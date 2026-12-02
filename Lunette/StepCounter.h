#pragma once
#include <Arduino.h>
#include <math.h>
#include "Config.h"

// ---------------------------------------------------------------------------
// StepCounter — turns raw accelerometer samples into step counts + cadence.
//
// Same relationship to Imu.h that Clock.h has to Rtc.h: Imu.h is the raw
// driver, this is the "what does the data actually mean" layer built on top of
// it. It takes ax/ay/az directly rather than a Qmi8658*, so it stays testable
// and reusable regardless of how/when samples get pumped in.
//
// WHO CALLS THIS, AND HOW OFTEN
// StepSampler.h, from a dedicated FreeRTOS task at a fixed STEP_SAMPLE_HZ.
// That fixed rate is load-bearing, not incidental: STEP_LP_ALPHA and
// STEP_ENV_DECAY are per-SAMPLE blend factors, so their real time constants
// are (1 / alpha*Hz). Feed this from a variable-rate caller — the main loop,
// say — and the filter and envelope silently change character with frame rate.
// It used to be fed exactly that way, and that is a large part of why the
// 2026-08-10 field run counted half the steps it should have.
//
// ===========================================================================
// THE TWO-STAGE DESIGN, AND WHY IT IS TWO STAGES
// ===========================================================================
//
// Stage 1 counts CYCLES of whatever oscillation dominates the wrist signal.
// Stage 2 decides whether one cycle means one step or two.
//
// That split exists because of a hard physical fact about wrists: while
// running, the arm swings ONCE PER STRIDE, but the feet land TWICE. A hand
// travelling ~0.5m at 1.4Hz experiences roughly 2g; the footfall impact that
// reaches the wrist is a few tenths of a g. So the biggest thing in the signal
// is usually the arm, not the feet, and any detector that simply finds the
// dominant rhythm counts strides and reports half your steps.
//
// This is exactly what the 2026-08-10 run did. 2.30 miles in 16:59 logged 1414
// steps: a cadence of 83.3/min, implying a 2.62m step. Doubled, it becomes
// 166.5/min and a 1.31m stride — textbook for that 7:23/mi pace. Counted over
// true was 50.0%.
//
// Stage 1: ADAPTIVE MIDPOINT DETECTION, not fixed thresholds.
//   Track a decaying max and min of the filtered magnitude; the threshold is
//   their midpoint and the hysteresis band is a FRACTION of their difference.
//   Everything scales with the signal, so one set of constants covers a stroll
//   and a sprint.
//
//   The previous fixed-threshold version could not do this. Simulated across a
//   cadence x arm-swing grid it read anywhere from 77% to 248% of true,
//   because its "latch breaker" timeout had quietly become the primary
//   mechanism: it free-ran at the timeout rate whenever the signal was
//   energetic, which happened to look correct in the narrow band where that
//   rate resembled a real cadence, and looked like nonsense everywhere else.
//   Fixed thresholds against a signal whose amplitude varies 10x across gaits
//   cannot be rescued by tuning; this is the structural fix.
//
// Stage 2: SECONDARY-PEAK EVIDENCE, not a blanket x2.
//   Between two consecutive cycles, count local maxima whose rise-and-fall
//   exceeds STEP_SEC_PROM_FRAC of the current envelope. Subtract the one that
//   IS the cycle. What remains is, on average:
//
//     ~1  the other footfall, sitting in the arm-swing trough
//          -> the cycle is a STRIDE -> two steps
//     ~0  nothing between peaks
//          -> the cycle is a FOOTFALL -> one step
//
//   Simulated, that evidence figure comes out 0.00-0.28 when arms are still
//   and 0.79-2.40 when they swing. The separation is wide enough to threshold
//   with hysteresis (STEP_DOUBLE_ON / _OFF) and not flap.
//
//   THIS IS WHY THE DOUBLING IS CONDITIONAL AND NOT A CONSTANT. Arms do not
//   always swing — hands in pockets, carrying a bag, pushing a stroller. Then
//   the arm-swing component collapses, stage 1 locks onto footfalls directly,
//   and an unconditional x2 would over-count by exactly 2x. A cadence sanity
//   gate (STEP_STRIDE_MIN_CPM..MAX_CPM) backs the evidence test up, since a
//   cycle rate above ~120/min cannot be a stride rate for any human gait.
//
// RESULT. Across a simulated grid of 9 cadences (60-220spm) x 8 arm-swing
// amplitudes, output is 96-100% of true footfalls, against 77-248% for the
// version this replaced. Steps accumulate INCREMENTALLY at the multiplier in
// force at the time, so a mid-run mode change never retroactively rewrites a
// count the user has already seen.
//
// KNOWN LIMIT: this counts rhythmic arm motion, and vigorous non-gait arm
// movement inside a started run will register. STEP_MIN_AMPLITUDE_G is the
// defence and is set at the knee of the tradeoff — raising it further starts
// dropping genuine slow walking before it removes much else.
// ---------------------------------------------------------------------------
class StepCounter {
public:
  void reset() {
    _init          = false;
    _cycles        = 0;
    _steps         = 0;
    _haveLastCycle = false;
    _lastCycleMs   = 0;
    _above         = false;
    _wasRising     = false;
    _peakPending   = false;
    _peaksThisCycle = 0;
    _swingEvidence = 0;
    _doubling      = false;
    _haveInterval  = false;
    _avgIntervalMs = 0;
    _windowMinDyn  =  1e9f;
    _windowMaxDyn  = -1e9f;
    _peakDyn       = 0;
  }

