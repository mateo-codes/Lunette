#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"

// ---------------------------------------------------------------------------
// TemplateApp — the starting point for a new app.
//
// TO MAKE YOUR OWN
//   1. Copy this whole folder to apps/<yourid>/.
//   2. Rename the class, and set id() and name() below.
//   3. Edit app.json to match — id, name, class, header, needs.
//   4. Run: python3 tools/generate_apps.py
//   5. Build and flash. It appears in the launcher on its own.
//
// There is no step where you edit Lunette.ino. That is the point: the sketch
// does not know your app exists, the generator reads your folder and writes
// the registration. It is also why the build service can accept an app it has
// never seen — your folder IS the submission format.
//
// THE ID IS NOT THE NAME
//   id()   "steps"     stable, lowercase, [a-z0-9_], 11 chars max.
//   name() "Steps"     the launcher label, change it whenever you like.
//
//   The id keys your saved data. Change it after release and every user's
//   stored settings are orphaned — there is no migration path. Pick it once.
//   The 11-character cap is NVS: namespaces stop at 15 and storage() spends
//   four on "app_". AppManager rejects a bad id at boot with a serial line
//   rather than letting it fail at the first write.
//
// THE CONTRACT (App.h)
//   id()       stable slug, see above.
//   name()     launcher label. ~10 characters at text size 2.
//   attach()   receives SystemServices. Keep what you need, ignore the rest.
//   onEnter()  every time the app comes forward. Reset state HERE, not in the
//              constructor: the object is reused across visits.
//   onExit()   on the way out. Stop timers, save anything pending.
//   update()   logic, once per loop with millis(). No drawing. Nothing that
//              blocks — a delay() here freezes touch, WiFi and rendering for
//              the whole watch, not just your app.
//   render()   paint the entire frame. Called only when the display is dirty.
//   onEvent()  handle a gesture. Return true if you consumed it.
//
// THE ONE RULE THAT MATTERS
//   Nothing repaints on its own. When state changes in a way the user should
//   see, call display->markDirty(). Forget it and your app looks frozen; call
//   it every loop and you burn battery redrawing an identical frame.
//
// WHY render() CAN REPAINT EVERYTHING
//   It draws into a framebuffer in PSRAM, not to the panel — only
//   Display::flush() touches hardware. So fillScreen() plus a full repaint is
//   correct and flicker-free. Don't hand-roll partial redraws; they are not
//   faster here and they leave artifacts.
//
// GESTURES AND THE BACK ACTION
//   AppManager routes swipe-up to back() for any event onEvent() returns false
//   for. Consume the gestures you use; always leave swipe-up alone.
//
// SERVICES CAN BE NULL
//   The IMU is missing on some board revisions, BLE is off unless the user
//   enabled it, and a given build may exclude a subsystem outright. Null-check
//   and degrade: an app that says "no IMU" is fine, one that shows a blank
//   screen is a bug. Declare what you use in app.json's "needs" so the catalog
//   can warn before install rather than after.
//
// DRAWING
//   Colors from Theme.h, never literal RGB565, so a restyle stays one file.
//   Shared widgets in UI.h: header, hint, centerText, rightText, button, card,
//   outlinedPanel, progressBar, toggleSwitch, and hit() for hit-testing.
// ---------------------------------------------------------------------------
class TemplateApp : public App {
public:
  const char *id()   const override { return "template"; }
  const char *name() const override { return "Template"; }

  // Delete this entirely if your app needs nothing from the system.
  void attach(const SystemServices &sys) override {
    _clock   = sys.clock;
    _battery = sys.battery;
  }

  void onEnter() override {
    _taps = 0;

    // Per-app persistent storage, namespaced to "app_<id>". Nothing else can
    // reach these keys, and you cannot reach anyone else's.
    //
    // NVS is flash with a finite erase budget: read here, write on a user
    // action, NEVER from update() or render(). AppSnake's rule is the one to
    // copy — one write per game, and only on a genuine high score.
    _bestTaps = storage().getUShort("best", 0);
  }

  void onExit() override {
    if (_taps > _bestTaps) {
      _bestTaps = _taps;
      storage().putUShort("best", _bestTaps);
    }
  }

  // Runs every loop, so keep it cheap and gate real work on your own timer:
  //
  //   if (now - _lastTick >= 1000) {
  //     _lastTick = now;
  //     ...update state...
  //     display->markDirty();   // only when the user would see a change
  //   }
  void update(uint32_t now) override {
    (void)now;
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    UI::header(g, "TEMPLATE");

    // centerText handles horizontal centering; y is the text's TOP edge, and a
    // line at size N is 8*N pixels tall.
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, "Hello", SCREEN_H / 2 - 20, 3);
    UI::centerText(g, "World", SCREEN_H / 2 + 8,  3);

    if (_taps > 0) {
      char buf[32];
      snprintf(buf, sizeof(buf), "taps: %u  best: %u",
               (unsigned)_taps, (unsigned)_bestTaps);
      g->setTextColor(Theme::ACCENT);
      UI::centerText(g, buf, SCREEN_H / 2 + 48, 1);
    }

    UI::hint(g, "swipe up to go back");
  }

  bool onEvent(const InputEvent &e) override {
    switch (e.type) {
      case EventType::Tap:
        // e.x / e.y are panel coordinates. For a button, keep the Rect that
        // UI::button() returned in render() and test it:
        //
        //   if (UI::hit(e.x, e.y, _btn, 4)) { ... }
        //
        _taps++;
        display->markDirty();
        return true;

      default:
        // Everything else — including SwipeUp — goes to the system.
        return false;
    }
  }

private:
  // Services kept from attach(). Null-check before use.
  Clock   *_clock   = nullptr;
  Battery *_battery = nullptr;

  // Per-session state. Initialize in onEnter(), not here.
  uint16_t _taps     = 0;
  uint16_t _bestTaps = 0;

  // Cached hit target from the last render(), for the UI::hit() pattern above.
  // UI::Rect _btn{0, 0, 0, 0};
};
