#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"

// ---------------------------------------------------------------------------
// TouchTestApp — your original coordinate readout, now flicker-free, plus a
// live view of what the gesture recognizer decided. Handy for tuning the
// SWIPE_MIN constant in Input.h and LONG_PRESS_MS in Config.h.
// ---------------------------------------------------------------------------
class TouchTestApp : public App {
public:
  const char *id()   const override { return "touch"; }
  const char *name() const override { return "Touch"; }

  void onEnter() override {
    _x = _y = -1;
    _last = "-";
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);

    UI::header(g, "TOUCH TEST");

    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 50);
    g->printf("X: %d", _x);
    g->setCursor(Theme::PAD, 78);
    g->printf("Y: %d", _y);

    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, 116);
    g->print(_last);

    // Crosshair at the last touch point
    if (_x >= 0 && _y >= 0) {
      g->drawCircle(_x, _y, 14, Theme::ACCENT);
      g->drawFastHLine(_x - 20, _y, 40, Theme::ACCENT);
      g->drawFastVLine(_x, _y - 20, 40, Theme::ACCENT);
    }

    UI::hint(g, "swipe up to go back");
  }

  bool onEvent(const InputEvent &e) override {
    _x = e.x;
    _y = e.y;
    switch (e.type) {
      case EventType::Tap:       _last = "tap";        break;
      case EventType::LongPress: _last = "long press"; break;
      case EventType::SwipeUp:   _last = "swipe up";   break;
      case EventType::SwipeLeft: _last = "swipe left"; break;
      case EventType::SwipeRight:_last = "swipe right";break;
      case EventType::SwipeDown: _last = "swipe down"; break;
      default: break;
    }
    display->markDirty();

    // Let swipe down bubble up to the system back action.
    return e.type != EventType::SwipeUp;
  }

private:
  int16_t     _x = -1, _y = -1;
  const char *_last = "-";
};