  // Feed one accelerometer sample (in g), at STEP_SAMPLE_HZ. Returns true the
  // instant a new CYCLE is detected (edge event), so a caller can react
  // directly — a buzzer tick, a UI flash — without polling steps() every frame.
  // Note that one true return may have added two to steps().
  bool update(float ax, float ay, float az, uint32_t now) {
    float mag = sqrtf(ax * ax + ay * ay + az * az);

    if (!_init) {
      // Seed everything from the first sample rather than ramping from zero,
      // which would otherwise spend the first second of a run reading as one
      // enormous fake step.
      _lp = _prev = _envMax = _envMin = _valley = _peak = mag;
      _init = true;
      return false;
    }

    // ---- filter ------------------------------------------------------------
    // Kills impact ringing, which would otherwise put spurious local maxima on
    // both flanks of every footfall. The corner has a floor: footfalls arrive
    // at 1-3.7Hz and arm swing at half that, so filtering too hard erases the
    // footfall content entirely. See STEP_LP_ALPHA in Config.h.
    _lp += STEP_LP_ALPHA * (mag - _lp);

    // ---- envelope ----------------------------------------------------------
    // Peaks jump to the signal and decay back slowly, so the envelope follows
    // a change of gait within a couple of seconds but is unmoved by any single
    // stride.
    if (_lp > _envMax) _envMax = _lp; else _envMax += STEP_ENV_DECAY * (_lp - _envMax);
    if (_lp < _envMin) _envMin = _lp; else _envMin += STEP_ENV_DECAY * (_lp - _envMin);

    float amp       = _envMax - _envMin;
    float threshold = (_envMax + _envMin) * 0.5f;
    float dyn       = _lp - threshold;

    // ---- stage 2 evidence: local maxima between cycles ---------------------
    // Prominence-gated so noise wiggles don't register: a maximum only counts
    // if the signal both rose into it and fell out of it by the same margin.
    float prom = STEP_SEC_PROM_FRAC * amp;
    bool rising = _lp > _prev;
    if (rising && !_wasRising) _valley = _prev;          // just passed a trough
    if (!rising && _wasRising) { _peak = _prev; _peakPending = true; }
    _wasRising = rising;
    if (_peakPending && (_peak - _lp) >= prom && (_peak - _valley) >= prom) {
      _peakPending = false;
      _peaksThisCycle++;
    }
    _prev = _lp;

    // ---- stage 1: cycle detection on a midpoint crossing --------------------
    // Counted on the DOWNWARD crossing. Either edge works; picking one and
    // requiring the signal to have been above the upper band first is what
    // makes it a Schmitt trigger rather than a comparator that chatters.
    bool stepped = false;
    if (_lp > threshold + STEP_HYST_FRAC * amp) {
      _above = true;
    } else if (_lp < threshold - STEP_HYST_FRAC * amp && _above) {
      _above = false;
      if (amp >= STEP_MIN_AMPLITUDE_G &&
          (!_haveLastCycle || (uint32_t)(now - _lastCycleMs) >= STEP_CYCLE_MIN_MS)) {
        recordInterval(now);
        _cycles++;
        _steps += _doubling ? 2 : 1;   // incremental: never rewrites history
        _lastCycleMs   = now;
        _haveLastCycle = true;
        stepped        = true;
        classify();
      }
    }

    _lastDyn = dyn;
    _lastMag = mag;
    _amp     = amp;
    _thr     = threshold;
    if (dyn > _peakDyn)      _peakDyn      = dyn;
    if (dyn > _windowMaxDyn) _windowMaxDyn = dyn;
    if (dyn < _windowMinDyn) _windowMinDyn = dyn;
    return stepped;
  }

