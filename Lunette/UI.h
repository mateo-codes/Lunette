#pragma once
#include <Arduino_GFX_Library.h>
#include "Config.h"
#include "Theme.h"
#include "UiGeom.h"

// ---------------------------------------------------------------------------
// UI
//
// Shared drawing helpers used by every App. Pulled out once the same handful
// of patterns — header/hint text, rounded buttons, centered/right-aligned
// text, progress bars, cards, toggle switches, hit-testing — started showing
// up as independent copies in AppSettings, AppMenu, AppRun, AppMusic,
// AppSnake, AppWatchFace and AppImuTest. One copy here beats N copies that
// quietly drift out of sync with each other.
//
// Everything is a free function taking Arduino_GFX* first, so call sites read
// UI::button(g, ...) the same way they already read g->fillRoundRect(...).
// Nothing here is stateful — these just paint into whatever canvas the app's
// own render() was already given.
//
// The one exception is HitRegistry at the bottom, and it is not an exception to
// that rule so much as a way of keeping it: rather than making the draw calls
// remember what they drew, it is a separate object the caller owns and hands
// rects to. The free functions are unchanged and still know nothing.
// ---------------------------------------------------------------------------
namespace UI {

  // Rect, ListGeom and List live in UiGeom.h — same namespace, no Arduino
  // dependency, so the list arithmetic can be compiled and tested on a host.
  // Using them still reads as UI::Rect / UI::List; only the file moved.

  // Where text sits horizontally inside a Rect. Vertical placement is always
  // centered — there is no screen in this codebase that wants text pinned to
  // the top or bottom of a box, and adding the option would mean every call
  // site states an answer to a question it does not have.
  enum class Align : uint8_t { Left, Center, Right };

  // The width every full-bleed element on every screen already uses:
  // SCREEN_W - Theme::PAD * 2. Written out by hand roughly forty times across
  // the apps before this existed, which is forty places that would need
  // editing if the padding ever changed.
  inline int16_t contentW() { return (int16_t)(SCREEN_W - Theme::PAD * 2); }

  // A full-width row at `y`, inset by the standard padding. The common case
  // for buttons, cards and progress bars, all of which span the content area.
  inline Rect content(int16_t y, int16_t h) {
    return Rect{Theme::PAD, y, contentW(), h};
  }

  // Width of `s` set in the built-in 6x8 font at `size`. Every app assumes
  // this font (see AppMusic's original comment on the same formula), so this
  // is exact, not a measurement — no need for the heavier getTextBounds call.
  inline int16_t textWidth(const char *s, uint8_t size = 1) {
    return (int16_t)(strlen(s) * 6 * size);
  }

