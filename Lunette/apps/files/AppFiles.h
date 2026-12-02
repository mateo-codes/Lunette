#pragma once
#include <LittleFS.h>
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "FilesFormat.h"

// ---------------------------------------------------------------------------
// FilesApp — read-only browser for the watch's filesystem.
//
// Answers "what is actually on this thing" without USB: which apps got seeded,
// whether an asset really landed, how big the store download was, what a
// half-written app.json says. Tap a folder to descend, tap a file to read it,
// swipe up for the parent — and at the root, swipe up leaves the app, which is
// why nothing here consumes the back gesture it does not use.
//
// READ-ONLY, ON PURPOSE. There is no delete, and adding one is not a matter of
// wiring up LittleFS.remove(): anything under /apps/<id> is an INSTALLED APP,
// and removing it properly means the store's uninstall path — which also
// clears the app_<id> NVS namespace and the seed-state hash that stops a
// deleted app coming back on the next boot. A raw delete here would leave
// orphaned settings and a folder that reappears by itself. If delete lands
// later it routes through AppStore for anything under /apps, or it is not
// offered there at all.
//
// WHY NOTHING READS A WHOLE FILE
// Vfs::readAll returns a String, which for a 188KB sprite is a 188KB
// allocation on the internal heap — the ~240KB WiFi and BLE share — to show
// sixteen lines. Everything below works through a fixed 512-byte window read
// at an offset (see loadPage), the same reasoning as Vfs::bytesMatch walking a
// file through a small stack buffer rather than materialising it.
//
// And nothing touches flash from render(). A page is read ONCE when it
// changes, into _buf; render lays out what is already in memory. Reading per
// frame would put flash access on the render loop at whatever TARGET_FPS is,
// for a screen whose contents cannot change between frames.
// ---------------------------------------------------------------------------
class FilesApp : public App {
public:
  const char *id()   const override { return "files"; }
  const char *name() const override { return "Files"; }

  void onEnter() override {
    _view = UI::ListGeom{Theme::PAD, UI::contentW(),
                         VIEW_TOP, VIEW_BOTTOM, VIEW_PITCH, 0, 0};
    openDir("/");
  }

  void render(Arduino_GFX *g) override {
    if (_screen == Screen::List) renderList(g);
    else                          renderFile(g);
  }

  bool onEvent(const InputEvent &e) override {
    return (_screen == Screen::List) ? eventList(e) : eventFile(e);
  }

private:
  enum class Screen : uint8_t { List, File };

  // ---- limits -------------------------------------------------------------
  // MAX_ENTRIES is a display cap, not a filesystem one. A directory with more
  // is listed as far as this and says so in the footer rather than pretending
  // it is complete — silently showing the first 48 of 300 is the failure mode
  // worth avoiding in a tool whose whole job is telling you what is there.
  //
  // NAME_CAP is 64 for the same reason Vfs::pruneAssets sizes its buffer that
  // way: this walks whatever is actually on the filesystem, including names
  // written by some earlier firmware under different rules. The full name is
  // kept because it is what builds the path to descend into — truncating here
  // would make a long-named folder permanently unopenable.
  //
  // Named CAP rather than MAX because PATH_MAX and NAME_MAX are POSIX macros
  // from <limits.h>. If anything in the include graph defines them, a constant
  // by that name is not shadowed — it is textually replaced, and the error
  // lands somewhere else entirely.
  static const uint8_t  MAX_ENTRIES = 48;
  static const size_t   NAME_CAP    = 64;
  static const size_t   PATH_CAP    = 160;

  struct Entry {
    char     name[NAME_CAP];
    uint32_t size;
    bool     dir;
  };

  // ---- list geometry ------------------------------------------------------
  //
  // 176px of space between LIST_TOP and LIST_BOTTOM, and the row count falls
  // out of the pitch rather than being declared. ROW_H 28 fitted six rows in
  // a 22px card, which was cramped to read and a small target to hit; 34 fits
  // five in a 28px card — the same row height AppStore's lists use.
  //
  // Of the pitches that still yield five (30..35), 34 is the one that fills
  // the space without sitting on the edge: 6px left over, and 4.7px of margin
  // before a sixth row would fit. 35 leaves 1px, so any later nudge to
  // LIST_TOP or UI::HINT_Y would silently drop a row. tools/test_list.cpp
  // pins the count either way.
  static const int16_t PATH_Y      = 40;
  static const int16_t LIST_TOP    = 58;
  static const int16_t ROW_H       = 34;
  static const int16_t ROW_GAP     = 6;
  static const int16_t LIST_BOTTOM = UI::HINT_Y - 4 - (UI::PAGER_H + 4);
  static const int16_t PAGER_Y     = LIST_BOTTOM + 4;

