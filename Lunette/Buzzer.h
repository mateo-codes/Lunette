#pragma once
#include <Arduino.h>
#include "driver/gpio.h"
#include "Config.h"
#include "SoundPattern.h"

// ---------------------------------------------------------------------------
// Buzzer — non-blocking tones and patterns on the board's passive buzzer.
//
// PASSIVE means it only sounds while it is being driven with a square wave,
// so this is LEDC PWM, not digitalWrite. Duty is the volume: 50% is as loud as
// a passive element gets, so the 0..10 volume scale tops out there.
//
// NON-BLOCKING. Nothing here calls delay(). A pattern is a list of steps and
// update(now) advances it from loop(), same contract as Net and Bt.
//
// THE LEDC TIMER TRAP (Arduino-ESP32 3.x). Channels that share a timer share a
// frequency, and ledcChangeFrequency() reconfigures the timer in place. The
// core picks a timer at attach time by looking for one already running at the
// SAME frequency AND resolution — so attaching here at 5000 Hz / 8 bit would
// land on the backlight's timer, and every tone would retune the backlight.
// Attaching at 10 bit (the backlight is 8) guarantees a timer of our own.
// Keep BUZZER_RES different from Display.h's backlight resolution.
//
// VOICES. One buzzer, several callers, so every sound carries a priority:
//   App    < System < Alarm
// play() refuses while something HIGHER is playing, and stop(v) only stops a
// sound at or below v. So an alarm always wins, and no app can silence one.
// When a higher sound ends, the lower one does not resume.
//
// COPIED, NOT REFERENCED. play() copies the steps into a buffer of its own,
// so callers (a Lua script whose VM is about to close, a stack array) never
// have to keep them alive.
//
// MUTING is per voice: a muted voice still "plays" — the pattern advances and
// playing() is true, so a game's timing does not change — but the pin stays
// silent.
// ---------------------------------------------------------------------------
class Buzzer {
public:
  using Step = SoundPattern::Step;   // {hz (0 = silence), ms}

  enum class Voice : uint8_t { None = 0, App = 1, System = 2, Alarm = 3 };

  // The alarm: three short beeps, then a pause. Loops until stop().
  static const Step *alarmPattern(uint8_t &count) {
    static const Step p[] = {
      {BUZZER_TONE_HZ, 150}, {0, 100},
      {BUZZER_TONE_HZ, 150}, {0, 100},
      {BUZZER_TONE_HZ, 150}, {0, 700},
    };
    count = sizeof(p) / sizeof(p[0]);
    return p;
  }

  void begin() {
    // enterDeepSleep() holds this pin LOW; release it before LEDC takes over.
    gpio_hold_dis((gpio_num_t)PIN_BUZZER);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    _ok = ledcAttach(PIN_BUZZER, BUZZER_TONE_HZ, BUZZER_RES);
#else
    ledcSetup(BUZZER_CHANNEL, BUZZER_TONE_HZ, BUZZER_RES);
    ledcAttachPin(PIN_BUZZER, BUZZER_CHANNEL);
    _ok = true;
#endif
    silence();
    if (!_ok) Serial.println("[buzzer] LEDC attach failed");
  }

  bool ok() const { return _ok; }

  // 0..10. Applies to the note playing now as well as later ones.
  void setVolume(uint8_t v) {
    _volume = v > 10 ? 10 : v;
    if (_playing) drive(_buf[_index].hz);
  }
  uint8_t volume() const { return _volume; }

  // One tone for `ms`, then silence.
  bool tone(uint16_t hz, uint16_t ms, Voice v = Voice::System) {
    const Step one{hz, ms};
    return play(&one, 1, false, v);
  }

  // Returns false (and changes nothing) if a higher voice is playing.
  // Patterns longer than BUF_STEPS are cut to fit.
  bool play(const Step *steps, uint8_t count, bool loop, Voice v = Voice::System) {
    if (v == Voice::None) return false;
    if (playing() && _voice > v) return false;
    if (!steps || !count) { stop(v); return true; }
    if (count > BUF_STEPS) count = BUF_STEPS;
    memmove(_buf, steps, (size_t)count * sizeof(Step));
    _count = count;
    _loop  = loop;
    _index = 0;
    _voice = v;
    _playing = true;
    _startMs = millis();
    startStep(_startMs);
    return true;
  }

  // Stops the current sound if its voice is at or below `v`.
  void stop(Voice v = Voice::System) {
    if (!_playing || _voice > v) return;
    _playing = false;
    _voice = Voice::None;
    _count = 0;
    silence();
  }

