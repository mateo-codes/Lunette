#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Clock.h"
#include "Net.h"
#include "Bt.h"
#include "Settings.h"
#include "Notifications.h"
#include "Keyboard.h"
#include "Battery.h"
#include "Buzzer.h"
#include "Ota.h"
#include "Vfs.h"
#include <esp_ota_ops.h>
#include "WebEdit.h"

// ---------------------------------------------------------------------------
// SettingsApp — one launcher entry, several screens behind it.
//
// The sub-screens are an internal state machine rather than separate App
// objects. The launcher should show one "Settings" row, not six rows of
// plumbing — that reasoning holds independent of how big AppManager::MAX_APPS
// is (it was 8 when this was written; see App.h for where that stands now).
// The cost is that this file owns its own tiny back stack; swipe-up pops it,
// and only when the stack is empty does the gesture fall through unhandled so
// AppManager takes us back to the watch face. That fall-through is the whole
// contract between this app and the system.
//
// Date & Time uses a select-then-step model instead of a +/- pair per field.
// Seven fields with their own buttons would mean ~20px targets; here one
// component is selected and driven by two half-width buttons that are hard to
// miss. Fewer things on screen, bigger things on screen.
// ---------------------------------------------------------------------------
class SettingsApp : public App {
public:
  const char *id()   const override { return "settings"; }
  const char *name() const override { return "Settings"; }

  void attach(const SystemServices &sys) override {
    _clock = sys.clock; _net = sys.net; _bt = sys.bt;
    _cfg = sys.settings; _battery = sys.battery;
    _buzzer = sys.buzzer;
    _notify = sys.notifications;
  }

  // Not part of SystemServices by design — see the note there. Settings owns
  // the entry point to the update flow, so it is handed the pointer directly.
  void setOta(Ota *o) { _ota = o; }

  // Index of UpdateApp in the AppManager. Software Update is a full screen of
  // its own rather than another Screen:: case in this file, so tapping the row
  // hands off to the manager the same way the watch face hands off to here.
  // Left at -1 the row still draws but does nothing, which is the right
  // behaviour on a build where the update app was not registered.
  void setUpdateApp(int8_t i) { _updateApp = i; }

  // Index of InstalledApp, for the "Installed Apps" row. A separate App for
  // the same kind of reason as Update, plus one of its own: it needs
  // AppStore.h, which sits below this file in the sketch's include order.
  // -1 leaves the row drawn but inert, and its subtitle says so.
  void setInstalledApp(int8_t i) { _installedApp = i; }

  // Shutting the watch down means dropping the SYS_EN latch, and restarting it
  // means esp_restart() after the settings have been flushed — both of which
  // live in the sketch, next to the pin defines and the globals they touch.
  // Rather than pull those into this header (or into SystemServices, which
  // App.h deliberately keeps free of anything that can replace or end the
  // running firmware — same argument that keeps Ota out of it), the sketch
  // hands the two entry points over here, the same way setOta() does.
  //
  // NULL IS A VALID ARGUMENT. A build that never wires these gets a Power row
  // that says so and does nothing, rather than a row that looks live and
  // silently ignores the tap.
  typedef void (*PowerFn)();
  void attachWebEdit(WebEdit *w) { _web = w; }

  void setPowerHandlers(PowerFn shutdown, PowerFn reboot) {
    _onShutdown = shutdown;
    _onReboot   = reboot;
  }

  void onEnter() override {
    _screen = Screen::Root;
    _depth = 0;
    _toast[0] = 0;

    // Geometry for the four lists this app draws. Assigned here rather than
    // initialised at the declaration because UI::list() reads Theme::PAD and
    // contentW(). Row counts that never change are set once, here; the Wi-Fi
    // list's count is whatever the scan currently holds, so it is refreshed at
    // the point of use instead (see syncWifiRows).
    _rootRows = UI::list(ROOT_TOP, ROOT_ROW, ROOT_GAP, LIST_BOTTOM);
    _rootRows.setCount(ROOT_ROWS);
    _pwrRows  = UI::list(PWR_TOP, PWR_ROW, PWR_GAP, LIST_BOTTOM);
    _pwrRows.setCount(PWR_ROWS);
    _dispRows = UI::list(DISP_TOP, DISP_ROW, DISP_GAP, LIST_BOTTOM);
    _dispRows.setCount(DISP_ROWS);
    _wifiRows = UI::list(WIFI_TOP, WIFI_ROW, WIFI_GAP, WIFI_FOOT);
    display->markDirty();
  }

  void update(uint32_t now) override {
    // Net::update() is pumped once from loop(), not here. Calling it from two
    // places meant the connection state machine advanced twice per frame and
    // timeouts fired early. This app just repaints on a timer instead.
    if (_screen == Screen::DateTime && !_editing) display->markDirty();
    // Dev joins these because its diagnostics tick on their own — the request
    // counter is the whole point, and a screen that only repaints on a tap
    // would show a stale zero while a browser hammered the watch.
    if (_screen == Screen::WifiList || _screen == Screen::WifiStatus ||
        _screen == Screen::Dev) {
      if (now - _lastPoll > 400) { _lastPoll = now; display->markDirty(); }
    }
    // BLE connects and disconnects arrive asynchronously from the host task,
    // so the only way the screen learns about them is by asking. Cheap: a bool
    // read, and only while the Settings app is the one on screen.
    if (_bt->consumeChange() &&
        (_screen == Screen::Root || _screen == Screen::Bluetooth)) {
      display->markDirty();
    }
    // millis(), not `now`: `now` is a snapshot from the top of loop(), taken
    // before input was polled or handled. toast() stamps _toastMs with its
    // own fresh millis() call, which can land *after* that snapshot — a
    // flash write in _cfg->save() alone is enough to push it past. Diffing
    // against the stale `now` then underflows (_toastMs > now), wraps to
    // ~4.29 billion, and clears the toast in the same frame it was set,
    // before render() ever draws it. A fresh read here is guaranteed >=
    // _toastMs, so the underflow can't happen.
    if (_screen == Screen::Sound && _soundTestPlaying && _buzzer && !_buzzer->playing()) {
      _soundTestPlaying = false;
      display->markDirty();
    }
    if (_toast[0] && (millis() - _toastMs) > 2500) { _toast[0] = 0; display->markDirty(); }

    // The one-frame delay between committing to a power action and performing
    // it. Deferred here rather than done in the tap handler for the reason
    // spelled out in renderPowerConfirm(): the frame that says "restarting..."
    // has to reach the panel first, and loop() renders after it handles input,
    // so anything done inline is composed and then discarded. millis() again,
    // not `now`, for the same underflow reason as the toast above.
    if (_powerPending && (millis() - _powerPendingMs) >= POWER_SETTLE_MS) {
      _powerPending = false;              // only reached if the callback returns
      if (PowerFn fn = handlerFor(_powerAction)) fn();
      // shutDown() never returns and reboot() ends in esp_restart(), so
      // arriving here at all means the sketch handed over something that does
      // neither. Say so instead of leaving a dead confirm screen up.
      toast("power action failed");
      pop();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    switch (_screen) {
      case Screen::Root:       renderRoot(g);       break;
      case Screen::DateTime:   renderDateTime(g);   break;
      case Screen::WifiList:   renderWifiList(g);   break;
      case Screen::WifiPass:   renderWifiPass(g);   break;
      case Screen::WifiStatus: renderWifiStatus(g); break;
      case Screen::Bluetooth:  renderBluetooth(g);  break;
      case Screen::DisplayRoot:  renderDisplayRoot(g);  break;
      case Screen::DisplayCfg:   renderDisplay(g);      break;
      case Screen::DisplaySleep: renderDisplaySleep(g); break;
      case Screen::Sound:        renderSound(g);        break;
      case Screen::About:      renderAbout(g);      break;
      case Screen::Power:        renderPower(g);        break;
      case Screen::Dev:          renderDev(g);          break;
      case Screen::PowerConfirm: renderPowerConfirm(g); break;
      case Screen::Notify:       renderNotify(g);       break;
    }
    // Toast goes at the TOP, over the header. The obvious place is the bottom
    // of the screen, but that is exactly where every screen puts its Save or
    // footer button — the banner would cover the control you just pressed, at
    // the moment you are looking at it. The header is a title nobody needs to
    // read for two and a half seconds.
    if (_toast[0] && _screen != Screen::WifiPass) {
      UI::card(g, Theme::PAD, Theme::PAD, SCREEN_W - Theme::PAD * 2, 22, Theme::SURFACE, 6);
      g->setTextSize(1);
      g->setTextColor(Theme::ACCENT);
      g->setCursor(Theme::PAD + 8, Theme::PAD + 11);
      g->print(_toast);
    }
  }

  bool onEvent(const InputEvent &e) override {
    // Swipe up is the general "back" gesture: pops one Settings screen at a
    // time, and once the stack is empty falls through unhandled so
    // AppManager's own fallback (App.h) sends us to the watch face. That
    // fallback only fires on SwipeUp — it's shared by every app, so it isn't
    // the place to special-case a second direction just for Settings.
    // Committed. Swallow everything until update() fires the callback — a
    // swipe-up landing in that window would pop the screen out from under an
    // action that is about to happen anyway, so the last frame before the
    // reboot would be some unrelated screen.
    if (_powerPending) return true;

    if (e.type == EventType::SwipeUp) {
      if (_depth > 0) { pop(); return true; }
      return false;    // let AppManager take us home
    }

    // Sideways pages any screen that is a list. Consumed even at the first or
    // last page, and even where everything fits on one — a sideways swipe
    // should never fall through to the system back action the way an unhandled
    // gesture would. Every other screen still returns false for these, so
    // nothing else changes.
    //
    // The Wi-Fi list used to be the exception, paging by tapping a footer
    // button that cycled with wraparound. That was a third idiom on the third
    // screen and the only one you had to discover by tapping something whose
    // label did not say it paged; it now works like the launcher and the store.
    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      const int16_t delta = (e.type == EventType::SwipeRight) ? 1 : -1;
      if (_screen == Screen::Root) {
        if (_rootRows.pageBy(delta)) display->markDirty();
        return true;
      }
      if (_screen == Screen::WifiList) {
        syncWifiRows();
        if (_wifiRows.pageBy(delta)) display->markDirty();
        return true;
      }
      return false;
    }

    if (e.type != EventType::Tap) return false;

    switch (_screen) {
      case Screen::Root:       return tapRoot(e.x, e.y);
      case Screen::DateTime:   return tapDateTime(e.x, e.y);
      case Screen::WifiList:   return tapWifiList(e.x, e.y);
      case Screen::WifiPass:   return tapWifiPass(e.x, e.y);
      case Screen::WifiStatus: return tapWifiStatus(e.x, e.y);
      case Screen::Bluetooth:  return tapBluetooth(e.x, e.y);
      case Screen::DisplayRoot:  return tapDisplayRoot(e.x, e.y);
      case Screen::DisplayCfg:   return tapDisplay(e.x, e.y);
      case Screen::DisplaySleep: return tapDisplaySleep(e.x, e.y);
      case Screen::Sound:        return tapSound(e.x, e.y);
      case Screen::About:      return true;
      case Screen::Power:        return tapPower(e.x, e.y);
      case Screen::Dev:          return tapDev(e.x, e.y);
      case Screen::PowerConfirm: return tapPowerConfirm(e.x, e.y);
      case Screen::Notify:       return tapNotify(e.x, e.y);
    }
    return false;
  }

private:
  // DisplayRoot is the two-row submenu (Brightness / Sleep) that Display now
  // opens onto — brightness took a full screen on its own already, so the
  // sleep timers get their own screen behind their own row rather than
  // fighting brightness for space on one. DisplayCfg is that pre-existing
  // brightness screen, unrenamed so the diff against it stays small.
  // DisplaySleep is the new screen for the auto-sleep / deep-sleep timers.
  //
  // Power is the two-row menu behind the root's "Power" row; PowerConfirm is
  // the shared Restart/Shut Down confirmation behind either of those. One
  // confirm screen for both actions rather than two near-identical ones — the
  // only thing that differs is three strings, and _powerAction carries which.
  enum class Screen : uint8_t {
    Root, DateTime, WifiList, WifiPass, WifiStatus, Bluetooth,
    DisplayRoot, DisplayCfg, DisplaySleep, About, Power, PowerConfirm, Dev,
    Sound, Notify
  };
  enum class Field : uint8_t { Year, Month, Day, Hour, Minute, Tz, COUNT };

