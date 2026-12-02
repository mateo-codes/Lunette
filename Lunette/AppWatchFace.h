#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Clock.h"
#include "Net.h"
#include "Bt.h"
#include "Alarms.h"


#include "Config.h"

// Defined in Lunette.ino. Declared again here so this header can call it
// regardless of where the .ino's own auto-generated prototype for it lands
// relative to this #include — the Arduino build only auto-prototypes
// functions defined directly in the .ino, and only ABOVE the point they're
// first used, so a header included near the top of the .ino (like this one)
// can't otherwise see a function defined near the bottom of it.
void enterSleep();

// ---------------------------------------------------------------------------
// WatchFaceApp — the home screen.
//
// Time now comes from Clock (RTC-backed), not millis(). The face itself is
// deliberately dumb about where that time originates: RTC, NTP or a manual
// set all arrive here identically.
//
// When the clock has never been set, the digits render dim and a prompt
// appears. Showing a confident wrong time is worse than admitting you don't
// know — the whole point of the RTC work is that this state is rare.
//
// Swipe down -> app menu.
// ---------------------------------------------------------------------------
class WatchFaceApp : public App {
public:
  const char *id()   const override { return "watchface"; }
  const char *name() const override { return "Watch"; }

  void setMenuApp(int8_t index) { _menuIndex = index; }
  void setSettingsApp(int8_t index) { _settingsIndex = index; }
  void attach(const SystemServices &sys) override {
    _clock = sys.clock; _net = sys.net; _bt = sys.bt; _alarms = sys.alarms;
  }

  void update(uint32_t now) override {
    (void)now;
    // Clock::tick() is driven from the main loop; we just watch for the
    // second to roll over so a still face costs no drawing and no SPI.
    uint32_t s = _clock ? _clock->unixLocal() : 0;
    if (s != _lastSecs) {
      _lastSecs = s;
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    WallTime t = _clock ? _clock->now() : WallTime();
    bool known = _clock && _clock->valid();

    g->fillScreen(Theme::BG);

    // Status bar
    UI::header(g, LUNETTE_VERSION);
    // Icon x is fixed; the percent label is right-aligned to sit flush
    // against it regardless of whether it's rendering "8%" or "100%".
    // Layout, left to right: wifi, bluetooth, battery%, battery icon.
    const int16_t battX = SCREEN_W - Theme::PAD - 26;
    drawWifi(g, SCREEN_W - Theme::PAD - 86, Theme::PAD - 1);
    drawBluetooth(g, SCREEN_W - Theme::PAD - 70, Theme::PAD - 2);
    drawBatteryPercent(g, battX - 4, Theme::PAD - 1, _batteryPct);
    drawBattery(g, battX, Theme::PAD - 2, _batteryPct);

    char buf[16];

    // Day and date, above the time
    snprintf(buf, sizeof(buf), "%s %u %s", Clock::dayName(t.weekday),
             t.day, Clock::monthName(t.month));
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, buf, 74, 2);

    // HH:MM, large
    snprintf(buf, sizeof(buf), "%02u:%02u", t.hour, t.minute);
    g->setTextColor(known ? Theme::TEXT : Theme::TEXT_DIM);
    UI::centerText(g, buf, 118, 5);

    // Seconds, smaller and dimmer
    snprintf(buf, sizeof(buf), "%02u", t.second);
    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, buf, 168, 2);

    // Next alarm, when one is due within a day. Nothing when the clock is a
    // guess — alarms don't ring then, so advertising one would be a lie.
    if (known && _alarms) drawNextAlarm(g);

    // Hint
    g->setTextColor(known ? Theme::TEXT_DIM : Theme::WARN);
    // Not UI::hint() only because the colour changes with `known`; it is the
    // same line in the same place, so it tracks the same constant.
    UI::centerText(g, known ? "swipe down for apps" : "clock not set - Settings",
                   UI::HINT_Y, 1);
  }

  bool onEvent(const InputEvent &e) override {
    if (e.type == EventType::LongPress) {
      enterSleep();
      return true;
    }
    if (e.type == EventType::SwipeDown && _menuIndex >= 0) {
      manager->switchTo(_menuIndex);
      return true;
    }
    if (e.type == EventType::SwipeLeft && _settingsIndex >= 0) {
      manager->switchTo(_settingsIndex);
      return true;
    }
    return false;
  }

  void setBatteryPercent(uint8_t pct) { _batteryPct = pct; }

