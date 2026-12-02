#pragma once
#include <stdio.h>
#include <LittleFS.h>
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Imu.h"
#include "../../StepSampler.h"
#include "../../Settings.h"

// ---------------------------------------------------------------------------
// RunApp — elapsed time, distance, and live pace, driven by StepSampler.h.
//
// STATE MACHINE
// Idle (nothing started, or a run just finished) -> tap START -> Running ->
// tap -> Paused -> tap -> Running again, or long-press while Paused -> Idle
// (ends the run and snapshots it as the "last run" recap shown on the Idle
// screen). Idle also reaches Calibrating, via the CAL button. Swipe-up (the
// system "back" gesture) is deliberately blocked while Running, and only works
// from Idle/Paused/Calibrating.
//
// WHY BLOCK BACK WHILE RUNNING
// So a stray swipe can't lose your run. Note that this used to have a second,
// mechanical reason — AppManager only calls update() on the FOREGROUND app
// (see App.h), and this app's IMU polling happened in update(), so swiping
// away silently stopped accumulating steps while elapsed time kept counting.
// That reason is GONE: sampling now lives on StepSampler's own task and keeps
// running regardless of which app is on screen. The gesture stays blocked
// anyway, because "don't throw away someone's run on one errant swipe" was
// always the better half of the argument.
//
// WHAT DISTANCE ACTUALLY IS
// There's no GPS here — distance is step count x Settings::runStepMeters, one
// per-person constant. The CALIBRATE screen is how it gets set: finish a run
// over a route whose true length you know, enter that length, and the app
// back-solves the stride and saves it.
//
// Live pace is NOT distance-over-time; it's the sampler's smoothed cadence x
// step length, which responds in a couple of steps rather than needing a
// meaningful stretch of distance to settle — the standard approach for a wrist
// pedometer with no independent speed reference. The recap screen shown after
// finishing uses the other definition (true elapsed / true distance) since by
// then both numbers are final and an average is the more honest summary than
// whatever the cadence happened to be at the last instant.
//
// A NOTE ON TRUSTING ANY OF THIS
// A 2.30 mile test run on 2026-08-10 displayed 0.81 mi. The stride constant
// was not the problem — the step COUNT was, by roughly 3x, because sampling
// was bound to the render loop. That is fixed in StepSampler.h. The two
// defenses that keep it from recurring silently live here: the LOG toggle,
// which records what the sampler actually achieved, and the calibration
// screen's refusal to accept an anatomically impossible stride, which turns
// "distance is mysteriously wrong" into "your step count is wrong, here's the
// number that proves it".
// ---------------------------------------------------------------------------
// Calibration stepper labels and their increments, declared once and side by
// side so the drawing and the hit-testing cannot drift apart. At namespace
// scope with internal linkage rather than as class members: a static array
// member would need an out-of-class definition on the pre-C++17 toolchains
// this sketch may still be built with, which a header-only app can't provide
// cleanly.
namespace RunCal {
  static const uint8_t BTNS      = 6;
  static const char   *LABELS[6] = {"-1", "-.1", "-.01", "+.01", "+.1", "+1"};
  static const float   DELTAS[6] = {-1.0f, -0.1f, -0.01f, 0.01f, 0.1f, 1.0f};
}

class RunApp : public App {
public:
  const char *id()   const override { return "run"; }
  const char *name() const override { return "Run"; }

  void attach(const SystemServices &sys) override {
    _sampler  = sys.steps;
    _settings = sys.settings;
  }

  void onEnter() override {
    // Persisted in this app's own NVS namespace rather than system Settings:
    // it's a debugging affordance for one app, not a system preference, and
    // App::storage() already scopes it safely (see App.h).
    _logging = storage().getBool("log", false);
    if (_sampler) _sampler->setLogging(_logging);
  }

