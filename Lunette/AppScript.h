#pragma once
#include <esp_heap_caps.h>
#include <new>            // placement new, for constructing the pool in PSRAM
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Vfs.h"
#include "Json.h"
#include "LuaVm.h"
#include "DevLog.h"

// ---------------------------------------------------------------------------
// ScriptApp — a Lua app wearing the same App interface as a compiled one.
//
// AppManager, the launcher, the back stack and the render loop cannot tell the
// difference, which is the whole design: installing an app does not change any
// system code, it adds a folder to the filesystem and one more App* to a list.
//
// LIFETIME
// The Lua state is created in onEnter() and destroyed in onExit(). Only one app
// is on screen at a time, so at most one VM exists at once and its memory is
// returned the moment you leave. The cost is a load-and-parse per visit —
// measured in the serial log; on a few KB of source it is a couple of
// milliseconds, which is invisible against a screen transition.
//
// WHEN A SCRIPT FAILS
// Errors are caught at the C boundary, the app is marked failed, and it renders
// an error screen naming the app and the message. It is not called again until
// re-entered. A broken app is a broken screen, never a broken watch — the
// property that makes it safe to install code from strangers.
// ---------------------------------------------------------------------------
class ScriptApp : public App {
public:
  // Per-app Lua heap ceiling, and the REAL ceiling on how big an app can be:
  // everything a script does — its compiled form, its tables, every sprite
  // sprite.load pulls in — comes out of this. Generous for UI work (the demo
  // app peaks around 20KB) and still small enough that a runaway allocation is
  // caught long before it threatens WiFi or BLE, which draw from internal RAM
  // this does not touch. Lua allocations go to PSRAM first (LuaVm.h's allocFn).
  //
  // RAISED 2MB -> 4MB on 2026-09-16, and the reason is not just generosity:
  // at 2MB it was EQUAL to STORE_MAX_SCRIPT, which made that cap unreachable.
  // A script has to compile and run inside this, so a 2MB app could be
  // downloaded and installed and then never load. The script cap is now half
  // the heap, which is a limit you can actually spend.
  //
  // PSRAM BUDGET, since two large consumers can now be live at once: 8MB
  // total, framebuffer ~134KB, this heap up to 4MB, and Catalog's download
  // buffer up to STORE_MAX_SCRIPT (2MB) — which does NOT close when you leave
  // the store, because catalog.update() is pumped from loop() unconditionally
  // so a download survives you navigating away. Worst case is roughly 6.2MB of
  // 8MB. Raising either number further should start from that sum, not from
  // the 8MB.
  //
  // Only ever one VM open: onExit() closes it (see below), so these do not
  // stack across apps.
  static const size_t MEM_CAP = 4 * 1024 * 1024;

  // Called once at boot by scanning the filesystem. Reads metadata only; the
  // script itself is not loaded until the user opens the app.
  bool begin(const char *folderId) {
    strlcpy(_id, folderId, sizeof(_id));
    snprintf(_luaPath, sizeof(_luaPath), "/apps/%s/main.lua", folderId);
    reloadMeta();
    return LittleFS.exists(_luaPath);
  }

