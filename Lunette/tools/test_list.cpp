// ---------------------------------------------------------------------------
// test_list.cpp — host test for UI::ListGeom / UI::List.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_list tools/test_list.cpp && /tmp/test_list
//
// Run by tools/preflight.sh, which is where this earns its keep: it is the
// only check in that script that compiles anything, and the arithmetic it
// covers is the kind that reads correctly and is wrong anyway — a partial last
// page, an empty list, a page index that outlived the list under it.
//
// UiGeom.h includes <stdint.h> and nothing else, which is the whole reason it
// is a separate file from UI.h. If this ever stops compiling with a plain host
// compiler, something Arduino-flavoured has leaked into it.
// ---------------------------------------------------------------------------
#include "../UiGeom.h"
#include <cstdio>

static int failures = 0;
static int cases    = 0;

#define CHECK(expr, expected)                                                  \
  do {                                                                         \
    cases++;                                                                    \
    long long got_ = (long long)(expr);                                         \
    long long want_ = (long long)(expected);                                    \
    if (got_ != want_) {                                                        \
      std::printf("  FAIL %s:%d  %s == %lld, expected %lld\n",                  \
                  __FILE__, __LINE__, #expr, got_, want_);                      \
      failures++;                                                               \
    }                                                                           \
  } while (0)

// AppMenu's real numbers. LIST_TOP 40, ROW_H 48, card ROW_H-8, full screen
// height 280 — chosen so five rows fit with nothing left over, which the
// launcher's own comment calls out as deliberate.
static UI::List launcher(uint16_t count) {
  UI::List l;
  l.geom = UI::ListGeom{24, 192, 40, 280, 48, 8, 0};
  l.setCount(count);
  return l;
}

int main() {
  // ---- the even fit the launcher relies on -------------------------------
  {
    UI::List l = launcher(5);
    CHECK(l.geom.perPage(), 5);
    CHECK(l.pages(), 1);
    CHECK(l.first(), 0);
    CHECK(l.end(), 5);

    UI::Rect r = l.rectFor(0);
    CHECK(r.x, 24); CHECK(r.y, 40); CHECK(r.w, 192);
    CHECK(r.h, 40);                       // pitch - gap, i.e. the card
    CHECK(l.rectFor(4).y, 40 + 4 * 48);   // last row still inside `bottom`
    CHECK(l.rectFor(4).y + l.rectFor(4).h <= 280, 1);
  }

  // ---- an uneven fit leaves its leftover at the bottom -------------------
  {
    UI::List l;
    l.geom = UI::ListGeom{24, 192, 40, 270, 48, 8, 0};   // 230px / 48 = 4 rem 38
    l.setCount(9);
    CHECK(l.geom.perPage(), 4);
    CHECK(l.pages(), 3);
    CHECK(l.rectFor(3).y + l.rectFor(3).h <= 270, 1);
  }

  // ---- empty ------------------------------------------------------------
  // pages() is 1, not 0: a list with nothing in it is still showing page 1 of
  // 1, and a caller testing `pages() > 1` must not see a pager appear.
  {
    UI::List l = launcher(0);
    CHECK(l.pages(), 1);
    CHECK(l.first(), 0);
    CHECK(l.end(), 0);
    CHECK(l.indexAt(40), -1);
    CHECK(l.indexAt(100), -1);
  }

  // ---- fewer items than one page ----------------------------------------
  {
    UI::List l = launcher(3);
    CHECK(l.pages(), 1);
    CHECK(l.end(), 3);
    CHECK(l.indexAt(40), 0);
    CHECK(l.indexAt(40 + 2 * 48), 2);
    CHECK(l.indexAt(40 + 3 * 48), -1);    // slot exists, item does not
    CHECK(l.indexAt(40 + 4 * 48), -1);
  }

  // ---- partial last page -------------------------------------------------
  {
    UI::List l = launcher(12);
    CHECK(l.pages(), 3);
    CHECK(l.geom.firstOn(2), 10);
    CHECK(l.geom.countOn(2), 2);
    l.page = 2;
    CHECK(l.first(), 10);
    CHECK(l.end(), 12);
    CHECK(l.rectFor(10).y, 40);           // absolute index 10 is slot 0
    CHECK(l.rectFor(11).y, 40 + 48);
    CHECK(l.indexAt(40), 10);
    CHECK(l.indexAt(40 + 48), 11);
    CHECK(l.indexAt(40 + 2 * 48), -1);    // past the end of a short page
  }

  // ---- the page must not outlive the list --------------------------------
  {
    UI::List l = launcher(12);
    l.page = 2;
    l.setCount(3);                        // two apps uninstalled
    CHECK(l.page, 0);
    CHECK(l.end(), 3);

    UI::List m = launcher(12);
    m.page = 2;
    m.setCount(7);                        // still two pages
    CHECK(m.page, 1);
  }

  // ---- a page index nobody clamped yields an empty range, not garbage ----
  {
    UI::List l = launcher(3);
    l.page = 9;                           // set directly, bypassing clampPage
    CHECK(l.first(), 3);
    CHECK(l.end(), 3);                    // render loop draws nothing
    CHECK(l.indexAt(40), -1);
  }

  // ---- pageBy reports movement, and clamps -------------------------------
  {
    UI::List l = launcher(12);
    CHECK(l.pageBy(-1), 0);               // already at the first page
    CHECK(l.page, 0);
    CHECK(l.pageBy(1), 1);
    CHECK(l.page, 1);
    CHECK(l.pageBy(1), 1);
    CHECK(l.pageBy(1), 0);                // already at the last page
    CHECK(l.page, 2);
    CHECK(l.pageBy(-99), 1);
    CHECK(l.page, 0);
  }

  // ---- slotAt edges ------------------------------------------------------
  {
    UI::List l = launcher(5);
    CHECK(l.geom.slotAt(39), -1);         // above the list
    CHECK(l.geom.slotAt(40), 0);
    CHECK(l.geom.slotAt(79), 0);          // last pixel of the card
    CHECK(l.geom.slotAt(83), 0);          // inside the gap: belongs to the row above
    CHECK(l.geom.slotAt(88), 1);
    CHECK(l.geom.slotAt(279), 4);         // bottom is exclusive
    CHECK(l.geom.slotAt(280), -1);
    CHECK(l.geom.slotAt(400), -1);
  }

  // ---- degenerate geometry answers rather than dividing by zero ----------
  {
    UI::ListGeom g{24, 192, 40, 280, 0, 0, 10};   // no pitch
    CHECK(g.perPage(), 0);
    CHECK(g.pages(), 1);
    CHECK(g.countOn(0), 0);
    CHECK(g.slotAt(100), -1);

    UI::ListGeom h{24, 192, 40, 60, 48, 8, 10};   // not one row of space
    CHECK(h.perPage(), 0);
    CHECK(h.pages(), 1);
    CHECK(h.slotAt(50), -1);
  }

  // ---- a list long enough to overflow a uint8_t page count ---------------
  // The launcher never gets here; a directory listing does. 400 entries at six
  // rows a page is 67 pages, and at 2000 entries the count passes 255.
  {
    UI::List l;
    l.geom = UI::ListGeom{24, 192, 40, 244, 34, 6, 0};   // 204 / 34 = 6 exactly
    l.setCount(400);
    CHECK(l.geom.perPage(), 6);
    CHECK(l.pages(), 67);
    l.page = 66;
    CHECK(l.first(), 396);
    CHECK(l.end(), 400);
    CHECK(l.indexAt(40), 396);
    CHECK(l.indexAt(40 + 4 * 34), -1);

    l.setCount(2000);
    CHECK(l.pages(), 334);
    l.page = 333;
    CHECK(l.first(), 1998);
    CHECK(l.end(), 2000);
  }

  // ---- Settings root: clears the header, and shows five -----------------
  // ROOT_TOP 40, ROOT_ROW 42, ROOT_GAP 4, LIST_BOTTOM = UI::HINT_Y - 4 = 258.
  //
  // Both assertions are here because both were wrong on hardware: the first
  // card started at 28 and painted over the header and its "n/N" counter, and
  // that was the price of fitting a sixth row. UI::header draws at y=24 in the
  // 8px font, so nothing may start above 32.
  {
    UI::List l;
    l.geom = UI::ListGeom{24, 192, 40, 258, 42, 4, 0};
    l.setCount(7);

    CHECK(l.geom.rectForSlot(0).y >= 36, 1);   // clear of the header
    CHECK(l.geom.perPage(), 5);
    CHECK(l.pages(), 2);

    // A sixth row must not fit. This is the assertion that would have caught
    // the old 28/38 geometry, which reported six.
    CHECK(6 * 42 > 258 - 40, 1);

    UI::Rect last = l.rectFor(4);
    CHECK(last.y + last.h <= 262, 1);          // clear of the hint line

    // The card has to hold two lines of text: a 16px title at y+6 and an 8px
    // subtitle at y+24. Anything under 38 clips the subtitle.
    CHECK(last.h >= 38, 1);

    l.page = 1;
    CHECK(l.first(), 5);
    CHECK(l.end(), 7);
  }

  // ---- Files app: five rows, clear of the path line and the pager --------
  // LIST_TOP 58, ROW_H 34, ROW_GAP 6, LIST_BOTTOM = HINT_Y - 4 - (PAGER_H + 4)
  // = 234. The path line sits at y=40 in the 8px font, so nothing may start
  // above 48; the pager strip starts at 238.
  {
    UI::List l;
    l.geom = UI::ListGeom{24, 192, 58, 234, 34, 6, 0};
    l.setCount(12);

    CHECK(l.geom.perPage(), 5);
    CHECK(l.geom.rectForSlot(0).y >= 50, 1);   // clear of the path line
    CHECK(l.rectFor(0).h, 28);                 // readable card, not 22

    UI::Rect last = l.geom.rectForSlot(4);
    CHECK(last.y + last.h <= 234, 1);          // clear of the pager strip
    CHECK(6 * 34 > 234 - 58, 1);               // a sixth row cannot fit
    CHECK(l.pages(), 3);
  }

  if (failures) {
    std::printf("%d of %d cases FAILED\n", failures, cases);
    return 1;
  }
  std::printf("%d cases, all pass\n", cases);
  return 0;
}
