#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Vfs.h"
#include "AppMenu.h"
#include "AppStore.h"

// ---------------------------------------------------------------------------
// InstalledApp — Settings > Installed Apps.
//
// Everything on the watch that can be removed, biggest first, with a storage
// bar on top. Tap one for its details, then Clear data or Uninstall.
//
// This is the other half of what StoreApp used to be. The store now only
// adds (it needs Wi-Fi and the catalog); this screen only manages what is
// already here (it needs neither). Nothing on it touches the network, so it
// works the same offline, and it is the one place an app can be deleted.
//
// WHY A SEPARATE APP AND NOT A SCREEN INSIDE SETTINGS
// AppSettings.h sits ABOVE AppScript.h and AppStore.h in Lunette.ino's include
// order, and pulling AppStore.h into it builds a cycle (the same constraint
// that keeps WebEdit.h away from it). So this lives below AppStore.h as its own
// App, hidden from the launcher, and Settings hands off to it by index — the
// same arrangement as Software Update. Swipe-up from the list goes back to
// Settings through AppManager's back stack.
//
// BIGGEST FIRST because the question someone brings here is almost always
// "what do I remove to make room", and a list in install order makes them open
// every row to answer it.
//
// CLEAR DATA vs UNINSTALL. Both are destructive and both confirm. Clear data
// wipes the app's `store` namespace (high scores, settings) and leaves the app;
// Uninstall removes the app, its files, its saved data and its alarms.
// ---------------------------------------------------------------------------
class InstalledApp : public App {
public:
  const char *id()   const override { return "installed"; }
  const char *name() const override { return "Installed Apps"; }

  // Needed for uninstall: the freed slot's launcher hide entry has to be
  // cleared, see MenuApp::unhide().
  void attachMenu(MenuApp *m) { _menu = m; }

  void onEnter() override {
    _screen   = Screen::List;
    _rows     = UI::list(LIST_TOP, ROW_H, ROW_GAP, LIST_BOTTOM);
    _selected = -1;
    _toast[0] = 0;
    buildList();
    display->markDirty();
  }

  void update(uint32_t now) override {
    (void)now;
    // Fresh millis(), not `now`: toast() stamps its own millis() after loop()
    // took `now`, and the unsigned diff against the older value would wrap.
    if (_toast[0] && (millis() - _toastMs) > 2400) {
      _toast[0] = 0;
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    switch (_screen) {
      case Screen::List:    renderList(g);    break;
      case Screen::Detail:  renderDetail(g);  break;
      case Screen::Confirm: renderConfirm(g); break;
    }

    // Toast at the TOP, over the header — Settings' placement and for its
    // reason: every screen here has its buttons or its pager at the bottom,
    // and a banner there would cover the control that was just pressed.
    if (_toast[0]) {
      UI::Rect box = UI::card(g, UI::content(Theme::PAD - 4, 22), Theme::SURFACE, 6);
      g->setTextColor(Theme::ACCENT);
      UI::textIn(g, box, _toast, 1);
    }
  }

  bool onEvent(const InputEvent &e) override {
    if (_screen == Screen::Confirm) {
      if (e.type == EventType::SwipeUp) { _screen = Screen::Detail; display->markDirty(); return true; }
      if (e.type != EventType::Tap) return true;
      if (UI::hit(e.x, e.y, _confirmBtn, 6))     doConfirm();
      else if (UI::hit(e.x, e.y, _cancelBtn, 6)) { _screen = Screen::Detail; display->markDirty(); }
      return true;
    }

    if (_screen == Screen::Detail) {
      if (e.type == EventType::SwipeUp) { _screen = Screen::List; display->markDirty(); return true; }
      if (e.type != EventType::Tap) return true;
      if (UI::hit(e.x, e.y, _clearBtn, 6)) {
        _action = Action::Clear;  _screen = Screen::Confirm; display->markDirty();
      } else if (UI::hit(e.x, e.y, _removeBtn, 6)) {
        _action = Action::Remove; _screen = Screen::Confirm; display->markDirty();
      }
      return true;
    }

    // List. Sideways pages, consumed at either end, same as everywhere else.
    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      pageBy(e.type == EventType::SwipeRight ? 1 : -1);
      return true;
    }

    if (e.type != EventType::Tap) return false;   // swipe-up: back to Settings

    // Guarded on the page count: listPager zeroes the rects at one page, and
    // hit()'s slop would still match a tap near the origin.
    if (_rows.pages() > 1) {
      if (UI::hit(e.x, e.y, _pager.prev, 6)) { pageBy(-1); return true; }
      if (UI::hit(e.x, e.y, _pager.next, 6)) { pageBy(1);  return true; }
    }

    int32_t row = _rows.indexAt(e.y);
    if (row < 0) return true;
    openDetail(_list[row]);
    return true;
  }

private:
  enum class Screen : uint8_t { List, Detail, Confirm };
  enum class Action : uint8_t { Clear, Remove };