  // Re-reads app.json: the launcher name and the "needs" grants. begin() calls
  // it once at registration; the dev server calls it again whenever app.json
  // is saved, so a changed "needs" applies the next time the app is OPENED
  // rather than after a reboot. It cannot reach an app that is already on
  // screen: grants are baked into the Lua state when onEnter() opens it, so a
  // running app keeps the old set until you leave and come back.
  void reloadMeta() {
    char metaPath[64];
    snprintf(metaPath, sizeof(metaPath), "/apps/%s/app.json", _id);
    String meta = Vfs::readAll(metaPath);

    // Fall back to the id so a missing or malformed manifest still yields a
    // usable launcher row rather than an unnamed one.
    if (!meta.length() || !Json::str(meta, "name", _name, sizeof(_name))) {
      strlcpy(_name, _id, sizeof(_name));
    }

    // "needs" stops being decoration here. Anything an app did not declare
    // reads as nil from Lua, so the catalog's permission list is the actual
    // permission list rather than a promise nothing checks. A manifest that
    // failed to load grants nothing, which is the safe direction to fail.
    _grants = 0;
    if (meta.length()) {
      if (Json::arrayHas(meta, "needs", "clock"))    _grants |= LuaVmDetail::G_CLOCK;
      if (Json::arrayHas(meta, "needs", "battery"))  _grants |= LuaVmDetail::G_BATTERY;
      if (Json::arrayHas(meta, "needs", "imu"))      _grants |= LuaVmDetail::G_IMU;
      if (Json::arrayHas(meta, "needs", "net"))      _grants |= LuaVmDetail::G_NET;
      if (Json::arrayHas(meta, "needs", "alarm"))    _grants |= LuaVmDetail::G_ALARM;
      if (Json::arrayHas(meta, "needs", "sound"))    _grants |= LuaVmDetail::G_SOUND;
      if (Json::arrayHas(meta, "needs", "media"))    _grants |= LuaVmDetail::G_MEDIA;
      if (Json::arrayHas(meta, "needs", "notify"))   _grants |= LuaVmDetail::G_NOTIFY;
      if (Json::arrayHas(meta, "needs", "steps"))    _grants |= LuaVmDetail::G_STEPS;
    }
  }

  uint16_t grants() const { return _grants; }

  const char *id()   const override { return _id; }
  const char *name() const override { return _name; }

  // Unlike a compiled app, this one really can be deleted — its whole
  // existence is a folder on the filesystem.
  bool removable() const override { return true; }

  // Slot bookkeeping. The instances live in a fixed array (see ScriptApps
  // below) and are recycled, so "is this slot in use" is just "does it have an
  // id". release() must run AFTER AppManager::remove(), which is what calls
  // onExit() and tears down the Lua state.
  bool active() const { return _id[0] != 0; }
  void release() {
    _vm.close();
    _id[0] = 0;
    _name[0] = 0;
    _luaPath[0] = 0;
    _loadError = nullptr;
  }

  void attach(const SystemServices &sys) override { _sys = sys; }

  void onEnter() override {
    String src = Vfs::readAll(_luaPath);
    if (!src.length()) {
      _loadError = "main.lua missing or empty";
      DevLog::printf("[%s] error: %s\n", _id, _loadError);
      display->markDirty();
      return;
    }

    uint32_t t0 = millis();
    size_t heapBefore = ESP.getFreeHeap();

    _loadError = nullptr;
    if (!_vm.open(src.c_str(), src.length(), _id, display, &storage(), MEM_CAP,
                  &_sys, _grants, _id)) {
      _loadError = _vm.error();
      display->markDirty();
      return;
    }
    // Steps count only while an app that asked for them is open — there is no
    // all-day count. Started before on_enter so it reads a zero, not nil.
    if (countsSteps()) _sys.steps->start();
    _vm.callVoid("on_enter", 100);

    Serial.printf("[lua] %s loaded in %ums, lua peak %uB, heap delta %dB\n",
                  _id, (unsigned)(millis() - t0), (unsigned)_vm.peakBytes(),
                  (int)heapBefore - (int)ESP.getFreeHeap());
    // After on_enter, so an error in on_enter is logged (by LuaVm) BEFORE this
    // line rather than after a "loaded" that suggests all went well.
    if (_vm.ok()) {
      DevLog::printf("[%s] loaded in %ums, peak %uKB\n", _id,
                     (unsigned)(millis() - t0), (unsigned)(_vm.peakBytes() / 1024));
    }
    display->markDirty();
  }

  void onExit() override {
    if (_vm.ok()) _vm.callVoid("on_exit", 100);
    // After on_exit, so a script can still read its final count there.
    if (countsSteps()) _sys.steps->stop();
    // The quit flag lives in shared context, not on this object. A script
    // setting it from on_exit() would otherwise leave it armed for whichever
    // app opens next — which, if that app is also a ScriptApp, would boot the
    // user straight back out of it. open() clears it too; this covers the
    // case where the next app is a compiled one and never calls open().
    _vm.clearQuit();
    _vm.close();
  }

