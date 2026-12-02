#pragma once
#include <stdint.h>

// ---------------------------------------------------------------------------
// UiGeom — the parts of UI.h that are pure arithmetic.
//
// Split out of UI.h for exactly one reason: UI.h includes
// Arduino_GFX_Library.h, so nothing in it can be compiled anywhere but the
// watch, so the paging arithmetic below could only ever be checked by flashing
// a board and counting rows by eye. That is the wrong way to test a partial
// last page, an empty list, or a page index that outlived the list which
// justified it — all of which are off-by-one bugs that look correct when you
// read them.
//
// So: <stdint.h> and nothing else, and tools/test_list.cpp compiles this file
// with a plain host compiler and checks the edges. That test is also the first
// check in preflight.sh that compiles anything at all.
//
// UI.h includes this file and everything here is used as UI::Rect,
// UI::ListGeom. Nothing else should need to include it directly.
// ---------------------------------------------------------------------------
namespace UI {

  struct Rect { int16_t x, y, w, h; };

  // -------------------------------------------------------------------------
  // ListGeom — where the rows of a paged list go.
  //
  // WHY PAGES AND NOT SCROLLING. Input.h runs the touch chip in release-only
  // mode: a tap is reported once, on release, and everything else arrives as a
  // discrete hardware gesture. There is no drag stream and the event cache is
  // a single overwritable slot, not a FIFO — so a scroll offset that follows a
  // finger is not something this hardware can produce, at any price. Discrete
  // steps are the only option.
  //
  // WHY THOSE STEPS ARE HORIZONTAL. An unhandled SwipeUp is the system back
  // action (App.h). A list that consumed it would owe the user another way out
  // of the app, and one that only scrolled downward would be worse than paging.
  // So left/right, which is what AppMenu already does and what AppStore's
  // arrows already mean.
  //
  // WHAT THIS DOES NOT DO: draw a row. The launcher draws one size-2 label,
  // the store draws name + version + badge, Settings' Wi-Fi list draws SSID +
  // lock + signal, and a file browser wants name + size + chevron. There is no
  // shared row to extract. What IS duplicated across those screens is the
  // arithmetic — rows-per-page, first index, last-page count, index-from-y,
  // clamping the page when the list shrinks — and that is all this holds. It
  // hands out rects, like Column and card() already do.
  //
  // GEOMETRY. `pitch` is row-to-row distance; `gap` is how much of that pitch
  // is empty. rectForSlot returns the CARD — pitch minus gap — because that is
  // what callers actually draw. This is the one place the difference is
  // written down: AppMenu spells it `ROW_H - 8` and AppStore spells it
  // `ROW_H - 6`, which is two files quietly disagreeing about what ROW_H means.
  //
  // `bottom` is EXCLUSIVE, and it is where the list stops rather than where the
  // screen does — a pager strip or a hint line at the foot of the screen is
  // excluded by passing its top edge here. Rows that do not fit evenly leave
  // their leftover pixels at the bottom; perPage() floors.
  // -------------------------------------------------------------------------
  struct ListGeom {
    int16_t  x      = 0;
    int16_t  w      = 0;
    int16_t  top    = 0;
    int16_t  bottom = 0;   // exclusive
    int16_t  pitch  = 0;
    int16_t  gap    = 0;
    uint16_t count  = 0;

    uint16_t perPage() const {
      if (pitch <= 0) return 0;
      int32_t space = (int32_t)bottom - (int32_t)top;
      if (space < (int32_t)pitch) return 0;
      return (uint16_t)(space / pitch);
    }

    // Never zero. A list with nothing in it is still showing page 1 of 1, and
    // returning 0 here would make every "pages() > 1" test at a call site read
    // correctly while every "page + 1 <= pages()" test read wrong.
    uint16_t pages() const {
      uint16_t per = perPage();
      if (per == 0 || count == 0) return 1;
      return (uint16_t)(((uint32_t)count + per - 1) / per);
    }

    // Clamped to count rather than wrapping or asserting: a page index past
    // the end yields an empty range (firstOn == count, countOn == 0), so the
    // caller's render loop simply draws nothing. That is the behaviour that
    // survives a list shrinking under a page index nobody re-clamped.
    uint16_t firstOn(uint16_t page) const {
      uint16_t per = perPage();
      if (per == 0) return 0;
      uint32_t first = (uint32_t)page * per;
      return (first >= count) ? count : (uint16_t)first;
    }

