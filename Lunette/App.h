#pragma once
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include "Display.h"
#include "Input.h"

class AppManager;

// Forward declarations only. SystemServices holds pointers, and pointers do
// not need complete types — which keeps App.h free of includes for the entire
// system. That matters more than it looks: Ota.h already includes Settings.h,
// Net.h and Battery.h, and AppSettings.h includes Ota.h, so pulling those in
// here would build a cycle that #pragma once cannot untangle. Apps include
// whichever real headers they actually use.
class Clock;
class Net;
class Bt;
class Ams;
class Settings;
class Battery;
class Qmi8658;
class StepSampler;
class Buzzer;
class Alarms;
class Notifications;
class Ancs;

// ---------------------------------------------------------------------------
// SystemServices
//
// Every shared thing an app is allowed to touch, in one struct.
//
// This replaces the per-app attach() signatures that used to exist — attach(&imu),
// attach(&bt, &ams), attach(&clock, &net, &bt, &settings, &battery, &ota) —
// each of which the sketch had to know and call by hand. That was fine while a
// human wrote every line of setup(). It does not survive a build service, which
// has to register an app it has never seen without knowing what that app wants.
// One signature means the generated registration is identical for every app.
//
// ANY MEMBER CAN BE NULL. The IMU is missing on some board revisions, BLE is
// off unless the user enabled it, and a build may exclude a subsystem entirely.
// Check before dereferencing and degrade gracefully — an app that blanks its
// screen because the IMU is absent is a bug, an app that says "no IMU" is not.
//
// WHAT IS DELIBERATELY ABSENT: Ota. Firmware updates are initiated from
// Settings, by the user. A third-party app has no business reaching for the
// mechanism that replaces the firmware it is running inside.
struct SystemServices {
  Clock    *clock    = nullptr;   // wall time, RTC-backed
  Net      *net      = nullptr;   // WiFi + NTP, non-blocking
  Bt       *bt       = nullptr;   // BLE HID media remote
  Ams      *ams      = nullptr;   // what the paired phone is playing
  Settings *settings = nullptr;   // system prefs (READ mostly; see storage())
  Battery  *battery  = nullptr;   // charge level
  Qmi8658  *imu      = nullptr;   // accel + gyro

  // Steps and cadence, sampled at a fixed rate on its own task. Exposed
  // alongside the raw IMU rather than instead of it: an app that wants to
  // watch acceleration directly (AppImuTest) still wants `imu`, but any app
  // counting steps must go through this, because pulling samples from its own
  // update() means sampling at the render loop's mercy — which is exactly the
  // bug that made the Run app under-count a real run by 3x. See StepSampler.h.
  StepSampler *steps = nullptr;

  // The onboard buzzer. Native apps: play on Buzzer::Voice::App, which the
  // system stops when your app leaves the screen and which never interrupts
  // an alarm. Lua reaches it through `sound` (needs "sound").
  Buzzer   *buzzer   = nullptr;

  // Alarm table (Alarms.h). The Alarm app edits it; everything else should
  // go through the owner-scoped calls.
  Alarms   *alarms   = nullptr;

  // The phone's recent notifications (Notifications.h), and the ANCS client
  // that fills that store and sends the phone's positive/negative actions.
  // Read-only for apps; Lua reaches both through `sys.notify` (needs "notify").
  Notifications *notifications = nullptr;
  Ancs          *ancs          = nullptr;
};

// ---------------------------------------------------------------------------
// App
//
// One screen of the watch. The contract is deliberately small:
//
//   id()      — stable slug. Identity for storage and the app catalog.
//   name()    — launcher label.
//   attach()  — receive the system services. Store what you need.
//   update()  — logic. Call display.markDirty() when the visuals change.
//   render()  — paint the whole app into the framebuffer. Never partial.
//   onEvent() — react to a gesture. Return true if handled.
//
// render() painting the full frame every time is safe here precisely because
// it goes to the framebuffer, not the panel. No flicker, no clearing artifacts.
// ---------------------------------------------------------------------------
class App {
public:
  virtual ~App() {}

