#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Buzzer.h"
#include "../../Settings.h"

// ---------------------------------------------------------------------------
// BuzzerTestApp — confirms the buzzer pin and driver on real hardware.
//
// Drives Buzzer.h directly, so a pass here proves the driver as well as the
// pin. What to check:
//   - Beep is audible and stops by itself.
//   - Sweep: note the loudest frequency and set BUZZER_TONE_HZ in Config.h.
//     A passive buzzer has a resonant peak, usually somewhere 2-4 kHz.
//   - Alarm plays the real ring pattern until Stop.
//   - The backlight does NOT change brightness or flicker while a tone plays
//     (that would mean the buzzer landed on the backlight's LEDC timer).
//   - Silence after Stop, and after swiping out mid-tone.
// ---------------------------------------------------------------------------
class BuzzerTestApp : public App {
public:
  const char *id()   const override { return "buzzer"; }
  const char *name() const override { return "Buzzer"; }

  void attach(const SystemServices &sys) override { _bz = sys.buzzer; _cfg = sys.settings; }

  void onEnter() override { _lastHz = 0xFFFF; _mode = "-"; }

  // Never leave a tone running behind the user's back. Vol -/+ here is a test
  // knob, not a setting: put the Settings > Sound volume back, or leaving this
  // app at 2 would quietly turn every alarm down until the next reboot.
  void onExit() override {
    if (!_bz) return;
    _bz->stop();
    if (_cfg) _bz->setVolume(_cfg->effectiveVolume());
  }

  void update(uint32_t now) override {
    (void)now;
    if (!_bz) return;
    uint16_t hz = _bz->frequency();
    bool playing = _bz->playing();
    if (hz != _lastHz || playing != _lastPlaying) {
      _lastHz = hz;
      _lastPlaying = playing;
      if (!playing) _mode = "-";
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    UI::header(g, "BUZZER TEST");

    if (!_bz || !_bz->ok()) {
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "buzzer not available", 120, 1);
      UI::hint(g, "swipe up to go back");
      return;
    }

    char line[32];
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    snprintf(line, sizeof(line), "GPIO %d   vol %u/10", PIN_BUZZER, _bz->volume());
    g->setCursor(Theme::PAD, 40);
    g->print(line);

    g->setTextSize(2);
    g->setTextColor(_bz->frequency() ? Theme::ACCENT : Theme::TEXT);
    if (_bz->frequency()) snprintf(line, sizeof(line), "%u Hz", _bz->frequency());
    else                  snprintf(line, sizeof(line), "silent");
    g->setCursor(Theme::PAD, 58);
    g->print(line);

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    snprintf(line, sizeof(line), "%s  duty %u/1023", _mode, _bz->duty());
    g->setCursor(Theme::PAD, 82);
    g->print(line);

    // 2 x 3 grid of buttons.
    const int16_t top = 100, h = 44, gap = 8;
    const int16_t w = (int16_t)((UI::contentW() - gap) / 2);
    const int16_t x0 = Theme::PAD, x1 = (int16_t)(Theme::PAD + w + gap);
    _beep    = UI::button(g, x0, top,                 w, h, "Beep",   false, 2);
    _sweep   = UI::button(g, x1, top,                 w, h, "Sweep",  false, 2);
    _alarm   = UI::button(g, x0, top + (h + gap),     w, h, "Alarm",  false, 2);
    _stop    = UI::button(g, x1, top + (h + gap),     w, h, "Stop",   true,  2);
    _volDown = UI::button(g, x0, top + 2 * (h + gap), w, h, "Vol -",  false, 2);
    _volUp   = UI::button(g, x1, top + 2 * (h + gap), w, h, "Vol +",  false, 2);

    UI::hint(g, "swipe up to go back");
  }

  bool onEvent(const InputEvent &e) override {
    if (e.type != EventType::Tap || !_bz) return false;

    if (UI::hit(e.x, e.y, _beep)) {
      _bz->tone(BUZZER_TONE_HZ, 200);
      _mode = "beep";
    } else if (UI::hit(e.x, e.y, _sweep)) {
      _bz->play(sweep(), SWEEP_STEPS, false);
      _mode = "sweep";
    } else if (UI::hit(e.x, e.y, _alarm)) {
      uint8_t n;
      const Buzzer::Step *p = Buzzer::alarmPattern(n);
      _bz->play(p, n, true);
      _mode = "alarm";
    } else if (UI::hit(e.x, e.y, _stop)) {
      _bz->stop();
      _mode = "-";
    } else if (UI::hit(e.x, e.y, _volDown)) {
      if (_bz->volume() > 0) _bz->setVolume(_bz->volume() - 1);
    } else if (UI::hit(e.x, e.y, _volUp)) {
      _bz->setVolume(_bz->volume() + 1);
    } else {
      return true;
    }
    display->markDirty();
    return true;
  }

private:
  // 500 Hz to 4 kHz in 250 Hz steps, 400 ms each — long enough to read the
  // number on screen while listening.
  static const uint8_t SWEEP_STEPS = 15;
  static const Buzzer::Step *sweep() {
    static Buzzer::Step s[SWEEP_STEPS];
    for (uint8_t i = 0; i < SWEEP_STEPS; i++) {
      s[i].hz = (uint16_t)(500 + 250 * i);
      s[i].ms = 400;
    }
    return s;
  }

  Buzzer     *_bz = nullptr;
  Settings   *_cfg = nullptr;
  const char *_mode = "-";
  uint16_t    _lastHz = 0xFFFF;
  bool        _lastPlaying = false;
  UI::Rect    _beep{0,0,0,0}, _sweep{0,0,0,0}, _alarm{0,0,0,0},
              _stop{0,0,0,0}, _volDown{0,0,0,0}, _volUp{0,0,0,0};
};