private:
  void drawWifi(Arduino_GFX *g, int16_t x, int16_t y) {
    if (!_net) return;
    bool up = (_net->state() == Net::State::Connected);
    // The watch's own hotspot is on the air: ACCENT rather than GOOD, so a
    // network you forgot you were broadcasting is visible from the face and
    // not only from Settings -> Developer.
    const bool ap = _net->hosting();
    // Three stacked arcs, faked with rectangles at this size — a real arc is
    // unreadable in 8 pixels.
    for (uint8_t i = 0; i < 3; i++) {
      uint16_t c = ap ? Theme::ACCENT : up ? Theme::GOOD : Theme::SURFACE;
      g->fillRect(x + i * 4, y + 6 - i * 2, 3, 2 + i * 2, c);
    }
  }

  // The Bluetooth "rune" logo, drawn as its own 6-segment path rather than
  // faked with rectangles like the wifi bars — a zigzag reads fine as line
  // strokes at this size in a way an arc or a "B" glyph wouldn't.
  //
  // Color carries the state, same convention as drawWifi: Off renders in
  // Theme::SURFACE so it blends into the background instead of drawing a
  // false-positive icon, rather than being hidden outright.
  void drawBluetooth(Arduino_GFX *g, int16_t x, int16_t y) {
    if (!_bt) return;

    uint16_t color;
    switch (_bt->state()) {
      case Bt::State::Connected:    color = _bt->paired() ? Theme::GOOD : Theme::WARN; break;
      case Bt::State::Discoverable: color = Theme::ACCENT; break;
      case Bt::State::Failed:       color = Theme::WARN;   break;
      default:                      color = Theme::SURFACE; break;   // Off
    }

    const int16_t w = 8, h = 10;
    int16_t cx = x + w / 2;
    int16_t top = y,          bot = y + h;
    int16_t midHi = y + h / 4, midLo = y + (h * 3) / 4;

    g->drawLine(cx, top,   x + w, midHi, color);
    g->drawLine(x + w, midHi, x,   midLo, color);
    g->drawLine(x,   midLo, cx,   bot,   color);
    g->drawLine(cx,   bot,  x + w, midLo, color);
    g->drawLine(x + w, midLo, x,   midHi, color);
    g->drawLine(x,   midHi, cx,   top,   color);
  }

  void drawNextAlarm(Arduino_GFX *g) {
    const uint32_t next = _alarms->nextFire();
    const uint32_t now  = _clock->unixLocal();
    if (!next || next <= now || next - now >= AlarmSchedule::DAY) return;

    WallTime at = Clock::fromUnix(next);
    char buf[8];
    AlarmSchedule::formatTime(at.hour, at.minute, buf, sizeof(buf));

    // Bell, 9x10, then the time — centered as one group.
    const int16_t textW = UI::textWidth(buf, 1);
    const int16_t groupW = (int16_t)(9 + 5 + textW);
    const int16_t x = (int16_t)((SCREEN_W - groupW) / 2);
    const int16_t y = 204;
    g->fillRoundRect(x + 1, y, 7, 7, 3, Theme::TEXT_DIM);    // dome
    g->fillRect(x, y + 5, 9, 2, Theme::TEXT_DIM);             // rim
    g->fillRect(x + 3, y + 8, 3, 2, Theme::TEXT_DIM);         // clapper
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(x + 14, y + 1);
    g->print(buf);
  }

  // Right-aligned so the text stays flush against the icon at any width —
  // "8%" and "100%" both end at the same x, they just start in different
  // places.
  static void drawBatteryPercent(Arduino_GFX *g, int16_t rightX, int16_t y, uint8_t pct) {
    char buf[5];
    snprintf(buf, sizeof(buf), "%u%%", pct);
    g->setTextColor(Theme::TEXT_DIM);
    UI::rightText(g, rightX, y, buf);
  }

  static void drawBattery(Arduino_GFX *g, int16_t x, int16_t y, uint8_t pct) {
    const int16_t w = 22, h = 10;
    uint16_t color = (pct > 40) ? Theme::GOOD : (pct > 15 ? Theme::WARN : 0xF800);
    g->drawRect(x, y, w, h, Theme::TEXT_DIM);
    g->fillRect(x + w, y + 3, 2, 4, Theme::TEXT_DIM);
    int16_t fill = ((w - 4) * pct) / 100;
    if (fill > 0) g->fillRect(x + 2, y + 2, fill, h - 4, color);
  }

  Clock   *_clock      = nullptr;
  Net     *_net        = nullptr;
  Bt      *_bt         = nullptr;
  Alarms  *_alarms     = nullptr;
  int8_t   _menuIndex     = -1;
  int8_t   _settingsIndex = -1;
  uint32_t _lastSecs   = 0;
  uint8_t  _batteryPct = 100;
};