  void update(uint32_t now) override {
    _vm.callUpdate(now);
    checkQuit();
  }

  void render(Arduino_GFX *g) override {
    if (_loadError || _vm.failed()) { renderError(g); return; }

    // The drawing bindings need the canvas, and only render() is ever handed
    // one. Cleared afterwards so a stray draw from update() or an event
    // handler is a no-op rather than a write into a stale pointer.
    _vm.setGfx(g);

    // Widgets drawn with an id record their rects between these two calls, so
    // on_event() can answer ui.tapped('id') without the app holding rects of
    // its own. See UI::HitRegistry.
    _vm.beginHitFrame();

    if (!_vm.hasFunction("render")) {
      g->fillScreen(Theme::BG);
      UI::header(g, _name);
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "no render()", SCREEN_H / 2, 2);
    } else {
      _vm.callVoid("render", 50);
    }
    _vm.setGfx(nullptr);

    // A script that faulted mid-frame leaves a partial screen. Repaint over it
    // with the error rather than showing the wreckage.
    if (_vm.failed()) { renderError(g); return; }

    // Only a frame that finished becomes the one taps are tested against. An
    // early return above leaves the previous good frame in place — but a
    // faulted app stops receiving events anyway (see onEvent), so in practice
    // this protects the case where it recovers on re-entry rather than a live
    // mismatch.
    _vm.commitHitFrame(_id);
  }

  bool onEvent(const InputEvent &e) override {
    if (_loadError || _vm.failed()) return false;   // swipe-up still escapes
    bool handled = _vm.callEvent(kindOf(e.type), e.x, e.y);
    checkQuit();
    return handled;
  }

private:
  bool countsSteps() const {
    return (_grants & LuaVmDetail::G_STEPS) && _sys.steps;
  }

  // Acts on quit(), and only from here — never from inside a Lua call.
  // manager->back() runs this app's onExit(), which closes the lua_State; if
  // that happened while the state was still executing the call that requested
  // it, the interpreter would be freed out from under its own stack frame.
  //
  // Deliberately not checked after on_enter(): that runs inside enter(), so
  // leaving from there would re-enter the navigation code that is still
  // unwinding. An app that wants to refuse to open should render an
  // explanation instead.
  void checkQuit() {
    if (!_vm.wantsQuit()) return;
    _vm.clearQuit();
    if (manager) manager->back();
  }

  static const char *kindOf(EventType t) {
    switch (t) {
      case EventType::Tap:        return "tap";
      case EventType::LongPress:  return "long_press";
      case EventType::SwipeUp:    return "swipe_up";
      case EventType::SwipeDown:  return "swipe_down";
      case EventType::SwipeLeft:  return "swipe_left";
      case EventType::SwipeRight: return "swipe_right";
      default:                    return "none";
    }
  }

  void renderError(Arduino_GFX *g) {
    const char *msg = _loadError ? _loadError : _vm.error();
    g->fillScreen(Theme::BG);
    UI::header(g, _name);

    g->setTextColor(Theme::WARN);
    UI::centerText(g, "Script error", 70, 2);

    // Lua messages are "chunk:line: text" and run well past one line at this
    // width, so wrap into three rows of 39 characters rather than truncating —
    // the line number is at the front and the cause is usually at the back.
    g->setTextColor(Theme::TEXT);
    char line[40];
    size_t len = strlen(msg);
    for (int row = 0; row < 3; row++) {
      size_t off = (size_t)row * 39;
      if (off >= len) break;
      strlcpy(line, msg + off, sizeof(line));
      UI::centerText(g, line, 110 + row * 14, 1);
    }

    UI::hint(g, "swipe up to go back");
  }

  SystemServices _sys;
  LuaVm          _vm;
  const char    *_loadError = nullptr;
  uint16_t       _grants   = 0;      // from app.json "needs"
  char           _id[12]    = {0};   // 11 chars + NUL, matching App::id()
  char           _name[20]  = {0};
  char           _luaPath[48] = {0};
};

