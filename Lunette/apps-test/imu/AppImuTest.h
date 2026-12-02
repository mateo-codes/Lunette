#pragma once
#include <math.h>
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Imu.h"
#include "../../StepCounter.h"

// ---------------------------------------------------------------------------
// ImuTestApp — live readout of the QMI8658 plus the step detector built on
// top of it. Same job AppTouchTest.h does for the touch chip: confirm the
// driver actually works, and now also a tuning tool for StepCounter.h before
// anything (pace math, a real running screen) trusts its output.
//
// The magnitude bar is the exact signal StepCounter.h thresholds against,
// with tick marks at the adaptive threshold and its hysteresis band, so a
// mis-scaled detector is visible directly against the live signal instead
// of having to reason about it from the step count alone. The step counter resets
// every time this screen is entered, so each look is a clean session.
//
// DO NOT TUNE ANYTHING AGAINST THE STEP COUNT ON THIS SCREEN. It keeps its OWN
// StepCounter, fed from update(), which means fed at the render loop's rate —
// whereas the real one (StepSampler.h) is fed at a fixed STEP_SAMPLE_HZ.
// STEP_LP_ALPHA and STEP_ENV_DECAY are per-SAMPLE blend factors, so at a
// different, jittery rate the filter and envelope here have materially
// different time constants and this counter will disagree with the Run app's.
// That disagreement is not a bug in either one.
//
// The live |a| bar and the raw axis readout are still exactly right, and are
// what this screen is for: confirming the chip is alive and seeing the signal
// envelope. For threshold tuning, use the Run app's LOG toggle and read
// STEP_LOG_PATH — that records the detector as it actually runs.
// ---------------------------------------------------------------------------
class ImuTestApp : public App {
public:
  const char *id()   const override { return "imu"; }
  const char *name() const override { return "IMU"; }

  void attach(const SystemServices &sys) override { _imu = sys.imu; }

  void onEnter() override {
    _sample = ImuSample();
    _haveSample = false;
    _stepCounter.reset();
    _flashActive = false;
    _flashUntilMs = 0;
  }

  void update(uint32_t now) override {
    if (_imu && _imu->present()) {
      if (_imu->read(_sample)) {
        _haveSample = true;
        if (_stepCounter.update(_sample.ax, _sample.ay, _sample.az, now)) {
          _flashUntilMs = now + 150;
        }
      }
    }
    _flashActive = (_flashUntilMs != 0) && ((int32_t)(_flashUntilMs - now) > 0);

    // Live readout: always redraw. This app is a bring-up tool, not part of
    // the power-conscious steady state, so there's no dirty-tracking here.
    display->markDirty();
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);

    UI::header(g, "IMU TEST");

    if (!_imu || !_imu->present()) {
      g->setTextSize(2);
      g->setTextColor(Theme::WARN);
      g->setCursor(Theme::PAD, 60);
      g->print("QMI8658");
      g->setCursor(Theme::PAD, 84);
      g->print("not found");
      UI::hint(g, "swipe up to go back");
      return;
    }

    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(SCREEN_W - Theme::PAD - 60, Theme::PAD);
    g->printf("0x%02X", _imu->address());

    int16_t y = 48;
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, y);
    g->print("ACCEL (g)");
    y += 16;
    y = axisLine(g, y, "X", _sample.ax);
    y = axisLine(g, y, "Y", _sample.ay);
    y = axisLine(g, y, "Z", _sample.az);

    y += 10;
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, y);
    g->print("STEPS");
    y += 18;

    g->setTextSize(2);
    g->setTextColor(_flashActive ? Theme::GOOD : Theme::TEXT);
    g->setCursor(Theme::PAD, y);
    g->printf("%lu", (unsigned long)_stepCounter.steps());
    y += 22;

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, y);
    float spm = _stepCounter.cadenceSpm();
    if (spm > 0) g->printf("cadence %.0f spm", spm);
    else         g->print("cadence --");
    y += 16;

    // Magnitude bar: the exact |a| signal StepCounter.h works on. Scale 0..3g
    // across the bar width so a firm shake visibly maxes it out without
    // clipping on every small movement.
    //
    // The ticks are the ADAPTIVE threshold and its hysteresis band, not fixed
    // constants — there are no fixed thresholds any more. They move with the
    // signal envelope, so watch them settle to either side of the rhythm
    // rather than checking them against a number.
    float mag = sqrtf(_sample.ax * _sample.ax + _sample.ay * _sample.ay +
                       _sample.az * _sample.az);
    int16_t barY = y;
    int16_t barW = SCREEN_W - Theme::PAD * 2;
    int16_t barH = 18;
    uint16_t barColor = _flashActive ? Theme::GOOD : Theme::ACCENT;
    UI::progressBar(g, Theme::PAD, barY, barW, barH, mag / 3.0f, barColor, Theme::SURFACE, true, 4);

    float thr  = _stepCounter.threshold();
    float band = STEP_HYST_FRAC * _stepCounter.amplitude();
    tick(g, barY, barH, thr,        barW, Theme::WARN);
    tick(g, barY, barH, thr + band, barW, Theme::TEXT_DIM);
    tick(g, barY, barH, thr - band, barW, Theme::TEXT_DIM);

    y = barY + barH + 8;
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, y);
    g->printf("|a| %.2fg  amp %.2f  x%d", mag, _stepCounter.amplitude(),
              _stepCounter.doubling() ? 2 : 1);

    UI::hint(g, "swipe up to go back");
  }

private:
  int16_t axisLine(Arduino_GFX *g, int16_t y, const char *label, float value) {
    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, y);
    g->printf("%s %+6.2f", label, value);
    return y + 20;
  }

  // Short vertical mark inside the magnitude bar at the screen position that
  // corresponds to accel value `value`, using the same 0..3g scale as the
  // bar fill. Values outside that range are clamped rather than skipped, so
  // a threshold that's drifted off-scale still shows up pinned at an edge
  // instead of silently vanishing.
  void tick(Arduino_GFX *g, int16_t barY, int16_t barH, float value,
            int16_t barW, uint16_t color) {
    int16_t x = Theme::PAD + 2 +
                (int16_t)constrain(value / 3.0f * (barW - 4), 0, barW - 4);
    g->drawFastVLine(x, barY - 3, barH + 6, color);
  }

  Qmi8658     *_imu = nullptr;
  ImuSample    _sample;
  bool         _haveSample = false;
  StepCounter  _stepCounter;
  bool         _flashActive  = false;
  uint32_t     _flashUntilMs = 0;
};
