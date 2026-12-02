#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// ---------------------------------------------------------------------------
// DevLog — the dev server's console. What a script prints, and the errors that
// stop it, kept in a small ring the browser polls through GET /api/log.
//
// WHY IT EXISTS. Until this, print() and every Lua error went to Serial and
// nowhere else, so debugging an app edited from a phone meant a USB cable and
// a serial monitor — the very things the dev server is meant to make
// unnecessary. The error screen on the watch shows one truncated message; this
// shows the whole history of the run, next to the code.
//
// A COPY, NOT A REDIRECT. Everything written here still goes to Serial from the
// call site. Nothing that already logs changes behaviour.
//
// ARDUINO-FREE CORE. Ring is plain C++ and tools/test_devlog.cpp builds it
// with a host compiler, the same arrangement as WebPaths.h and ApCreds.h. The
// Arduino part at the bottom only allocates the buffer and formats lines.
//
// THE CURSOR. The ring counts every byte ever written (head). A reader keeps
// the cursor it was handed last time and asks for "everything since N". The
// watch keeps no per-client state at all, so two browser tabs, a reconnect or
// a page reload all just work. If N has already been overwritten — or is AHEAD
// of head, which is what an open page sees after the watch reboots — the read
// starts at the oldest byte still held, and `from != since` tells the caller
// that output was skipped.
//
// Comparisons are signed differences for the same reason as Net::elapsed:
// head is a free-running uint32 and wraps after 4 GB. Nobody will log 4 GB to a
// 4 KB ring, but the idiom costs nothing and is the one the codebase uses.
//
// SINGLE-THREADED. Every writer (LuaVm, ScriptApp, WebEdit) and the only
// reader (WebEdit's /api/log handler) run on the loop thread. A reader can
// therefore never see half a line. Anything that wants to log from another
// task needs a lock first.
// ---------------------------------------------------------------------------

namespace DevLog {

struct Ring {
  char     *buf  = nullptr;
  uint32_t  size = 0;
  uint32_t  head = 0;   // total bytes ever written (free-running, wraps)
  uint32_t  pos  = 0;   // next slot to write, 0..size-1
  uint32_t  held = 0;   // bytes currently readable, saturates at size

  // pos and held are kept separately rather than derived as head % size and
  // min(head, size): both of those break when head wraps past 2^32 unless
  // size happens to be a power of two. The host test pins that case.
  void attach(char *b, uint32_t n) { buf = b; size = n; head = pos = held = 0; }
  bool ready() const { return buf != nullptr && size > 0; }

  void write(const char *s, size_t n) {
    if (!ready() || !s) return;
    for (size_t i = 0; i < n; i++) {
      buf[pos] = s[i];
      pos = (pos + 1 == size) ? 0 : pos + 1;
      head++;
      if (held < size) held++;
    }
  }
  void write(const char *s) { if (s) write(s, strlen(s)); }

  // The oldest byte still held.
  uint32_t oldest() const { return head - held; }

  // Copies up to `cap` bytes starting at `since` (or at oldest(), if `since`
  // is no longer held or lies in the future) into dst. Not NUL-terminated —
  // the caller has the count. `from` is where the copy actually started; the
  // next cursor is from + the return value.
  size_t read(uint32_t since, char *dst, size_t cap, uint32_t &from) const {
    const uint32_t old = oldest();
    const bool isHeld = (int32_t)(since - old) >= 0 && (int32_t)(head - since) >= 0;
    from = isHeld ? since : old;
    if (!ready() || !dst) return 0;
    const uint32_t avail = head - from;          // <= held
    size_t n = avail;
    if (n > cap) n = cap;
    // Physical slot of `from`: `avail` bytes back from pos.
    uint32_t idx = (pos + size - avail) % size;
    for (size_t i = 0; i < n; i++) {
      dst[i] = buf[idx];
      idx = (idx + 1 == size) ? 0 : idx + 1;
    }
    return n;
  }
};

// One ring for the whole firmware. `inline` (not `static`) so every
// translation unit shares the same instance.
inline Ring &ring() {
  static Ring r;
  return r;
}

inline void write(const char *s, size_t n) { ring().write(s, n); }
inline void write(const char *s)           { ring().write(s); }

} // namespace DevLog

#if defined(ARDUINO)
#include <stdarg.h>
#include <stdio.h>
#include <esp_heap_caps.h>

namespace DevLog {

// PSRAM, because internal RAM is the heap WiFi and BLE share. Only called by
// WebEdit::begin(), so a WEB_EDIT 0 build never allocates it — and with no
// buffer, every write above is a single null check. That is what lets LuaVm.h
// call this unconditionally with no #if.
//
// Idempotent: a second begin() keeps the buffer and what is in it.
inline bool begin(uint32_t bytes) {
  if (ring().ready()) return true;
  char *b = (char *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!b) return false;
  ring().attach(b, bytes);
  return true;
}

// One formatted line (or part of one — no newline is added). Truncates past
// the stack buffer rather than allocating; a console line longer than that is
// unreadable anyway.
inline void printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
inline void printf(const char *fmt, ...) {
  if (!ring().ready()) return;
  char line[192];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n >= sizeof(line)) {
    n = sizeof(line) - 1;
    line[n - 1] = '\n';   // keep the line ending a truncated line would lose
  }
  ring().write(line, (size_t)n);
}

} // namespace DevLog
#endif