// ---------------------------------------------------------------------------
// Script app registry
//
// Scans /apps at boot and registers one ScriptApp per folder. The instances
// live in a fixed-size pool allocated ONCE from PSRAM — fixed-size for the
// original reason (no allocator pressure, nothing to leak, no lifecycle to get
// wrong), in PSRAM because internal SRAM is the scarce pool and these objects
// are large. One allocation at boot, never freed, so there is still no
// half-way failure to report: either the pool exists or script apps are off.
// ---------------------------------------------------------------------------
namespace ScriptApps {

  // How many script apps can exist at once. THERE IS DELIBERATELY NO SECOND
  // NUMBER HERE: a script app cannot register without an AppManager slot, so
  // any value other than MAX_APPS is either a hidden lower ceiling or objects
  // that can never be reached.
  //
  // Was 12, which quietly became the binding constraint the moment the seeded
  // set reached 13 (adding spriteload did it): every app was written to the
  // filesystem correctly, and the thirteenth simply never got a slot, so it
  // vanished from the launcher with nothing in the log. See registerAll below,
  // which no longer fails silently.
  //
  // Then 20, matched by hand to "MAX_APPS minus the compiled-in ones". THAT
  // ARITHMETIC DRIFTS, AND DID — twice. The comment here once said "MAX_APPS
  // is 24 and the firmware registers 4 core native apps", true when written
  // and quietly false once imu, music, run, snake, touch and files were added.
  // Later, with MAX_APPS at 32 and 20 here, the dev server reported 19 free
  // slots on a watch that had 20 — accurate, since this was the tighter of the
  // two, and confusing for exactly the reason that two ceilings are confusing.
  //
  // So it is derived now, on 2026-09-16, and the drift cannot come back.
  // slotsFree() in the sketch still takes the smaller of the two; with them
  // equal that always resolves to AppManager's, which is the number a user can
  // reason about.
  //
  // WHAT MADE DERIVING IT AFFORDABLE. At 20 these were real objects in .bss,
  // ~350 bytes each (a LuaVm with its 128-byte error buffer plus the id/name/
  // path buffers) — about 7KB of INTERNAL SRAM, the ~240KB WiFi and BLE
  // compete for. That is why this used to be the expensive ceiling and why it
  // could not simply be raised. The pool moved to PSRAM below, so a slot now
  // costs PSRAM (8MB, shared with the framebuffer and the Lua heap) and the
  // internal-RAM argument is gone.
  static const uint8_t MAX = AppManager::MAX_APPS;

  // The pool itself: one PSRAM allocation, placement-constructed, never freed.
  //
  // Allocated on first use rather than statically because a global's
  // constructor runs before setup(), and therefore before PSRAM is up — the
  // same reason Catalog takes nothing PSRAM-backed in its constructor. Every
  // caller here is reached from setup() or later.
  //
  // Returns nullptr if PSRAM is unavailable, which disables script apps rather
  // than crashing: the watch still boots with its compiled-in apps, and the
  // log says why. Every caller checks.
  inline ScriptApp *slots() {
    static ScriptApp *pool = nullptr;
    static bool tried = false;
    if (!pool && !tried) {
      tried = true;
      pool = (ScriptApp *)heap_caps_malloc(sizeof(ScriptApp) * MAX,
                                           MALLOC_CAP_SPIRAM);
      if (!pool) {
        Serial.println("[lua] FATAL: no PSRAM for the script app pool; "
                       "script apps disabled");
        return nullptr;
      }
      // Placement-new so the default member initialisers actually run —
      // heap_caps_malloc returns raw bytes, not constructed objects. Note this
      // constructs each element individually rather than with array placement
      // new, which on some ABIs writes a count cookie before the first object.
      for (uint8_t i = 0; i < MAX; i++) new (&pool[i]) ScriptApp();
      Serial.printf("[lua] script app pool: %u B in PSRAM (%u B x %u slots)\n",
                    (unsigned)(sizeof(ScriptApp) * MAX),
                    (unsigned)sizeof(ScriptApp), (unsigned)MAX);
    }
    return pool;
  }

