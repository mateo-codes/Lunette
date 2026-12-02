#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// FilesFormat — the string and byte work behind the Files app.
//
// Separate from AppFiles.h, and free of Arduino, for the same reason UiGeom.h
// is separate from UI.h: every function here is pure, every one of them is
// fiddly, and none of them can be checked by looking at the watch. A page
// offset that advances by the wrong number of bytes does not draw wrong — it
// silently skips or repeats part of the file, which is invisible unless you
// already know what the file says. tools/test_files.cpp compiles this with a
// host compiler and checks the edges.
//
// Nothing here allocates. Every function writes into a caller-owned buffer and
// is told how big it is.
// ---------------------------------------------------------------------------
namespace FilesFormat {

  // Case-insensitive name ordering, written out rather than calling
  // strcasecmp: that lives in <strings.h> (POSIX, not ISO C), which Arduino.h
  // does not promise to have pulled in. Two lines beats a portability bet.
  inline int nameCmp(const char *a, const char *b) {
    for (;; a++, b++) {
      unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
      if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
      if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
      if (ca != cb) return (int)ca - (int)cb;
      if (ca == 0)  return 0;
    }
  }

  inline const char *baseName(const char *p) {
    if (!p) return "";
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
  }

  // "512 B", "1.5K", "2.3M". One decimal, computed in integers — there is no
  // reason to pull float formatting into a build for three digits.
  inline void fmtSize(char *dst, size_t n, uint32_t bytes) {
    if (!dst || n == 0) return;
    if (bytes < 1024u) {
      snprintf(dst, n, "%u B", (unsigned)bytes);
    } else if (bytes < 1024u * 1024u) {
      snprintf(dst, n, "%u.%uK", (unsigned)(bytes / 1024u),
               (unsigned)((bytes % 1024u) * 10u / 1024u));
    } else {
      snprintf(dst, n, "%u.%uM", (unsigned)(bytes / (1024u * 1024u)),
               (unsigned)((bytes / 1024u % 1024u) * 10u / 1024u));
    }
  }

  // "<dir>/<name>", or "/<name>" when dir is the root.
  //
  // Returns false when the result would not fit rather than handing back a
  // truncated path: snprintf would produce a path that still EXISTS often
  // enough to be dangerous — "/apps/verylongname/main.lua" cut short is
  // "/apps/verylongname/main.lu", but cut in the wrong place it is a real
  // directory, and the app would open something other than what was tapped.
  inline bool childPath(char *dst, size_t dstSize,
                        const char *dir, const char *name) {
    if (!dst || dstSize == 0) return false;
    dst[0] = 0;
    if (!dir || !name) return false;
    const bool root = (strcmp(dir, "/") == 0);
    int n = root ? snprintf(dst, dstSize, "/%s", name)
                 : snprintf(dst, dstSize, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= dstSize) { dst[0] = 0; return false; }
    return true;
  }

  // The containing directory. False at the root, which is what tells the app
  // to let swipe-up fall through to the system back action instead.
  inline bool parentPath(char *dst, size_t dstSize, const char *dir) {
    if (!dst || dstSize == 0 || !dir) return false;
    if (strcmp(dir, "/") == 0) return false;
    if (strlen(dir) >= dstSize) return false;

    strcpy(dst, dir);
    char *slash = strrchr(dst, '/');
    if (!slash) { dst[0] = 0; return false; }
    if (slash == dst) dst[1] = 0;     // "/apps" -> "/"
    else              *slash = 0;
    return true;
  }

  // Copy `n` bytes as printable text, substituting '.' for anything the 6x8
  // font has no glyph for. Printing a raw control byte draws whatever happens
  // to sit at that index in the font table.
  inline void sanitize(char *dst, size_t dstSize, const uint8_t *src, size_t n) {
    if (!dst || dstSize == 0) return;
    if (n > dstSize - 1) n = dstSize - 1;
    for (size_t i = 0; i < n; i++) {
      const uint8_t c = src[i];
      dst[i] = (c >= 32 && c <= 126) ? (char)c : '.';
    }
    dst[n] = 0;
  }