  void update(uint32_t now) override {
    if (_state != RunState::Running) return;

    // No IMU polling here any more. The sampler task has been reading the
    // chip at a fixed STEP_SAMPLE_HZ this whole time, independent of how often
    // (or whether) this runs.
    if (_logging) writeLogRow(now);

    // Only repaint once the displayed second actually changes. A running
    // screen can be on-wrist for the length of an entire run, so this is worth
    // doing properly rather than marking dirty every loop.
    uint32_t sec = elapsedMs(now) / 1000;
    if (sec != _lastRenderedSec) {
      _lastRenderedSec = sec;
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    uint32_t now = millis();

    UI::header(g, "RUN");

    g->setTextSize(1);
    g->setTextColor(_state == RunState::Running ? Theme::GOOD
                    : _state == RunState::Paused ? Theme::WARN
                                                  : Theme::TEXT_DIM);
    UI::rightText(g, SCREEN_W - Theme::PAD, Theme::PAD,
                  _state == RunState::Running     ? "RUNNING"
                  : _state == RunState::Paused    ? "PAUSED"
                  : _state == RunState::Calibrating ? "CALIBRATE"
                                                    : "READY");

    switch (_state) {
      case RunState::Idle:        renderIdle(g);          break;
      case RunState::Calibrating: renderCalibrate(g);     break;
      default:                    renderActive(g, now);   break;
    }
  }

  bool onEvent(const InputEvent &e) override {
    uint32_t now = millis();

    if (_state == RunState::Calibrating) return onCalibrateEvent(e);

    if (e.type == EventType::Tap) {
      switch (_state) {
        case RunState::Idle:    onIdleTap(e, now); break;
        case RunState::Running: pause(now);        break;
        case RunState::Paused:  resume(now);       break;
        default: break;
      }
      display->markDirty();
      return true;
    }

    if (e.type == EventType::LongPress && _state == RunState::Paused) {
      finish(now);
      display->markDirty();
      return true;
    }

    // See the class comment for why this specific gesture, in this specific
    // state, is the one thing this screen refuses to hand off.
    if (e.type == EventType::SwipeUp && _state == RunState::Running) {
      return true;
    }

    return false;
  }

private:
  enum class RunState { Idle, Running, Paused, Calibrating };

  static constexpr float METERS_PER_MILE = 1609.344f;

  // ---- state transitions ---------------------------------------------------

  void start(uint32_t now) {
    _state = RunState::Running;
    _startMs = now;
    _pausedTotalMs = 0;
    _lastRenderedSec = (uint32_t)-1;   // force the first tick to repaint
    _lastLogSec = (uint32_t)-1;

    if (_sampler) {
      _sampler->setLogging(_logging);
      _sampler->start();
    }
    if (_logging) openLog();
  }

  void pause(uint32_t now) {
    _pauseStartMs = now;
    _state = RunState::Paused;
    if (_sampler) _sampler->setActive(false);
  }

  void resume(uint32_t now) {
    _pausedTotalMs += now - _pauseStartMs;
    _state = RunState::Running;
    if (_sampler) _sampler->setActive(true);
  }

  void finish(uint32_t now) {
    uint32_t elapsed = elapsedMs(now);
    float    dist    = distanceMiles();

    StepSnapshot s = snap();

    _lastElapsedMs      = elapsed;
    _lastDistanceMiles  = dist;
    // True run average, not the last live cadence reading — see the class
    // comment on why this differs from what renderActive() shows.
    _lastAvgPaceMinPerMi = (dist > 0.01f) ? ((elapsed / 60000.0f) / dist) : 0;
    _lastSteps           = s.steps;
    _lastSampleHz        = s.sampleHz;
    _lastDoubling        = s.doubling;
    _haveLastRun         = true;

    if (_sampler) _sampler->stop();
    if (_logging) { dumpRaw(); closeLog(); }

    _state = RunState::Idle;
  }

  // ---- live derived values --------------------------------------------------

  StepSnapshot snap() const {
    return _sampler ? _sampler->snapshot() : StepSnapshot{};
  }

  uint32_t elapsedMs(uint32_t now) const {
    switch (_state) {
      case RunState::Running: return now - _startMs - _pausedTotalMs;
      case RunState::Paused:  return _pauseStartMs - _startMs - _pausedTotalMs;
      default:                return 0;
    }
  }

  float distanceMiles() const {
    if (!_settings) return 0;
    return (snap().steps * _settings->runStepMeters) / METERS_PER_MILE;
  }

  // Instantaneous-ish pace from smoothed cadence, not distance/time — see
  // class comment. Returns 0 (renders as "--:--") until cadence has settled.
  float livePaceMinPerMile() const {
    if (!_settings) return 0;
    float spm = snap().cadenceSpm;
    if (spm <= 0) return 0;
    float speedMPerMin = spm * _settings->runStepMeters;
    if (speedMPerMin <= 0.0f) return 0;
    return METERS_PER_MILE / speedMPerMin;
  }

  // ---- formatting -----------------------------------------------------------

  static void formatDuration(uint32_t ms, char *buf, size_t bufSize) {
    uint32_t totalSec = ms / 1000;
    uint32_t h = totalSec / 3600;
    uint32_t m = (totalSec % 3600) / 60;
    uint32_t s = totalSec % 60;
    if (h > 0) snprintf(buf, bufSize, "%lu:%02lu:%02lu", (unsigned long)h, (unsigned long)m, (unsigned long)s);
    else       snprintf(buf, bufSize, "%lu:%02lu", (unsigned long)m, (unsigned long)s);
  }

  // minPerMile <= 0 covers "no data yet"; the upper bound covers a near-zero
  // cadence producing an enormous, meaningless pace rather than a merely
  // large one.
  static void formatPace(float minPerMile, char *buf, size_t bufSize) {
    if (!(minPerMile > 0.0f) || minPerMile > 99.0f) {
      snprintf(buf, bufSize, "--:--");
      return;
    }
    uint32_t totalSec = (uint32_t)(minPerMile * 60.0f + 0.5f);
    snprintf(buf, bufSize, "%lu:%02lu", (unsigned long)(totalSec / 60), (unsigned long)(totalSec % 60));
  }

  // ---- idle screen ----------------------------------------------------------

  void renderIdle(Arduino_GFX *g) {
    char buf[24];

    if (_haveLastRun) {
      int16_t y = 50;

      g->setTextSize(1);
      g->setTextColor(Theme::ACCENT);
      g->setCursor(Theme::PAD, y);
      g->print("LAST RUN");
      y += 18;

      formatDuration(_lastElapsedMs, buf, sizeof(buf));
      g->setTextSize(3);
      g->setTextColor(Theme::TEXT);
      g->setCursor(Theme::PAD, y);
      g->print(buf);
      y += 30;

      g->setTextSize(2);
      g->setTextColor(Theme::TEXT);
      g->setCursor(Theme::PAD, y);
      g->printf("%.2f mi", _lastDistanceMiles);
      y += 22;

      formatPace(_lastAvgPaceMinPerMi, buf, sizeof(buf));
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD, y);
      g->printf("%s /mi  -  %lu steps", buf, (unsigned long)_lastSteps);
      y += 12;

      // The health line, and it judges on ONE thing: achieved sample rate. A
      // run sampled below STEP_SAMPLE_HZ produced a step count that should not
      // be trusted and above all must not be used to calibrate a stride.
      //
      // The x1/x2 flag is printed alongside because it is the other thing
      // that can silently halve a run: if it read x1 for a run you did with
      // arms swinging, the count is half and the stride you calibrate from it
      // would be double. See StepCounter.h.
      bool healthy = _lastSampleHz >= STEP_SAMPLE_HZ * 0.9f;
      g->setTextColor(healthy ? Theme::TEXT_DIM : Theme::WARN);
      g->setCursor(Theme::PAD, y);
      g->printf("%.0f Hz%s  -  x%d", _lastSampleHz,
                healthy ? "" : " LOW", _lastDoubling ? 2 : 1);
    } else {
      g->setTextSize(2);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD, 96);
      g->print("Ready to run?");
    }

