#pragma once
#include <Arduino_GFX_Library.h>
#include "Config.h"
#include "Theme.h"
#include "UI.h"
#include "Input.h"
#include "Display.h"
#include "Clock.h"
#include "Alarms.h"
#include "App.h"

// ---------------------------------------------------------------------------
// AlarmOverlay — the ring screen.
//
// Not an App. Switching to an app would run the foreground app's onExit(),
// which for a Lua app closes its VM and throws away its state. Instead loop()
// routes input and rendering here while Alarms::ringing() is true, and the
// app underneath keeps its place (and keeps running update()).
//
// ONLY THE TWO ON-SCREEN BUTTONS DO ANYTHING. Swipes are swallowed (swipe-up
// is not "back" here) and loop() ignores a PWR tap while ringing, so the only
// ways out are Snooze, Dismiss, or the ring timing out (= Dismiss).
//
// Taps are ignored for ARM_MS after the ring starts. Touch reports on release,
// so a tap the user began on the app underneath would otherwise land on
// whichever button happened to be under their finger.
// ---------------------------------------------------------------------------
class AlarmOverlay {
public:
  void begin(Display *d, Clock *c, Alarms *a, AppManager *apps) {
    _display = d; _clock = c; _alarms = a; _apps = apps;
  }

  // Call when an alarm starts ringing.
  void opened(uint32_t nowMs) {
    _openedMs = nowMs;
    _lastSec = 0xFFFFFFFFUL;
    _display->markDirty();
  }

  // Repaint once a second so the time stays live.
  void update(uint32_t nowMs) {
    (void)nowMs;
    uint32_t s = _clock ? _clock->unixLocal() : 0;
    if (s != _lastSec) { _lastSec = s; _display->markDirty(); }
  }

  void handle(const InputEvent &e, uint32_t nowMs) {
    if (!e || e.type != EventType::Tap) return;
    if ((int32_t)(nowMs - _openedMs) < (int32_t)ARM_MS) return;
    if (UI::hit(e.x, e.y, _snooze, 4)) {
      _alarms->snooze();
      _display->markDirty();
    } else if (UI::hit(e.x, e.y, _dismiss, 4)) {
      _alarms->dismiss();
      _display->markDirty();
    }
  }

  void render(Arduino_GFX *g) {
    const Alarms::Alarm *a = _alarms->ringingAlarm();
    g->fillScreen(Theme::BG);
    UI::header(g, "ALARM");

    // Pulsing ring around the time, alternating each second, so it reads as
    // "something is happening" even with the sound off.
    bool pulse = (_lastSec & 1) != 0;
    g->drawRoundRect(Theme::PAD - 4, 38, UI::contentW() + 8, 64, 14,
                     pulse ? Theme::WARN : Theme::SURFACE);

    char buf[24];
    WallTime t = _clock ? _clock->now() : WallTime();
    AlarmSchedule::formatTime(t.hour, t.minute, buf, sizeof(buf));
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, buf, 50, 5);

    const char *label = (a && a->label[0]) ? a->label : "Alarm";
    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, label, 114, UI::textWidth(label, 2) <= UI::contentW() ? 2 : 1);

    // Who asked for it, when it wasn't the user.
    if (a && a->owner[0]) {
      const char *who = a->owner;
      if (_apps) {
        int8_t i = _apps->indexOf(a->owner);
        if (i >= 0 && _apps->at((uint8_t)i)) who = _apps->at((uint8_t)i)->name();
      }
      snprintf(buf, sizeof(buf), "from %s", who);
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, buf, 136, 1);
    }

    snprintf(buf, sizeof(buf), "Snooze %u min", a ? a->snoozeMin : ALARM_SNOOZE_DEFAULT);
    _snooze  = UI::button(g, UI::content(156, 50), buf, false, 2);
    _dismiss = UI::button(g, UI::content(216, 50), "Dismiss", true, 2);
  }

private:
  static const uint32_t ARM_MS = 1000;

  Display    *_display = nullptr;
  Clock      *_clock   = nullptr;
  Alarms     *_alarms  = nullptr;
  AppManager *_apps    = nullptr;
  uint32_t    _openedMs = 0;
  uint32_t    _lastSec  = 0;
  UI::Rect    _snooze{0,0,0,0};
  UI::Rect    _dismiss{0,0,0,0};
};
