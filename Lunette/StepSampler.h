#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "Config.h"
#include "Imu.h"
#include "StepCounter.h"

// ---------------------------------------------------------------------------
// StepSampler — reads the IMU at a fixed rate on its own FreeRTOS task and
// drives StepCounter from it.
//
// WHY THIS EXISTS
// This is the touch-task fix again, applied to the other time-critical sensor
// on the same bus, for the same underlying reason: a sensor whose data has a
// deadline cannot be serviced from loop(), because loop()'s period is set by
// display.flush()'s blocking SPI transfer and by whatever else happened to be
// pumped that pass (Net, Bt, the AMS GATT discovery, the catalog GET).
//
// The concrete failure: AppRun::update() used to read ONE IMU sample per
// main-loop pass and feed it straight to StepCounter. A footfall spike lasts
// roughly 50-80ms. At a nominal 30fps render cadence that is barely two
// samples per spike, and on any frame where flush() or a network call ran long
// it was zero — so peaks were missed outright, and the ones that were caught
// arrived with enough jitter that the hysteresis detector's re-arm condition
// was frequently never observed. A 2.30 mile test run recorded 1414 steps
// against an expected ~3200.
//
// Here the IMU is read every STEP_SAMPLE_PERIOD_MS by a task that does not
// care what the renderer is doing, and the achieved rate is measured and
// logged so this can never again be a silent assumption.
//
// THREADING CONTRACT
//   - The task runs on core 0 (APP_CPU) alongside the touch task, off core 1
//     where Arduino's loopTask lives. Priority 2, matching touch: above
//     loopTask's default 1 so a busy render loop cannot delay its wakeup.
//   - Imu::read() takes I2cBus::Guard internally, which is what keeps this
//     task's I2C transaction from interleaving with the 2ms touch task's and
//     with Clock::tick()'s RTC read. This class deliberately does NOT hold its
//     own mutex across that call: holding two locks in an order nothing else
//     agrees on is how deadlocks get built. Read first, then lock, then
//     publish.
//   - Everything a reader touches goes through snapshot(), guarded by _mutex.
//     Callers get a consistent copy rather than fields that may have been
//     rewritten halfway through being read. A 32-bit step count would in
//     practice be atomic on this core, but steps/cadence/rate are read
//     TOGETHER and rendered as one coherent screen, and it is the tearing
//     between them that would look like a bug.
//
// The task is created once and lives for the boot. Running is gated by an
// _active flag rather than by creating and deleting the task per run: task
// teardown while it may be mid-I2C-transaction is a much sharper edge than an
// idle task waking 50 times a second to check a bool.
// ---------------------------------------------------------------------------

// One coherent read of everything the sampler knows.
struct StepSnapshot {
  uint32_t steps        = 0;
  float    cadenceSpm   = 0;
  float    lastDyn      = 0;
  float    baseline     = 0;
  bool     armed        = true;
  bool     active       = false;

  // ---- diagnostics, all surfaced in the run log ----
  float    sampleHz     = 0;   // MEASURED, not STEP_SAMPLE_HZ. The whole point.
  uint32_t reads        = 0;   // successful IMU reads this run
  uint32_t readFails    = 0;   // I2C transactions that came back short
  uint32_t cycles       = 0;   // raw detector cycles, before any doubling
  bool     doubling     = false; // is one cycle being counted as two steps?
  float    swingEvidence = 0;  // secondary peaks per cycle; drives `doubling`
  float    amplitude    = 0;   // envelope height, g — the signal it all scales to
  float    cycleCpm     = 0;   // cycles/min, i.e. stride rate when doubling
};

class StepSampler {
public:
  static const uint32_t TASK_STACK = 4096;

  // Safe to call with a null or absent IMU: the task starts either way and
  // simply never produces samples, which keeps AppRun's "no IMU" path a
  // display concern rather than a lifecycle one.
  void begin(Qmi8658 *imu) {
    _imu = imu;
    if (_mutex == nullptr) _mutex = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(taskFn, "step_svc", TASK_STACK, this, 2,
                            &_taskHandle, 0 /* APP_CPU */);
  }

  // ---- run lifecycle, called from the main loop ---------------------------

  void start() {
    Lock l(_mutex);
    _counter.reset();
    _active       = true;
    _reads        = 0;
    _readFails    = 0;
    _rateReads    = 0;
    _rateWindowMs = millis();
    _measuredHz   = 0;
    _rawCount     = 0;
    _rawHead      = 0;
  }

  // Pausing stops sampling outright rather than sampling-and-discarding. A
  // paused run's step count must not move, and the cadence EMA must not be
  // fed the enormous interval that spans the pause — StepCounter already
  // discards intervals over MAX_SANE_INTERVAL_MS, so a resume starts a fresh
  // cadence average by itself.
  void setActive(bool on) {
    Lock l(_mutex);
    _active = on;
    if (on) _rateWindowMs = millis();
  }

  void stop() {
    Lock l(_mutex);
    _active = false;
  }

  bool active() const { return _active; }