  // Stable, lowercase, [a-z0-9_], 11 characters or fewer. Never change it
  // once published: it is the key for this app's saved data, and renaming it
  // orphans everything the user had stored under the old one.
  //
  // The 11 is not arbitrary. NVS namespaces are capped at 15 characters and
  // storage() prefixes "app_", which spends 4 of them. AppManager::add()
  // checks this at boot rather than letting it fail silently at the first
  // write — see the validation there.
  virtual const char *id() const = 0;

  // Shown in the launcher. Roughly 10 characters at text size 2 before it
  // overruns the row.
  virtual const char *name() const = 0;

  // Called once at registration, before onEnter(). Grab the pointers you need
  // and keep them; the struct itself is not retained.
  virtual void attach(const SystemServices &sys) { (void)sys; }

  virtual void onEnter() {}
  virtual void onExit()  {}
  virtual void update(uint32_t now) { (void)now; }
  virtual void render(Arduino_GFX *g) = 0;
  virtual bool onEvent(const InputEvent &e) { (void)e; return false; }

  // Can the user uninstall this? False for everything compiled into the
  // firmware — those cannot be removed without a reflash, so offering it would
  // be a lie. ScriptApp overrides it, because deleting a folder really does
  // remove the app. This is also what stops an "uninstall" call from taking
  // the watch face out from under itself.
  virtual bool removable() const { return false; }

protected:
  // ---- per-app persistent storage ----------------------------------------
  // Preferences scoped to this app alone, in an NVS namespace of "app_<id>".
  //
  // Why this exists rather than letting apps call _prefs.begin() themselves,
  // which is what AppSnake used to do with a bare "snake": nothing stopped two
  // apps from choosing the same namespace, and nothing stopped either of them
  // from choosing "lunette" and overwriting the WiFi password. With untrusted
  // apps in the image that stops being a hypothetical. Here the namespace is
  // derived from the id the catalog already enforces as unique, so collisions
  // are structurally impossible rather than merely unlikely.
  //
  // Opened lazily — an app that never stores anything never touches NVS.
  //
  // NVS is flash with a finite erase budget. Write on user action, never from
  // update() or render(). AppSnake's rule is the right one: one write per game,
  // and only on a genuine high score.
  Preferences &storage() {
    if (!_storageOpen) {
      char ns[16];                       // 15 chars + NUL, the NVS maximum
      snprintf(ns, sizeof(ns), "app_%s", id());
      _storage.begin(ns, false);
      _storageOpen = true;
    }
    return _storage;
  }

  Display    *display = nullptr;
  AppManager *manager = nullptr;

private:
  Preferences _storage;
  bool        _storageOpen = false;

  friend class AppManager;
};

// ---------------------------------------------------------------------------
// AppManager
//
// Holds the registered apps and tracks which one is on screen, plus a
// one-level "back" target so swiping down always returns to the watch face.
// ---------------------------------------------------------------------------
class AppManager {
public:
  // Was 8, then 24, then 32, now 127. It only costs a few bytes of pointer
  // array — the things sized by it are this array plus the small per-slot
  // lists in AppMenu, AppStore and AppInstalled, about 12 bytes a slot.
  // AppMenu.h pages the launcher so a wall of apps stays usable regardless of
  // count.
  //
  // WHY IT WENT TO 32, on 2026-09-16: at 24 this was strictly below the
  // OTHER ceiling and wasting it. ScriptApps::MAX was 20, but a script app can
  // only register if this has room left after the compiled-in ones — 5 core
  // plus 6 native is 11, so only 13 of those 20 slots were reachable and seven
  // ScriptApp objects (~2.4KB of .bss) sat allocated and unusable.
  //
  // THIS IS NOW THE ONLY CEILING. Later the same day ScriptApps::MAX stopped
  // being a number at all — it is defined as MAX_APPS, and its pool moved to
  // PSRAM so that is affordable. Raising this raises both, and there is no
  // second constant left to forget. The cost per slot is ~12 bytes here plus
  // one ~350-byte ScriptApp in PSRAM, which is the cheap pool.
  //
  // WHY 127, on 2026-10-03: it is the hard wall, so there is no number left to
  // raise. add() returns int8_t, and _current, _stack[], indexOf() and the
  // _list arrays in AppMenu and AppInstalled are all int8_t — going past it
  // means widening every one of those, not editing this line. At 127 the cost
  // is ~1.5KB of internal RAM for the lists above and ~44KB of PSRAM for the
  // ScriptApp pool. Flash space and the boot-time scan of /apps run out long
  // before the slots do.
  static const uint8_t MAX_APPS = 127;