  // First unused instance, or nullptr when they are all taken. Recycling
  // matters because these objects outlive an uninstall: without it, installing
  // and uninstalling repeatedly would exhaust the pool even though nothing is
  // installed.
  inline ScriptApp *acquire() {
    ScriptApp *s = slots();
    if (!s) return nullptr;
    for (uint8_t i = 0; i < MAX; i++) {
      if (!s[i].active()) return &s[i];
    }
    return nullptr;
  }

  inline uint8_t inUse() {
    ScriptApp *s = slots();
    if (!s) return MAX;   // no pool means no slot is available, not that all are
    uint8_t n = 0;
    for (uint8_t i = 0; i < MAX; i++) if (s[i].active()) n++;
    return n;
  }

  inline uint8_t registerAll(AppManager &apps) {
    // Touch the pool first so a PSRAM failure is reported once, by its real
    // name, instead of once per folder as a misleading "NO SLOT".
    if (!slots()) return 0;

    File dir = LittleFS.open("/apps");
    if (!dir || !dir.isDirectory()) {
      Serial.println("[lua] no /apps directory");
      return 0;
    }

    // NOTE THE LOOP CONDITION IS NOT `n < MAX`.
    //
    // It used to be, and that is precisely how a full registry hid itself: the
    // walk stopped at the ceiling, so the app that did not fit was never named,
    // never counted, and never reached the "no free script slots" message below
    // — which was unreachable for exactly this reason. The symptom was an app
    // present on the filesystem and absent from the launcher, with a completely
    // clean boot log.
    //
    // So the scan now visits every folder and reports what it could not take.
    // Continuing rather than breaking is deliberate: one line per app that did
    // not fit tells you the size of the problem, where the first failure alone
    // only tells you that there is one.
    uint8_t n = 0, noSlot = 0, rejected = 0;
    File entry;
    while ((entry = dir.openNextFile())) {
      if (!entry.isDirectory()) { entry.close(); continue; }

      // ESP32 LittleFS returns bare names here on some core versions and full
      // paths on others. Take whatever follows the last slash and it is right
      // either way.
      String nm = String(entry.name());
      int slash = nm.lastIndexOf('/');
      if (slash >= 0) nm = nm.substring(slash + 1);
      entry.close();

      if (!nm.length() || nm.length() > 11) {
        Serial.printf("[lua] skipping \"%s\": id must be 1-11 chars\n", nm.c_str());
        continue;
      }

      ScriptApp *a = acquire();
      if (!a) {
        Serial.printf("[lua] NO SLOT for \"%s\" (the pool holds %u)\n",
                      nm.c_str(), (unsigned)MAX);
        noSlot++;
        continue;
      }

      if (!a->begin(nm.c_str())) {
        Serial.printf("[lua] skipping \"%s\": no main.lua\n", nm.c_str());
        a->release();
        continue;
      }
      // add() validates the id charset and rejects duplicates against every
      // app already registered, compiled ones included.
      if (apps.add(a) < 0) {
        // Also worth saying out loud: this is the OTHER ceiling
        // (AppManager::MAX_APPS, shared with native apps), or a duplicate id.
        Serial.printf("[lua] REJECTED \"%s\": app list full or id already taken\n",
                      nm.c_str());
        a->release();
        rejected++;
        continue;
      }

      Serial.printf("[lua] registered \"%s\"\n", nm.c_str());
      n++;
    }
    dir.close();

    if (noSlot || rejected) {
      Serial.printf("[lua] %u registered, %u without a slot, %u rejected — "
                    "%u app(s) on the filesystem are NOT in the launcher\n",
                    n, noSlot, rejected, noSlot + rejected);
    } else {
      Serial.printf("[lua] %u app(s) registered\n", n);
    }
    return n;
  }

} // namespace ScriptApps