  // ---- viewer geometry ----------------------------------------------------
  // COLS is contentW() / 6 at text size 1. VIEW_ROWS and BUF_BYTES are derived
  // from the geometry rather than stated, same rule as everywhere else.
  static const int16_t VIEW_TOP    = 58;
  static const int16_t VIEW_PITCH  = 12;
  static const int16_t VIEW_BOTTOM = UI::HINT_Y - 4;
  static const uint8_t VIEW_ROWS   = (VIEW_BOTTOM - VIEW_TOP) / VIEW_PITCH;
  static const uint8_t COLS        = 32;
  static const uint8_t HEX_COLS    = 8;
  static const size_t  BUF_BYTES   = (size_t)VIEW_ROWS * COLS;

  // How far back the viewer can page.
  //
  // Text pages are NOT a fixed number of bytes — a line ends at a newline or
  // at COLS, whichever comes first — so the offset a page started at cannot be
  // recomputed from its number. Each forward step pushes the offset it came
  // from; going back pops. Past this depth the oldest is dropped, so a very
  // long file can always be paged back 32 screens, just not to the beginning.
  static const uint8_t OFF_STACK = 32;

  // =========================================================================
  // Directory listing
  // =========================================================================

  void openDir(const char *path) {
    strlcpy(_path, path, sizeof(_path));
    _count     = 0;
    _truncated = false;

    File dir = LittleFS.open(_path);
    if (dir && dir.isDirectory()) {
      File e;
      while ((e = dir.openNextFile())) {
        if (_count >= MAX_ENTRIES) { _truncated = true; e.close(); break; }
        Entry &en = _entries[_count];
        // name() is the BASENAME on this core, which is what Vfs.h already
        // relies on everywhere it rebuilds a child path by concatenation.
        strlcpy(en.name, e.name(), sizeof(en.name));
        en.dir  = e.isDirectory();
        en.size = en.dir ? 0u : (uint32_t)e.size();
        e.close();
        _count++;
      }
    }
    if (dir) dir.close();

    sortEntries();

    _rows = UI::list(LIST_TOP, ROW_H, ROW_GAP, LIST_BOTTOM);
    _rows.setCount(_count);
    _screen = Screen::List;
    if (display) display->markDirty();
  }

  // Folders first, then case-insensitive by name. LittleFS hands entries back
  // in whatever order they sit in its metadata, which for a browser means the
  // same folder looks different after every write.
  //
  // Insertion sort: 48 entries at the very most, once per directory open, and
  // it beats anything cleverer on a list this size for a fraction of the code.
  void sortEntries() {
    for (uint8_t i = 1; i < _count; i++) {
      Entry key = _entries[i];
      int8_t j = (int8_t)i - 1;
      while (j >= 0 && after(_entries[j], key)) {
        _entries[j + 1] = _entries[j];
        j--;
      }
      _entries[j + 1] = key;
    }
  }

  static bool after(const Entry &a, const Entry &b) {
    if (a.dir != b.dir) return !a.dir;       // folders sort first
    return FilesFormat::nameCmp(a.name, b.name) > 0;
  }

  // Builds "<_path>/<name>", or "/<name>" at the root. Returns false when the
  // result would not fit, which is the one case where carrying on would open
  // something other than what was tapped.
  // True if it moved. False means we are at the root, and the caller lets the
  // gesture fall through so AppManager takes the user home — that is the whole
  // exit story for this app, and why it never needs to consume swipe-up.
  bool parentDir() {
    char parent[PATH_CAP];
    if (!FilesFormat::parentPath(parent, sizeof(parent), _path)) return false;
    openDir(parent);
    return true;
  }

  void renderList(Arduino_GFX *g) {
    g->fillScreen(Theme::BG);
    UI::header(g, "FILES");

    char shown[PATH_CAP];
    FilesFormat::fitMiddle(shown, sizeof(shown), _path, UI::contentW(), 1);
    g->setTextSize(1);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, PATH_Y);
    g->print(shown);