  // Same list geometry as the store, so the two halves of app management page
  // identically: five rows, pager strip above the hint. The storage bar sits
  // in the band the store's old tab row used, between the header and the list.
  static const int16_t BAR_Y       = 38;
  static const int16_t BAR_H       = 5;
  static const int16_t LIST_TOP    = 50;
  static const int16_t ROW_H       = 34;
  static const int16_t ROW_GAP     = 6;
  static const int16_t LIST_BOTTOM = 220;
  static const int16_t PAGER_Y     = LIST_BOTTOM + 4;
  static const int16_t ARROW_H     = 20;

  static const int16_t BTN_STACK_TOP = 158;
  static const int16_t BTN_GAP       = 8;

  // ---- list --------------------------------------------------------------

  void buildList() {
    _listCount = 0;
    for (uint8_t i = 0; i < manager->count(); i++) {
      App *a = manager->at(i);
      // Holes from remove(), and everything compiled in, are both skipped —
      // offering "uninstall" for an app that needs a reflash would be a lie.
      if (!a || !a->removable()) continue;
      if (_listCount >= AppManager::MAX_APPS) break;
      // Sized once here, not per frame: installedInfo() reads app.json and
      // walks assets/, which is flash I/O the list does not need at 30fps.
      _bytes[_listCount] = AppStore::installedInfo(a->id()).total();
      _list[_listCount]  = (int8_t)i;
      _listCount++;
    }

    // Insertion sort, largest first. At most MAX_APPS entries, so the
    // simplest stable sort is the right one.
    for (uint8_t i = 1; i < _listCount; i++) {
      uint32_t b = _bytes[i]; int8_t l = _list[i];
      int16_t j = (int16_t)i - 1;
      while (j >= 0 && _bytes[j] < b) {
        _bytes[j + 1] = _bytes[j]; _list[j + 1] = _list[j]; j--;
      }
      _bytes[j + 1] = b; _list[j + 1] = l;
    }

    _fsUsed  = (uint32_t)LittleFS.usedBytes();
    _fsTotal = (uint32_t)LittleFS.totalBytes();

    // Also clamps the page: removing the only app on the last page would
    // otherwise leave an empty screen.
    _rows.setCount(_listCount);
  }

  void pageBy(int16_t delta) {
    if (_rows.pageBy(delta)) display->markDirty();
  }

  void openDetail(int8_t appIndex) {
    App *a = manager->at(appIndex);
    if (!a) return;
    _selected = appIndex;
    // Read once on the way in. The detail screen repaints on toasts, and each
    // repaint re-reading app.json would be flash I/O for nothing.
    _info = AppStore::installedInfo(a->id());
    _screen = Screen::Detail;
    display->markDirty();
  }

  // ---- actions -----------------------------------------------------------

  void doConfirm() {
    App *a = (_selected >= 0) ? manager->at(_selected) : nullptr;
    if (!a || !a->removable()) { _screen = Screen::List; buildList(); display->markDirty(); return; }

    // Copy before anything is released — a->id() points into the ScriptApp.
    char id[12];
    strlcpy(id, a->id(), sizeof(id));

    if (_action == Action::Clear) {
      AppStore::clearStorage(id);
      toast((String("cleared ") + id).c_str());
      _screen = Screen::Detail;
      display->markDirty();
      return;
    }

    if (!_menu) { toast("unavailable"); _screen = Screen::Detail; display->markDirty(); return; }

    AppStore::Result r = AppStore::uninstall(*manager, *_menu, id);
    toast(r == AppStore::Result::Ok ? (String("removed ") + id).c_str()
                                    : AppStore::resultText(r));
    _selected = -1;
    _screen = Screen::List;
    buildList();
    display->markDirty();
  }

  // ---- drawing -----------------------------------------------------------