  void begin(Display *d) { _display = d; }

  // Hand the services over once, here, so every app is wired identically and
  // the generated registration has nothing app-specific left to say.
  void setServices(const SystemServices &sys) { _sys = sys; }

  // Called on every switch, after the old app's onExit(). The sketch uses it
  // to stop app sounds, so no app has to remember to. A plain function
  // pointer rather than a Buzzer* so this header stays include-free (see the
  // note on SystemServices).
  void setOnSwitch(void (*fn)()) { _onSwitch = fn; }

  // Reuses a slot left behind by remove() before growing the array, so a watch
  // that installs and uninstalls repeatedly does not walk off the end of
  // MAX_APPS with a mostly-empty list.
  int8_t add(App *app) {
    if (!app) return -1;
    if (!validId(app)) return -1;

    int8_t slot = -1;
    for (uint8_t i = 0; i < _count; i++) {
      if (!_apps[i]) { slot = (int8_t)i; break; }
    }
    if (slot < 0) {
      if (_count >= MAX_APPS) return -1;
      slot = (int8_t)_count++;
    }

    app->display = _display;
    app->manager = this;
    _apps[slot] = app;
    app->attach(_sys);
    return slot;
  }

  // ---- removal -----------------------------------------------------------
  // Leaves a HOLE rather than compacting. That looks wasteful and is the whole
  // point: indices handed out by add() are cached all over the system — the
  // watch face keeps the launcher's, Settings keeps Update's, MenuApp keeps a
  // list of hidden ones. Shuffling the array down would leave every one of
  // those pointing at the wrong app, silently, with no error anywhere. A hole
  // costs one pointer and keeps every other index true for the life of the
  // boot.
  //
  // Callers must not hold an App* across this.
  bool remove(int8_t index) {
    if (index < 0 || index >= (int8_t)_count || !_apps[index]) return false;
    if (!_apps[index]->removable()) return false;

    // Leaving the app properly matters: onExit() is where a ScriptApp tears
    // down its Lua state, and skipping it would strand the VM's memory for
    // the rest of the boot.
    bool wasCurrent = (_current == index);
    if (wasCurrent) {
      _apps[index]->onExit();
      if (_onSwitch) _onSwitch();
      _current = -1;
    }

    // Purge the back stack. An entry pointing at a removed app would send the
    // user to a blank screen on the next swipe up.
    uint8_t w = 0;
    for (uint8_t r = 0; r < _depth; r++) {
      if (_stack[r] != index) _stack[w++] = _stack[r];
    }
    _depth = w;

    _apps[index] = nullptr;

    if (wasCurrent) enter(0);            // fall back to the watch face
    if (_display) _display->markDirty();
    return true;
  }