  // "0012F  41 42 43 ..." — address then up to `n` bytes.
  inline void hexLine(char *dst, size_t dstSize, uint32_t addr,
                      const uint8_t *src, size_t n) {
    if (!dst || dstSize == 0) return;
    int at = snprintf(dst, dstSize, "%05lX ", (unsigned long)addr);
    if (at < 0) { dst[0] = 0; return; }
    for (size_t i = 0; i < n; i++) {
      if ((size_t)at + 4 > dstSize) break;      // " XX" plus the NUL
      at += snprintf(dst + at, dstSize - (size_t)at, " %02X", src[i]);
    }
  }

  // Split `buf` into at most `maxRows` display lines of at most `cols`
  // characters, breaking at '\n'.
  //
  // RETURNS THE NUMBER OF BYTES CONSUMED, which is the whole point: a text
  // line ends at a newline or at `cols`, whichever comes first, so a page is
  // NOT a fixed number of bytes and the next page's offset cannot be derived
  // from the page number. The caller advances by exactly this, which is what
  // guarantees no byte of the file is skipped or shown twice.
  //
  // The newline itself is consumed but belongs to no line — it is a break, not
  // a character, and counting it into the line would leave a stray '.' at the
  // end of every row once sanitize() got to it.
  inline size_t layoutText(const uint8_t *buf, size_t len,
                           uint8_t maxRows, uint8_t cols,
                           size_t *starts, uint8_t *lens, uint8_t *nLines) {
    uint8_t rows = 0;
    size_t  i    = 0;
    if (!buf || !starts || !lens || !nLines || cols == 0) {
      if (nLines) *nLines = 0;
      return 0;
    }
    while (rows < maxRows && i < len) {
      const size_t start = i;
      uint8_t made = 0;
      while (i < len && made < cols && buf[i] != '\n') { i++; made++; }
      starts[rows] = start;
      lens[rows]   = made;
      rows++;
      if (i < len && buf[i] == '\n') i++;
    }
    *nLines = rows;
    return i;
  }

  // Fit `src` into `maxPx` pixels at text size `size`, cutting the MIDDLE.
  //
  // Tail truncation is the wrong call for filenames: "sprite_frame_01.spr" and
  // "sprite_frame_02.spr" both become "sprite_frame_0", and the two pieces
  // that tell files apart — the number and the extension — are exactly what
  // falls off the end.
  //
  // One '~' rather than three dots: the 6x8 font has no ellipsis glyph, and
  // three characters is a lot of budget when the row only fits twenty.
  inline void fitMiddle(char *dst, size_t dstSize, const char *src,
                        int16_t maxPx, uint8_t size) {
    if (!dst || dstSize == 0) return;
    dst[0] = 0;
    if (!src) return;
    // Two, not one: the short path below writes "~" plus its NUL, so a
    // one-byte buffer has to bail before reaching it.
    if (dstSize < 2) return;

    const int16_t chPx = (int16_t)(6 * (size ? size : 1));
    if (maxPx < chPx) return;                 // no room for even one character

    size_t maxCh = (size_t)(maxPx / chPx);
    if (maxCh > dstSize - 1) maxCh = dstSize - 1;

    const size_t len = strlen(src);
    if (len <= maxCh) { memcpy(dst, src, len); dst[len] = 0; return; }
    if (maxCh < 3)    { dst[0] = '~'; dst[1] = 0; return; }

    const size_t keep = maxCh - 1;            // one character for the '~'
    const size_t head = (keep + 1) / 2;
    const size_t tail = keep - head;
    memcpy(dst, src, head);
    dst[head] = '~';
    memcpy(dst + head + 1, src + len - tail, tail);
    dst[head + 1 + tail] = 0;
  }

} // namespace FilesFormat