  void renderList(Arduino_GFX *g) {
    UI::header(g, "INSTALLED APPS");

    // "412/1408 KB" on the header line, and the same figure as a bar under
    // it. The number is what About already shows; putting it here is what
    // makes it useful, next to the list of things taking the space.
    char used[24];
    snprintf(used, sizeof(used), "%u/%u KB",
             (unsigned)(_fsUsed / 1024), (unsigned)(_fsTotal / 1024));
    g->setTextColor(Theme::TEXT_DIM);
    UI::rightText(g, SCREEN_W - Theme::PAD, Theme::PAD, used, 1);

    float frac = _fsTotal ? (float)_fsUsed / (float)_fsTotal : 0.0f;
    // Warn colour past 90%: an install that fails with "write failed" on a
    // nearly full partition is the thing this bar exists to predict.
    UI::progressBar(g, UI::content(BAR_Y, BAR_H), frac,
                    frac > 0.9f ? Theme::WARN : Theme::ACCENT, Theme::SURFACE, false);

    if (_listCount == 0) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "no apps installed", LIST_TOP + 26, 1);
      UI::centerText(g, "get some from the App Store", LIST_TOP + 44, 1);
      UI::hint(g, "swipe up to go back");
      return;
    }

    for (uint16_t i = _rows.first(); i < _rows.end(); i++) {
      App *a = manager->at(_list[i]);
      if (!a) continue;
      UI::Rect row = UI::card(g, _rows.rectFor(i));
      g->setTextColor(Theme::TEXT);
      UI::textIn(g, row, a->name(), 1, UI::Align::Left, 10);

      char size[16];
      AppStore::oneSize(size, sizeof(size), _bytes[i]);
      g->setTextColor(Theme::TEXT_DIM);
      UI::textIn(g, row, size, 1, UI::Align::Right, 10);
    }

    _pager = UI::listPager(g, _rows, PAGER_Y, ARROW_H);
    UI::hint(g, _rows.pages() > 1 ? "swipe sideways for more" : "swipe up to go back");
  }

  void renderDetail(Arduino_GFX *g) {
    _clearBtn  = UI::Rect{0, 0, 0, 0};
    _removeBtn = UI::Rect{0, 0, 0, 0};

    UI::header(g, "INSTALLED APP");

    App *a = (_selected >= 0) ? manager->at(_selected) : nullptr;
    if (!a) { UI::centerText(g, "?", SCREEN_H / 2, 1); return; }

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, a->name(), 62, 2);

    g->setTextColor(Theme::TEXT_DIM);
    AppStore::wrappedText(g, _info.desc, 90, 14, 2, (int16_t)(UI::contentW() - 10));

    char sizeLabel[32];
    AppStore::sizeText(sizeLabel, sizeof(sizeLabel), _info.size, _info.assetBytes);
    char meta[48];
    snprintf(meta, sizeof(meta), "v%s  %s", _info.version[0] ? _info.version : "?", sizeLabel);
    UI::centerText(g, meta, 122, 1);

    UI::Column btns = UI::column(BTN_STACK_TOP, BTN_GAP);
    _clearBtn  = UI::button(g, btns.next(34), "Clear data", false);
    _removeBtn = UI::button(g, btns.next(34), "Uninstall", false);

    UI::hint(g, "swipe up to go back");
  }

  void renderConfirm(Arduino_GFX *g) {
    App *a = (_selected >= 0) ? manager->at(_selected) : nullptr;
    const bool remove = (_action == Action::Remove);
    UI::header(g, remove ? "REMOVE" : "CLEAR DATA");

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, a ? a->name() : "?", 62, 2);

    g->setTextColor(Theme::TEXT_DIM);
    UI::Column body = UI::column(96, 8);
    UI::textIn(g, body.next(8), remove ? "deletes the app and"  : "erases everything it", 1);
    UI::textIn(g, body.next(8), remove ? "everything it saved"  : "saved; the app stays", 1);

    UI::Column btns = UI::column(150, BTN_GAP);
    _confirmBtn = UI::button(g, btns.next(38), remove ? "Remove" : "Clear", true);
    _cancelBtn  = UI::button(g, btns.next(32), "Cancel", false);
  }

  void toast(const char *s) {
    strlcpy(_toast, s, sizeof(_toast));
    _toastMs = millis();
  }

  MenuApp *_menu = nullptr;

  Screen   _screen = Screen::List;
  Action   _action = Action::Remove;
  int8_t   _list[AppManager::MAX_APPS];
  uint32_t _bytes[AppManager::MAX_APPS] = {0};
  uint8_t  _listCount = 0;
  int8_t   _selected = -1;       // AppManager index, not a list position
  uint32_t _fsUsed = 0, _fsTotal = 0;

  AppStore::InstalledInfo _info;

  UI::List  _rows;
  UI::Pager _pager;

  UI::Rect _clearBtn{0, 0, 0, 0};
  UI::Rect _removeBtn{0, 0, 0, 0};
  UI::Rect _confirmBtn{0, 0, 0, 0};
  UI::Rect _cancelBtn{0, 0, 0, 0};

  char     _toast[32] = {0};
  uint32_t _toastMs = 0;
};