  // Small dim label at the top-left. Every screen's title: "SETTINGS",
  // "RUN", "IMU TEST", the watch face's "Lunette", etc.
  inline void header(Arduino_GFX *g, const char *title) {
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, Theme::PAD);
    g->print(title);
  }

  // Top edge of the hint line, and therefore the floor every list has to stay
  // above. Named because four screens need to know where it is, and because
  // "SCREEN_H - Theme::PAD" was never really about the padding — it borrowed a
  // number that means something else and happened to look right.
  //
  // 18 rather than 24: the hint is 8px tall, so this leaves 10px under it,
  // which is enough clearance on a round-cornered panel and hands 6px back to
  // the lists above. AppMusic has been drawing its status line at this exact y
  // since long before this was a constant, which is the evidence it is safe.
  static const int16_t HINT_Y = SCREEN_H - 18;

  // Small dim line pinned to the bottom, usually "swipe up to go back".
  // Horizontally centered — matches centerText() below rather than pinning
  // to Theme::PAD, since a left-aligned hint reads oddly on a round-cornered
  // watch face where nothing else in the chrome is left-justified.
  inline void hint(Arduino_GFX *g, const char *text) {
    if (!text || !text[0]) return;
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor((SCREEN_W - textWidth(text, 1)) / 2, HINT_Y);
    g->print(text);
  }

  // Text horizontally centered on the panel at the given size. Caller sets
  // the color first, same as every other helper here.
  inline void centerText(Arduino_GFX *g, const char *text, int16_t y, uint8_t size = 1) {
    if (!text || !text[0]) return;
    g->setTextSize(size);
    g->setCursor((SCREEN_W - textWidth(text, size)) / 2, y);
    g->print(text);
  }

  // Text right-aligned so it ends flush at `rightX` regardless of how many
  // characters it is — the "8%" / "100%" problem, generalized.
  inline void rightText(Arduino_GFX *g, int16_t rightX, int16_t y, const char *text, uint8_t size = 1) {
    if (!text || !text[0]) return;
    g->setTextSize(size);
    g->setCursor(rightX - textWidth(text, size), y);
    g->print(text);
  }

  // Text placed inside a Rect: vertically centered always, horizontally per
  // `align`, with `inset` pulling it in from whichever edge it aligns to
  // (ignored when centered). Caller sets the color first, same as everything
  // else here.
  //
  // This is the helper that kills the `y + 10` / `y + 6` / `y + 17` baseline
  // nudges scattered through the row-drawing code. Those numbers are all the
  // same formula — (row height - text height) / 2 — recomputed by eye for
  // each row height, which is why AppSettings ended up with a
  // `y + (titleSize == 2 ? 5 : 9)` spelling out two of its answers inline.
  //
  // button() below is written in terms of this rather than repeating the
  // centering math, which is the deduplication that makes it worth having as
  // a named function rather than a local convention.
  inline void textIn(Arduino_GFX *g, const Rect &r, const char *text,
                      uint8_t size = 1, Align align = Align::Center,
                      int16_t inset = 0) {
    if (!text || !text[0]) return;
    g->setTextSize(size);
    int16_t tw = textWidth(text, size);
    int16_t th = (int16_t)(8 * size);
    int16_t tx;
    switch (align) {
      case Align::Left:  tx = (int16_t)(r.x + inset);                break;
      case Align::Right: tx = (int16_t)(r.x + r.w - inset - tw);     break;
      default:           tx = (int16_t)(r.x + (r.w - tw) / 2);       break;
    }
    g->setCursor(tx, (int16_t)(r.y + (r.h - th) / 2));
    g->print(text);
  }

  // Rounded-rect button with a centered label. Returns the rect so callers
  // can hit-test it later (via UI::hit) without repeating the geometry.
  inline Rect button(Arduino_GFX *g, int16_t x, int16_t y, int16_t w, int16_t h,
                      const char *label, bool filled, uint8_t textSize = 1) {
    g->fillRoundRect(x, y, w, h, 8, filled ? Theme::ACCENT : Theme::SURFACE);
    g->setTextColor(filled ? Theme::BG : Theme::TEXT);
    Rect r{x, y, w, h};
    textIn(g, r, label, textSize);
    return r;
  }

  // Plain rounded card background — the row/list-item look used everywhere
  // from the app launcher to Settings' Wi-Fi list. Returns the rect it just
  // drew, same as button() below, for the callers that also use a card as a
  // tap target (e.g. Settings' Bluetooth visibility toggle) — that way the
  // tap*() side reads back what render*() drew instead of re-stating the
  // same x/y/w/h a second time.
  inline Rect card(Arduino_GFX *g, int16_t x, int16_t y, int16_t w, int16_t h,
                    uint16_t color = Theme::SURFACE, int16_t radius = 8) {
    g->fillRoundRect(x, y, w, h, radius, color);
    return Rect{x, y, w, h};
  }

  // Filled-and-outlined panel, e.g. a modal card floating over a game board.
  inline void outlinedPanel(Arduino_GFX *g, int16_t x, int16_t y, int16_t w, int16_t h,
                             uint16_t fill = Theme::BG, uint16_t outline = Theme::SURFACE,
                             int16_t radius = 12) {
    g->fillRoundRect(x, y, w, h, radius, fill);
    g->drawRoundRect(x, y, w, h, radius, outline);
  }

  // Horizontal progress/level bar. `frac` is 0..1 (out-of-range values clamp
  // automatically). Two looks, matching what the apps already drew:
  //   outline=true  — a TEXT_DIM outlined track with an inset fill (used for
  //                   level meters like brightness and the IMU magnitude bar)
  //   outline=false — a flat filled track with the fill drawn directly on top
  //                   (used for playback/volume bars)
  inline void progressBar(Arduino_GFX *g, int16_t x, int16_t y, int16_t w, int16_t h,
                           float frac, uint16_t fillColor = Theme::ACCENT,
                           uint16_t trackColor = Theme::SURFACE,
                           bool outline = false, int16_t radius = -1) {
    int16_t r = (radius >= 0) ? radius : (int16_t)(h / 2);
    if (outline) {
      g->drawRoundRect(x, y, w, h, r, Theme::TEXT_DIM);
      int16_t fw = (int16_t)constrain(frac * (w - 4), 0, w - 4);
      int16_t fr = (r > 2) ? (int16_t)(r - 2) : (int16_t)0;
      if (fw > 0) g->fillRoundRect(x + 2, y + 2, fw, h - 4, fr, fillColor);
    } else {
      g->fillRoundRect(x, y, w, h, r, trackColor);
      int16_t fw = (int16_t)constrain(frac * w, 0, w);
      if (fw > 0) g->fillRoundRect(x, y, fw, h, r, fillColor);
    }
  }

  // ---- Rect overloads -----------------------------------------------------
  // The same four painters, taking a Rect instead of four loose coordinates.
  //
  // These exist so that anything PRODUCING a rect — Column below, content()
  // above, and eventually the list primitive — is usable without unpacking it
  // at the call site. `UI::button(g, col.next(44), "Save", true)` is the whole
  // point; `UI::button(g, r.x, r.y, r.w, r.h, ...)` would cost more to write
  // than the hand-computed y it replaces, and nobody would adopt it.
  //
  // One-line forwards on purpose: the geometry lives in exactly one place, so
  // these cannot drift from the functions they wrap.
  inline Rect button(Arduino_GFX *g, const Rect &r, const char *label,
                      bool filled, uint8_t textSize = 1) {
    return button(g, r.x, r.y, r.w, r.h, label, filled, textSize);
  }

  inline Rect card(Arduino_GFX *g, const Rect &r,
                    uint16_t color = Theme::SURFACE, int16_t radius = 8) {
    return card(g, r.x, r.y, r.w, r.h, color, radius);
  }

  inline void outlinedPanel(Arduino_GFX *g, const Rect &r,
                             uint16_t fill = Theme::BG,
                             uint16_t outline = Theme::SURFACE,
                             int16_t radius = 12) {
    outlinedPanel(g, r.x, r.y, r.w, r.h, fill, outline, radius);
  }

  inline void progressBar(Arduino_GFX *g, const Rect &r, float frac,
                           uint16_t fillColor = Theme::ACCENT,
                           uint16_t trackColor = Theme::SURFACE,
                           bool outline = false, int16_t radius = -1) {
    progressBar(g, r.x, r.y, r.w, r.h, frac, fillColor, trackColor, outline, radius);
  }

  // Default toggle pill size. Named because the Lua binding does not expose
  // w/h but still has to know the rect a default-sized toggle occupies in
  // order to register it for hit-testing — a second hardcoded 48x26 over there
  // would be right until the day someone retunes this one.
  static const int16_t TOGGLE_W = 48;
  static const int16_t TOGGLE_H = 26;

  // iOS-style toggle pill. Knob sits left when off, right when on; the track
  // carries the color so the state reads at a glance without needing a label.
  inline void toggleSwitch(Arduino_GFX *g, int16_t x, int16_t y, bool on,
                            int16_t w = TOGGLE_W, int16_t h = TOGGLE_H) {
    int16_t r = (int16_t)(h / 2);
    g->fillRoundRect(x, y, w, h, r, on ? Theme::ACCENT : Theme::TEXT_DIM);
    int16_t cx = on ? (int16_t)(x + w - r) : (int16_t)(x + r);
    g->fillCircle(cx, (int16_t)(y + r), (int16_t)(r - 3), Theme::BG);
  }

  // Point-in-rect hit test with optional slop — useful on a touch panel where
  // the reported release point drifts a few pixels from where you aimed.
  inline bool hit(int16_t px, int16_t py, int16_t x, int16_t y, int16_t w, int16_t h, int16_t slop = 0) {
    return px >= x - slop && px < x + w + slop && py >= y - slop && py < y + h + slop;
  }

  inline bool hit(int16_t px, int16_t py, const Rect &r, int16_t slop = 0) {
    return hit(px, py, r.x, r.y, r.w, r.h, slop);
  }

  // -------------------------------------------------------------------------
  // Column — a vertical cursor that hands out rects and advances itself.
  //
  // The problem it solves: before this, a screen with a stack of elements
  // wrote every y as an absolute number. AppUpdate placed things at 70, 92,
  // 112, 140, 170, 172, 180 and 200 across its states; AppStore at 62, 90,
  // 122, 150, 158, 168, 196 and 202. Every one of those was nudged by eye,
  // and adding a line of text anywhere meant re-nudging everything below it
  // by hand — which is exactly where the "off by a few pixels" polish bugs
  // came from.
  //
  // NOT STATEFUL ACROSS FRAMES. A Column is created inside render(), used,
  // and dropped when it returns. It holds a cursor for the duration of one
  // paint, the way a local loop counter does; nothing retains it, and there
  // is no Column that outlives the frame that made it. That keeps the
  // "everything here is a stateless free function" rule intact in the way
  // that matters — no drawing helper remembers anything between calls.
  //
  // WHAT IT IS NOT: a layout engine. There are no constraints, no fractional
  // sizing, and no reflow pass. It is a running total over heights, which is
  // all the hand-written arithmetic it replaces ever was.
  //
  // ANCHORS VS DERIVED POSITIONS. The right way to use this is to keep the
  // number that says where a stack STARTS — that is a real design decision,
  // usually named — and let the column derive every position after it. A
  // screen that ends up with two anchors (a text block at the top, an action
  // pinned near the bottom) should keep both and run a column from each,
  // rather than flowing the whole screen from y=0 and discovering that the
  // button moves whenever the text above it changes length.
  struct Column {
    int16_t x, y, w, gap;

    // The next row, `h` tall. Advances past it and the gap.
    Rect next(int16_t h) {
      Rect r{x, y, w, h};
      y = (int16_t)(y + h + gap);
      return r;
    }

    // The next row WITHOUT advancing — for measuring, or for drawing two
    // things into the same band.
    Rect peek(int16_t h) const { return Rect{x, y, w, h}; }

    // Extra space beyond the standard gap, for a deliberate break between
    // groups. Negative values pull back up, which is occasionally what a
    // tight pairing wants.
    void skip(int16_t dy) { y = (int16_t)(y + dy); }

    // Where the cursor currently sits, e.g. to check a stack has not run into
    // something pinned below it.
    int16_t cursor() const { return y; }
  };

  // A column down the standard content area, starting at `top`. The common
  // case by a wide margin — full-width rows inset by Theme::PAD.
  inline Column column(int16_t top, int16_t gap = 8) {
    return Column{Theme::PAD, top, contentW(), gap};
  }

  // A column inside an arbitrary rect, e.g. stacking two lines of text within
  // a list row's card.
  inline Column column(const Rect &r, int16_t gap = 8) {
    return Column{r.x, r.y, r.w, gap};
  }

  // A list down the standard content area, starting at `top`. Same reason
  // column() exists next to Column: ListGeom is deliberately Arduino-free, so
  // it cannot reach Theme::PAD or contentW() itself, and every caller would
  // otherwise restate the same two values.
  //
  // `bottom` defaults to the full screen height. Pass the top edge of whatever
  // is pinned at the foot — a pager strip, a hint line — when there is one.
  inline List list(int16_t top, int16_t pitch, int16_t gap = 8,
                    int16_t bottom = SCREEN_H) {
    List l;
    l.geom = ListGeom{Theme::PAD, contentW(), top, bottom, pitch, gap, 0};
    return l;
  }

  // Arrow rects from listPager, so the caller can hit-test what it drew.
  // Both are zeroed when there is only one page, which clears any stale target
  // left from when the list was longer.
  //
  // A zeroed rect is NOT self-guarding: hit() with slop matches a band around
  // the origin, so a tap in the top-left corner would land on an arrow that
  // was never drawn. Test pages() > 1 before hit-testing these, the way
  // AppStore and AppSettings both do.
  struct Pager { Rect prev{0,0,0,0}, next{0,0,0,0}; };

  // "<  n/N  >" across a strip at `y`. Draws nothing at one page.
  //
  // Lifted out of AppStore::renderPager once Settings' Wi-Fi list became its
  // second caller. Before that, Wi-Fi paged by tapping a footer button that
  // cycled with wraparound — a third paging idiom on the third screen, and the
  // one nobody would guess at from the other two.
  //
  // NOT built on button(): button() sets its own text colour, which silently
  // undid the dimming AppStore's version was asking for, so its arrows looked
  // live at both ends of the list. card() + textIn() paints the same pixels
  // and lets the colour through.
  // Height of the pager strip, and the room a list has to leave for one.
  // Named because the Lua binding reserves that room when a script says it
  // will draw a pager, and a second hardcoded 20 over there would be right
  // until the day this one is retuned.
  static const int16_t PAGER_H = 20;

  inline Pager listPager(Arduino_GFX *g, const List &l, int16_t y,
                          int16_t h = PAGER_H, int16_t arrowW = 40) {
    Pager p;
    const uint16_t pages = l.pages();
    if (pages <= 1) return p;

    p.prev = card(g, Theme::PAD, y, arrowW, h);
    g->setTextColor(l.page > 0 ? Theme::TEXT : Theme::TEXT_DIM);
    textIn(g, p.prev, "<", 1);

    p.next = card(g, (int16_t)(SCREEN_W - Theme::PAD - arrowW), y, arrowW, h);
    g->setTextColor(l.page + 1 < pages ? Theme::TEXT : Theme::TEXT_DIM);
    textIn(g, p.next, ">", 1);

    char label[12];
    snprintf(label, sizeof(label), "%u/%u",
             (unsigned)(l.page + 1), (unsigned)pages);
    g->setTextColor(Theme::TEXT_DIM);
    textIn(g, Rect{0, y, SCREEN_W, h}, label, 1);
    return p;
  }

  // -------------------------------------------------------------------------
  // HitRegistry — remembers what got drawn where, so the app doesn't have to.
  //
  // The free functions above are stateless on purpose (see the header note),
  // and they stay that way: this is a separate type the CALLER owns and drives.
  // Today the only caller is the Lua binding layer, where `ui.button(...)` with
  // an id records its rect here and `ui.tapped(id)` reads it back. It lives in
  // UI.h rather than LuaVm.h so a native app can adopt the same mechanism later
  // without moving code, and because a registry of Rects belongs next to Rect.
  //
  // WHY TWO ARRAYS. A frame writes into `pending`; `commit()` promotes it to
  // the one `find()` reads. Hit-testing must run against the LAST COMPLETED
  // frame — a script that faults halfway through render() has already
  // overwritten part of `pending` with a half-drawn screen, and answering taps
  // out of that would report widgets at positions that were never finished.
  // Not committing leaves the previous good frame in place instead.
  //
  // WHY A FIXED ARRAY, not a map. Same reason as everything else the sandbox
  // touches: the ceiling is known at compile time, so a script cannot make this
  // grow. 32 entries covers any screen that fits on a 240px display; past that
  // the extras are dropped (see add()) rather than allowed to allocate.
  // -------------------------------------------------------------------------
  class HitRegistry {
  public:
    static const uint8_t MAX = 32;

    // FNV-1a, 32-bit. Ids are short human-written strings ("start_btn",
    // "row_3"), so a full-width hash makes an accidental collision between two
    // widgets on one screen implausible, and comparing one uint32_t per lookup
    // beats storing and strcmp-ing the strings themselves — which would mean
    // either a per-frame copy of every id or holding pointers into Lua strings
    // that the collector is free to move out from under us.
    static uint32_t hashId(const char *s) {
      uint32_t h = 2166136261u;
      for (; s && *s; s++) {
        h ^= (uint8_t)*s;
        h *= 16777619u;
      }
      return h;
    }

    // Start a frame. Only the pending side is cleared; whatever find() is
    // serving stays valid until commit() replaces it.
    void beginFrame() {
      _pendingCount = 0;
      _overflowed   = false;
    }

    // Record one widget. A repeated id overwrites the earlier entry rather than
    // adding a second: the later call drew on top, so the later rect is the one
    // a tap would actually land on.
    void add(uint32_t hash, const Rect &r) {
      Entry *p = _entries[_pendingIdx];
      for (uint8_t i = 0; i < _pendingCount; i++) {
        if (p[i].hash == hash) { p[i].rect = r; return; }
      }
      if (_pendingCount >= MAX) { _overflowed = true; return; }
      p[_pendingCount].hash = hash;
      p[_pendingCount].rect = r;
      _pendingCount++;
    }

    // Promote the frame just drawn. Called only when render() finished cleanly.
    void commit() {
      _committedIdx   = _pendingIdx;
      _committedCount = _pendingCount;
      _pendingIdx     = (uint8_t)(1 - _pendingIdx);
    }

    // Last completed frame's rect for this id, or nullptr if it wasn't drawn.
    // Absent rather than an error: a widget that is conditionally skipped this
    // frame is a normal thing for an app to do, and the caller reads that as
    // "not tapped".
    const Rect *find(uint32_t hash) const {
      const Entry *c = _entries[_committedIdx];
      for (uint8_t i = 0; i < _committedCount; i++) {
        if (c[i].hash == hash) return &c[i].rect;
      }
      return nullptr;
    }

    // True when the frame just drawn had more ids than MAX. Reported once by
    // the caller rather than every frame — at 30fps a per-frame warning buries
    // the log it is trying to be useful in.
    bool overflowed() const { return _overflowed; }

    // Full reset, for when the VM behind these ids is torn down. Without it a
    // newly opened app would inherit the previous app's committed frame and
    // could answer a tap before drawing anything.
    void reset() {
      _pendingCount = _committedCount = 0;
      _pendingIdx   = 0;
      _committedIdx = 1;
      _overflowed   = false;
    }

  private:
    struct Entry { uint32_t hash; Rect rect; };   // 12 bytes

    Entry   _entries[2][MAX];
    uint8_t _pendingIdx     = 0;
    uint8_t _committedIdx   = 1;
    uint8_t _pendingCount   = 0;
    uint8_t _committedCount = 0;
    bool    _overflowed     = false;
  };

} // namespace UI