    _startBtn = UI::button(g, Theme::PAD, 158, SCREEN_W - 2 * Theme::PAD, 42,
                           "START", true, 2);

    // CAL is only meaningful with a finished run to calibrate against; with
    // no step count there is nothing to divide by.
    int16_t bw = (SCREEN_W - 2 * Theme::PAD - 8) / 2;
    if (_haveLastRun) {
      _calBtn = UI::button(g, Theme::PAD, 210, bw, 34, "CAL", false, 1);
    } else {
      _calBtn = UI::Rect{0, 0, 0, 0};
    }
    snprintf(buf, sizeof(buf), "LOG %s", _logging ? "ON" : "OFF");
    _logBtn = UI::button(g, Theme::PAD + bw + 8, 210, bw, 34, buf, _logging, 1);

    UI::hint(g, "swipe up to exit");
  }

  void onIdleTap(const InputEvent &e, uint32_t now) {
    if (_haveLastRun && UI::hit(e.x, e.y, _calBtn, 4)) {
      beginCalibrate();
      return;
    }
    if (UI::hit(e.x, e.y, _logBtn, 4)) {
      _logging = !_logging;
      // One NVS write per toggle, on a deliberate user action — the rule from
      // App::storage(). Never from update() or render().
      storage().putBool("log", _logging);
      if (_sampler) _sampler->setLogging(_logging);
      return;
    }
    if (UI::hit(e.x, e.y, _startBtn, 4)) {
      start(now);
      return;
    }
  }

  // ---- active screen --------------------------------------------------------

  void renderActive(Arduino_GFX *g, uint32_t now) {
    char buf[16];
    int16_t y = 54;
    StepSnapshot s = snap();

    label(g, y, "TIME");
    y += 16;
    formatDuration(elapsedMs(now), buf, sizeof(buf));
    value(g, y, buf);
    y += 38;

    label(g, y, "PACE");
    y += 16;
    formatPace(livePaceMinPerMile(), buf, sizeof(buf));
    g->setTextSize(3);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, y);
    g->printf("%s /mi", buf);
    y += 38;

    label(g, y, "DISTANCE");
    y += 16;
    g->setTextSize(3);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, y);
    g->printf("%.2f mi", distanceMiles());
    y += 34;

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, y);
    g->printf("%lu steps  -  %.0f spm", (unsigned long)s.steps, s.cadenceSpm);
    y += 14;

    // Live sampler health, only while logging — the number that says whether
    // to believe the three big figures above it.
    if (_logging) {
      bool healthy = s.sampleHz >= STEP_SAMPLE_HZ * 0.9f;
      g->setTextColor(healthy ? Theme::GOOD : Theme::WARN);
      g->setCursor(Theme::PAD, y);
      g->printf("LOG %.0fHz f%lu x%d ev%.1f", s.sampleHz,
                (unsigned long)s.readFails, s.doubling ? 2 : 1, s.swingEvidence);
    }

    UI::hint(g, _state == RunState::Running ? "tap to pause"
                                            : "tap resume, hold to end");
  }

  void label(Arduino_GFX *g, int16_t y, const char *text) {
    g->setTextSize(1);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, y);
    g->print(text);
  }

  void value(Arduino_GFX *g, int16_t y, const char *text) {
    g->setTextSize(3);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, y);
    g->print(text);
  }

  // ---- calibration ----------------------------------------------------------
  //
  // Back-solves the stride from a run you already did and a distance you
  // already know: metersPerStep = (true miles * 1609.344) / steps.
  //
  // The screen shows that quotient live, as you dial the distance in, and
  // colours it against the anatomical bounds. That readout is the real feature.
  // The 2026-08-10 test run would have displayed "= 2.62 m/step" in orange with
  // "impossible - step count is wrong" underneath, which is a diagnosis, where
  // a bare distance field would have silently accepted the number and buried
  // the actual defect under a plausible-looking calibration.

  static constexpr float CAL_MIN_MILES = 0.05f;
  static constexpr float CAL_MAX_MILES = 99.0f;

  void beginCalibrate() {
    // Seed from what the watch thought, so the adjustment is a correction
    // rather than an entry from zero.
    _calMiles = (_lastDistanceMiles > CAL_MIN_MILES) ? _lastDistanceMiles : 1.00f;
    _calSaved = false;
    _state = RunState::Calibrating;
  }

  float calStrideMeters() const {
    if (_lastSteps == 0) return 0;
    return (_calMiles * METERS_PER_MILE) / (float)_lastSteps;
  }

  void renderCalibrate(Arduino_GFX *g) {
    char buf[32];
    float stride = calStrideMeters();
    bool  ok = (stride >= RUN_STEP_METERS_MIN && stride <= RUN_STEP_METERS_MAX);

    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, "ACTUAL DISTANCE", 50, 1);

    snprintf(buf, sizeof(buf), "%.2f mi", _calMiles);
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, buf, 66, 3);

    // Six steppers, coarse to fine and back. Buttons are 32px wide, which is
    // narrow — hence the generous slop passed to UI::hit in the tap handler.
    int16_t bw = 32, gap = 3;
    int16_t x0 = (SCREEN_W - (RunCal::BTNS * bw + (RunCal::BTNS - 1) * gap)) / 2;
    for (uint8_t i = 0; i < RunCal::BTNS; i++) {
      _calBtns[i] = UI::button(g, x0 + i * (bw + gap), 100, bw, 40, RunCal::LABELS[i], false, 1);
    }

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    snprintf(buf, sizeof(buf), "from %lu steps", (unsigned long)_lastSteps);
    UI::centerText(g, buf, 152, 1);

    snprintf(buf, sizeof(buf), "= %.2f m / step", stride);
    g->setTextColor(ok ? Theme::GOOD : Theme::WARN);
    UI::centerText(g, buf, 166, 1);

    if (!ok) {
      g->setTextColor(Theme::WARN);
      if (stride > RUN_STEP_METERS_MAX) {
        // The 2026-08-10 case. Steps missing, not stride wrong.
        UI::centerText(g, "impossible stride -", 182, 1);
        UI::centerText(g, "steps were UNDER-counted", 194, 1);
      } else {
        UI::centerText(g, "impossible stride -", 182, 1);
        UI::centerText(g, "steps were OVER-counted", 194, 1);
      }
    } else if (_calSaved) {
      g->setTextColor(Theme::GOOD);
      UI::centerText(g, "saved", 188, 1);
    }

    _calSaveBtn = UI::button(g, Theme::PAD, 210, SCREEN_W - 2 * Theme::PAD, 38,
                             ok ? "SAVE" : "CAN'T SAVE", ok, 2);

    UI::hint(g, "swipe up to cancel");
  }

  bool onCalibrateEvent(const InputEvent &e) {
    if (e.type == EventType::SwipeUp) {
      _state = RunState::Idle;
      display->markDirty();
      return true;
    }
    if (e.type != EventType::Tap) return true;   // swallow everything else

    for (uint8_t i = 0; i < RunCal::BTNS; i++) {
      if (UI::hit(e.x, e.y, _calBtns[i], 6)) {
        _calMiles += RunCal::DELTAS[i];
        if (_calMiles < CAL_MIN_MILES) _calMiles = CAL_MIN_MILES;
        if (_calMiles > CAL_MAX_MILES) _calMiles = CAL_MAX_MILES;
        _calSaved = false;
        display->markDirty();
        return true;
      }
    }

    if (UI::hit(e.x, e.y, _calSaveBtn, 4) && _settings) {
      // saveStepMeters() re-checks the bounds itself and is the authority —
      // the greyed-out button is a courtesy, not the enforcement.
      if (_settings->saveStepMeters(calStrideMeters())) {
        _calSaved = true;
        // Restate the finished run in the new units, so the recap the user
        // returns to agrees with what they just calibrated.
        _lastDistanceMiles = (_lastSteps * _settings->runStepMeters) / METERS_PER_MILE;
        _lastAvgPaceMinPerMi = (_lastDistanceMiles > 0.01f)
                                   ? ((_lastElapsedMs / 60000.0f) / _lastDistanceMiles)
                                   : 0;
      }
      display->markDirty();
      return true;
    }

    return true;
  }

  // ---- diagnostic logging ---------------------------------------------------
  //
  // All file I/O happens HERE, on the main loop, never on the sampler task —
  // a LittleFS write blocks for tens of milliseconds and would corrupt the
  // very sampling cadence the log exists to measure.
  //
  // Each run truncates the previous log. One run's data at a time keeps flash
  // usage bounded and means the file on the watch is always the run you just
  // did rather than an unbounded append of every run since the last reflash.

  void openLog() {
    _logFile = LittleFS.open(STEP_LOG_PATH, "w");
    if (!_logFile) {
      Serial.println("[run] could not open " STEP_LOG_PATH);
      return;
    }
    // Stamp the tuning constants into the file. A log is close to useless six
    // weeks later if you can't tell which thresholds produced it.
    _logFile.printf("# lunette run log  hz=%d lp=%.2f env=%.3f hyst=%.2f "
                    "minamp=%.2f cyclemin=%d prom=%.2f on=%.2f off=%.2f stride=%.3f\n",
                    STEP_SAMPLE_HZ, STEP_LP_ALPHA, STEP_ENV_DECAY, STEP_HYST_FRAC,
                    STEP_MIN_AMPLITUDE_G, STEP_CYCLE_MIN_MS, STEP_SEC_PROM_FRAC,
                    STEP_DOUBLE_ON, STEP_DOUBLE_OFF,
                    _settings ? _settings->runStepMeters : 0.0f);
    _logFile.println("sec,steps,cycles,cadence_spm,cycle_cpm,doubling,evidence,"
                     "amplitude,sample_hz,dyn_lo,dyn_hi,reads,fails");
    _logFile.flush();
  }

  void writeLogRow(uint32_t now) {
    if (!_logFile) return;
    uint32_t sec = elapsedMs(now) / 1000;
    if (sec == _lastLogSec) return;
    _lastLogSec = sec;

    StepSnapshot s = snap();
    float lo = 0, hi = 0;
    if (_sampler) _sampler->takeDynEnvelope(lo, hi);

    _logFile.printf("%lu,%lu,%lu,%.1f,%.1f,%d,%.2f,%.3f,%.1f,%.3f,%.3f,%lu,%lu\n",
                    (unsigned long)sec, (unsigned long)s.steps,
                    (unsigned long)s.cycles, s.cadenceSpm, s.cycleCpm,
                    s.doubling ? 1 : 0, s.swingEvidence, s.amplitude,
                    s.sampleHz, lo, hi,
                    (unsigned long)s.reads, (unsigned long)s.readFails);
    // Flushed every row. A run that ends with a flat battery or a crash is
    // exactly the run whose log you most want, and buffering would lose it.
    _logFile.flush();
  }

  // Dumps the sampler's ring — the last STEP_RAW_CAPTURE_SEC of the run — for
  // offline replay. Streams one sample at a time (see StepSampler::rawAt) so
  // it costs no buffer. Blocks for a few hundred ms; acceptable exactly once,
  // at the end of a run, on a screen that's about to change anyway.
  void dumpRaw() {
    if (!_sampler) return;
    size_t n = _sampler->rawCount();
    if (n == 0) return;

    File f = LittleFS.open(STEP_RAW_PATH, "w");
    if (!f) {
      Serial.println("[run] could not open " STEP_RAW_PATH);
      return;
    }
    f.printf("# last %us at %dHz, milli-g\n", (unsigned)STEP_RAW_CAPTURE_SEC, STEP_SAMPLE_HZ);
    f.println("i,mag_mg,dyn_mg");
    StepSampler::RawSample rs;
    for (size_t i = 0; i < n; i++) {
      if (!_sampler->rawAt(i, rs)) break;
      f.printf("%u,%d,%d\n", (unsigned)i, rs.magMg, rs.dynMg);
    }
    f.close();
    Serial.printf("[run] wrote %u raw samples to %s\n", (unsigned)n, STEP_RAW_PATH);
  }

  void closeLog() {
    if (_logFile) _logFile.close();
  }

  // ---- members --------------------------------------------------------------

  StepSampler *_sampler  = nullptr;
  Settings    *_settings = nullptr;

  RunState _state = RunState::Idle;

  uint32_t _startMs         = 0;
  uint32_t _pausedTotalMs   = 0;
  uint32_t _pauseStartMs    = 0;
  uint32_t _lastRenderedSec = (uint32_t)-1;

  bool     _haveLastRun         = false;
  uint32_t _lastElapsedMs       = 0;
  float    _lastDistanceMiles   = 0;
  float    _lastAvgPaceMinPerMi = 0;
  uint32_t _lastSteps           = 0;
  float    _lastSampleHz        = 0;
  bool     _lastDoubling        = false;

  // Hit rects, written by render*() and read by the tap handlers, so the
  // geometry is stated once — the convention UI::button()'s return value
  // exists to support.
  UI::Rect _startBtn   = {0, 0, 0, 0};
  UI::Rect _calBtn     = {0, 0, 0, 0};
  UI::Rect _logBtn     = {0, 0, 0, 0};
  UI::Rect _calBtns[RunCal::BTNS] = {};
  UI::Rect _calSaveBtn = {0, 0, 0, 0};

  float _calMiles = 1.0f;
  bool  _calSaved = false;

  bool     _logging    = false;
  File     _logFile;
  uint32_t _lastLogSec = (uint32_t)-1;
};