  uint32_t steps()  const { return _steps; }
  uint32_t cycles() const { return _cycles; }

  // True when one detected cycle is being counted as two steps, i.e. the
  // detector believes it is locked to arm swing. Logged per run: if this is
  // false during a run where it should be true, the step count is half.
  bool  doubling()      const { return _doubling; }
  float swingEvidence() const { return _swingEvidence; }
  float amplitude()     const { return _amp; }

  float lastDyn()   const { return _lastDyn; }   // signal minus adaptive threshold
  float threshold() const { return _thr; }       // the adaptive midpoint itself
  float baseline()  const { return _thr; }       // kept for AppImuTest's bar
  float lastMag()   const { return _lastMag; }   // unfiltered, for the raw log
  float filtered()  const { return _lp; }
  bool  armed()     const { return !_above; }

  // Read-and-clear, for the per-second log row.
  float takePeakDyn() { float p = _peakDyn; _peakDyn = 0; return p; }
  void  takeDynEnvelope(float &lo, float &hi) {
    lo = (_windowMinDyn >  1e8f) ? 0 : _windowMinDyn;
    hi = (_windowMaxDyn < -1e8f) ? 0 : _windowMaxDyn;
    _windowMinDyn =  1e9f;
    _windowMaxDyn = -1e9f;
  }

  // STEP cadence, so it already includes the doubling — this is what the pace
  // display wants. cycleCpm() below is the raw detector rate, for the log.
  float cadenceSpm() const {
    if (!_haveInterval) return 0;
    return (60000.0f / _avgIntervalMs) * (_doubling ? 2.0f : 1.0f);
  }

  float cycleCpm() const {
    if (!_haveInterval) return 0;
    return 60000.0f / _avgIntervalMs;
  }

private:
  static constexpr float INTERVAL_EMA_ALPHA   = 0.30f;  // ~3-cycle smoothing
  static const uint32_t  MAX_SANE_INTERVAL_MS = 3000;   // longer gap = a pause

  void recordInterval(uint32_t now) {
    if (!_haveLastCycle) return;   // first cycle ever: no interval yet

    uint32_t interval = now - _lastCycleMs;
    if (interval > MAX_SANE_INTERVAL_MS) {
      // A long gap (paused, watch picked back up, first step of a run) — don't
      // let one stale interval poison the average. Start fresh.
      _haveInterval = false;
      return;
    }
    if (_haveInterval) _avgIntervalMs += INTERVAL_EMA_ALPHA * ((float)interval - _avgIntervalMs);
    else             { _avgIntervalMs = (float)interval; _haveInterval = true; }
  }

  // Decide, once per cycle, whether cycles are strides or footfalls.
  void classify() {
    // One of the peaks counted since the last cycle IS this cycle. What's left
    // over is the evidence for a second footfall hiding inside the cycle.
    float extra = (_peaksThisCycle > 0) ? (float)(_peaksThisCycle - 1) : 0.0f;
    _swingEvidence += STEP_SEC_EMA_ALPHA * (extra - _swingEvidence);
    _peaksThisCycle = 0;

    // Cadence sanity gate. No human strides more than about twice a second, so
    // a faster cycle rate cannot be a stride however the peaks look — this is
    // what stops a brisk footfall-locked walk from being doubled.
    float cpm = cycleCpm();
    bool rateIsStride = (cpm >= STEP_STRIDE_MIN_CPM && cpm <= STEP_STRIDE_MAX_CPM);

    // Asymmetric thresholds so a marginal signal doesn't oscillate between
    // modes, which would make the displayed distance visibly stutter.
    if (!_doubling) {
      if (rateIsStride && _swingEvidence >= STEP_DOUBLE_ON) _doubling = true;
    } else {
      if (!rateIsStride || _swingEvidence <= STEP_DOUBLE_OFF) _doubling = false;
    }
  }

  bool  _init = false;
  float _lp = 1, _prev = 1, _envMax = 1, _envMin = 1;
  float _valley = 0, _peak = 0;
  float _lastDyn = 0, _lastMag = 0, _amp = 0, _thr = 1;

  uint32_t _cycles = 0, _steps = 0;
  bool     _haveLastCycle = false;
  uint32_t _lastCycleMs   = 0;
  bool     _above = false;

  bool     _wasRising = false, _peakPending = false;
  int16_t  _peaksThisCycle = 0;
  float    _swingEvidence  = 0;
  bool     _doubling       = false;

  bool  _haveInterval  = false;
  float _avgIntervalMs = 0;

  float _peakDyn = 0, _windowMinDyn = 1e9f, _windowMaxDyn = -1e9f;
};