  StepSnapshot snapshot() {
    Lock l(_mutex);
    StepSnapshot s;
    s.steps        = _counter.steps();
    s.cadenceSpm   = _counter.cadenceSpm();
    s.lastDyn      = _counter.lastDyn();
    s.baseline     = _counter.baseline();
    s.armed        = _counter.armed();
    s.cycles        = _counter.cycles();
    s.doubling      = _counter.doubling();
    s.swingEvidence = _counter.swingEvidence();
    s.amplitude     = _counter.amplitude();
    s.cycleCpm      = _counter.cycleCpm();
    s.active       = _active;
    s.sampleHz     = _measuredHz;
    s.reads        = _reads;
    s.readFails    = _readFails;
    return s;
  }

  // Read-and-clear dyn envelope for the per-second log row. Kept here rather
  // than on the snapshot because it mutates.
  void takeDynEnvelope(float &lo, float &hi) {
    Lock l(_mutex);
    _counter.takeDynEnvelope(lo, hi);
  }

  // ---- raw capture ring ---------------------------------------------------
  // Holds the last STEP_RAW_CAPTURE_SEC of samples so a finished run can dump
  // the tail — the steady-state part — for offline replay. Storing milli-g in
  // int16 rather than float halves the buffer and still resolves 0.001g,
  // which is 60x finer than the smallest threshold we tune against.

  struct RawSample {
    int16_t magMg;   // unfiltered |a|, milli-g
    int16_t dynMg;   // filtered |a| - baseline, milli-g
  };

  // One sample by chronological index, 0 being the oldest still retained.
  //
  // Deliberately not a bulk copyRaw(buffer, n): the ring is STEP_RAW_CAPTURE_N
  // entries and a caller-side copy of it would be several KB of stack on
  // loopTask, whose default is only 8KB. Streaming it one sample at a time
  // costs a mutex round-trip per sample and no memory at all, and the only
  // caller writes each one straight to a file.
  bool rawAt(size_t i, RawSample &out) {
    Lock l(_mutex);
    if (i >= _rawCount) return false;
    // _rawHead is the next write slot, so once the ring has wrapped the oldest
    // retained sample sits exactly there.
    size_t start = (_rawCount < STEP_RAW_CAPTURE_N) ? 0 : _rawHead;
    out = _raw[(start + i) % STEP_RAW_CAPTURE_N];
    return true;
  }

  size_t rawCount() {
    Lock l(_mutex);
    return _rawCount;
  }

  void setLogging(bool on) {
    Lock l(_mutex);
    _logging = on;
  }

private:
  // Tiny RAII lock, same reasoning as I2cBus::Guard: an early return must not
  // be able to leak the mutex.
  class Lock {
  public:
    explicit Lock(SemaphoreHandle_t m) : _m(m) {
      if (_m) xSemaphoreTake(_m, portMAX_DELAY);
    }
    ~Lock() { if (_m) xSemaphoreGive(_m); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
  private:
    SemaphoreHandle_t _m;
  };

  static void taskFn(void *arg) {
    StepSampler *self = static_cast<StepSampler *>(arg);
    const TickType_t period = pdMS_TO_TICKS(STEP_SAMPLE_PERIOD_MS);
    TickType_t lastWake = xTaskGetTickCount();
    for (;;) {
      self->tick();
      // vTaskDelayUntil, not vTaskDelay: the wakeup is anchored to an absolute
      // schedule, so the time tick() itself takes does not accumulate into the
      // period. That is the difference between "50Hz" and "50Hz minus however
      // long the I2C bus was busy", and the latter is the drift this whole
      // class exists to eliminate.
      vTaskDelayUntil(&lastWake, period);
    }
  }

  void tick() {
    if (!_active || !_imu || !_imu->present()) return;

    // I2C first, WITHOUT our mutex held — see the threading contract above.
    ImuSample s;
    bool ok = _imu->read(s);
    uint32_t now = millis();

    Lock l(_mutex);
    if (!_active) return;            // stopped while we were on the bus
    if (!ok) { _readFails++; return; }
    _reads++;
    _rateReads++;

    _counter.update(s.ax, s.ay, s.az, now);

    if (_logging) {
      _raw[_rawHead].magMg = (int16_t)(_counter.lastMag() * 1000.0f);
      _raw[_rawHead].dynMg = (int16_t)(_counter.lastDyn() * 1000.0f);
      _rawHead = (_rawHead + 1) % STEP_RAW_CAPTURE_N;
      if (_rawCount < STEP_RAW_CAPTURE_N) _rawCount++;
    }

    // Achieved rate over a rolling one-second window. This is the single most
    // useful number in the whole log: if it reads well under STEP_SAMPLE_HZ,
    // no amount of threshold tuning will fix the step count, because the
    // samples the detector needs were never taken.
    uint32_t elapsed = now - _rateWindowMs;
    if (elapsed >= 1000) {
      _measuredHz   = (_rateReads * 1000.0f) / (float)elapsed;
      _rateReads    = 0;
      _rateWindowMs = now;
    }
  }

  Qmi8658          *_imu        = nullptr;
  TaskHandle_t      _taskHandle = nullptr;
  SemaphoreHandle_t _mutex      = nullptr;

  StepCounter _counter;
  volatile bool _active  = false;
  bool          _logging = false;

  uint32_t _reads        = 0;
  uint32_t _readFails    = 0;
  uint32_t _rateReads    = 0;
  uint32_t _rateWindowMs = 0;
  float    _measuredHz   = 0;

  RawSample _raw[STEP_RAW_CAPTURE_N];
  size_t    _rawHead  = 0;
  size_t    _rawCount = 0;
};