  // ---- navigation --------------------------------------------------------
  void push(Screen s) {
    if (_depth < STACK) _stack[_depth++] = _screen;
    _screen = s;
    onScreenEnter();
    display->markDirty();
  }

  void pop() {
    // Swiping away with an unsaved offset would leave the RTC already shifted
    // but the offset itself un-persisted — the clock would look right until the
    // next NTP sync silently converted UTC with the old value and broke it
    // again. Flush on the way out rather than leaving that trap armed.
    if (_screen == Screen::DateTime && _tzDirty) {
      _cfg->save();
      _tzDirty = false;
    }
    // Same reasoning as DateTime above: a stepped-but-unsaved sleep timeout
    // would revert to whatever was last on flash the moment the watch
    // rebooted, silently undoing a change the screen had already shown as
    // applied (the steppers live-update _cfg, same as brightness's do).
    if (_screen == Screen::DisplaySleep && _sleepDirty) {
      _cfg->save();
      _sleepDirty = false;
    }
    // Sound: same live-edit-then-persist rule, and never leave a test tone
    // playing on the screen underneath.
    if (_screen == Screen::Sound) {
      if (_buzzer) _buzzer->stop();
      if (_soundDirty) { _cfg->save(); _soundDirty = false; }
    }
    if (_screen == Screen::Notify && _notifyDirty) {
      _cfg->save();
      _notifyDirty = false;
    }
    _screen = (_depth > 0) ? _stack[--_depth] : Screen::Root;
    display->markDirty();
  }

  void onScreenEnter() {
    switch (_screen) {
      case Screen::DateTime:
        _edit = _clock->now();
        _editing = false;
        _tzDirty = false;
        _field = Field::Hour;   // the field people actually change
        break;
      case Screen::DisplaySleep:
        _sleepDirty = false;
        break;
      case Screen::Sound:
        _soundDirty = false;
        break;
      case Screen::Notify:
        _notifyDirty = false;
        break;
      case Screen::WifiList:
        _wifiRows.page = 0;
        _net->requestScan();
        break;
      case Screen::WifiPass:
        _kb.reset();
        break;
      case Screen::PowerConfirm:
        // Belt and braces. _powerPending is only ever set on the way out of
        // this screen and the watch does not normally come back from it, but a
        // handler that returned would otherwise leave the flag armed and fire
        // the moment this screen is opened again.
        _powerPending = false;
        break;
      default:
        break;
    }
  }

  void toast(const char *msg) {
    strncpy(_toast, msg, sizeof(_toast) - 1);
    _toast[sizeof(_toast) - 1] = 0;
    _toastMs = millis();
    display->markDirty();
  }

  // =========================================================================
  // Root
  // =========================================================================
  // Five rows a page, ten rows total (eleven with Developer), so it pages.
  //
  // ROOT_TOP WAS 28, WHICH PAINTED THE FIRST CARD OVER THE HEADER. UI::header
  // draws at y = Theme::PAD (24) in the 8px font, so it occupies 24..32; a card
  // starting at 28 covered its last four pixels and the "n/N" counter beside
  // it. That was a deliberate trade at the time — it was the only way to fit a
  // sixth row above a hint line that sat at 256 — and it is exactly the kind of
  // trade that stops being necessary once the numbers move. 40 matches
  // MenuApp's LIST_TOP and leaves the header eight clear pixels.
  //
  // The five is DERIVED, not declared: 258 - 40 = 218px of space, and at a
  // pitch of 42 that is five rows — a sixth would need 252. tools/test_list.cpp
  // pins both the count and the header clearance, so neither can drift back by
  // accident the way they did here.
  //
  // WHY 42 AND NOT 38. Five rows at 38 left 28px of dead space above the hint,
  // which read as a half-empty page. Every pitch from 37 to 43 still yields
  // five; 42 is the one that both fills the space (8px left over) and divides
  // evenly — the two text lines occupy y+6..y+32, so a 38px card centres them
  // with exactly 6px above and below. 43 fills 5px more but centres on a half
  // pixel and leaves only 3px of headroom, so a later nudge to UI::HINT_Y would
  // silently cost a row.
  //
  // Rows per page is UI::List's to derive from these numbers, so retuning
  // ROOT_TOP or ROOT_ROW cannot leave a row painted on top of the hint — the
  // failure mode the comment above was warning about. Paging is MenuApp's,
  // deliberately: swipe left/right, an "n/N" counter in the header, and both
  // only appear once there is more than one page, so a build that trims a row
  // back down to six looks exactly as it did before.
  //
  // ROOT_ROWS is the TOTAL across pages, not the number on screen. Add a row by
  // bumping it and extending labels[] and the two switches below; nothing else
  // needs to know.
  //
  // LIST_BOTTOM is shared by every list on this screen stack: no list may run
  // into the hint line, wherever UI::HINT_Y currently puts it.
  static const int16_t  LIST_BOTTOM = UI::HINT_Y - 4;
  //
  // Eleven rows in a WEB_EDIT build, ten otherwise.
  //
  // ON-SCREEN ORDER IS ALPHABETICAL, and is separate from the row ids. The
  // ids (labels[] index, and the case numbers in renderRoot/tapRoot) never
  // move; ROOT_ORDER below lists them in the order they are drawn, and
  // rootRowId() maps a position on screen to an id. So adding a row means a
  // new id at the end of labels[] plus one entry in ROOT_ORDER where its name
  // sorts, and no existing case renumbers.
  //
  // Developer (id 9) sorts into the middle, so it cannot simply fall off the
  // end any more: rootRowId() skips it when WEB_EDIT is off.
  static const uint8_t  ROOT_ROWS = WEB_EDIT ? 11 : 10;
  static const uint8_t  ROOT_DEV_ID = 9;
  static constexpr uint8_t ROOT_ORDER[11] = {
    7,  // About
    2,  // Bluetooth
    0,  // Date & Time
    9,  // Developer (WEB_EDIT only)
    3,  // Display
    5,  // Installed Apps
    10, // Notifications
    8,  // Power
    6,  // Software Update
    4,  // Sound
    1,  // Wi-Fi
  };

  // Row id for the row drawn at `pos`, skipping Developer on builds without
  // the dev server. 0xFF for a position past the end (cannot happen through
  // indexAt(), which is bounded by ROOT_ROWS, but costs nothing to guard).
  static uint8_t rootRowId(uint16_t pos) {
    uint16_t seen = 0;
    for (uint8_t k = 0; k < sizeof(ROOT_ORDER); k++) {
      if (!WEB_EDIT && ROOT_ORDER[k] == ROOT_DEV_ID) continue;
      if (seen++ == pos) return ROOT_ORDER[k];
    }
    return 0xFF;
  }
  static const int16_t  ROOT_TOP  = 40;
  static const int16_t  ROOT_ROW  = 42;
  static const int16_t  ROOT_GAP  = 4;

  void renderRoot(Arduino_GFX *g) {
    UI::header(g, "SETTINGS");

    const char *labels[11] =
        {"Date & Time", "Wi-Fi", "Bluetooth", "Display", "Sound",
         "Installed Apps", "Firmware", "About", "Power", "Developer",
         "Notifications"};
    char sub[40];

    const uint16_t pages = _rootRows.pages();
    if (pages > 1) {
      // Same placement as MenuApp's counter: right-hand end of the header row.
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(SCREEN_W - Theme::PAD - 18, Theme::PAD);
      g->printf("%u/%u", (unsigned)(_rootRows.page + 1), (unsigned)pages);
    }

    for (uint16_t i = _rootRows.first(); i < _rootRows.end(); i++) {
      const int16_t y = UI::card(g, _rootRows.rectFor(i)).y;

      // Falls back to size 1 for any label too wide for the card at size 2,
      // rather than shrinking every row to accommodate the longest one.
      // No current label trips this, but it stays as a safety net.
      const uint8_t id = rootRowId(i);
      if (id >= 11) continue;
      uint8_t titleSize = (UI::textWidth(labels[id], 2) > SCREEN_W - Theme::PAD * 2 - 20) ? 1 : 2;
      g->setTextSize(titleSize);
      g->setTextColor(Theme::TEXT);
      // Both sizes put the title's vertical CENTRE at y+14, which is what
      // keeps a row that falls back to size 1 from sitting higher than its
      // neighbours: size 2 is 16px tall, size 1 is 8.
      g->setCursor(Theme::PAD + 10, y + (titleSize == 2 ? 6 : 10));
      g->print(labels[id]);

      // Second line: current value, so the list answers the question without
      // needing to open the screen.
      sub[0] = 0;
      switch (id) {
        case 0: {
          WallTime t = _clock->now();
          // Offset once the clock is trustworthy, "(not set)" while it isn't —
          // showing a timezone next to a time nobody has ever set implies a
          // precision that isn't there.
          snprintf(sub, sizeof(sub), "%02u:%02u  %s %u  %s",
                   t.hour, t.minute, Clock::monthName(t.month), t.day,
                   _clock->valid() ? _cfg->tzLabel() : "(not set)");
          break;
        }
        case 1:
          if (_net->connected())
            snprintf(sub, sizeof(sub), "%s", _net->ssid());
          else
            snprintf(sub, sizeof(sub), "%s", _net->stateText());
          break;
        case 2: snprintf(sub, sizeof(sub), "%s", _bt->stateText()); break;
        case 3: snprintf(sub, sizeof(sub), "brightness %u%%", (_cfg->backlight * 100) / 255); break;
        case 4:
          snprintf(sub, sizeof(sub), "volume %u/%u%s", _cfg->buzzerVolume, BUZZER_VOLUME_MAX,
                   !_cfg->soundEnabled    ? "  alarms off"
                   : !_cfg->appSoundEnabled ? "  apps off" : "");
          break;
        case 5:
          snprintf(sub, sizeof(sub), "%s", _installedApp >= 0
                   ? "storage, clear data, remove" : "unavailable in this build");
          break;
        case 6:
          // Surfaces a pending update on the row itself, so it is visible
          // without opening the screen — the same reasoning as every other
          // subtitle here. Ota is optional, so a build without it just reads
          // as the neutral prompt.
          if (_ota && _ota->state() == Ota::State::Available)
            snprintf(sub, sizeof(sub), "%s available", _ota->availableVersion());
          else if (_ota && _ota->state() == Ota::State::Downloading)
            snprintf(sub, sizeof(sub), "downloading %u%%", (unsigned)_ota->percent());
          else
            snprintf(sub, sizeof(sub), "check for updates");
          break;
        case 7: snprintf(sub, sizeof(sub), "Lunette %s", LUNETTE_VERSION); break;
        case 8:
          // Says what the screen behind the row offers, same as every other
          // subtitle here. When the handlers were never wired (see
          // setPowerHandlers) the row would open onto two dead buttons, so it
          // says so up front rather than at the second tap.
          if (!_onShutdown && !_onReboot)
            snprintf(sub, sizeof(sub), "unavailable in this build");
          else
            snprintf(sub, sizeof(sub), "restart or shut down");
          break;
        case 9:
          // The running state belongs on the ROW, not only inside the screen:
          // a server you forgot about is the failure mode worth surfacing
          // where you would actually notice it.
          if (_web && _web->hosting())
            snprintf(sub, sizeof(sub), "hotspot %s", _web->apSsid());
          else if (_web && _web->running())
            snprintf(sub, sizeof(sub), "serving on %s", _web->host());
          else
            snprintf(sub, sizeof(sub), "web editor off");
          break;
        case 10:
          if (!_cfg->notifyEnabled)  snprintf(sub, sizeof(sub), "off");
          else if (_cfg->notifyDnd)  snprintf(sub, sizeof(sub), "do not disturb");
          else if (_cfg->notifyInstant) snprintf(sub, sizeof(sub), "on, instant");
          else snprintf(sub, sizeof(sub), "on, every %u min asleep", (unsigned)_cfg->notifyBatchMin);
          break;
      }
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD + 10, y + 24);
      g->print(sub);
    }