    uint16_t countOn(uint16_t page) const {
      uint16_t per = perPage();
      if (per == 0) return 0;
      uint32_t first = (uint32_t)page * per;
      if (first >= count) return 0;
      uint32_t left = (uint32_t)count - first;
      return (left < per) ? (uint16_t)left : per;
    }

    Rect rectForSlot(uint16_t slot) const {
      return Rect{ x,
                   (int16_t)((int32_t)top + (int32_t)slot * pitch),
                   w,
                   (int16_t)(pitch - gap) };
    }

    // Which on-screen slot a y lands in, or -1.
    //
    // The WHOLE PITCH is tappable, gap included — a tap in the 8px space
    // between two cards belongs to the row above it. That is what AppMenu's
    // rowAt() already did by dividing by ROW_H, and it is the better answer on
    // a touch panel that reports release coordinates a few pixels off from
    // where you aimed. Shrinking the target to the drawn card would be a
    // regression dressed up as precision.
    int32_t slotAt(int16_t py) const {
      if (pitch <= 0 || py < top || py >= bottom) return -1;
      int32_t slot = ((int32_t)py - (int32_t)top) / pitch;
      return (slot >= (int32_t)perPage()) ? -1 : slot;
    }
  };

  // -------------------------------------------------------------------------
  // List — a ListGeom plus the page it is showing.
  //
  // The page is state, which is why this is a struct an app OWNS rather than a
  // free function like everything else in UI.h. That is not a new cost: every
  // screen with a list already carries a `_page` member and the three or four
  // methods that maintain it. This replaces those, it does not add to them.
  //
  // Deliberately takes no InputEvent. Mapping a gesture to a direction is two
  // lines at the call site, and it keeps UI.h from having to include Input.h —
  // which would drag Wire, FreeRTOS and the vendored touch library into a
  // header whose entire job is drawing.
  // -------------------------------------------------------------------------
  struct List {
    ListGeom geom;

    // uint16_t, not the uint8_t the launcher gets away with. A launcher tops
    // out at MAX_APPS; a directory listing does not, and 400 files at 6 rows
    // is 67 pages.
    uint16_t page = 0;

    // Set only by the Lua binding, which uses it to decide how much room the
    // default bottom bound leaves. Native screens state their own bounds and
    // never read this.
    bool wantsPager = false;

    void setCount(uint16_t n) { geom.count = n; clampPage(); }

    // Called by setCount, and worth calling by hand after editing geom
    // directly. Without it, removing the last item on the last page leaves the
    // user looking at a blank screen with no way to know the list moved.
    void clampPage() {
      uint16_t last = (uint16_t)(geom.pages() - 1);
      if (page > last) page = last;
    }

    // True only when the page actually MOVED. Call sites use that to decide
    // whether to repaint — and should still consume the gesture either way, so
    // a sideways swipe at the first or last page does not fall through to the
    // system back action.
    bool pageBy(int16_t delta) {
      int32_t next = (int32_t)page + delta;
      int32_t last = (int32_t)geom.pages() - 1;
      if (next < 0)    next = 0;
      if (next > last) next = last;
      if ((uint16_t)next == page) return false;
      page = (uint16_t)next;
      return true;
    }

    uint16_t pages() const { return geom.pages(); }

    // The half-open range of ABSOLUTE indices on screen right now, so a render
    // loop reads `for (uint16_t i = list.first(); i < list.end(); i++)` and
    // indexes the app's own array with i directly — no start/end arithmetic
    // and no separate slot counter to keep in step.
    uint16_t first() const { return geom.firstOn(page); }
    uint16_t end()   const { return (uint16_t)(first() + geom.countOn(page)); }

    // Takes an ABSOLUTE index, the same one the loop above hands out.
    Rect rectFor(uint16_t index) const {
      return geom.rectForSlot((uint16_t)(index - first()));
    }

    // Absolute index under `py`, or -1. Returns int32_t because -1 has to be
    // distinguishable from index 0 and the index itself can exceed int16_t.
    int32_t indexAt(int16_t py) const {
      int32_t slot = geom.slotAt(py);
      if (slot < 0) return -1;
      uint32_t idx = (uint32_t)first() + (uint32_t)slot;
      return (idx >= geom.count) ? -1 : (int32_t)idx;
    }
  };

} // namespace UI