  // Slots in use, live apps excluded — count() is the iteration bound, not a
  // population figure. Anything walking the list must skip nulls.
  uint8_t liveCount() const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < _count; i++) if (_apps[i]) n++;
    return n;
  }

  void switchTo(int8_t index) {
    if (_current >= 0) push(_current);
    enter(index);
  }

  // Run an app from the dev server's Run button. For any other app this is
  // switchTo(). For the app already on screen it is a full exit and re-entry:
  // enter() refuses index == _current on purpose, but "run the code I just
  // saved" means exactly that — and for a ScriptApp, onEnter() is what reads
  // main.lua off the filesystem into a fresh Lua state.
  void relaunch(int8_t index) {
    if (index < 0 || index >= (int8_t)_count || !_apps[index]) return;
    if (index != _current) { switchTo(index); return; }
    _apps[_current]->onExit();
    if (_onSwitch) _onSwitch();
    _apps[_current]->onEnter();
    if (_display) _display->markDirty();
  }

  // Pops the navigation stack. Keeps popping past anything that has been
  // uninstalled since it was pushed, and falls back to app 0 (the watch face)
  // when there's nowhere left to go — without the loop, one stale entry would
  // make swipe-up do nothing at all.
  void back() {
    while (_depth > 0) {
      int8_t target = _stack[--_depth];
      if (target >= 0 && target < (int8_t)_count && _apps[target]) {
        enter(target);
        return;
      }
    }
    enter(0);
  }

  App *current() { return (_current >= 0) ? _apps[_current] : nullptr; }

  // Number of SLOTS, which is the bound for iteration — not the number of
  // apps. at() returns nullptr for slots freed by remove(); every caller
  // walking this list has to skip them. liveCount() is the population.
  uint8_t count() const { return _count; }
  App *at(uint8_t i) { return (i < _count) ? _apps[i] : nullptr; }

  // Resolve an app by its slug. This is how one app refers to another without
  // the sketch passing indices around by hand — and the only way a generated
  // registration could ever do it, since indices depend on what got bundled.
  int8_t indexOf(const char *id) const {
    if (!id) return -1;
    for (uint8_t i = 0; i < _count; i++) {
      if (_apps[i] && strcmp(_apps[i]->id(), id) == 0) return (int8_t)i;
    }
    return -1;
  }

  void update(uint32_t now) {
    if (App *a = current()) a->update(now);
  }

  void handle(const InputEvent &e) {
    if (!e) return;
    App *a = current();
    if (!a) return;
    if (a->onEvent(e)) return;

    // Unhandled gestures fall through to system-level behaviour.
    if (e.type == EventType::SwipeUp) back();
  }

  void render() {
    if (App *a = current()) a->render(_display->gfx());
  }

private:
  static const uint8_t STACK_DEPTH = 4;

  // Checked at registration rather than at first use. A bad id fails at the
  // first NVS write otherwise — which is minutes or days into a session, in
  // whatever app happened to save something, and looks nothing like the
  // naming mistake it actually is.
  bool validId(App *app) {
    const char *id = app->id();
    if (!id || !id[0]) {
      Serial.printf("[apps] REJECTED \"%s\": empty id\n", app->name());
      return false;
    }
    size_t len = strlen(id);
    if (len > 11) {
      // Truncation would silently merge two apps' storage, so refuse.
      Serial.printf("[apps] REJECTED \"%s\": id \"%s\" is %u chars, max 11\n",
                    app->name(), id, (unsigned)len);
      return false;
    }
    for (size_t i = 0; i < len; i++) {
      char c = id[i];
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
        Serial.printf("[apps] REJECTED \"%s\": id \"%s\" has illegal char '%c'\n",
                      app->name(), id, c);
        return false;
      }
    }
    if (indexOf(id) >= 0) {
      // Two apps sharing an id share an NVS namespace and would corrupt each
      // other's saved data. This is the check that matters most once apps
      // come from strangers.
      Serial.printf("[apps] REJECTED \"%s\": duplicate id \"%s\"\n", app->name(), id);
      return false;
    }
    return true;
  }

  void enter(int8_t index) {
    if (index < 0 || index >= (int8_t)_count || index == _current) return;
    if (!_apps[index]) return;          // freed slot
    if (_current >= 0) _apps[_current]->onExit();
    if (_onSwitch) _onSwitch();
    _current = index;
    _apps[_current]->onEnter();
    _display->markDirty();
  }

  void push(int8_t index) {
    if (_depth < STACK_DEPTH) {
      _stack[_depth++] = index;
    } else {
      // Drop the oldest entry so deep navigation can't overflow.
      for (uint8_t i = 1; i < STACK_DEPTH; i++) _stack[i - 1] = _stack[i];
      _stack[STACK_DEPTH - 1] = index;
    }
  }

  Display       *_display = nullptr;
  SystemServices _sys;
  void         (*_onSwitch)() = nullptr;
  App           *_apps[MAX_APPS] = {nullptr};
  uint8_t        _count   = 0;
  int8_t         _current = -1;
  int8_t         _stack[STACK_DEPTH];
  uint8_t        _depth   = 0;
};