    if (_count == 0) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "empty", LIST_TOP + 24, 1);
    }

    for (uint16_t i = _rows.first(); i < _rows.end(); i++) {
      const Entry &en = _entries[i];
      UI::Rect row = UI::card(g, _rows.rectFor(i));

      char right[12];
      if (en.dir) strlcpy(right, ">", sizeof(right));
      else        FilesFormat::fmtSize(right, sizeof(right), en.size);

      // The name gets whatever the size column does not want. Measured rather
      // than assumed, because "1023 B" and ">" are not the same width and a
      // fixed split would either clip names or waste a third of the row.
      const int16_t avail = (int16_t)(row.w - 20 - UI::textWidth(right, 1) - 8);
      char nm[NAME_CAP + 2];
      FilesFormat::fitMiddle(nm, sizeof(nm), en.name, avail, 1);

      g->setTextColor(en.dir ? Theme::ACCENT : Theme::TEXT);
      UI::textIn(g, row, nm, 1, UI::Align::Left, 10);
      g->setTextColor(Theme::TEXT_DIM);
      UI::textIn(g, row, right, 1, UI::Align::Right, 10);
    }

    _pager = UI::listPager(g, _rows, PAGER_Y);

    if (_truncated) {
      char foot[32];
      snprintf(foot, sizeof(foot), "first %u shown", (unsigned)_count);
      UI::hint(g, foot);
    } else {
      UI::hint(g, strcmp(_path, "/") == 0 ? "swipe up to leave"
                                          : "swipe up for parent");
    }
  }

  bool eventList(const InputEvent &e) {
    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      if (_rows.pageBy(e.type == EventType::SwipeRight ? 1 : -1)) {
        display->markDirty();
      }
      return true;
    }

    if (e.type == EventType::SwipeUp) return parentDir();

    if (e.type != EventType::Tap) return false;

    // Guarded on the page count, not just on the rects: listPager zeroes them
    // at one page, and UI::hit's slop would still match near the origin.
    if (_rows.pages() > 1) {
      if (UI::hit(e.x, e.y, _pager.prev, 6)) {
        if (_rows.pageBy(-1)) display->markDirty();
        return true;
      }
      if (UI::hit(e.x, e.y, _pager.next, 6)) {
        if (_rows.pageBy(1)) display->markDirty();
        return true;
      }
    }

    int32_t row = _rows.indexAt(e.y);
    if (row < 0) return true;

    const Entry &en = _entries[row];
    char next[PATH_CAP];
    if (!FilesFormat::childPath(next, sizeof(next), _path, en.name)) return true;

    if (en.dir) openDir(next);
    else        openFile(next, en.size);
    return true;
  }

  // =========================================================================
  // File viewer
  // =========================================================================

  void openFile(const char *path, uint32_t size) {
    strlcpy(_file, path, sizeof(_file));
    _fileSize = size;
    _off      = 0;
    _offTop   = 0;
    _screen   = Screen::File;

    // Decided ONCE, from the head of the file, and then left alone. Deciding
    // per page would flip a file between text and hex as you scrolled through
    // a run of binary in the middle of it, which reads as a bug.
    _hex = looksBinary();

    // Where the directory was, so closing the file returns you to the page you
    // opened it from rather than the top of a long folder.
    _listPage = _rows.page;

    loadPage();
    if (display) display->markDirty();
  }

  bool looksBinary() {
    uint8_t probe[64];
    size_t n = readAt(0, probe, sizeof(probe));
    if (n == 0) return false;                 // empty reads as text: "0 B"
    size_t odd = 0;
    for (size_t i = 0; i < n; i++) {
      const uint8_t c = probe[i];
      if (c == '\n' || c == '\r' || c == '\t') continue;
      if (c < 32 || c > 126) odd++;
    }
    return odd * 10 > n;                      // more than 10% unprintable
  }

  size_t readAt(uint32_t off, uint8_t *dst, size_t max) {
    File f = LittleFS.open(_file, "r");
    if (!f) return 0;
    if (!f.seek(off)) { f.close(); return 0; }
    int n = f.read(dst, max);
    f.close();
    return n > 0 ? (size_t)n : 0;
  }

  // One flash read per page change, never per frame. Everything render()
  // needs afterwards is in _buf and the line table.
  void loadPage() {
    const size_t want = _hex ? (size_t)VIEW_ROWS * HEX_COLS : BUF_BYTES;
    _bufLen = readAt(_off, _buf, want);
    layout();
  }

  // Splits _buf into up to VIEW_ROWS lines and records how many bytes that
  // consumed. The consumed count is what the next page starts at — a text line
  // ends at a newline or at COLS, so pages are not a fixed size and the next
  // offset cannot be computed from the page number.
  void layout() {
    _lines = 0;

    if (_hex) {
      _lines    = (uint8_t)((_bufLen + HEX_COLS - 1) / HEX_COLS);
      if (_lines > VIEW_ROWS) _lines = VIEW_ROWS;
      _consumed = _bufLen;
      return;
    }

    _consumed = FilesFormat::layoutText(_buf, _bufLen, VIEW_ROWS, COLS,
                           _lineStart, _lineLen, &_lines);
  }

  bool hasNextPage() const {
    return _consumed > 0 && (uint32_t)(_off + _consumed) < _fileSize;
  }

  void pageForward() {
    if (!hasNextPage()) return;
    if (_offTop < OFF_STACK) {
      _offStack[_offTop++] = _off;
    } else {
      // Full: drop the oldest so the most recent 32 are always available.
      for (uint8_t i = 1; i < OFF_STACK; i++) _offStack[i - 1] = _offStack[i];
      _offStack[OFF_STACK - 1] = _off;
    }
    _off += (uint32_t)_consumed;
    loadPage();
    display->markDirty();
  }

  void pageBack() {
    if (_offTop == 0) return;
    _off = _offStack[--_offTop];
    loadPage();
    display->markDirty();
  }

  void renderFile(Arduino_GFX *g) {
    g->fillScreen(Theme::BG);
    UI::header(g, _hex ? "HEX" : "TEXT");

    // Name on the left, size and offset on the right, sharing one line. The
    // readout is measured FIRST and the name gets what is left — fitting the
    // name to the full content width would run it straight under the numbers.
    char size[12];
    FilesFormat::fmtSize(size, sizeof(size), _fileSize);
    char info[40];
    snprintf(info, sizeof(info), "%s @%lu", size, (unsigned long)_off);

    char shown[NAME_CAP + 2];
    const int16_t nameW = (int16_t)(UI::contentW() - UI::textWidth(info, 1) - 8);
    FilesFormat::fitMiddle(shown, sizeof(shown), FilesFormat::baseName(_file), nameW, 1);

    g->setTextSize(1);
    g->setTextColor(Theme::ACCENT);
    g->setCursor(Theme::PAD, PATH_Y);
    g->print(shown);
    g->setTextColor(Theme::TEXT_DIM);
    UI::rightText(g, SCREEN_W - Theme::PAD, PATH_Y, info, 1);

    if (_bufLen == 0) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, _fileSize == 0 ? "empty file" : "unreadable",
                     VIEW_TOP + 24, 1);
    }

    char line[40];
    g->setTextSize(1);
    g->setTextColor(_hex ? Theme::TEXT_DIM : Theme::TEXT);
    for (uint8_t i = 0; i < _lines; i++) {
      if (_hex) {
        const size_t base = (size_t)i * HEX_COLS;
        const size_t n    = (_bufLen - base < HEX_COLS) ? _bufLen - base : HEX_COLS;
        FilesFormat::hexLine(line, sizeof(line), _off + (uint32_t)base, _buf + base, n);
      } else {
        FilesFormat::sanitize(line, sizeof(line), _buf + _lineStart[i], _lineLen[i]);
      }
      g->setCursor(Theme::PAD, _view.rectForSlot(i).y);
      g->print(line);
    }

    if (hasNextPage() || _offTop > 0) {
      UI::hint(g, "swipe sideways  -  up to close");
    } else {
      UI::hint(g, "swipe up to close");
    }
  }

  bool eventFile(const InputEvent &e) {
    if (e.type == EventType::SwipeUp) {
      openDir(_path);
      _rows.page = _listPage;
      _rows.clampPage();
      return true;
    }
    if (e.type == EventType::SwipeRight) { pageForward(); return true; }
    if (e.type == EventType::SwipeLeft)  { pageBack();    return true; }
    return false;
  }

  // Everything string- and byte-shaped lives in FilesFormat.h so it can be
  // compiled and tested on a host — see the note at the top of that file.
  // Qualified at every call, the same way UI:: and Vfs:: are.

  // ---- state --------------------------------------------------------------
  Screen   _screen = Screen::List;

  char     _path[PATH_CAP] = "/";
  Entry    _entries[MAX_ENTRIES];
  uint8_t  _count     = 0;
  bool     _truncated = false;

  UI::List  _rows;
  UI::Pager _pager;

  char     _file[PATH_CAP] = {0};
  uint32_t _fileSize = 0;
  bool     _hex      = false;

  UI::ListGeom _view{};
  uint8_t  _buf[BUF_BYTES];
  size_t   _bufLen   = 0;
  size_t   _consumed = 0;
  uint8_t  _lines    = 0;
  size_t   _lineStart[VIEW_ROWS];
  uint8_t  _lineLen[VIEW_ROWS];

  uint16_t _listPage = 0;   // directory page to restore when a file closes

  uint32_t _off = 0;
  uint32_t _offStack[OFF_STACK];
  uint8_t  _offTop = 0;
};
