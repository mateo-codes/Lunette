#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"

// ---------------------------------------------------------------------------
// MenuApp — the launcher.
//
// Lists every registered app except itself and the watch face. Tap a row to
// open it; swipe up goes back (handled by AppManager).
//
// PAGING
// Handled by UI::List, which owns the page index and all the arithmetic that
// used to live here — rows per page, first/last index, index-from-y, and
// clamping the page when an uninstall shrinks the list. Five rows fit in the
// space below the header at the current LIST_TOP/ROW_H; that is still worth
// knowing, but it is now derived rather than declared, so the two anchors can
// be retuned without a constant elsewhere quietly disagreeing.
//
// Swipe left/right moves between pages; a "n/N" counter appears only once
// there's more than one page, so nothing changes visually until it needs to.
// ---------------------------------------------------------------------------
class MenuApp : public App {
public:
  const char *id()   const override { return "menu"; }
  const char *name() const override { return "Apps"; }

  // Apps that shouldn't appear in the list (the launcher, the watch face).
  void hide(int8_t index) {
    if (_hiddenCount < MAX_HIDDEN) _hidden[_hiddenCount++] = index;
  }

  // Uninstalling frees a slot that add() will hand out again later. A stale
  // hide entry would then apply to whatever app lands there next, and the
  // symptom is an installed app that simply never appears in the launcher —
  // with nothing logged anywhere. So removal has to clear it.
  void unhide(int8_t index) {
    uint8_t w = 0;
    for (uint8_t r = 0; r < _hiddenCount; r++) {
      if (_hidden[r] != index) _hidden[w++] = _hidden[r];
    }
    _hiddenCount = w;
  }

  void onEnter() override {
    _pressedRow = -1;
    _rows = UI::list(LIST_TOP, ROW_H);
    buildList();
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);

    UI::header(g, "APPS");

    if (_rows.pages() > 1) {
      g->setCursor(SCREEN_W - Theme::PAD - 30, Theme::PAD);
      g->printf("%u/%u", (unsigned)(_rows.page + 1), (unsigned)_rows.pages());
    }

    for (uint16_t i = _rows.first(); i < _rows.end(); i++) {
      bool pressed = (_pressedRow == (int8_t)i);

      UI::Rect row = UI::card(g, _rows.rectFor(i),
                              pressed ? Theme::ACCENT : Theme::SURFACE);

      g->setTextColor(pressed ? Theme::BG : Theme::TEXT);
      UI::textIn(g, row, manager->at(_list[i])->name(), 2, UI::Align::Left, 12);
    }

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, SCREEN_H - 24);
  }

  bool onEvent(const InputEvent &e) override {
    if (e.type == EventType::Tap) {
      int32_t row = _rows.indexAt(e.y);
      _pressedRow = -1;
      if (row >= 0) {
        manager->switchTo(_list[row]);
        return true;
      }
      display->markDirty();
      return true;
    }

    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      if (_rows.pageBy(e.type == EventType::SwipeRight ? 1 : -1)) {
        _pressedRow = -1;
        display->markDirty();
      }
      // Consumed either way, including at the first/last page where there's
      // nothing to do - a sideways swipe should never fall through to the
      // system back action the way an unhandled gesture would.
      return true;
    }

    // Any other gesture cancels the press highlight but stays unhandled so
    // swipe-up still falls through to the system back action.
    if (_pressedRow != -1) {
      _pressedRow = -1;
      display->markDirty();
    }
    return false;
  }

private:
  static const int16_t LIST_TOP      = 40;
  static const int16_t ROW_H         = 48;
  // Was 4, which exactly covered the watch face, the launcher and the update
  // screen. Generated bundles can mark apps hidden too (app.json "hidden"),
  // and silently dropping a hide once the array filled would leak an app into
  // the launcher with no error anywhere. Cheap to oversize.
  static const uint8_t MAX_HIDDEN    = 8;

  void buildList() {
    _listCount = 0;
    for (uint8_t i = 0; i < manager->count(); i++) {
      // count() is a slot count, and remove() leaves holes. Skipping nulls is
      // what keeps an uninstalled app from showing as a blank row.
      if (!manager->at(i)) continue;
      bool skip = false;
      for (uint8_t h = 0; h < _hiddenCount; h++) {
        if (_hidden[h] == (int8_t)i) skip = true;
      }
      if (!skip && _listCount < AppManager::MAX_APPS) _list[_listCount++] = i;
    }

    // Not just bookkeeping: an app uninstalled from the last page would
    // otherwise leave the user looking at an empty screen, with the only way
    // back a gesture nothing on screen suggests. setCount clamps the page.
    _rows.setCount(_listCount);
  }

  int8_t  _hidden[MAX_HIDDEN];
  uint8_t _hiddenCount = 0;
  int8_t  _list[AppManager::MAX_APPS];
  uint8_t _listCount = 0;
  int8_t  _pressedRow = -1;

  // Geometry and page index. Assigned in onEnter() rather than initialised
  // here because UI::list() reads Theme::PAD and contentW().
  UI::List _rows;
};
