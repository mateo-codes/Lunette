#pragma once
#include <Arduino.h>
#include "Config.h"

// ---------------------------------------------------------------------------
// Battery — reads pack voltage off PIN_BAT_ADC and turns it into a percentage.
//
// This board has no fuel-gauge IC (the ETA6098 on it is a charger only), so
// voltage is all there is to go on. That makes the percentage an estimate,
// not a measurement: a Li-ion cell's voltage sags under load and rebounds at
// rest, so the same charge state reads lower while the radios are busy than
// it will a few seconds later. Averaging + smoothing below cut the noise this
// causes down to something a status icon can live with, but chasing more
// precision than that would be chasing a signal that isn't in the data.
//
// analogReadMilliVolts() rather than raw analogRead()+math: the ESP32-S3's
// ADC is non-linear near both rails, and this call runs the reading through
// Espressif's eFuse-calibrated curve instead of assuming a straight line from
// 0-4095 to 0-3.3V. Skipping it is the classic way to get a battery gauge
// that reads fine at 50% and lies at the top and bottom of the range.
// ---------------------------------------------------------------------------
class Battery {
public:
  void begin() {
    pinMode(PIN_BAT_ADC, INPUT);
    // Prime both the raw and smoothed readings so the first frame doesn't
    // show a phantom 100% (the struct default) before the first sample lands.
    // _voltage has to be set here too, not just _percent — it used to only
    // compute _percent and leave _voltage sitting at its struct-default value
    // until the first update() sample landed up to BATTERY_SAMPLE_MS later,
    // so the About screen could briefly show a percent and a voltage that
    // didn't agree with each other.
    _emaMv = sampleMv();
    _voltage = millivoltsToPack(_emaMv);
    _percent = percentFromVoltage(_voltage);
  }

  // Returns true when the displayed percentage changed, so callers only need
  // to markDirty() on an actual change rather than every sample.
  bool update(uint32_t now) {
    if (now - _lastSampleMs < BATTERY_SAMPLE_MS) return false;
    _lastSampleMs = now;

    uint32_t mv = sampleMv();
    // Exponential smoothing across samples, not just within one — a single
    // 4-second sample still catches the pack mid-sag from a WiFi burst.
    // Weighting the new sample at 25% settles out that kind of transient
    // over ~20-30s without making the icon feel unresponsive to a real trend.
    _emaMv = (uint32_t)((_emaMv * 3 + mv) / 4);

    _voltage = millivoltsToPack(_emaMv);
    uint8_t pct = percentFromVoltage(_voltage);
    bool changed = (pct != _percent);
    _percent = pct;
    return changed;
  }

  uint8_t percent() const { return _percent; }
  float   voltage() const { return _voltage; }

private:
  // Averages several back-to-back readings to knock down ADC quantization
  // noise before it ever reaches the EMA.
  static uint32_t sampleMv() {
    const uint8_t N = 16;
    uint32_t sum = 0;
    for (uint8_t i = 0; i < N; i++) sum += analogReadMilliVolts(PIN_BAT_ADC);
    return sum / N;
  }

  // GPIO1 sees pack voltage through a 200k/100k divider (R3 top, R7 bottom),
  // i.e. 1/3 of B+. Multiplying back by 3 recovers pack voltage.
  static float millivoltsToPack(uint32_t mv) {
    return (mv * 3.0f) / 1000.0f;
  }

  // Rest-voltage curve for a single-cell Li-ion/LiPo, interpolated linearly
  // between the points below. This is the shape every consumer LiPo gauge
  // uses (steep at both ends, flat through the middle) and is close enough
  // under light load — exact chemistry/cell variance is well inside the
  // margin a battery ICON needs.
  static uint8_t percentFromVoltage(float v) {
    static const float   V[] = {3.00f, 3.50f, 3.60f, 3.65f, 3.70f, 3.73f,
                                 3.76f, 3.80f, 3.90f, 3.95f, 4.00f};
    static const uint8_t P[] = {0,     10,    20,    30,    40,    50,
                                 60,    70,    80,    90,    100};
    static const uint8_t N   = sizeof(P) / sizeof(P[0]);

    if (v <= V[0])     return P[0];
    if (v >= V[N - 1])  return P[N - 1];

    for (uint8_t i = 1; i < N; i++) {
      if (v <= V[i]) {
        float span = V[i] - V[i - 1];
        float frac = (span > 0) ? (v - V[i - 1]) / span : 0;
        return (uint8_t)(P[i - 1] + frac * (P[i] - P[i - 1]));
      }
    }
    return P[N - 1];
  }

  uint32_t _lastSampleMs = 0;
  uint32_t _emaMv         = 0;
  // Matches the curve's top anchor below (100% == 4.00f), not the generic
  // 4.2f LiPo "full charge" figure — this is only ever visible for the first
  // frame or two before begin() overwrites it with a real sample anyway.
  float    _voltage       = 4.0f;
  uint8_t  _percent       = 100;
};