    UI::hint(g, pages > 1 ? "swipe sideways for more" : "swipe up to go back");
  }

  bool tapRoot(int16_t x, int16_t y) {
    (void)x;
    // Resolves against the CURRENT page only, which is right — only the
    // current page is on screen to be tapped. Returns -1 for a tap in the
    // empty space below a short last page, so that opens nothing.
    const int32_t row = _rootRows.indexAt(y);
    if (row < 0) return true;
    switch (rootRowId((uint16_t)row)) {
      case 0: push(Screen::DateTime); return true;
      case 1:
        // WifiStatus is the screen that knows how to reconnect with the
        // saved password (its Connect button calls _net->connect(_cfg->
        // wifiSsid, _cfg->wifiPass)) — so route there whenever a network is
        // SAVED, not only when one happens to be connected right now. Using
        // _net->connected() here was the bug: disconnect, or even just the
        // few seconds a fresh boot spends reconnecting, left this reading
        // false with a perfectly good password sitting in Settings, and sent
        // you to the scan-and-retype-everything screen instead.
        push(_cfg->hasWifi() ? Screen::WifiStatus : Screen::WifiList);
        return true;
      case 2: push(Screen::Bluetooth);  return true;
      case 3: push(Screen::DisplayRoot); return true;
      case 4: push(Screen::Sound);      return true;
      case 5:
        // Hands off to InstalledApp, same as Software Update below.
        if (_installedApp >= 0) manager->switchTo(_installedApp);
        return true;
      case 6:
        // Hands off to a different App rather than pushing a Screen — the
        // update flow owns the whole panel and blocks swipe-up while it is
        // writing flash, neither of which fits this file's back stack.
        if (_updateApp >= 0) manager->switchTo(_updateApp);
        return true;
      case 7: push(Screen::About);      return true;
      case 8: push(Screen::Power);      return true;
      case 9: push(Screen::Dev);        return true;
      case 10: push(Screen::Notify);    return true;
    }
    return true;
  }

  // =========================================================================
  // Power
  // =========================================================================
  // Two rows in the same layout language as Display's submenu, each opening a
  // confirmation screen rather than acting on the tap.
  //
  // WHY CONFIRM AT ALL, given the PWR button already shuts the watch down on a
  // 1.5s hold: that hold is itself the confirmation. A row in a list is one
  // stray tap, and on a 240px panel a stray tap is not rare. Same reasoning
  // AppInstalled.h uses for uninstall, and the same two-button screen.
  //
  // BOTH ACTIONS ARE BLOCKED WHILE AN UPDATE IS SETTLING. Ota.h writes an NVS
  // breadcrumb on the first boot after an update and only clears it after
  // OTA_CONFIRM_MS; a boot that finds the breadcrumb still set concludes the
  // new image failed and rolls back. Restarting or powering off inside that
  // window would therefore silently undo the update the user just installed,
  // and it would look like the update never took. The window is ~20 seconds,
  // so waiting it out costs nothing next to that failure mode. (Holding PWR
  // can still do it — this is a UI guard, not a lock on the hardware.)
  //
  // ota->busy() is blocked for the plainer reason: it is a download or a flash
  // write in progress, and the watch should not be invited to cut power to it.
  static const uint8_t  PWR_ROWS = 2;
  static const int16_t  PWR_TOP  = 40;
  static const int16_t  PWR_ROW  = 56;
  static const int16_t  PWR_GAP  = 8;

  // Which action the confirm screen is confirming. Held rather than passed,
  // because the confirm screen is entered through push() like every other
  // screen here and push() carries no payload.
  enum class PowerAction : uint8_t { Reboot, Shutdown };

  // True when a power action is off the table right now, with the reason in
  // `why` (nullptr when it is allowed). One function so the row subtitles, the
  // row taps and the confirm screen cannot disagree about it.
  bool powerBlocked(const char **why) const {
    if (_ota && _ota->awaitingConfirm()) { if (why) *why = "finishing update"; return true; }
    if (_ota && _ota->busy())            { if (why) *why = "update in progress"; return true; }
    if (why) *why = nullptr;
    return false;
  }

  void renderPower(Arduino_GFX *g) {
    UI::header(g, "POWER");

    const char *why = nullptr;
    const bool blocked = powerBlocked(&why);

    const char *labels[PWR_ROWS] = {"Restart", "Shut Down"};
    for (uint16_t i = _pwrRows.first(); i < _pwrRows.end(); i++) {
      const int16_t y = UI::card(g, _pwrRows.rectFor(i)).y;

      const bool dim = blocked || !handlerFor(i == 0 ? PowerAction::Reboot
                                                     : PowerAction::Shutdown);
      g->setTextSize(2);
      g->setTextColor(dim ? Theme::TEXT_DIM : Theme::TEXT);
      g->setCursor(Theme::PAD + 10, y + 8);
      g->print(labels[i]);

      // Subtitle answers "and then what?" — the shutdown one especially, since
      // the way back from a powered-off watch is not on the screen.
      const char *sub;
      if (blocked)                      sub = why;
      else if (dim)                     sub = "unavailable in this build";
      else if (i == 0)                  sub = "reboot now, keeps settings";
      else                              sub = "press PWR to turn back on";
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD + 10, y + 32);
      g->print(sub);
    }

    UI::hint(g, "swipe up to go back");
  }

  bool tapPower(int16_t x, int16_t y) {
    (void)x;
    const int32_t row = _pwrRows.indexAt(y);
    if (row < 0) return true;

    const char *why = nullptr;
    if (powerBlocked(&why)) { toast(why); return true; }

    PowerAction a = (row == 0) ? PowerAction::Reboot : PowerAction::Shutdown;
    if (!handlerFor(a)) return true;      // dead row, see setPowerHandlers
    _powerAction = a;
    push(Screen::PowerConfirm);
    return true;
  }

  // =========================================================================
  // Developer — the web editor
  // =========================================================================
  // The token is shown HERE and nowhere else, and it is regenerated every time
  // the server starts. That is the whole authentication story: the credential
  // lives on a screen only someone holding the watch can read, so there is
  // nothing stored to leak and nothing to reset if it is seen.
  static const int16_t DEV_TOP = 56;

  void renderDev(Arduino_GFX *g) {
    UI::header(g, "DEVELOPER");
    _devBtn   = UI::Rect{0, 0, 0, 0};
    _devApBtn = UI::Rect{0, 0, 0, 0};

    if (!WebEdit::available()) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "not in this build", DEV_TOP + 30, 1);
      UI::centerText(g, "see WEB_EDIT in Config.h", DEV_TOP + 50, 1);
      UI::hint(g, "swipe up to go back");
      return;
    }

    if (_web && _web->hosting()) { renderDevHotspot(g); return; }

    UI::Column col = UI::column(DEV_TOP, 10);

    if (_web && _web->running()) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "browse to", col.next(12).y, 1);

      char url[32];
      //snprintf(url, sizeof(url), "http://%s", _web->host()); // this prints the ip url ex) http://192.168.4.46
      snprintf(url, sizeof(url), "http://%s.local", WEB_MDNS_NAME); // this prints http://lunette.local
      g->setTextColor(Theme::ACCENT);
      UI::centerText(g, url, col.next(14).y, 1);

      col.skip(6);
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "code", col.next(12).y, 1);
      g->setTextColor(Theme::TEXT);
      UI::centerText(g, _web->token(), col.next(26).y, 3);

      col.skip(8);
      g->setTextColor(Theme::TEXT);
      _devBtn = UI::button(g, col.next(36), "Stop", true, 2);

      // Live diagnostics, on the device, because serial is not always working
      // when you need it and this watch has a perfectly good screen.
      //
      // `reqs` is the one to watch. Load the page in a browser: if it does not
      // move, nothing is reaching the watch and the fault is on the network —
      // wrong subnet, client isolation, or a phone on cellular. If it climbs
      // and the page still fails, the fault is in a handler.
      //
      // The IP is read live from the radio, so if it disagrees with the one
      // printed above — cached when the server started — the lease moved and
      // the address you typed is stale.
      char live[20];
      _web->liveIp(live, sizeof(live));
      char diag[40];
      snprintf(diag, sizeof(diag), "ip %s  sta %d", live, _web->staStatus());
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, diag, col.next(12).y, 1);

      snprintf(diag, sizeof(diag), "reqs %lu   idle %lus",
               (unsigned long)_web->requests(),
               (unsigned long)_web->idleSecs(millis()));
      UI::centerText(g, diag, col.next(12).y, 1);

      UI::hint(g, "stops itself when idle");
      return;
    }

    // Two ways in. "On Wi-Fi" serves over the router the watch is already
    // on, and is greyed without one rather than offering a button that would
    // silently do nothing. "Hotspot" raises the watch's own network and works
    // anywhere — it is the one to reach for with no router, or one that
    // isolates clients.
    const bool ready = _net && _net->connected();
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, "edit files from a browser", col.next(12).y, 1);
    UI::centerText(g, ready ? "on this Wi-Fi, or its own"
                            : "no Wi-Fi: use Hotspot", col.next(12).y, 1);

    col.skip(4);
    g->setTextColor(ready ? Theme::TEXT : Theme::TEXT_DIM);
    _devBtn = UI::button(g, col.next(36), "On Wi-Fi", ready, 2);
    g->setTextColor(Theme::TEXT);
    _devApBtn = UI::button(g, col.next(36), "Hotspot", true, 2);

    UI::hint(g, "swipe up to go back");
  }

  // Hotspot running. Everything a phone needs, top to bottom in the order
  // you use it: join this network, open this address, type this code. One
  // screen rather than pages — the password and the code are both needed at
  // the same time, and a watch you have to swipe while typing on a phone is
  // one hand short. Tight gaps are what make it fit above UI::HINT_Y.
  void renderDevHotspot(Arduino_GFX *g) {
    UI::Column col = UI::column(DEV_TOP - 8, 6);

    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, "join Wi-Fi", col.next(10).y, 1);
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, _web->apSsid(), col.next(16).y, 2);
    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, _web->apPass(), col.next(16).y, 2);

    col.skip(4);
    char url[32];
    //snprintf(url, sizeof(url), "then open http://%s", _web->host()); // this prints the ip url ex) http://192.168.4.1
    snprintf(url, sizeof(url), "http://%s.local", WEB_MDNS_NAME); // this prints: http://lunette.local
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, url, col.next(10).y, 1);

    col.skip(2);
    UI::centerText(g, "code", col.next(10).y, 1);
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, _web->token(), col.next(24).y, 3);

    col.skip(2);
    _devBtn = UI::button(g, col.next(32), "Stop", true, 2);

    // Same diagnostics as the Wi-Fi screen, with the client count in place of
    // the STA status (which means nothing in AP mode). clients 0 with a phone
    // "connected" means it joined and left — usually a phone deciding a
    // network with no internet is not worth staying on.
    char diag[40];
    snprintf(diag, sizeof(diag), "clients %u   reqs %lu   idle %lus",
             (unsigned)_web->clients(),
             (unsigned long)_web->requests(),
             (unsigned long)_web->idleSecs(millis()));
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, diag, col.next(10).y, 1);

    UI::hint(g, "stops itself when idle");
  }

  bool tapDev(int16_t x, int16_t y) {
    if (!WebEdit::available() || !_web) return true;

    // Only drawn while stopped, so it cannot collide with Stop.
    if (UI::hit(x, y, _devApBtn, 6)) {
      if (const char *err = _web->startHotspot()) toast(err);
      display->markDirty();
      return true;
    }

    if (!UI::hit(x, y, _devBtn, 6)) return true;

    if (_web->running()) {
      _web->stop();
      toast("stopped");
    } else if (_net && _net->connected()) {
      _web->start();
      if (!_web->running()) toast("could not start");
    } else {
      toast("no Wi-Fi");
    }
    display->markDirty();
    return true;
  }

  // =========================================================================
  // Power — confirm
  // =========================================================================
  void renderPowerConfirm(Arduino_GFX *g) {
    const bool reboot = (_powerAction == PowerAction::Reboot);
    UI::header(g, reboot ? "RESTART" : "SHUT DOWN");

    // The committed frame. Once the tap lands there is one paint left before
    // the callback runs, and it has to say so — Ota.h learned this the hard
    // way: a reboot composed into the framebuffer and then thrown away leaves
    // the last thing the user ever saw as the screen they just tapped, which
    // reads as a crash rather than as the thing they asked for.
    if (_powerPending) {
      g->setTextColor(Theme::ACCENT);
      UI::centerText(g, reboot ? "restarting..." : "powering off...", SCREEN_H / 2, 1);
      return;
    }

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, reboot ? "Restart?" : "Shut down?", 62, 2);

    g->setTextColor(Theme::TEXT_DIM);
    UI::Column body = UI::column(96, 8);
    if (reboot) {
      UI::textIn(g, body.next(8), "settings are saved", 1);
      UI::textIn(g, body.next(8), "first; apps reload", 1);
    } else {
      UI::textIn(g, body.next(8), "settings are saved", 1);
      UI::textIn(g, body.next(8), "press PWR to wake", 1);
    }

    UI::Column btns = UI::column(150, 8);
    _pwrConfirm = UI::button(g, btns.next(38), reboot ? "Restart" : "Shut Down", true);
    _pwrCancel  = UI::button(g, btns.next(32), "Cancel", false);
  }

  bool tapPowerConfirm(int16_t x, int16_t y) {
    if (_powerPending) return true;       // already committed, ignore everything

    if (UI::hit(x, y, _pwrCancel, 6)) { pop(); return true; }

    if (UI::hit(x, y, _pwrConfirm, 6)) {
      // Re-checked here rather than trusted from the row tap: the confirm
      // screen can sit open indefinitely, and an OTA can start (or a
      // just-installed one can still be settling) in between.
      const char *why = nullptr;
      if (powerBlocked(&why)) { toast(why); pop(); return true; }

      _powerPending   = true;
      _powerPendingMs = millis();
      display->markDirty();               // paint the "restarting..." frame
      return true;
    }
    return true;
  }

  PowerFn handlerFor(PowerAction a) const {
    return (a == PowerAction::Reboot) ? _onReboot : _onShutdown;
  }

  // =========================================================================
  // Date & Time
  // =========================================================================
  // Everything above Sync moved up to open 34px for the timezone card, and the
  // stepper lost 8px of height to help pay for it. Sync and Save do not move:
  // Save's bottom edge is already two pixels off the "swipe up" hint, so there
  // is nothing to reclaim at the bottom of this screen.
  static const int16_t DATE_Y = 36;   // baseline of the date string
  static const int16_t TIME_Y = 72;
  static const int16_t TZ_Y   = 106;
  static const int16_t TZ_H   = 30;
  static const int16_t TZ_DST_W = 46;
  static const int16_t TZ_DST_X = SCREEN_W - Theme::PAD - 8 - TZ_DST_W;
  static const int16_t STEP_Y = 142;
  static const int16_t STEP_H = 42;
  static const int16_t SYNC_Y = 190;
  static const int16_t SAVE_Y = 228;
  static const int16_t BTN_H  = 32;

  void renderDateTime(Arduino_GFX *g) {
    UI::header(g, "DATE & TIME");

    // While not editing, mirror the live clock so the screen stays truthful.
    if (!_editing) _edit = _clock->now();

    char date[12], tim[8];
    snprintf(date, sizeof(date), "%04u-%02u-%02u", _edit.year, _edit.month, _edit.day);
    snprintf(tim,  sizeof(tim),  "%02u:%02u", _edit.hour, _edit.minute);

    const int16_t dx = (SCREEN_W - 10 * 18) / 2;   // size 3 -> 18px per char
    const int16_t tx = (SCREEN_W - 5 * 18) / 2;

    g->setTextSize(3);
    g->setTextColor(_editing ? Theme::TEXT : Theme::TEXT_DIM);
    g->setCursor(dx, DATE_Y);
    g->print(date);
    g->setCursor(tx, TIME_Y);
    g->print(tim);

    // Underline the selected component. Tz lives in its own card below and
    // draws its own marker, so it is excluded here rather than falling into
    // the default arm and underlining the minutes.
    if (_field != Field::Tz) {
      int16_t ux = 0, uw = 0, uy = 0;
      switch (_field) {
        case Field::Year:   ux = dx;          uw = 4 * 18; uy = DATE_Y + 26; break;
        case Field::Month:  ux = dx + 5 * 18; uw = 2 * 18; uy = DATE_Y + 26; break;
        case Field::Day:    ux = dx + 8 * 18; uw = 2 * 18; uy = DATE_Y + 26; break;
        case Field::Hour:   ux = tx;          uw = 2 * 18; uy = TIME_Y + 26; break;
        default:            ux = tx + 3 * 18; uw = 2 * 18; uy = TIME_Y + 26; break;
      }
      g->fillRect(ux, uy, uw, 3, Theme::ACCENT);
    }

    // ---- timezone ----------------------------------------------------------
    // The label shows the EFFECTIVE offset, DST folded in, because that is the
    // number that has to match the wall clock. The chip is what explains where
    // the extra hour came from.
    UI::card(g, Theme::PAD, TZ_Y, SCREEN_W - Theme::PAD * 2, TZ_H);

    const char *tzs = _cfg->tzLabel();
    g->setTextSize(2);
    g->setTextColor(_field == Field::Tz ? Theme::ACCENT : Theme::TEXT);
    g->setCursor(Theme::PAD + 8, TZ_Y + 7);
    g->print(tzs);

    if (_field == Field::Tz)
      g->fillRect(Theme::PAD + 8, TZ_Y + 24, (int16_t)strlen(tzs) * 12, 2, Theme::ACCENT);

    // DST's own drawn rect is smaller than its tap zone (see tapDateTime),
    // so it isn't captured into a member here — capturing it would just
    // invite someone to "simplify" the tap test back down to the tight
    // visual rect and shrink the target.
    UI::button(g, TZ_DST_X, TZ_Y + 5, TZ_DST_W, TZ_H - 10, "DST", _cfg->dst, 1);

    _dtStepMinus = UI::button(g, 12,  STEP_Y, 100, STEP_H, "-", false, 3);
    _dtStepPlus  = UI::button(g, 128, STEP_Y, 100, STEP_H, "+", false, 3);

    char sync[32];
    if (_net->connected())
      snprintf(sync, sizeof(sync), _net->ntpSynced() ? "Re-sync over Wi-Fi" : "Sync over Wi-Fi");
    else
      snprintf(sync, sizeof(sync), "Sync (Wi-Fi off)");
    _dtSync = UI::button(g, Theme::PAD, SYNC_Y, SCREEN_W - Theme::PAD * 2, BTN_H, sync,
           false, 1);

    const char *saveLabel = _editing  ? "Save to RTC"
                          : _tzDirty  ? "Save timezone"
                                      : "Tap a number to edit";
    _dtSave = UI::button(g, Theme::PAD, SAVE_Y, SCREEN_W - Theme::PAD * 2, BTN_H,
           saveLabel, _editing || _tzDirty, 1);

    UI::hint(g, _clock->hasRtc() ? "RTC detected" : "no RTC - time resets on reboot");
  }

  bool tapDateTime(int16_t x, int16_t y) {
    const int16_t dx = (SCREEN_W - 10 * 18) / 2;
    const int16_t tx = (SCREEN_W - 5 * 18) / 2;

    // Select a component
    if (y >= DATE_Y - 4 && y < DATE_Y + 30) {
      if (x >= dx && x < dx + 4 * 18)                      _field = Field::Year;
      else if (x >= dx + 5 * 18 && x < dx + 7 * 18)        _field = Field::Month;
      else if (x >= dx + 8 * 18 && x < dx + 10 * 18)       _field = Field::Day;
      // A miss between the groups must still move focus off Tz, or the stepper
      // would drive the timezone while the underline sits on the date.
      else if (_field == Field::Tz)                        _field = Field::Day;
      beginEdit();
      return true;
    }
    if (y >= TIME_Y - 4 && y < TIME_Y + 30) {
      if (x >= tx && x < tx + 2 * 18)                      _field = Field::Hour;
      else if (x >= tx + 3 * 18 && x < tx + 5 * 18)        _field = Field::Minute;
      else if (_field == Field::Tz)                        _field = Field::Hour;
      beginEdit();
      return true;
    }

    // Timezone card. DST chip is tested first because it sits inside the
    // card's own bounds; both targets use the full card height so neither is
    // a 20px sliver. Both zones are expanded past their drawn rects on
    // purpose, so they stay on TZ_Y/TZ_H/TZ_DST_X/TZ_DST_W directly rather
    // than a captured button Rect.
    if (UI::hit(x, y, TZ_DST_X - 4, TZ_Y, TZ_DST_W + 12, TZ_H)) {
      toggleDst();
      return true;
    }
    if (UI::hit(x, y, Theme::PAD, TZ_Y, TZ_DST_X - 4 - Theme::PAD, TZ_H)) {
      _field = Field::Tz;
      _editing = false;          // tz and manual date entry are separate modes
      _edit = _clock->now();
      display->markDirty();
      return true;
    }

    if (UI::hit(x, y, _dtStepMinus)) { beginEdit(); step(-1); return true; }
    if (UI::hit(x, y, _dtStepPlus))  { beginEdit(); step(+1); return true; }

    if (UI::hit(x, y, _dtSync)) {
      if (_net->connected()) {
        _net->requestNtp();
        _editing = false;
        toast("syncing...");
      } else {
        toast("connect to Wi-Fi first");
      }
      return true;
    }

    if (UI::hit(x, y, _dtSave)) {
      if (_editing) {
        _edit.second = 0;   // committing on a known second is the usual habit
        _clock->set(_edit);
        _editing = false;
        if (_tzDirty) { _cfg->save(); _tzDirty = false; }
        toast(_clock->hasRtc() ? "saved to RTC" : "saved (no RTC)");
      } else if (_tzDirty) {
        _cfg->save();
        _tzDirty = false;
        toast("timezone saved");
      }
      return true;
    }
    return true;
  }

  void beginEdit() {
    // The timezone is not part of the WallTime being edited and commits through
    // its own path, so the stepper must not flip the screen into manual-entry
    // mode just because it was pressed while Tz is selected.
    if (_field == Field::Tz) return;
    if (!_editing) {
      _edit = _clock->now();
      _editing = true;
    }
    display->markDirty();
  }

  // ---- timezone ----------------------------------------------------------
  // 15-minute steps because real offsets are not all whole hours — Nepal is
  // +5:45, Chatham is +12:45. Range is the full -12:00..+14:00 the IANA
  // database actually uses.
  void stepTz(int8_t dir) {
    int16_t before = _cfg->effectiveTzMinutes();
    _cfg->tzMinutes = (int16_t)constrain(_cfg->tzMinutes + dir * TZ_STEP_MINUTES,
                                        TZ_MIN_MINUTES, TZ_MAX_MINUTES);
    applyTzShift(before);
  }

  void toggleDst() {
    int16_t before = _cfg->effectiveTzMinutes();
    _cfg->dst = !_cfg->dst;
    applyTzShift(before);
  }

  // Moving the offset moves the wall clock with it, so the digits above correct
  // themselves as you step. This is not cosmetic: the RTC holds LOCAL time, so
  // without the shift the new offset would only take effect at the next NTP
  // sync and the screen would sit there showing the wrong time.
  void applyTzShift(int16_t beforeEff) {
    int16_t delta = (int16_t)(_cfg->effectiveTzMinutes() - beforeEff);
    if (delta != 0 && _clock->valid()) {
      _clock->set(Clock::fromUnix(
          (uint32_t)((int32_t)_clock->unixLocal() + (int32_t)delta * 60)));
    }
    _tzDirty = true;
    _editing = false;
    _edit = _clock->now();
    display->markDirty();
  }

  void step(int8_t dir) {
    switch (_field) {
      case Field::Year:
        _edit.year = (uint16_t)constrain((int)_edit.year + dir, 2000, 2099);
        break;
      case Field::Month:
        _edit.month = (uint8_t)wrap(_edit.month + dir, 1, 12);
        break;
      case Field::Day:
        _edit.day = (uint8_t)wrap(_edit.day + dir, 1, Clock::daysInMonth(_edit.year, _edit.month));
        break;
      case Field::Hour:
        _edit.hour = (uint8_t)wrap(_edit.hour + dir, 0, 23);
        break;
      case Field::Tz:
        stepTz(dir);
        return;             // not a WallTime field; skip the day clamp below
      default:
        _edit.minute = (uint8_t)wrap(_edit.minute + dir, 0, 59);
        break;
    }
    // Changing month or year can strand the day on the 31st of a 30-day month.
    uint8_t maxDay = Clock::daysInMonth(_edit.year, _edit.month);
    if (_edit.day > maxDay) _edit.day = maxDay;
    display->markDirty();
  }

  static int wrap(int v, int lo, int hi) {
    int span = hi - lo + 1;
    return lo + ((v - lo) % span + span) % span;
  }

  // =========================================================================
  // Wi-Fi radio toggle — shared between Wi-Fi list and Wi-Fi status
  // =========================================================================
  // Which of those two screens you land on depends on whether a network is
  // saved (see tapRoot's routing comment) — but the radio itself isn't tied
  // to that. You should be able to switch WiFi off before ever saving a
  // network, or from the status screen afterwards, so one drawing routine
  // keeps both from drifting into two slightly different toggles.
  static const int16_t WIFI_TOGGLE_H = 32;

  void renderWifiToggle(Arduino_GFX *g, int16_t y) {
    const int16_t cw = SCREEN_W - Theme::PAD * 2;
    _wifiToggle = UI::card(g, Theme::PAD, y, cw, WIFI_TOGGLE_H);
    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD + 12, y + 8);
    g->print("Wi-Fi");
    UI::toggleSwitch(g, Theme::PAD + cw - 12 - 48, y + 3, _net->enabled());
  }

  bool tapWifiToggle(int16_t x, int16_t y) {
    if (!UI::hit(x, y, _wifiToggle)) return false;
    _net->setEnabled(!_net->enabled());
    // Same reasoning as Bluetooth's toggle: a flash write per tap is fine,
    // it's a deliberate user action, not a render-loop write.
    _cfg->wifiEnabled = _net->enabled();
    _cfg->save();
    toast(_net->enabled() ? "wifi on" : "wifi off");
    display->markDirty();
    return true;
  }

  // =========================================================================
  // Wi-Fi list
  // =========================================================================
  // Toggle sits right under the state line; the list starts 8px below that.
  // Four pixels of headroom above the "swipe up" hint is the same margin the
  // footer button already used before the toggle was added, just re-derived
  // for one fewer row per page (5 stopped fitting once the toggle took the
  // top of the screen).
  static const int16_t WIFI_TOGGLE_Y = 40;
  static const int16_t WIFI_TOP    = 80;
  static const int16_t WIFI_ROW    = 36;
  static const int16_t WIFI_GAP    = 5;
  static const int16_t WIFI_FOOT   = 224;   // four rows at WIFI_ROW
  static const int16_t WIFI_FOOT_H = 28;

  // The scan result grows under this screen as APs arrive, so the count is
  // refreshed wherever the list is used rather than at one moment that would
  // be stale by the next frame. Also clamps the page, which is what stops a
  // rescan that finds fewer networks from leaving you on an empty page.
  void syncWifiRows() { _wifiRows.setCount(_net->apCount()); }

  void renderWifiList(Arduino_GFX *g) {
    UI::header(g, "WI-FI");

    g->setTextSize(1);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, 28);
    g->print(_net->stateText());

    renderWifiToggle(g, WIFI_TOGGLE_Y);

    syncWifiRows();
    const uint8_t n = _net->apCount();
    if (!_net->enabled()) {
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD, WIFI_TOP + 20);
      g->print("wifi is off");
    } else if (_net->scanning()) {
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD, WIFI_TOP + 20);
      g->print("looking for networks...");
    } else if (n == 0) {
      g->setTextSize(1);
      // Two very different problems: the radio refused to scan, or it scanned
      // and the air really is empty. Saying "no networks found" for both sends
      // you looking at your router when the bug is on this side.
      g->setTextColor(_net->scanFailed() ? Theme::WARN : Theme::TEXT_DIM);
      g->setCursor(Theme::PAD, WIFI_TOP + 20);
      g->print(_net->scanFailed() ? "scan failed - see serial" : "no networks found");
    }

    if (_net->enabled()) {
      for (uint16_t i = _wifiRows.first(); i < _wifiRows.end(); i++) {
        const Net::Ap &a = _net->ap((uint8_t)i);
        const int16_t y = UI::card(g, _wifiRows.rectFor(i), Theme::SURFACE, 6).y;

        char label[19];
        strncpy(label, a.ssid, sizeof(label) - 1);
        label[sizeof(label) - 1] = 0;

        g->setTextSize(1);
        g->setTextColor(Theme::TEXT);
        g->setCursor(Theme::PAD + 8, y + 12);
        g->print(label);

        if (a.secure) {
          g->setTextColor(Theme::TEXT_DIM);
          g->setCursor(SCREEN_W - Theme::PAD - 46, y + 12);
          g->print("*");
        }
        drawBars(g, SCREEN_W - Theme::PAD - 36, y + 8, a.rssi);
      }
    }

    // The footer strip is the pager when there is more than one page, and the
    // rescan button when there is not — the two never fit at once, and paging
    // is the thing you need while looking at a long list.
    //
    // Skipped entirely while the radio is off: Net::requestScan() already
    // no-ops in that state, so a "rescan" button that does nothing is worse
    // than no button.
    //
    // Rescan is still reachable on a multi-page list by tapping ABOVE the
    // rows — the whole header strip does it (see tapWifiList).
    _wifiPager    = UI::Pager{};
    _wifiListFoot = UI::Rect{0, 0, 0, 0};
    if (_net->enabled()) {
      if (_wifiRows.pages() > 1) {
        _wifiPager = UI::listPager(g, _wifiRows, WIFI_FOOT, WIFI_FOOT_H);
      } else {
        _wifiListFoot = UI::button(g, Theme::PAD, WIFI_FOOT, UI::contentW(),
                                   WIFI_FOOT_H, "rescan", false, 1);
      }
    }

    UI::hint(g, (_net->enabled() && _wifiRows.pages() > 1)
                    ? "swipe sideways for more"
                    : "swipe up to go back");
  }

  bool tapWifiList(int16_t x, int16_t y) {
    if (tapWifiToggle(x, y)) return true;

    syncWifiRows();

    // Guarded on the page count, not just on the rects: listPager zeroes them
    // at one page, and UI::hit's slop would still match a tap in the top-left
    // corner against a zeroed rect.
    if (_wifiRows.pages() > 1) {
      if (UI::hit(x, y, _wifiPager.prev, 6)) {
        if (_wifiRows.pageBy(-1)) display->markDirty();
        return true;
      }
      if (UI::hit(x, y, _wifiPager.next, 6)) {
        if (_wifiRows.pageBy(1)) display->markDirty();
        return true;
      }
    }

    // Only drawn on a single-page list; zeroed otherwise, and hit() without
    // slop misses a zero-size rect.
    if (UI::hit(x, y, _wifiListFoot)) {
      _net->requestScan();
      display->markDirty();
      return true;
    }

    if (y < WIFI_TOP) { _net->requestScan(); display->markDirty(); return true; }

    const int32_t idx = _wifiRows.indexAt(y);
    if (idx >= 0) {
      const Net::Ap &a = _net->ap((uint8_t)idx);
      strncpy(_pendingSsid, a.ssid, sizeof(_pendingSsid) - 1);
      _pendingSsid[sizeof(_pendingSsid) - 1] = 0;

      if (!a.secure) {                     // open network, nothing to type
        _net->connect(_pendingSsid, "");
        strncpy(_cfg->wifiSsid, _pendingSsid, sizeof(_cfg->wifiSsid) - 1);
        _cfg->wifiPass[0] = 0;
        _cfg->save();
        push(Screen::WifiStatus);
      } else if (_cfg->hasWifi() && strcmp(_pendingSsid, _cfg->wifiSsid) == 0) {
        // This is the same fix as the root screen's routing, applied here
        // too: tapping a network you already have a saved password for is a
        // reconnect, not a new pairing. Landing on WifiPass anyway would
        // make "Other network..." the one remaining path that still forces
        // a retype for a network Settings already knows.
        _net->connect(_cfg->wifiSsid, _cfg->wifiPass);
        push(Screen::WifiStatus);
      } else {
        push(Screen::WifiPass);
      }
      return true;
    }
    return true;
  }

  static void drawBars(Arduino_GFX *g, int16_t x, int16_t y, int8_t rssi) {
    // -50 or better is full, -90 is empty. Four bars.
    int8_t level = 0;
    if (rssi > -55)      level = 4;
    else if (rssi > -68) level = 3;
    else if (rssi > -78) level = 2;
    else if (rssi > -88) level = 1;
    for (uint8_t i = 0; i < 4; i++) {
      int16_t h = 4 + i * 3;
      uint16_t c = (i < level) ? Theme::GOOD : Theme::SURFACE;
      g->fillRect(x + i * 7, y + (13 - h), 5, h, c);
    }
  }

  // =========================================================================
  // Wi-Fi password
  // =========================================================================
  static const int16_t KB_TOP = 92;

  void renderWifiPass(Arduino_GFX *g) {
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, Theme::PAD);
    g->print("PASSWORD FOR");

    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 28);
    char s[17];
    strncpy(s, _pendingSsid, sizeof(s) - 1);
    s[sizeof(s) - 1] = 0;
    g->print(s);

    // Show the tail of what's typed — a long key scrolls rather than clipping
    // the part you're currently working on.
    const char *txt = _kb.text();
    uint8_t len = _kb.length();
    const char *shown = (len > 34) ? txt + (len - 34) : txt;

    UI::card(g, Theme::PAD, 58, SCREEN_W - Theme::PAD * 2, 24, Theme::SURFACE, 6);
    g->setTextSize(1);
    g->setTextColor(len ? Theme::ACCENT : Theme::TEXT_DIM);
    g->setCursor(Theme::PAD + 6, 66);
    g->print(len ? shown : "tap keys to type");

    _kb.render(g, KB_TOP);
  }

  bool tapWifiPass(int16_t x, int16_t y) {
    switch (_kb.tap(x, y, KB_TOP)) {
      case Keyboard::Result::Accept: {
        strncpy(_cfg->wifiSsid, _pendingSsid, sizeof(_cfg->wifiSsid) - 1);
        _cfg->wifiSsid[sizeof(_cfg->wifiSsid) - 1] = 0;
        strncpy(_cfg->wifiPass, _kb.text(), sizeof(_cfg->wifiPass) - 1);
        _cfg->wifiPass[sizeof(_cfg->wifiPass) - 1] = 0;
        _cfg->save();
        _net->connect(_cfg->wifiSsid, _cfg->wifiPass);
        _screen = Screen::WifiStatus;   // replace, don't stack the keyboard
        display->markDirty();
        return true;
      }
      case Keyboard::Result::Changed:
        display->markDirty();
        return true;
      default:
        return true;
    }
  }

  // =========================================================================
  // Wi-Fi status
  // =========================================================================
  // Toggle at the top pushed everything else down by the same amount; the
  // three buttons went from 32px/40px-pitch to 28px/32px-pitch to still clear
  // the hint text at the bottom with room to spare.
  static const int16_t WIFI_STATUS_TOGGLE_Y = 30;
  static const int16_t WIFI_STATUS_BTN_H = 28;

  void renderWifiStatus(Arduino_GFX *g) {
    UI::header(g, "WI-FI");

    renderWifiToggle(g, WIFI_STATUS_TOGGLE_Y);

    bool up = (_net->connected());

    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 72);
    char s[17];
    strncpy(s, up ? _net->ssid() : _cfg->wifiSsid, sizeof(s) - 1);
    s[sizeof(s) - 1] = 0;
    g->print(s[0] ? s : "no network");

    g->setTextSize(1);
    g->setTextColor(up ? Theme::GOOD : Theme::WARN);
    g->setCursor(Theme::PAD, 98);
    g->print(_net->stateText());

    char line[40];
    g->setTextColor(Theme::TEXT_DIM);

    if (up) {
      IPAddress a = _net->ip();
      snprintf(line, sizeof(line), "IP   %u.%u.%u.%u", a[0], a[1], a[2], a[3]);
      g->setCursor(Theme::PAD, 120); g->print(line);
      snprintf(line, sizeof(line), "RSSI %d dBm", (int)_net->rssi());
      g->setCursor(Theme::PAD, 134); g->print(line);
      snprintf(line, sizeof(line), "NTP  %s", _net->ntpSynced() ? "time synced" : "waiting...");
      g->setCursor(Theme::PAD, 148); g->print(line);
    }

    _wifiConnect = UI::button(g, Theme::PAD, 160, SCREEN_W - Theme::PAD * 2, WIFI_STATUS_BTN_H,
           up ? "Disconnect" : "Connect", false, 1);
    _wifiOther  = UI::button(g, Theme::PAD, 192, SCREEN_W - Theme::PAD * 2, WIFI_STATUS_BTN_H, "Other network...", false, 1);
    _wifiForget = UI::button(g, Theme::PAD, 224, SCREEN_W - Theme::PAD * 2, WIFI_STATUS_BTN_H, "Forget this network", false, 1);

    UI::hint(g, "swipe up to go back");
  }

  bool tapWifiStatus(int16_t x, int16_t y) {
    if (tapWifiToggle(x, y)) return true;

    bool up = (_net->connected());

    if (UI::hit(x, y, _wifiConnect)) {
      if (up) { _net->disconnect(); toast("disconnected"); }
      else if (!_net->enabled()) { toast("turn Wi-Fi on first"); }
      else if (_cfg->hasWifi()) { _net->connect(_cfg->wifiSsid, _cfg->wifiPass); }
      else { _screen = Screen::WifiList; onScreenEnter(); }
      display->markDirty();
      return true;
    }
    if (UI::hit(x, y, _wifiOther)) {
      _screen = Screen::WifiList;
      onScreenEnter();
      return true;
    }
    if (UI::hit(x, y, _wifiForget)) {
      _net->disconnect();
      _cfg->forgetWifi();
      toast("network forgotten");
      _screen = Screen::WifiList;
      onScreenEnter();
      return true;
    }
    return true;
  }

  // =========================================================================
  // Bluetooth
  //
  // The watch pairs as a HID media remote, so unlike a plain BLE peripheral it
  // does show up in the phone's own Bluetooth menu. The instructions on screen
  // say so, because "where do I find it" is the only question this screen ever
  // gets asked.
  //
  // Forget pairings is not a nicety. A bond is invisible state held on both
  // sides, and reflashing the watch wipes its half — after which the phone
  // reconnects, silently fails to encrypt, and every button does nothing while
  // the screen cheerfully reads "connected". Clearing both sides is the cure,
  // so the control for it has to be somewhere findable.
  // =========================================================================
  static const int16_t BT_CARD_Y  = 84;
  static const int16_t BT_CARD_H  = 52;
  static const int16_t BT_FORGET_Y = 222;
  static const int16_t BT_FORGET_H = 30;

  void renderBluetooth(Arduino_GFX *g) {
    UI::header(g, "BLUETOOTH");

    // The name to look for in the phone's pairing list.
    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 42);
    g->print(_bt->name());

    g->setTextSize(1);
    switch (_bt->state()) {
      case Bt::State::Connected:
        g->setTextColor(_bt->paired() ? Theme::GOOD : Theme::WARN);
        break;
      case Bt::State::Discoverable: g->setTextColor(Theme::ACCENT);   break;
      case Bt::State::Failed:       g->setTextColor(Theme::WARN);     break;
      default:                      g->setTextColor(Theme::TEXT_DIM); break;
    }
    g->setCursor(Theme::PAD, 66);
    g->print(_bt->stateText());

    // Toggle card
    const int16_t cw = SCREEN_W - Theme::PAD * 2;
    _btToggle = UI::card(g, Theme::PAD, BT_CARD_Y, cw, BT_CARD_H);

    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD + 12, BT_CARD_Y + 18);
    g->print("Visible");

    UI::toggleSwitch(g, Theme::PAD + cw - 12 - 48, BT_CARD_Y + 13, _bt->wanted());

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    int16_t y = 150;
    const char *lines[3] = {
      "Pairs as a media remote.",
      "Find it under Bluetooth in your",
      "phone's settings while this is on."
    };
    for (uint8_t i = 0; i < 3; i++) {
      g->setCursor(Theme::PAD, y);
      g->print(lines[i]);
      y += 13;
    }

    char line[40];
    if (Bt::bondMgmtAvailable()) {
      snprintf(line, sizeof(line), "%u paired device(s)", _bt->bondCount());
    } else {
      // Don't display a bond count that is structurally always zero.
      snprintf(line, sizeof(line), "unpair from the phone side");
    }
    g->setCursor(Theme::PAD, 200);
    g->print(line);

    _btForget = UI::button(g, Theme::PAD, BT_FORGET_Y, cw, BT_FORGET_H,
           Bt::bondMgmtAvailable() ? "Forget pairings" : "Forget (unavailable)",
           false, 1);

    UI::hint(g, "swipe up to go back");
  }

  bool tapBluetooth(int16_t x, int16_t y) {
    if (UI::hit(x, y, _btToggle)) {
      _bt->toggle();
      // Persist immediately. This is a flash write per toggle, which is fine:
      // it's a deliberate user action, not something a render loop can spam.
      _cfg->btEnabled = _bt->wanted();
      _cfg->save();
      toast(_bt->wanted() ? "discoverable" : "bluetooth off");
      display->markDirty();
      return true;
    }
    if (UI::hit(x, y, _btForget)) {
      if (!Bt::bondMgmtAvailable()) {
        toast("NimBLE build - forget on phone");
        display->markDirty();
        return true;
      }
      uint8_t n = _bt->forgetPairings();
      // Half the job. The phone still holds its own copy of the bond and will
      // keep trying to use it, so it has to be told too.
      toast(n ? "cleared - now forget on phone" : "nothing paired");
      display->markDirty();
      return true;
    }
    return true;
  }

  // =========================================================================
  // Display — root submenu
  // =========================================================================
  // Two rows, same layout language as the Settings root list itself (card +
  // title + dim subtitle showing the current value). Brightness already used
  // a full screen for its +/- steppers and bar, and the sleep timers need two
  // steppers of their own plus two toggles — cramming both onto one screen
  // was the thing that didn't fit, hence this stop in between.
  static const uint8_t  DISP_ROWS = 2;
  static const int16_t  DISP_TOP  = 40;
  static const int16_t  DISP_ROW  = 56;
  static const int16_t  DISP_GAP  = 8;

  void renderDisplayRoot(Arduino_GFX *g) {
    UI::header(g, "DISPLAY");

    const char *labels[DISP_ROWS] = {"Brightness", "Screen Sleep"};
    char sub[40];

    for (uint16_t i = _dispRows.first(); i < _dispRows.end(); i++) {
      const int16_t y = UI::card(g, _dispRows.rectFor(i)).y;

      g->setTextSize(2);
      g->setTextColor(Theme::TEXT);
      g->setCursor(Theme::PAD + 10, y + 8);
      g->print(labels[i]);

      sub[0] = 0;
      if (i == 0) {
        snprintf(sub, sizeof(sub), "%u%%", (_cfg->backlight * 100) / 255);
      } else {
        // Mirrors what the Screen Sleep screen itself shows: "off" when the
        // user disabled that tier outright, otherwise the timeout in seconds.
        char light[20], deep[20];
        if (_cfg->sleepEnabled) snprintf(light, sizeof(light), "%us", _cfg->sleepTimeoutSec);
        else                    snprintf(light, sizeof(light), "off");
        if (_cfg->deepSleepEnabled) snprintf(deep, sizeof(deep), "%us", _cfg->deepSleepTimeoutSec);
        else                        snprintf(deep, sizeof(deep), "off");
        snprintf(sub, sizeof(sub), "%s / deep %s", light, deep);
      }
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(Theme::PAD + 10, y + 32);
      g->print(sub);
    }

    UI::hint(g, "swipe up to go back");
  }

  bool tapDisplayRoot(int16_t x, int16_t y) {
    (void)x;
    const int32_t row = _dispRows.indexAt(y);
    if (row < 0) return true;
    switch (row) {
      case 0: push(Screen::DisplayCfg);   return true;
      case 1: push(Screen::DisplaySleep); return true;
    }
    return true;
  }

  // =========================================================================
  // Display — Brightness
  // =========================================================================
  void renderDisplay(Arduino_GFX *g) {
    UI::header(g, "BRIGHTNESS");

    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 40);
    g->print("Brightness");

    char v[8];
    snprintf(v, sizeof(v), "%u%%", (_cfg->backlight * 100) / 255);
    g->setTextSize(3);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, 72);
    g->print(v);

    // Bar
    UI::progressBar(g, Theme::PAD, 116, SCREEN_W - Theme::PAD * 2, 16,
                    _cfg->backlight / 255.0f, Theme::ACCENT, Theme::SURFACE, true, 6);

    _dispMinus = UI::button(g, 12,  146, 100, 46, "-", false, 3);
    _dispPlus  = UI::button(g, 128, 146, 100, 46, "+", false, 3);
    _dispSave  = UI::button(g, Theme::PAD, 206, SCREEN_W - Theme::PAD * 2, 32, "Save", true, 1);

    UI::hint(g, "swipe up to go back");
  }

  bool tapDisplay(int16_t x, int16_t y) {
    int16_t bl = _cfg->backlight;
    if (UI::hit(x, y, _dispMinus))      bl -= 15;
    else if (UI::hit(x, y, _dispPlus))  bl += 15;
    else if (UI::hit(x, y, _dispSave)) {
      _cfg->save();
      toast("saved");
      return true;
    } else return true;

    // 10 is the floor on purpose: 0 is a black screen with no way to tap your
    // way back out of it.
    _cfg->backlight = (uint8_t)constrain(bl, BACKLIGHT_MIN, BACKLIGHT_MAX);
    display->setBacklight(_cfg->backlight);   // live preview
    display->markDirty();
    return true;
  }

  // =========================================================================
  // Display — Screen Sleep
  // =========================================================================
  // Two stacked cards, light sleep on top of deep sleep, each with its own
  // on/off toggle and a +/- stepper pair for the timeout. Deep sleep's
  // toggle and stepper are dimmed and their taps ignored while light sleep
  // itself is off — deep sleep is only ever ENTERED from inside light sleep
  // (see Lunette.ino's loop()), so a deep-sleep timeout has no meaning
  // without it and offering to edit it here would be a control that lies
  // about what it does.
  //
  // Same deferred-save contract as Brightness right above: taps update RAM
  // and the live preview, a Save button commits to flash once. A stepper is
  // exactly the case that pattern exists for — a few quick taps landing a
  // value would otherwise be a flash write per tap.
  static const int16_t SLEEP_CARD_H   = 90;
  static const int16_t SLEEP_LIGHT_Y  = 30;
  static const int16_t SLEEP_DEEP_Y   = SLEEP_LIGHT_Y + SLEEP_CARD_H + 6;
  static const int16_t SLEEP_SAVE_Y   = SLEEP_DEEP_Y + SLEEP_CARD_H + 8;
  static const int16_t SLEEP_SAVE_H   = 28;
  static const int16_t SLEEP_STEP_W   = 44;
  static const int16_t SLEEP_STEP_H   = 34;

  // Shared by both cards. Returns the toggle rect; steppers are written into
  // the two out-params so tapDisplaySleep can hit-test them without a second
  // near-identical block of geometry.
  //
  // toggleOut is the toggle SWITCH's own rect, not the whole card — the
  // steppers live inside the same card, and a card-sized tap target would
  // shadow them: any tap on the card, "-" and "+" included, would land on
  // the toggle branch first since it's checked before the steppers in
  // tapDisplaySleep. A little slop is added at hit-test time instead (see
  // there) so the switch itself doesn't shrink to a tiny visual target.
  void renderSleepCard(Arduino_GFX *g, int16_t y, const char *title,
                        bool enabled, uint16_t seconds,
                        bool dim, UI::Rect &toggleOut,
                        UI::Rect &minusOut, UI::Rect &plusOut) {
    const int16_t cw = SCREEN_W - Theme::PAD * 2;
    UI::card(g, Theme::PAD, y, cw, SLEEP_CARD_H);

    const int16_t togX = Theme::PAD + cw - 12 - 48;
    const int16_t togY = y + 8;

    // Size 1, not 2 like Brightness's screen: at size 2, "Screen Sleep"
    // (this row's own title) runs into the toggle's x position, and "Deep
    // sleep" lands with zero clearance from it — same overrun problem the
    // Root screen's "Software Update" row hits, solved here by just always
    // using the smaller size rather than picking per-title, since neither
    // title actually fits at size 2 next to the toggle.
    g->setTextSize(1);
    g->setTextColor(dim ? Theme::TEXT_DIM : Theme::TEXT);
    g->setCursor(Theme::PAD + 12, y + 14);
    g->print(title);

    UI::toggleSwitch(g, togX, togY, enabled);
    toggleOut = UI::Rect{togX, togY, 48, 26};

    char val[16];
    if (enabled) snprintf(val, sizeof(val), "%u sec", seconds);
    else         snprintf(val, sizeof(val), "off");
    g->setTextSize(1);
    g->setTextColor(dim ? Theme::TEXT_DIM : Theme::ACCENT);
    g->setCursor(Theme::PAD + 12, y + 32);
    g->print(val);

    // Steppers still draw (so the layout doesn't jump when the toggle
    // flips) but read as disabled — same visual language as everything
    // else that goes inactive rather than disappearing, e.g. the paging
    // arrows on Wi-Fi's list.
    //
    // y+48 leaves a clear 8px gap below the value text (which sits at y+32,
    // 8px tall at size 1, ending y+40) — the steppers used to start right
    // where that text ended and the button fill clipped its bottom edge.
    bool stepDim = dim || !enabled;
    g->setTextColor(stepDim ? Theme::TEXT_DIM : Theme::TEXT);
    minusOut = UI::button(g, Theme::PAD + 12, y + 48, SLEEP_STEP_W, SLEEP_STEP_H, "-", false, 2);
    plusOut  = UI::button(g, Theme::PAD + 12 + SLEEP_STEP_W + 10, y + 48, SLEEP_STEP_W, SLEEP_STEP_H, "+", false, 2);
    if (stepDim) { minusOut = UI::Rect{0,0,0,0}; plusOut = UI::Rect{0,0,0,0}; }
  }

  // =========================================================================
  // Sound
  // =========================================================================
  // One volume for the buzzer, and one on/off switch per kind of sound:
  // Alarms and App sounds. The switches are separate from the stepper (which
  // floors at BUZZER_VOLUME_MIN) so silence is only an explicit choice, the
  // same rule DisplaySleep follows. Everything applies live; Save (or leaving
  // the screen) persists. Test plays the alarm pattern once at the chosen
  // volume, on the System voice, so it is audible even with both switched off.
  static const int16_t SOUND_ALARM_Y = 36;
  static const int16_t SOUND_APP_Y   = 66;
  static const int16_t SOUND_VOL_Y   = 102;
  static const int16_t SOUND_STEP_Y  = 126;
  static const int16_t SOUND_TEST_Y  = 180;
  static const int16_t SOUND_SAVE_Y  = 218;

  void applySound() {
    if (!_buzzer) return;
    _buzzer->setVolume(_cfg->effectiveVolume());
    _buzzer->setMuted(Buzzer::Voice::Alarm, !_cfg->soundEnabled);
    _buzzer->setMuted(Buzzer::Voice::App,   !_cfg->appSoundEnabled);
  }

  UI::Rect soundSwitchRow(Arduino_GFX *g, int16_t y, const char *label, bool on) {
    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, y + 5);
    g->print(label);
    const int16_t tx = (int16_t)(SCREEN_W - Theme::PAD - UI::TOGGLE_W);
    UI::toggleSwitch(g, tx, y, on);
    // The whole row is the target, not just the pill.
    return UI::Rect{Theme::PAD, y, UI::contentW(), UI::TOGGLE_H};
  }

  void renderSound(Arduino_GFX *g) {
    UI::header(g, "SOUND");

    _soundToggle    = soundSwitchRow(g, SOUND_ALARM_Y, "Alarms",     _cfg->soundEnabled);
    _appSoundToggle = soundSwitchRow(g, SOUND_APP_Y,   "App sounds", _cfg->appSoundEnabled);

    const bool anyOn = _cfg->soundEnabled || _cfg->appSoundEnabled;
    char v[16];
    snprintf(v, sizeof(v), "%u/%u", _cfg->buzzerVolume, BUZZER_VOLUME_MAX);
    g->setTextSize(2);
    g->setTextColor(anyOn ? Theme::ACCENT : Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, SOUND_VOL_Y);
    g->print(v);
    const int16_t barX = (int16_t)(Theme::PAD + 72);
    UI::progressBar(g, barX, SOUND_VOL_Y + 1, (int16_t)(SCREEN_W - Theme::PAD - barX), 14,
                    (float)_cfg->buzzerVolume / BUZZER_VOLUME_MAX,
                    anyOn ? Theme::ACCENT : Theme::TEXT_DIM, Theme::SURFACE, true, 6);

    _soundMinus = UI::button(g, 12,  SOUND_STEP_Y, 100, 44, "-", false, 3);
    _soundPlus  = UI::button(g, 128, SOUND_STEP_Y, 100, 44, "+", false, 3);
    _soundTest  = UI::button(g, Theme::PAD, SOUND_TEST_Y, SCREEN_W - Theme::PAD * 2, 30,
                             (_buzzer && _buzzer->playing()) ? "Stop" : "Test", false, 1);
    _soundSave  = UI::button(g, Theme::PAD, SOUND_SAVE_Y, SCREEN_W - Theme::PAD * 2, 30,
                             _soundDirty ? "Save" : "Saved", _soundDirty, 1);

    UI::hint(g, _cfg->soundEnabled ? "swipe up to go back" : "alarms will not make a sound");
  }

  bool tapSound(int16_t x, int16_t y) {
    if (UI::hit(x, y, _soundToggle, 4)) {
      _cfg->soundEnabled = !_cfg->soundEnabled;
      _soundDirty = true;
    } else if (UI::hit(x, y, _appSoundToggle, 4)) {
      _cfg->appSoundEnabled = !_cfg->appSoundEnabled;
      _soundDirty = true;
    } else if (UI::hit(x, y, _soundMinus) || UI::hit(x, y, _soundPlus)) {
      int v = _cfg->buzzerVolume + (UI::hit(x, y, _soundPlus) ? 1 : -1);
      _cfg->buzzerVolume = (uint8_t)constrain(v, BUZZER_VOLUME_MIN, BUZZER_VOLUME_MAX);
      _soundDirty = true;
    } else if (UI::hit(x, y, _soundTest)) {
      if (!_buzzer) return true;
      if (_buzzer->playing()) {
        _buzzer->stop();
      } else {
        applySound();
        uint8_t n;
        const Buzzer::Step *p = Buzzer::alarmPattern(n);
        _buzzer->play(p, n, false);   // System voice, once, ~1.4s
        _soundTestPlaying = true;
      }
    } else if (UI::hit(x, y, _soundSave)) {
      if (_soundDirty) {
        _cfg->save();
        _soundDirty = false;
        toast("saved");
      }
      return true;
    } else {
      return true;
    }
    applySound();                     // live: a playing test tone changes too
    display->markDirty();
    return true;
  }

  // =========================================================================
  // Notifications
  // =========================================================================
  // Four switches, then the power mode and the batch interval, each row a
  // size-1 title over a dim line saying what it does — "Do not disturb" and
  // "Message preview" do not fit at size 2 beside a toggle. Same live-edit
  // contract as Sound: every tap applies at once (the store's policy through
  // applyNotify(), the power mode is read live by the sleep code), and Save
  // or leaving the screen persists. With notifications off, everything below
  // the first switch is dimmed and ignores taps, as Screen Sleep does for its
  // deep-sleep card.
  //
  // Subtitles on the two value rows must stay within 19 characters: the text
  // runs from PAD to the value button at SCREEN_W - PAD - NTF_VALUE_W.
  static const int16_t NTF_ON_Y      = 36;
  static const int16_t NTF_BUZZ_Y    = 66;
  static const int16_t NTF_DND_Y     = 96;
  static const int16_t NTF_PREVIEW_Y = 126;
  static const int16_t NTF_MODE_Y    = 158;
  static const int16_t NTF_BATCH_Y   = 190;
  static const int16_t NTF_SAVE_Y    = 224;
  static const int16_t NTF_SAVE_H    = 28;
  static const int16_t NTF_VALUE_W   = 76;

  void applyNotify() {
    if (_notify) _notify->setPrefs(_cfg->notifyPrefs());
  }

  void notifyLabel(Arduino_GFX *g, int16_t y, const char *title, const char *sub, bool dim) {
    g->setTextSize(1);
    g->setTextColor(dim ? Theme::TEXT_DIM : Theme::TEXT);
    g->setCursor(Theme::PAD, y + 4);
    g->print(title);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, y + 16);
    g->print(sub);
  }

  // Returns the whole row as the target, like soundSwitchRow.
  UI::Rect notifySwitchRow(Arduino_GFX *g, int16_t y, const char *title,
                           const char *sub, bool on, bool dim) {
    notifyLabel(g, y, title, sub, dim);
    const int16_t tx = (int16_t)(SCREEN_W - Theme::PAD - UI::TOGGLE_W);
    UI::toggleSwitch(g, tx, y, on && !dim);
    if (dim) return UI::Rect{0, 0, 0, 0};
    return UI::Rect{Theme::PAD, y, UI::contentW(), UI::TOGGLE_H};
  }

  // A row whose value is a button on the right that steps through choices.
  UI::Rect notifyValueRow(Arduino_GFX *g, int16_t y, const char *title,
                          const char *sub, const char *value, bool dim) {
    notifyLabel(g, y, title, sub, dim);
    const int16_t bx = (int16_t)(SCREEN_W - Theme::PAD - NTF_VALUE_W);
    if (dim) {
      const UI::Rect r = UI::card(g, bx, y, NTF_VALUE_W, UI::TOGGLE_H);
      g->setTextColor(Theme::TEXT_DIM);
      UI::textIn(g, r, value, 1);
      return UI::Rect{0, 0, 0, 0};
    }
    UI::button(g, bx, y, NTF_VALUE_W, UI::TOGGLE_H, value, false, 1);
    return UI::Rect{Theme::PAD, y, UI::contentW(), UI::TOGGLE_H};
  }

  void renderNotify(Arduino_GFX *g) {
    UI::header(g, "NOTIFICATIONS");

    const bool off = !_cfg->notifyEnabled;
    _ntfOn      = notifySwitchRow(g, NTF_ON_Y, "Notifications", "from your iPhone",
                                  _cfg->notifyEnabled, false);
    _ntfBuzz    = notifySwitchRow(g, NTF_BUZZ_Y, "Buzz", "sound for new ones",
                                  _cfg->notifyBuzz, off);
    _ntfDnd     = notifySwitchRow(g, NTF_DND_Y, "Do not disturb", "keep them, no alerts",
                                  _cfg->notifyDnd, off);
    _ntfPreview = notifySwitchRow(g, NTF_PREVIEW_Y, "Message preview", "text on the banner",
                                  _cfg->notifyPreview, off);

    _ntfMode = notifyValueRow(g, NTF_MODE_Y, "Delivery",
                              _cfg->notifyInstant ? "blocks deep sleep" : "saves battery",
                              _cfg->notifyInstant ? "Instant" : "Batched", off);
    char every[12];
    snprintf(every, sizeof(every), "%u min", (unsigned)_cfg->notifyBatchMin);
    _ntfBatch = notifyValueRow(g, NTF_BATCH_Y, "Check every", "in deep sleep",
                               every, off);

    _ntfSave = UI::button(g, Theme::PAD, NTF_SAVE_Y, UI::contentW(), NTF_SAVE_H,
                          _notifyDirty ? "Save" : "Saved", _notifyDirty, 1);

    UI::hint(g, "swipe up to go back");
  }

  bool tapNotify(int16_t x, int16_t y) {
    // Zero-sized rects (dimmed rows) never match: hit() is only tested when
    // w is non-zero, since a zeroed rect with slop would match the corner.
    auto on = [&](const UI::Rect &r) { return r.w && UI::hit(x, y, r, 2); };
    if (on(_ntfOn))           _cfg->notifyEnabled = !_cfg->notifyEnabled;
    else if (on(_ntfBuzz))    _cfg->notifyBuzz    = !_cfg->notifyBuzz;
    else if (on(_ntfDnd))     _cfg->notifyDnd     = !_cfg->notifyDnd;
    else if (on(_ntfPreview)) _cfg->notifyPreview = !_cfg->notifyPreview;
    else if (on(_ntfMode))    _cfg->notifyInstant = !_cfg->notifyInstant;
    else if (on(_ntfBatch))   _cfg->notifyBatchMin = Settings::nextBatchMin(_cfg->notifyBatchMin);
    else if (UI::hit(x, y, _ntfSave)) {
      if (_notifyDirty) {
        _cfg->save();
        _notifyDirty = false;
        toast("saved");
      }
      return true;
    } else {
      return true;
    }
    _notifyDirty = true;
    applyNotify();
    display->markDirty();
    return true;
  }

  void renderDisplaySleep(Arduino_GFX *g) {
    UI::header(g, "SCREEN SLEEP");

    renderSleepCard(g, SLEEP_LIGHT_Y, "Screen Sleep", _cfg->sleepEnabled, _cfg->sleepTimeoutSec,
                     false, _sleepToggle, _sleepMinus, _sleepPlus);
    renderSleepCard(g, SLEEP_DEEP_Y, "Deep sleep", _cfg->deepSleepEnabled, _cfg->deepSleepTimeoutSec,
                     !_cfg->sleepEnabled, _deepToggle, _deepMinus, _deepPlus);

    _sleepSave = UI::button(g, Theme::PAD, SLEEP_SAVE_Y, SCREEN_W - Theme::PAD * 2, SLEEP_SAVE_H,
           _sleepDirty ? "Save" : "Saved", _sleepDirty, 1);

    UI::hint(g, "swipe up to go back");
  }

  bool tapDisplaySleep(int16_t x, int16_t y) {
    // 8px slop on the toggle: it's a 48x26 switch, smaller than most other
    // tap targets on this screen, and sits well clear of the steppers below
    // it (steppers start at y+48, toggle ends at y+34) so the extra margin
    // can't bleed into them.
    if (UI::hit(x, y, _sleepToggle, 8)) {
      _cfg->sleepEnabled = !_cfg->sleepEnabled;
      // Deep sleep only ever triggers from inside light sleep (see
      // Lunette.ino's loop()), so turning light sleep off has to turn deep
      // sleep off with it — otherwise its toggle would sit there reading
      // "on" for a state that can no longer be reached, and its card would
      // stay locked out with no way to change that reading back to "off"
      // (its own controls are gated behind sleepEnabled, on purpose — see
      // the comment below). Turning light sleep back ON does NOT restore
      // deep sleep: that would silently re-enable a radio-pausing behavior
      // the user gets no say in, so it simply stays off until turned back
      // on by hand.
      if (!_cfg->sleepEnabled) _cfg->deepSleepEnabled = false;
      _sleepDirty = true;
      display->markDirty();
      return true;
    }
    if (UI::hit(x, y, _sleepMinus) && _sleepMinus.w) {
      stepSleepTimeout(-SLEEP_TIMEOUT_STEP_SEC);
      return true;
    }
    if (UI::hit(x, y, _sleepPlus) && _sleepPlus.w) {
      stepSleepTimeout(SLEEP_TIMEOUT_STEP_SEC);
      return true;
    }

    // Deep sleep's controls only respond while light sleep is on — see the
    // comment on renderSleepCard's `dim` parameter above.
    if (_cfg->sleepEnabled) {
      if (UI::hit(x, y, _deepToggle, 8)) {
        _cfg->deepSleepEnabled = !_cfg->deepSleepEnabled;
        _sleepDirty = true;
        display->markDirty();
        return true;
      }
      if (UI::hit(x, y, _deepMinus) && _deepMinus.w) {
        stepDeepSleepTimeout(-DEEP_SLEEP_TIMEOUT_STEP_SEC);
        return true;
      }
      if (UI::hit(x, y, _deepPlus) && _deepPlus.w) {
        stepDeepSleepTimeout(DEEP_SLEEP_TIMEOUT_STEP_SEC);
        return true;
      }
    }

    if (UI::hit(x, y, _sleepSave) && _sleepDirty) {
      _cfg->save();
      _sleepDirty = false;
      toast("saved");
      display->markDirty();
      return true;
    }
    return true;
  }

  void stepSleepTimeout(int16_t delta) {
    if (!_cfg->sleepEnabled) return;
    int32_t v = (int32_t)_cfg->sleepTimeoutSec + delta;
    _cfg->sleepTimeoutSec = (uint16_t)constrain(v, SLEEP_TIMEOUT_MIN_SEC, SLEEP_TIMEOUT_MAX_SEC);
    _sleepDirty = true;
    display->markDirty();
  }

  void stepDeepSleepTimeout(int16_t delta) {
    if (!_cfg->deepSleepEnabled) return;
    int32_t v = (int32_t)_cfg->deepSleepTimeoutSec + delta;
    _cfg->deepSleepTimeoutSec = (uint16_t)constrain(v, DEEP_SLEEP_TIMEOUT_MIN_SEC, DEEP_SLEEP_TIMEOUT_MAX_SEC);
    _sleepDirty = true;
    display->markDirty();
  }

  // =========================================================================
  // About
  // =========================================================================
  void renderAbout(Arduino_GFX *g) {
    UI::header(g, "ABOUT");

    char line[42];
    g->setTextSize(2);
    g->setTextColor(Theme::TEXT);
    g->setCursor(Theme::PAD, 36);
    g->print("Lunette");
    g->setTextSize(1);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, 58);
    g->print(LUNETTE_VERSION);

    g->setTextColor(Theme::TEXT_DIM);
    int16_t y = 86;
    if (_battery) {
      snprintf(line, sizeof(line), "Battery  %u%%  (%.2fV)",
               _battery->percent(), _battery->voltage());
      g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    }
    snprintf(line, sizeof(line), "RTC      %s", _clock->hasRtc() ? "PCF85063 ok" : "not found");
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "Time     %s", _clock->valid() ? "set" : "never set");
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "Wi-Fi    %s", _net->stateText());
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "BLE      %s", _bt->stateText());
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "MAC      %s", WiFi.macAddress().c_str());
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "Heap     %u KB free", (unsigned)(ESP.getFreeHeap() / 1024));
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "PSRAM    %u KB", (unsigned)(ESP.getPsramSize() / 1024));
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;

    // Firmware: how much of the app0/app1 OTA slot the running binary
    // occupies.
    //
    // NOT ESP.getSketchSize() + ESP.getFreeSketchSpace(). That combination
    // looks plausible and is wrong: getFreeSketchSpace() reports room in the
    // OTHER OTA slot (the one an update would write to), not headroom left in
    // the slot currently running. It used to render as "1509/7653 KB" — 7653
    // being 1509 (used) + 6144 (the entire other slot), not a real ceiling.
    //
    // And NOT a constant from Config.h either, which is what this read before
    // the slots were resized on 2026-09-16. A partition table only reaches a
    // watch over USB, never over OTA, so a watch updated the usual way keeps
    // whatever layout it was flashed with — and a hardcoded size would then
    // describe a partition that watch does not have. Asking the bootloader
    // what it actually mapped is right on every layout, and is one fewer
    // number that can silently drift from partitions.csv.
    const esp_partition_t *running = esp_ota_get_running_partition();
    const uint32_t fwUsed = ESP.getSketchSize();
    if (running) {
      snprintf(line, sizeof(line), "Firmware %u/%u KB",
               (unsigned)(fwUsed / 1024), (unsigned)(running->size / 1024));
    } else {
      snprintf(line, sizeof(line), "Firmware %u KB", (unsigned)(fwUsed / 1024));
    }
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;

    // Storage: the spiffs partition as a whole (LittleFS total/used), plus
    // how much of that is /apps specifically — seeded + store-installed apps
    // are indistinguishable on disk, so this is "apps" not "installed apps".
    snprintf(line, sizeof(line), "Storage  %u/%u KB",
             (unsigned)(LittleFS.usedBytes() / 1024),
             (unsigned)(LittleFS.totalBytes() / 1024));
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;
    snprintf(line, sizeof(line), "Apps     %u KB", (unsigned)(Vfs::appsBytes() / 1024));
    g->setCursor(Theme::PAD, y); g->print(line); y += 16;

    //snprintf(line, sizeof(line), "Touch    swap=%d ix=%d iy=%d",
             //TOUCH_SWAP_XY, TOUCH_INVERT_X, TOUCH_INVERT_Y);
    //g->setCursor(Theme::PAD, y); g->print(line);

    UI::hint(g, "swipe up to go back");
  }

  // ---- state -------------------------------------------------------------
  static const uint8_t STACK = 4;

  Clock    *_clock   = nullptr;
  Net      *_net     = nullptr;
  Bt       *_bt      = nullptr;
  Settings *_cfg     = nullptr;
  Battery  *_battery = nullptr;
  Ota      *_ota     = nullptr;
  int8_t    _updateApp = -1;
  int8_t    _installedApp = -1;
  PowerFn   _onShutdown = nullptr;
  PowerFn   _onReboot   = nullptr;

  Screen  _screen = Screen::Root;
  Screen  _stack[STACK];
  uint8_t _depth = 0;

  // Root list paging. NOT reset by pop(): coming back from Power (page 2)
  // should land where you left, not jump to page 1. onEnter() resets it, so
  // opening Settings fresh always starts at the top of the list.
  // Row geometry and page index for the four lists this app draws. Assigned
  // in onEnter() — see the note there.
  UI::List _rootRows;
  UI::List _pwrRows;
  UI::List _dispRows;
  UI::List _wifiRows;
  UI::Pager _wifiPager;

  // One frame between committing to a power action and performing it — see
  // update() and renderPowerConfirm(). Sized the same way Ota.h sizes its own
  // settle delay, as a multiple of the frame interval rather than a flat
  // number, so it survives a change to TARGET_FPS.
  static const uint32_t POWER_SETTLE_MS = FRAME_INTERVAL_MS * 5 / 2;
  PowerAction _powerAction  = PowerAction::Reboot;
  bool        _powerPending = false;
  uint32_t    _powerPendingMs = 0;

  WallTime _edit;
  Field    _field   = Field::Hour;
  bool     _editing = false;
  bool     _tzDirty = false;   // offset changed in RAM, not yet written to NVS
  bool     _sleepDirty = false; // Display > Sleep: change in RAM, not yet written to NVS
  bool     _soundDirty = false; // Sound: same
  bool     _soundTestPlaying = false;
  Buzzer  *_buzzer = nullptr;
  bool     _notifyDirty = false; // Notifications: same
  Notifications *_notify = nullptr;

  Keyboard _kb;
  char     _pendingSsid[33] = {0};

  char     _toast[28] = {0};
  uint32_t _toastMs = 0;
  uint32_t _lastPoll = 0;

  // Tap targets, captured from what render*() just drew. UI::button()/
  // UI::card() both return the Rect they painted, so tap*() reads that back
  // instead of re-typing the same x/y/w/h a screen down — the two numbers
  // could never drift apart because there's only one number now. This works
  // because render always runs before the next input event can reach
  // tap*(): loop() polls input (step 1) and renders (step 5) in the same
  // pass, and pushing a new screen marks the display dirty in that same
  // pass too, so by the time a human can physically tap again the screen
  // they're looking at has already populated its own rects.
  //
  // Not every tap zone is captured this way. A few are deliberately BIGGER
  // than what's drawn (Date & Time's DST chip, the TZ label strip) — those
  // stay on named constants on purpose so the larger touch target doesn't
  // get silently overwritten by whatever the visible button rect is. See
  // the comments at those call sites.
  UI::Rect _dtStepMinus, _dtStepPlus, _dtSync, _dtSave;   // Date & Time
  UI::Rect _wifiToggle;                       // Wi-Fi list AND Wi-Fi status
  WebEdit *_web = nullptr;
  UI::Rect _devBtn{0, 0, 0, 0};
  UI::Rect _devApBtn{0, 0, 0, 0};   // Hotspot; zero-sized unless drawn

  UI::Rect _wifiListFoot;                                 // Wi-Fi list
  UI::Rect _wifiConnect, _wifiOther, _wifiForget;         // Wi-Fi status
  UI::Rect _btToggle, _btForget;                          // Bluetooth
  UI::Rect _dispMinus, _dispPlus, _dispSave;              // Display
  UI::Rect _sleepToggle, _sleepMinus, _sleepPlus;         // Display > Sleep (light)
  UI::Rect _deepToggle,  _deepMinus,  _deepPlus;          // Display > Sleep (deep)
  UI::Rect _sleepSave;                                    // Display > Sleep (footer)
  UI::Rect _pwrConfirm, _pwrCancel;                       // Power > confirm
  UI::Rect _soundToggle{0,0,0,0}, _appSoundToggle{0,0,0,0}, _soundMinus{0,0,0,0},   // Sound
           _soundPlus{0,0,0,0}, _soundTest{0,0,0,0}, _soundSave{0,0,0,0};
  UI::Rect _ntfOn{0,0,0,0}, _ntfBuzz{0,0,0,0}, _ntfDnd{0,0,0,0},             // Notifications
           _ntfPreview{0,0,0,0}, _ntfMode{0,0,0,0}, _ntfBatch{0,0,0,0}, _ntfSave{0,0,0,0};
};