  bool  playing() const { return _playing; }
  Voice voice()   const { return _playing ? _voice : Voice::None; }

  // Per-voice mute (Settings > Sound). Takes effect on the note playing now.
  void setMuted(Voice v, bool muted) {
    uint8_t bit = (uint8_t)(1u << (uint8_t)v);
    _muted = muted ? (uint8_t)(_muted | bit) : (uint8_t)(_muted & ~bit);
    if (_playing && _voice == v) drive(_buf[_index].hz);
  }
  bool muted(Voice v) const { return (_muted >> (uint8_t)v) & 1u; }
  uint16_t frequency() const { return _hz; }

  // Current duty in LEDC counts, for the test app's readout.
  uint16_t duty() const { return _hz ? dutyFor(_volume) : 0; }

  void update(uint32_t now) {
    if (!_playing) return;
    // App loops are capped: the one thing that could otherwise drone forever.
    if (_voice == Voice::App && _loop &&
        (int32_t)(now - _startMs) >= (int32_t)SOUND_LOOP_MAX_MS) {
      stop(Voice::App);
      return;
    }
    // Signed: _stepStart is stamped by play(), which can run later in the
    // same loop iteration than `now` was captured (see feedback_millis_deltas).
    if ((int32_t)(now - _stepStart) < (int32_t)_buf[_index].ms) return;
    if (++_index >= _count) {
      if (!_loop) { stop(_voice); return; }
      _index = 0;
    }
    startStep(now);
  }

  // Deep sleep: take the pin back from LEDC and hold it LOW, so the buzzer
  // neither sounds nor draws current. Needs gpio_deep_sleep_hold_en(), which
  // enterDeepSleep() already calls for SYS_EN. begin() releases it.
  void holdForDeepSleep() {
    stop(Voice::Alarm);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcDetach(PIN_BUZZER);
#else
    ledcDetachPin(PIN_BUZZER);
#endif
    gpio_reset_pin((gpio_num_t)PIN_BUZZER);
    gpio_set_direction((gpio_num_t)PIN_BUZZER, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)PIN_BUZZER, 0);
    gpio_hold_en((gpio_num_t)PIN_BUZZER);
  }

private:
  static const uint8_t BUZZER_RES     = 10;   // NOT 8 — see the header note
  static const uint8_t BUZZER_CHANNEL = 2;    // core 2.x only; timer 1, not BL's 0
  // Room for any app pattern, and for the Buzzer app's 15-step sweep.
  static const uint8_t BUF_STEPS = SoundPattern::MAX_STEPS;

  static uint16_t dutyFor(uint8_t vol) {
    // 50% of a 10-bit period is 512.
    return (uint16_t)((uint32_t)vol * 512UL / 10UL);
  }

  void startStep(uint32_t now) {
    _stepStart = now;
    drive(_buf[_index].hz);
  }

  void drive(uint16_t hz) {
    if (!_ok) return;
    if (hz == 0 || _volume == 0 || (_playing && muted(_voice))) { silence(); return; }
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (hz != _timerHz) {
      ledcChangeFrequency(PIN_BUZZER, hz, BUZZER_RES);
      _timerHz = hz;
    }
    ledcWrite(PIN_BUZZER, dutyFor(_volume));
#else
    if (hz != _timerHz) {
      ledcSetup(BUZZER_CHANNEL, hz, BUZZER_RES);
      _timerHz = hz;
    }
    ledcWrite(BUZZER_CHANNEL, dutyFor(_volume));
#endif
    _hz = hz;
  }

  void silence() {
    _hz = 0;
    if (!_ok) return;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcWrite(PIN_BUZZER, 0);
#else
    ledcWrite(BUZZER_CHANNEL, 0);
#endif
  }

  bool        _ok        = false;
  uint8_t     _volume    = BUZZER_VOLUME_DEFAULT;
  uint16_t    _hz        = 0;
  uint16_t    _timerHz   = BUZZER_TONE_HZ;
  Step        _buf[SoundPattern::MAX_STEPS] = {};
  uint8_t     _count     = 0;
  uint8_t     _index     = 0;
  bool        _loop      = false;
  bool        _playing   = false;
  Voice       _voice     = Voice::None;
  uint8_t     _muted     = 0;              // bit per Voice
  uint32_t    _startMs   = 0;
  uint32_t    _stepStart = 0;
};
