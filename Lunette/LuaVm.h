#pragma once
#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <LittleFS.h>   // sprite.load — see l_spriteLoad for why NOT Vfs.h
#include "Config.h"
#include "Theme.h"
#include "UI.h"
#include "Display.h"
#include "App.h"        // SystemServices
#include "Clock.h"
#include "Battery.h"
#include "Imu.h"
#include "StepSampler.h"   // sys.steps — StepSnapshot
#include "Net.h"
#include "Bt.h"
#include "Ams.h"
#include "Ancs.h"
#include "Notifications.h"
#include "Alarms.h"
#include "AlarmSchedule.h"
#include "Buzzer.h"
#include "Settings.h"
#include "SoundPattern.h"
#include "DevLog.h"      // the dev server console; a no-op without WEB_EDIT

extern "C" {
#include "src/lua/lua.h"
#include "src/lua/lualib.h"
#include "src/lua/lauxlib.h"
}

// ---------------------------------------------------------------------------
// Lua.h — the sandbox third-party apps run inside.
//
// A compiled app can do anything the firmware can: write any GPIO, spin the
// loop forever, exhaust the heap. That is why the native app checklist has to
// be enforced by review. Everything here exists so that stops being true.
//
// THREE MECHANISMS, and they are the whole reason for choosing a VM:
//
//   1. TIME. A count hook fires every HOOK_EVERY instructions and kills the
//      call if it has overrun its millisecond budget. `while true do end` is
//      terminated, not tolerated. Authors cannot block the watch even if they
//      try, which takes the "never block" rule off their shoulders entirely.
//
//   2. MEMORY. A custom allocator refuses anything past a per-app cap and
//      reports it to Lua as a normal out-of-memory error. A leaky app hits its
//      own ceiling rather than the watch's.
//
//   3. REACH. Only base/table/string/math are opened, and the dangerous parts
//      of base are removed afterwards. There is no io, no os, no package, no
//      debug — so no filesystem, no sockets, no way to reach the firmware
//      except through the tables bound below.
//
// TWO SUBTLETIES WORTH KNOWING, because both are ways a sandbox leaks:
//
//   coroutine IS DELIBERATELY NOT OPENED. In Lua 5.4 hooks are per-thread and
//   a newly created coroutine does not inherit one. A script could therefore
//   put its infinite loop inside a coroutine and never be interrupted. Until
//   the hook is installed on every thread, coroutines stay out.
//
//   pcall CANNOT SWALLOW THE KILL. The hook raises an ordinary Lua error,
//   which a script could catch with pcall and then carry on looping. So once
//   the budget trips, the hook re-arms itself to fire on the very next
//   instruction and errors again — the script cannot make forward progress,
//   and control unwinds to our C-level lua_pcall no matter how many handlers
//   it wraps itself in.
//
// CHUNKS ARE LOADED AS TEXT ONLY ("t" mode). Lua's bytecode verifier does not
// exist; malformed precompiled chunks crash the VM outright. Accepting only
// source text closes that off, at the cost of parsing on every load.
// ---------------------------------------------------------------------------

namespace LuaVmDetail {

  // Fire the hook this often. Small enough that a tight loop is caught within
  // a fraction of a frame, large enough that the check itself is noise.
  static const int HOOK_EVERY = 1000;

  // What an app declared in app.json's "needs". Anything not granted reads as
  // nil from Lua rather than erroring, so an app written against a service it
  // forgot to declare degrades the same way it would on hardware that lacks
  // the chip — which is the behaviour authors already have to handle.
  enum Grant : uint16_t {
    G_CLOCK   = 1 << 0,
    G_BATTERY = 1 << 1,
    G_IMU     = 1 << 2,
    G_NET     = 1 << 3,
    G_ALARM   = 1 << 4,
    G_SOUND   = 1 << 5,
    G_MEDIA   = 1 << 6,
    // The most privacy-sensitive grant on the watch: every notification the
    // phone shows, message text included.
    G_NOTIFY  = 1 << 7,
    // The ninth grant, which is why `grants` is a uint16_t everywhere it is
    // stored (Ctx, open(), installBindings, ScriptApp). It was a uint8_t with
    // G_NOTIFY as the last free bit.
    G_STEPS   = 1 << 8,
  };

  // Context the C bindings read. Function-local statics rather than namespace
  // globals so this stays a header without depending on C++17 inline
  // variables — the Arduino core's standard level is not something to bet on.
  struct Ctx {
    Arduino_GFX          *gfx      = nullptr;
    Display              *display  = nullptr;
    Preferences          *store    = nullptr;
    const SystemServices *services = nullptr;
    uint16_t              grants   = 0;

    // Which app is running, so sprite.load can resolve a path inside that
    // app's own folder and nowhere else. A COPY, not a pointer to ScriptApp's
    // _id: release() zeroes that buffer, and while the VM is closed first
    // today, a 12-byte copy removes the ordering dependency entirely rather
    // than leaving it as something a future edit has to remember.
    //
    // Note this is NOT a capability. Every app gets it, the same way every app
    // gets `store` — it names the app to itself, it does not widen its reach.
    char                  appId[12] = {0};

    // Set by quit(), acted on by ScriptApp AFTER the Lua call returns. It
    // cannot be acted on immediately: leaving an app runs onExit(), which
    // closes the very lua_State currently executing the call that asked. The
    // flag is the whole reason quit() is safe to expose at all.
    bool                  quit     = false;

    // Retained hit-testing. Widgets given an id record their rect here during
    // render(); ui.tapped(id) reads it back during on_event(). See UI.h for why
    // it is double-buffered and why it is a fixed array.
    UI::HitRegistry       hits;

    // The point of the event currently being delivered, so ui.tapped(id) needs
    // no coordinates of its own. Valid only for the duration of one on_event()
    // call — hasEvent is false everywhere else, which is what makes a stray
    // ui.tapped() from render() or update() return false instead of answering
    // against whatever coordinates happened to be left in these two fields.
    bool                  hasEvent = false;
    int16_t               evX      = 0;
    int16_t               evY      = 0;
  };
  inline Ctx &ctx() { static Ctx c; return c; }

  struct Budget {
    uint32_t startMs = 0;
    uint32_t limitMs = 50;
    bool     tripped = false;

    // Milliseconds forgiven so far in this call for BLOCKING FILESYSTEM I/O
    // (sprite.load). See creditIo() below for why this exists and why it is
    // capped rather than unlimited.
    uint32_t credited = 0;
  };
  inline Budget &budget() { static Budget b; return b; }

  // Most of one full-screen asset's worth of read time, forgiven per call.
  // Chosen to be generous for the legitimate case (load your frames once in
  // on_enter) and far too small for the pathological one (re-read a file every
  // frame), so the second still trips the budget and gets killed.
  static const uint32_t IO_CREDIT_MAX_MS = 1500;

  // The time budget exists to catch a script that will not yield — a runaway
  // loop, not a legitimate call into firmware that happens to block. A 134KB
  // read off LittleFS can take longer than on_enter's entire 100ms allowance,
  // and charging that to the script would mean the sandbox kills an app for
  // doing exactly what the docs tell it to do.
  //
  // So I/O time is forgiven by pushing the budget's start forward. NOT by
  // raising limitMs: the limit is the caller's contract for how long the main
  // loop may be held, and quietly rewriting it would hide the cost from the
  // one place that gets to decide it.
  //
  // The forgiveness is CAPPED, and that cap is the load-bearing part. The
  // count hook cannot fire inside a C function, so a blocking read is
  // uninterruptible once started; an app calling sprite.load in a loop could
  // otherwise stall the watch indefinitely, one forgiven read at a time —
  // a way around the "you cannot block the watch" guarantee that mechanism 1
  // in this file's header promises. Past the cap, I/O counts against the
  // script like any other work and the ordinary kill applies.
  inline void creditIo(uint32_t elapsedMs) {
    Budget &b = budget();
    if (b.credited >= IO_CREDIT_MAX_MS) return;
    uint32_t room = IO_CREDIT_MAX_MS - b.credited;
    uint32_t give = elapsedMs < room ? elapsedMs : room;
    b.startMs  += give;
    b.credited += give;
  }

  struct Alloc {
    size_t used = 0;
    size_t peak = 0;
    size_t cap  = 0;
  };

  // Lua's allocator contract: nsize == 0 means free. When ptr is NULL, osize
  // is a type tag rather than a size, which is why it is only subtracted when
  // ptr is non-NULL — getting that backwards makes `used` drift until the cap
  // trips on a healthy app.
  inline void *allocFn(void *ud, void *ptr, size_t osize, size_t nsize) {
    Alloc *a = (Alloc *)ud;

    if (nsize == 0) {
      if (ptr) { a->used -= osize; free(ptr); }
      return nullptr;
    }

    size_t next = a->used - (ptr ? osize : 0) + nsize;
    if (next > a->cap) return nullptr;   // Lua turns NULL into a clean OOM error

    // PSRAM first — there are 8MB of it and only ~240KB of internal heap, and
    // internal is what WiFi and BLE compete for. Falls back rather than failing
    // outright, since small allocations are fine either way.
    void *np = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM);
    if (!np) np = realloc(ptr, nsize);
    if (!np) return nullptr;

    a->used = next;
    if (a->used > a->peak) a->peak = a->used;
    return np;
  }

  inline void hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    Budget &b = budget();
    if (b.tripped || (millis() - b.startMs) > b.limitMs) {
      b.tripped = true;
      lua_sethook(L, hook, LUA_MASKCOUNT, 1);   // see the pcall note above
      // %d, not %u. luaL_error formats through lua_pushfstring, which is NOT
      // printf: it understands only %s %d %c %f %p %I %U %%, and anything else
      // raises "invalid option ... to 'lua_pushfstring'". That replaces the
      // message you meant to send with one about your own format string —
      // which is exactly what the first Spin test reported.
      luaL_error(L, "script exceeded its %dms time budget", (int)b.limitMs);
    }
  }

  // ---- helpers -----------------------------------------------------------

  inline void pushRect(lua_State *L, const UI::Rect &r) {
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, r.x); lua_setfield(L, -2, "x");
    lua_pushinteger(L, r.y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, r.w); lua_setfield(L, -2, "w");
    lua_pushinteger(L, r.h); lua_setfield(L, -2, "h");
  }

  inline UI::Rect checkRect(lua_State *L, int idx) {
    UI::Rect r{0, 0, 0, 0};
    luaL_checktype(L, idx, LUA_TTABLE);
    lua_getfield(L, idx, "x"); r.x = (int16_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, idx, "y"); r.y = (int16_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, idx, "w"); r.w = (int16_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, idx, "h"); r.h = (int16_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    return r;
  }

  // ---- list specs ---------------------------------------------------------
  // A Lua list is a PLAIN TABLE, not an object. `ui.list{top=, pitch=}` fills
  // in the defaults and hands one back; the script keeps it and mutates
  // `count` and `page` as ordinary fields.
  //
  // Nothing about it is held on this side. The alternative — a C-side list
  // keyed by id, the way HitRegistry keys widgets — would need its own reset
  // on VM close and its own answer for an id that stops being drawn, and buys
  // nothing a Lua table does not already do. The page index has to live
  // somewhere that survives a frame, and a field in the script's own table is
  // the cheapest such place that already exists.
  //
  // PAGES AND ROWS ARE 1-BASED on this side. `files[i]` is the whole point of
  // the index, and Lua tables start at 1; the conversion happens here so no
  // script ever writes `i + 1`.
  inline UI::List checkList(lua_State *L, int idx) {
    UI::List l;
    if (!lua_isnoneornil(L, idx)) luaL_checktype(L, idx, LUA_TTABLE);

    auto field = [&](const char *k, lua_Integer def) -> lua_Integer {
      if (lua_isnoneornil(L, idx)) return def;
      lua_getfield(L, idx, k);
      lua_Integer v = luaL_optinteger(L, -1, def);
      lua_pop(L, 1);
      return v;
    };

    auto flag = [&](const char *k) -> bool {
      if (lua_isnoneornil(L, idx)) return false;
      lua_getfield(L, idx, k);
      bool v = lua_toboolean(L, -1);
      lua_pop(L, 1);
      return v;
    };

    l.geom.x      = (int16_t)field("x",      Theme::PAD);
    l.geom.w      = (int16_t)field("w",      UI::contentW());
    l.geom.top    = (int16_t)field("top",    0);

    // `pager = true` says the script will draw one, so the default bottom
    // reserves the strip for it. Without this, `ui.list{top=, pitch=}` followed
    // by `ui.pager(list)` puts the arrows exactly on the hint line — the
    // pager defaults to sitting just below the list, and the list defaulted
    // to ending just above the hint, leaving nothing in between.
    //
    // Not screen.h either way: almost every script draws ui.hint(), and a
    // list running under it is the other half of what this default prevents.
    // An explicit `bottom` always wins; pass `bottom = screen.h` deliberately
    // if you draw neither.
    const bool wantsPager = flag("pager");
    l.geom.bottom = (int16_t)field(
        "bottom", UI::HINT_Y - 4 - (wantsPager ? (UI::PAGER_H + 4) : 0));

    l.geom.pitch  = (int16_t)field("pitch",  0);
    l.geom.gap    = (int16_t)field("gap",    8);
    l.wantsPager  = wantsPager;

    lua_Integer n = field("count", 0);
    if (n < 0)     n = 0;
    if (n > 65535) n = 65535;
    l.geom.count = (uint16_t)n;

    lua_Integer pg = field("page", 1) - 1;     // 1-based in Lua
    if (pg < 0)     pg = 0;
    if (pg > 65535) pg = 65535;
    l.page = (uint16_t)pg;
    l.clampPage();
    return l;
  }

  // Hit-registry ids for a pager's two arrows.
  //
  // Derived from the list's own anchors so two lists on one screen do not
  // share them, and prefixed with a control character so they cannot collide
  // with an id a script wrote as a normal string.
  inline uint32_t pagerId(const UI::List &l, bool next) {
    uint32_t h = UI::HitRegistry::hashId(next ? "\1next" : "\1prev");
    h ^= (uint32_t)(uint16_t)l.geom.top;   h *= 16777619u;
    h ^= (uint32_t)(uint16_t)l.geom.pitch; h *= 16777619u;
    return h;
  }

  // Optional trailing id on a widget call. Absent (or nil) means the app is
  // using the old explicit-rect style, so nothing is recorded and the call
  // behaves exactly as it did before — which is what keeps every already-
  // published app working untouched.
  //
  // The id is hashed immediately and the string is not retained; see
  // UI::HitRegistry::hashId for why.
  inline void registerId(lua_State *L, int idx, const UI::Rect &r) {
    const char *id = luaL_optstring(L, idx, nullptr);
    if (!id || !id[0]) return;
    ctx().hits.add(UI::HitRegistry::hashId(id), r);
  }

  // ---- gfx ---------------------------------------------------------------

  inline int l_clear(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->fillScreen((uint16_t)luaL_optinteger(L, 1, Theme::BG));
    return 0;
  }
  inline int l_text(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    const char *s = luaL_checkstring(L, 1);
    g->setTextSize((uint8_t)luaL_optinteger(L, 4, 1));
    g->setTextColor((uint16_t)luaL_optinteger(L, 5, Theme::TEXT));
    g->setCursor((int16_t)luaL_checkinteger(L, 2), (int16_t)luaL_checkinteger(L, 3));
    g->print(s);
    return 0;
  }
  inline int l_fillRect(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->fillRect((int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
                (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
                (uint16_t)luaL_optinteger(L, 5, Theme::TEXT));
    return 0;
  }
  inline int l_fillRoundRect(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->fillRoundRect((int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
                     (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
                     (int16_t)luaL_optinteger(L, 5, 4),
                     (uint16_t)luaL_optinteger(L, 6, Theme::TEXT));
    return 0;
  }
  inline int l_rect(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->drawRect((int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
                (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
                (uint16_t)luaL_optinteger(L, 5, Theme::TEXT));
    return 0;
  }
  inline int l_circle(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    int16_t x = (int16_t)luaL_checkinteger(L, 1), y = (int16_t)luaL_checkinteger(L, 2);
    int16_t r = (int16_t)luaL_checkinteger(L, 3);
    uint16_t c = (uint16_t)luaL_optinteger(L, 4, Theme::TEXT);
    if (lua_toboolean(L, 5)) g->fillCircle(x, y, r, c); else g->drawCircle(x, y, r, c);
    return 0;
  }
  inline int l_line(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->drawLine((int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
                (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
                (uint16_t)luaL_optinteger(L, 5, Theme::TEXT));
    return 0;
  }
  // Three points and a colour. The panel has no rotated-blit primitive, so a
  // triangle is the only way a script draws a play arrow or a mute cone
  // without walking scanlines in Lua and spending its whole render budget on
  // six glyphs.
  inline int l_fillTriangle(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->fillTriangle((int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
                    (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
                    (int16_t)luaL_checkinteger(L, 5), (int16_t)luaL_checkinteger(L, 6),
                    (uint16_t)luaL_optinteger(L, 7, Theme::TEXT));
    return 0;
  }

  // Reserved chroma-key: pure magenta. Not in Theme's palette and unlikely to
  // appear in real art, so png_to_sprite.py can safely repaint any
  // fully-transparent source pixel to this value and the binding can treat it
  // as "skip" by default without every app having to pass its own color.
  static const uint16_t SPRITE_TRANSPARENT = 0xF81F;

  // data is a raw RGB565 byte string (already base64-decoded — see
  // l_spriteDecode), NATIVE (little-endian on ESP32) uint16_t pairs, row-major,
  // exactly w*h*2 bytes. This matters: Arduino_GFX::draw16bitRGBBitmap[...]
  // reads the buffer as `uint16_t *bitmap` and indexes it directly
  // (bitmap[offset++]) rather than assembling bytes itself, so the encoding
  // has to already match the CPU's native word order. There is a SEPARATE
  // "Be" (big-endian) family of draw calls for wire-order bytes, but it does
  // not take a transparent-color argument at all — using it would mean losing
  // chroma-key transparency, not just swapping a function name. So the
  // pipeline (png_to_sprite.py, l_spriteDecode) packs little-endian on
  // purpose, matching this call, not the more "obvious" big-endian choice.
  //
  // Length checked against the string's actual length before blitting: a
  // short buffer here would otherwise read past the Lua string into unrelated
  // memory.
  inline int l_sprite(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    size_t len;
    const char *data = luaL_checklstring(L, 1, &len);
    int16_t x = (int16_t)luaL_checkinteger(L, 2);
    int16_t y = (int16_t)luaL_checkinteger(L, 3);
    int16_t w = (int16_t)luaL_checkinteger(L, 4);
    int16_t h = (int16_t)luaL_checkinteger(L, 5);
    if (w <= 0 || h <= 0) return luaL_error(L, "gfx.sprite: w and h must be positive");

    size_t need = (size_t)w * (size_t)h * 2;
    if (len < need) {
      return luaL_error(L, "gfx.sprite: data is %d bytes, need %d for %dx%d",
                         (int)len, (int)need, w, h);
    }

    // Boolean false at arg 6 means "opaque, no transparency" (rare — a sprite
    // that intentionally covers everything under it, e.g. a full-tile
    // background swap). Anything else, including omitted, uses the reserved
    // chroma-key so the common case ("sprite over whatever's already drawn")
    // needs no extra argument.
    //
    // Arg order below matches Arduino_GFX's actual declaration —
    // (x, y, bitmap, transparent_color, w, h) — NOT (x, y, bitmap, w, h,
    // color) as it would be easy to assume by analogy with the other gfx.*
    // calls in this file, all of which take color last. Getting this wrong
    // once already produced a sprite that silently drew nothing, because the
    // library read this call's `w` as its `transparent_color` and this call's
    // `trans` as its `h`.
    if (lua_isboolean(L, 6) && !lua_toboolean(L, 6)) {
      g->draw16bitRGBBitmap(x, y, (uint16_t *)data, w, h);
    } else {
      uint16_t trans = (uint16_t)luaL_optinteger(L, 6, SPRITE_TRANSPARENT);
      g->draw16bitRGBBitmapWithTranColor(x, y, (uint16_t *)data, trans, w, h);
    }
    return 0;
  }

  // ---- sprite --------------------------------------------------------------
  // Sprite bytes live in main.lua as base64 text (png_to_sprite.py's output),
  // not raw bytes: Lua source has to be text, and raw RGB565 bytes routed
  // through a Lua string literal would mean escaping most of them as \ddd,
  // ~3-4x bigger on disk than the base64 form (~1.33x) that gets decoded here.
  //
  // Decoding in C rather than shipping a pure-Lua decoder as boilerplate in
  // every app keeps two things off the per-app budget: source-text bytes
  // (STORE_MAX_SCRIPT) that would otherwise go to decoder logic instead of
  // sprite data, and interpreter cycles inside the render/update time budget.

  inline int8_t b64Val(uint8_t c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;   // '=' padding or invalid — both just stop decoding that group
  }

  inline int l_spriteDecode(lua_State *L) {
    size_t inLen;
    const char *in = luaL_checklstring(L, 1, &inLen);

    // Upper bound on decoded size; luaL_Buffer grows in Lua's own allocator,
    // which is exactly the one the memory cap already watches, so an
    // oversized string here fails as an ordinary out-of-memory error rather
    // than needing its own check.
    luaL_Buffer b;
    luaL_buffinit(L, &b);

    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < inLen; i++) {
      int8_t v = b64Val((uint8_t)in[i]);
      if (v < 0) continue;   // skip '=' and any whitespace/newlines
      acc = (acc << 6) | (uint32_t)v;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        luaL_addchar(&b, (char)((acc >> bits) & 0xFF));
      }
    }

    luaL_pushresult(&b);
    return 1;
  }

  // ---- sprite.load — sidecar asset files -----------------------------------
  //
  // WHY THIS EXISTS ALONGSIDE decode()
  // An inline base64 sprite costs SOURCE TEXT: a 240x280 frame is 134,400 raw
  // bytes and ~179KB once base64'd into main.lua, all of it charged against
  // STORE_MAX_SCRIPT. A few frames of full-screen animation exhaust the script
  // cap long before the app comes near its runtime memory cap. A sidecar file
  // is raw RGB565 on the filesystem: no base64 expansion, and main.lua goes
  // back to bounding your LOGIC rather than your art.
  //
  // decode() is not deprecated by this. An icon-scale sprite is still simplest
  // as a literal in the one file that is already being downloaded — this is
  // headroom for asset-heavy apps, not a migration.
  //
  // THE FILE FORMAT carries its own dimensions:
  //   0..3  magic "SPR1"
  //   4..5  width  (uint16, little-endian)
  //   6..7  height (uint16, little-endian)
  //   8..   width * height * 2 bytes of RGB565, row-major, LITTLE-ENDIAN
  //         (same packing decode() produces — see the l_sprite comment for why
  //         native word order and not the more obvious network order)
  //
  // The roadmap sketched this as headerless raw bytes. It grew an 8-byte
  // header because without one the width and height live as hand-typed numbers
  // in main.lua, free to drift from the file they describe. gfx.sprite's length
  // check catches a SHORT buffer loudly, but 240x280 typed where 280x240 was
  // meant passes that check and draws garbage — the failure it cannot catch is
  // exactly the one a header makes impossible. Eight bytes is a cheap price for
  // deleting a whole class of silent bug.
  //
  // WHY THIS READS LittleFS DIRECTLY AND NOT Vfs::readAll
  // readAll returns an Arduino String, which lives on the INTERNAL heap — the
  // ~240KB that WiFi and BLE compete for. A 134KB frame there is a serious
  // regression in the exact resource the rest of this file is careful with.
  // Reading into a luaL_Buffer puts the bytes in the app's own PSRAM-first,
  // MEM_CAP-counted allocator instead, so an oversized asset fails as an
  // ordinary out-of-memory error against the app's ceiling — the same way a
  // too-large decode() already does, and without touching the radios' heap.
  //
  // SANDBOXING: `name` is a FLAT filename, resolved inside this app's own
  // assets folder. It is not a path. '/' is not in the accepted character set,
  // so there is no traversal to filter for and no ".." special case to get
  // wrong — an app cannot name another app's files, its own main.lua, or
  // anything outside /apps/<id>/assets/, because no accepted string can
  // express those. Same posture as `store`: the app reaches its own things and
  // has no vocabulary for anyone else's.
  //
  // Returns data, w, h — or nil, message. Nil rather than an error because a
  // missing asset is a condition an app can reasonably handle (fall back to a
  // placeholder, skip an animation) and killing it outright would remove that
  // choice. A CORRUPT asset returns nil too: there is nothing an app could do
  // differently, but the message is what makes the difference between "my
  // sprite is invisible" and a one-line diagnosis.
  inline int spriteLoadFail(lua_State *L, const char *why) {
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
  }

  inline bool assetNameOk(const char *s, size_t n) {
    if (n == 0 || n > ASSET_NAME_MAX) return false;
    // A leading dot would admit "." and ".." — rejected here as well as by the
    // charset, since '.' itself has to stay legal for the extension.
    if (s[0] == '.') return false;
    for (size_t i = 0; i < n; i++) {
      char c = s[i];
      bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '-' || c == '.';
      if (!ok) return false;
    }
    return true;
  }

  inline int l_spriteLoad(lua_State *L) {
    size_t nameLen;
    const char *name = luaL_checklstring(L, 1, &nameLen);

    if (!assetNameOk(name, nameLen)) {
      return spriteLoadFail(L, "sprite.load: bad asset name (a-z 0-9 . _ - only, "
                               "no slashes, max 15 chars)");
    }
    if (!ctx().appId[0]) return spriteLoadFail(L, "sprite.load: no app context");

    char path[48];
    snprintf(path, sizeof(path), "/apps/%s/assets/%s", ctx().appId, name);

    const uint32_t t0 = millis();

    File f = LittleFS.open(path, "r");
    if (!f || f.isDirectory()) {
      if (f) f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: no such asset");
    }

    const size_t total = (size_t)f.size();

    // Checked against the ceiling BEFORE reading, from the file's own size —
    // which is the whole reason the cap is per-file rather than per-load. An
    // oversized asset costs one open() and no allocation at all.
    if (total > (size_t)ASSET_MAX_BYTES) {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: asset exceeds ASSET_MAX_BYTES");
    }
    if (total < 8) {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: not a .spr file (too short)");
    }

    uint8_t hdr[8];
    if (f.read(hdr, 8) != 8) {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: header read failed");
    }
    if (hdr[0] != 'S' || hdr[1] != 'P' || hdr[2] != 'R' || hdr[3] != '1') {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: not a .spr file (bad magic)");
    }

    const uint16_t w = (uint16_t)(hdr[4] | (hdr[5] << 8));
    const uint16_t h = (uint16_t)(hdr[6] | (hdr[7] << 8));
    const size_t   payload = total - 8;

    if (w == 0 || h == 0) {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: zero-sized sprite");
    }

    // The header says one thing and the file length says another only if the
    // file was truncated or hand-edited. Caught here rather than left for
    // gfx.sprite, so the message names the file's problem instead of the
    // draw call's symptom.
    if (payload != (size_t)w * (size_t)h * 2) {
      f.close();
      creditIo(millis() - t0);
      return spriteLoadFail(L, "sprite.load: size does not match header w/h");
    }

    // ONE allocation of exactly the right size, not luaL_addchar in a loop:
    // luaL_Buffer grows by doubling, so filling a 134KB sprite a byte at a time
    // would transiently hold ~256KB and could trip MEM_CAP on an app that
    // comfortably fits its assets. prepbuffsize asks for the final size up
    // front, so the peak is the payload and nothing more.
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    char *dst = luaL_prepbuffsize(&b, payload);   // raises a clean OOM if capped

    size_t got = 0;
    while (got < payload) {
      int n = f.read((uint8_t *)dst + got, payload - got);
      if (n <= 0) break;      // short read — the length check below reports it
      got += (size_t)n;
    }
    f.close();

    // Filesystem time is not the script's fault; see creditIo().
    creditIo(millis() - t0);

    if (got != payload) {
      // The buffer is abandoned unfinished. That is safe: luaL_Buffer's storage
      // is a value on the Lua stack, so it is collected normally rather than
      // leaked, and nothing has been pushed as a result yet.
      return spriteLoadFail(L, "sprite.load: short read");
    }

    luaL_addsize(&b, payload);
    luaL_pushresult(&b);
    lua_pushinteger(L, (lua_Integer)w);
    lua_pushinteger(L, (lua_Integer)h);
    return 3;
  }

  // ---- ui ----------------------------------------------------------------

  inline int l_header(lua_State *L) {
    if (ctx().gfx) UI::header(ctx().gfx, luaL_checkstring(L, 1));
    return 0;
  }
  inline int l_hint(lua_State *L) {
    if (ctx().gfx) UI::hint(ctx().gfx, luaL_checkstring(L, 1));
    return 0;
  }
  inline int l_centerText(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    const char *s = luaL_checkstring(L, 1);
    int16_t y     = (int16_t)luaL_checkinteger(L, 2);
    uint8_t size  = (uint8_t)luaL_optinteger(L, 3, 1);
    g->setTextColor((uint16_t)luaL_optinteger(L, 4, Theme::TEXT));
    UI::centerText(g, s, y, size);
    return 0;
  }
  inline int l_rightText(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    g->setTextColor((uint16_t)luaL_optinteger(L, 5, Theme::TEXT));
    UI::rightText(g, (int16_t)luaL_checkinteger(L, 2), (int16_t)luaL_checkinteger(L, 3),
                  luaL_checkstring(L, 1), (uint8_t)luaL_optinteger(L, 4, 1));
    return 0;
  }
  // ui.text_in(rect, s, size?, align?, inset?, color?) — text placed inside a
  // rect, vertically centred, horizontally per `align`.
  //
  // The rect comes first here, unlike center_text/right_text which lead with
  // the string, because the useful thing to pass is what ui.card just
  // returned: `local row = ui.card(...)` then `ui.text_in(row, name, ...)`.
  // Reading "in this box, put this text" in that order is worth the
  // inconsistency with the two older text calls.
  //
  // `align` is a string rather than a number so a script says what it means,
  // and luaL_checkoption rejects anything that isn't one of the three —
  // a misspelled alignment is an error, not a silent fallback to centred.
  inline int l_textIn(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    UI::Rect r = checkRect(L, 1);
    const char *s = luaL_checkstring(L, 2);
    uint8_t size  = (uint8_t)luaL_optinteger(L, 3, 1);

    static const char *const ALIGNS[] = {"center", "left", "right", nullptr};
    int a = luaL_checkoption(L, 4, "center", ALIGNS);

    int16_t inset = (int16_t)luaL_optinteger(L, 5, 0);
    g->setTextColor((uint16_t)luaL_optinteger(L, 6, Theme::TEXT));

    UI::textIn(g, r, s, size,
               (a == 1) ? UI::Align::Left
             : (a == 2) ? UI::Align::Right
                        : UI::Align::Center,
               inset);
    return 0;
  }

  // The id goes LAST, after size — not at argument 7 where it is tempting to
  // put it, because 7 is already the text size. Sniffing the type of one
  // argument to decide which parameter it is would make ui.button('...', 2)
  // and ui.button('...', '2') mean different things, and the failure would be
  // silent. An extra positional slot is duller and always reads the same way.
  inline int l_button(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) { lua_pushnil(L); return 1; }
    UI::Rect r = UI::button(g,
      (int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
      (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
      luaL_checkstring(L, 5), lua_toboolean(L, 6),
      (uint8_t)luaL_optinteger(L, 7, 1));
    registerId(L, 8, r);
    pushRect(L, r);
    return 1;
  }
  // Two shapes:
  //   ui.card(rect, color?, id?)
  //   ui.card(x, y, w, h, color?, id?)
  //
  // This is the one place the "never sniff an argument's type" rule in
  // l_button does not apply, and the difference is that a table is never a
  // coordinate: there is no value that could plausibly be either, so no call
  // can be read two ways. The rect form exists because ui.rows hands you one
  // per row, and without it every list body would open with
  // `ui.card(row.x, row.y, row.w, row.h)` — unpacking a rect the system just
  // built, which is exactly what the Rect overloads on the native side exist
  // to avoid.
  inline int l_card(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) { lua_pushnil(L); return 1; }

    if (lua_istable(L, 1)) {
      UI::Rect r = UI::card(g, checkRect(L, 1),
        (uint16_t)luaL_optinteger(L, 2, Theme::SURFACE));
      registerId(L, 3, r);
      pushRect(L, r);
      return 1;
    }

    UI::Rect r = UI::card(g,
      (int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
      (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
      (uint16_t)luaL_optinteger(L, 5, Theme::SURFACE));
    registerId(L, 6, r);
    pushRect(L, r);
    return 1;
  }
  inline int l_progressBar(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    UI::progressBar(g,
      (int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
      (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
      (float)luaL_checknumber(L, 5),
      (uint16_t)luaL_optinteger(L, 6, Theme::ACCENT),
      (uint16_t)luaL_optinteger(L, 7, Theme::SURFACE),
      lua_toboolean(L, 8));
    return 0;
  }
  inline int l_toggle(lua_State *L) {
    if (!ctx().gfx) return 0;
    int16_t x = (int16_t)luaL_checkinteger(L, 1);
    int16_t y = (int16_t)luaL_checkinteger(L, 2);
    UI::toggleSwitch(ctx().gfx, x, y, lua_toboolean(L, 3));
    // A toggle is a tap target but draws no rect of its own to return, so the
    // registered one is reconstructed from the size it was actually drawn at.
    registerId(L, 4, UI::Rect{x, y, UI::TOGGLE_W, UI::TOGGLE_H});
    return 0;
  }
  inline int l_hit(lua_State *L) {
    UI::Rect r = checkRect(L, 3);
    lua_pushboolean(L, UI::hit((int16_t)luaL_checkinteger(L, 1),
                               (int16_t)luaL_checkinteger(L, 2), r,
                               (int16_t)luaL_optinteger(L, 4, 0)));
    return 1;
  }

  // ui.tapped(id, slop?) — did the event being delivered land on the widget
  // drawn under `id` last frame?
  //
  // This is the whole point of the id: no rect to declare, store or resync,
  // and no coordinates to pass, because the only event that could be asking is
  // the one currently in flight. Everything it needs — the point, and where
  // things were drawn — is already held by the system.
  //
  // Returns false rather than erroring for an id that was never drawn. A
  // conditionally-skipped widget is ordinary (a Pause button that only exists
  // while running), and "it isn't on screen, so you didn't tap it" is the
  // right answer for that. The cost is that a TYPO in an id also reads as
  // false, which is a real trade — it buys apps the ability to draw a
  // different set of widgets each frame without bookkeeping.
  //
  // Timing is unchanged from the explicit-rect style: a widget is tappable
  // only after a frame has fully drawn it, because that is the frame that
  // registered its rect. Same rule as before, different holder of the rect.
  inline int l_tapped(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    Ctx &c = ctx();
    if (!c.hasEvent) { lua_pushboolean(L, 0); return 1; }
    const UI::Rect *r = c.hits.find(UI::HitRegistry::hashId(id));
    if (!r) { lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, UI::hit(c.evX, c.evY, *r,
                               (int16_t)luaL_optinteger(L, 2, 0)));
    return 1;
  }

  // Width in pixels of a string at a given text size. Without this, centring
  // anything the app builds at runtime means hardcoding 6*size per character —
  // which is right today and silently wrong the moment the font changes.
  inline int l_textWidth(lua_State *L) {
    lua_pushinteger(L, UI::textWidth(luaL_checkstring(L, 1),
                                     (uint8_t)luaL_optinteger(L, 2, 1)));
    return 1;
  }

  inline int l_panel(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    UI::outlinedPanel(g,
      (int16_t)luaL_checkinteger(L, 1), (int16_t)luaL_checkinteger(L, 2),
      (int16_t)luaL_checkinteger(L, 3), (int16_t)luaL_checkinteger(L, 4),
      (uint16_t)luaL_optinteger(L, 5, Theme::BG),
      (uint16_t)luaL_optinteger(L, 6, Theme::SURFACE),
      (int16_t)luaL_optinteger(L, 7, 12));
    return 0;
  }

  // ---- lists --------------------------------------------------------------

  // ui.list{top=, pitch=, gap=, bottom=, x=, w=, count=, page=} -> table
  //
  // Returns a NEW table with every field resolved, so what the script holds is
  // plain numbers it can read and edit. Everything is optional; `top` and
  // `pitch` are the two you always want to pass.
  inline int l_list(lua_State *L) {
    UI::List l = checkList(L, 1);
    lua_createtable(L, 0, 9);
    auto set = [&](const char *k, lua_Integer v) {
      lua_pushinteger(L, v); lua_setfield(L, -2, k);
    };
    set("x",      l.geom.x);
    set("w",      l.geom.w);
    set("top",    l.geom.top);
    set("bottom", l.geom.bottom);
    set("pitch",  l.geom.pitch);
    set("gap",    l.geom.gap);
    set("count",  l.geom.count);
    set("page",   l.page + 1);
    // Written back so the table says what it is. `bottom` is already concrete
    // by now, so nothing downstream depends on this — it is there so a script
    // that prints its list can see the choice, and so checkList on the
    // returned table produces the same list it was handed.
    lua_pushboolean(L, l.wantsPager); lua_setfield(L, -2, "pager");
    return 1;
  }

  // The iterator behind ui.rows. Upvalues 1..7 are x, w, top, pitch, gap,
  // first and last — a SNAPSHOT taken when the loop started, so a script that
  // edits list.count mid-loop cannot walk off the end of what it is drawing.
  //
  // Lua's generic for feeds the previous first result back as the control
  // variable. That result is the 1-based absolute index, and the next 0-based
  // index is exactly that number, which is why this reads as `next0 = control`
  // with no adjustment: ui.rows seeds the control with `first` to start.
  inline int l_rowsIter(lua_State *L) {
    const lua_Integer next0 = lua_tointeger(L, 2);
    const lua_Integer last  = lua_tointeger(L, lua_upvalueindex(7));
    if (next0 >= last) { lua_pushnil(L); return 1; }

    const int16_t x     = (int16_t)lua_tointeger(L, lua_upvalueindex(1));
    const int16_t w     = (int16_t)lua_tointeger(L, lua_upvalueindex(2));
    const int16_t top   = (int16_t)lua_tointeger(L, lua_upvalueindex(3));
    const int16_t pitch = (int16_t)lua_tointeger(L, lua_upvalueindex(4));
    const int16_t gap   = (int16_t)lua_tointeger(L, lua_upvalueindex(5));
    const lua_Integer first = lua_tointeger(L, lua_upvalueindex(6));

    UI::ListGeom geom{x, w, top, 0, pitch, gap, 0};
    UI::Rect r = geom.rectForSlot((uint16_t)(next0 - first));

    lua_pushinteger(L, next0 + 1);   // 1-based index, and the next control
    pushRect(L, r);
    return 2;
  }

  // ui.rows(list) -> for i, rect in ...
  //
  // Also CLAMPS list.page to the current count and writes it back. A list that
  // shrank since the last frame would otherwise keep a page number pointing
  // past its own end, and the script's "n/N" would say something the rows on
  // screen disagree with. The native side gets this from List::setCount(); a
  // Lua script sets `count` as a bare field, so the clamp has to happen at the
  // first point that reads it.
  inline int l_rows(lua_State *L) {
    UI::List l = checkList(L, 1);
    if (lua_istable(L, 1)) {
      lua_pushinteger(L, l.page + 1);
      lua_setfield(L, 1, "page");
    }

    lua_pushinteger(L, l.geom.x);
    lua_pushinteger(L, l.geom.w);
    lua_pushinteger(L, l.geom.top);
    lua_pushinteger(L, l.geom.pitch);
    lua_pushinteger(L, l.geom.gap);
    lua_pushinteger(L, (lua_Integer)l.first());
    lua_pushinteger(L, (lua_Integer)l.end());
    lua_pushcclosure(L, l_rowsIter, 7);

    lua_pushnil(L);                              // state, unused
    lua_pushinteger(L, (lua_Integer)l.first());  // control seed
    return 3;
  }

  // ui.row_at(list, y) -> index or nil
  //
  // nil rather than 0 or -1: `if i then` is how a Lua script asks this, and a
  // falsy miss means a tap below a short last page reads as "no row" without
  // the script comparing against anything.
  inline int l_rowAt(lua_State *L) {
    UI::List l = checkList(L, 1);
    int32_t i = l.indexAt((int16_t)luaL_checkinteger(L, 2));
    if (i < 0) lua_pushnil(L);
    else       lua_pushinteger(L, i + 1);
    return 1;
  }

  inline int l_pageCount(lua_State *L) {
    lua_pushinteger(L, checkList(L, 1).pages());
    return 1;
  }

  // ui.pager(list, y?) — "<  n/N  >", nothing at one page.
  //
  // Defaults to the strip just under the list, which is the gap `bottom` was
  // left for. Registers the two arrows so ui.page(list, 'tap') can answer
  // them without the script holding any rects.
  inline int l_pager(lua_State *L) {
    Arduino_GFX *g = ctx().gfx; if (!g) return 0;
    UI::List l = checkList(L, 1);
    int16_t y = (int16_t)luaL_optinteger(L, 2, (lua_Integer)(l.geom.bottom + 4));
    UI::Pager p = UI::listPager(g, l, y);
    if (l.pages() > 1) {
      ctx().hits.add(pagerId(l, false), p.prev);
      ctx().hits.add(pagerId(l, true),  p.next);
    }
    return 0;
  }

  // ui.page(list, kind) -> consumed
  //
  // The whole of paging in one call: a sideways swipe, or a tap on an arrow
  // ui.pager drew. Writes the new page back into the table and marks the
  // display dirty, so a script that forwards its events here needs to know
  // nothing else.
  //
  // Returns true for ANY sideways swipe, including at the first or last page.
  // That is deliberate and matches every native screen: a swipe that falls
  // through unhandled reaches the system back action, so a list that stopped
  // consuming them at its ends would drop the user out of the app when they
  // swiped past the end.
  inline int l_page(lua_State *L) {
    UI::List l = checkList(L, 1);
    const char *kind = luaL_checkstring(L, 2);

    int16_t delta = 0;
    bool consumed = false;

    if (strcmp(kind, "swipe_right") == 0)     { delta =  1; consumed = true; }
    else if (strcmp(kind, "swipe_left") == 0) { delta = -1; consumed = true; }
    else if (strcmp(kind, "tap") == 0 && l.pages() > 1) {
      Ctx &c = ctx();
      if (c.hasEvent) {
        const UI::Rect *prev = c.hits.find(pagerId(l, false));
        const UI::Rect *next = c.hits.find(pagerId(l, true));
        if (prev && UI::hit(c.evX, c.evY, *prev, 6))      { delta = -1; consumed = true; }
        else if (next && UI::hit(c.evX, c.evY, *next, 6)) { delta =  1; consumed = true; }
      }
    }

    if (delta && l.pageBy(delta) && lua_istable(L, 1)) {
      lua_pushinteger(L, l.page + 1);
      lua_setfield(L, 1, "page");
      if (ctx().display) ctx().display->markDirty();
    }

    lua_pushboolean(L, consumed);
    return 1;
  }

  // ---- store -------------------------------------------------------------
  // Backed by App::storage(), so the namespace is already app_<id> and one app
  // physically cannot reach another's keys.

  // The DEFAULT decides the returned type. Pass 0 and you get an integer back;
  // pass 0.0 and you get a float.
  //
  // This is not fussiness. Everything numeric is stored as a float, so without
  // it a score saved as 3 comes back as 3.0 and every string built from it
  // reads "score 3.0". Authors would end up wrapping every single read in
  // math.tointeger, which is a tax on the common case to serve the rare one.
  //
  // Precision note: LUA_32BITS makes lua_Number a 32-bit float, so integers
  // above 2^24 lose exactness on the round trip. Counters and scores are fine;
  // do not keep a nanosecond timestamp here.
  inline int l_storeGet(lua_State *L) {
    Preferences *p = ctx().store;
    const char *k = luaL_checkstring(L, 1);
    if (!p) { lua_pushvalue(L, 2); return 1; }

    if (lua_isstring(L, 2) && !lua_isnumber(L, 2)) {
      String v = p->getString(k, luaL_optstring(L, 2, ""));
      lua_pushstring(L, v.c_str());
    } else if (lua_isinteger(L, 2)) {
      float v = p->getFloat(k, (float)lua_tointeger(L, 2));
      lua_pushinteger(L, (lua_Integer)lroundf(v));
    } else {
      lua_pushnumber(L, p->getFloat(k, (float)luaL_optnumber(L, 2, 0)));
    }
    return 1;
  }
  inline int l_storeSet(lua_State *L) {
    Preferences *p = ctx().store;
    const char *k = luaL_checkstring(L, 1);
    if (!p) return 0;
    if (lua_isstring(L, 2) && !lua_isnumber(L, 2)) p->putString(k, luaL_checkstring(L, 2));
    else                                           p->putFloat(k, (float)luaL_checknumber(L, 2));
    return 0;
  }

  // ---- sys ---------------------------------------------------------------
  // Read-only windows onto SystemServices, each gated by app.json's "needs".
  // Every one returns nil when the service is absent OR ungranted, so scripts
  // handle one case rather than two.

  inline bool granted(uint16_t bit) {
    return (ctx().grants & bit) && ctx().services;
  }

  inline int l_sysTime(lua_State *L) {
    Clock *c = granted(G_CLOCK) ? ctx().services->clock : nullptr;
    if (!c) { lua_pushnil(L); return 1; }
    WallTime t = c->now();
    lua_createtable(L, 0, 9);
    lua_pushinteger(L, t.year);    lua_setfield(L, -2, "year");
    lua_pushinteger(L, t.month);   lua_setfield(L, -2, "month");
    lua_pushinteger(L, t.day);     lua_setfield(L, -2, "day");
    lua_pushinteger(L, t.hour);    lua_setfield(L, -2, "hour");
    lua_pushinteger(L, t.minute);  lua_setfield(L, -2, "minute");
    lua_pushinteger(L, t.second);  lua_setfield(L, -2, "second");
    lua_pushinteger(L, t.weekday); lua_setfield(L, -2, "weekday");
    lua_pushstring(L, Clock::monthName(t.month)); lua_setfield(L, -2, "month_name");
    lua_pushstring(L, Clock::dayName(t.weekday)); lua_setfield(L, -2, "day_name");
    // False until NTP or a manual set. An app drawing a clock face should say
    // so rather than confidently showing a wrong time.
    lua_pushboolean(L, c->valid());  lua_setfield(L, -2, "valid");
    return 1;
  }

  inline int l_sysBattery(lua_State *L) {
    Battery *b = granted(G_BATTERY) ? ctx().services->battery : nullptr;
    if (!b) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, b->percent()); lua_setfield(L, -2, "percent");
    lua_pushnumber(L, b->voltage());  lua_setfield(L, -2, "volts");
    return 1;
  }

  // Steps since the app opened, from StepSampler's fixed-rate task — NOT from
  // sys.imu() in update(), which samples at the render loop's mercy and is the
  // bug that made the Run app under-count by 3x.
  //
  // No all-day count, by decision: the sampler runs only while an app that
  // declared "steps" is open. ScriptApp starts it (from zero) on enter and
  // stops it on exit, so the count here is always this visit's.
  //
  // `doubling` is true when the detector is counting one arm-swing cycle as
  // two steps; see docs/step-detection.md.
  inline int l_sysSteps(lua_State *L) {
    StepSampler *sp = granted(G_STEPS) ? ctx().services->steps : nullptr;
    if (!sp) { lua_pushnil(L); return 1; }
    const StepSnapshot s = sp->snapshot();
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, (lua_Integer)s.steps); lua_setfield(L, -2, "steps");
    lua_pushnumber(L, s.cadenceSpm);          lua_setfield(L, -2, "cadence");
    lua_pushboolean(L, s.doubling);           lua_setfield(L, -2, "doubling");
    return 1;
  }

  inline int l_sysImu(lua_State *L) {
    Qmi8658 *imu = granted(G_IMU) ? ctx().services->imu : nullptr;
    ImuSample s;
    if (!imu || !imu->read(s)) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, s.ax); lua_setfield(L, -2, "ax");
    lua_pushnumber(L, s.ay); lua_setfield(L, -2, "ay");
    lua_pushnumber(L, s.az); lua_setfield(L, -2, "az");
    lua_pushnumber(L, s.gx); lua_setfield(L, -2, "gx");
    lua_pushnumber(L, s.gy); lua_setfield(L, -2, "gy");
    lua_pushnumber(L, s.gz); lua_setfield(L, -2, "gz");
    return 1;
  }

  inline int l_sysWifi(lua_State *L) {
    Net *n = granted(G_NET) ? ctx().services->net : nullptr;
    if (!n) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, n->connected());   lua_setfield(L, -2, "connected");
    lua_pushstring(L, n->ssid());         lua_setfield(L, -2, "ssid");
    lua_pushinteger(L, n->rssi());        lua_setfield(L, -2, "rssi");
    return 1;
  }

  // Ungated: millis() since boot. Harmless, and the only monotonic source a
  // script has — update()'s argument is the same number, but render() and
  // event handlers need it too.
  inline int l_sysUptime(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)millis());
    return 1;
  }

  // ---- sys.media ---------------------------------------------------------
  // The media remote, gated by "media" in app.json's needs (without it,
  // sys.media is nil - see installBindings).
  //
  // ONE FEATURE, TWO TRANSPORTS. AMS carries metadata and the richer
  // commands; HID carries eight bits and works against anything. A script
  // never picks between them: send() tries AMS and falls back to HID, which
  // is exactly what the native Music app did in press(). Collapsing that here
  // rather than in Lua means every media app gets the fallback right, not
  // just the first one.
  //
  // NO RAW RADIO. There is no reachable NimBLE handle, no arbitrary HID
  // report, and no way to name a command outside the six below - the same
  // shape as sys.alarm, where a script schedules but never rings.

  inline Bt  *btFor()  { return granted(G_MEDIA) ? ctx().services->bt  : nullptr; }
  inline Ams *amsFor() { return granted(G_MEDIA) ? ctx().services->ams : nullptr; }

  inline int mediaFail(lua_State *L, const char *why) {
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
  }

  // sys.media.state() - everything a now-playing screen needs, in one table.
  //
  // ALWAYS A TABLE when granted, even with the radio down. An app still has
  // to draw "Bluetooth off", and returning nil there would make that case
  // indistinguishable from a missing grant - which is the one thing the rest
  // of sys uses nil to mean.
  inline int l_mediaState(lua_State *L) {
    Bt  *bt  = btFor();
    Ams *ams = amsFor();
    if (!bt) { lua_pushnil(L); return 1; }

    const uint32_t now = millis();
    const bool     av  = ams && ams->available();

    lua_createtable(L, 0, 15);
    lua_pushboolean(L, av);                            lua_setfield(L, -2, "available");
    lua_pushboolean(L, av && ams->playing());          lua_setfield(L, -2, "playing");
    lua_pushstring(L,  av ? ams->title()  : "");       lua_setfield(L, -2, "title");
    lua_pushstring(L,  av ? ams->artist() : "");       lua_setfield(L, -2, "artist");
    lua_pushstring(L,  av ? ams->album()  : "");       lua_setfield(L, -2, "album");
    lua_pushstring(L,  av ? ams->player() : "");       lua_setfield(L, -2, "player");
    lua_pushnumber(L,  av ? ams->duration()    : 0.0f); lua_setfield(L, -2, "duration");
    lua_pushnumber(L,  av ? ams->elapsed(now)  : 0.0f); lua_setfield(L, -2, "elapsed");
    lua_pushnumber(L,  av ? ams->volume()      : 0.0f); lua_setfield(L, -2, "volume");
    lua_pushboolean(L, av && ams->haveVolume());       lua_setfield(L, -2, "have_volume");
    lua_pushboolean(L, bt->connected());               lua_setfield(L, -2, "connected");
    lua_pushboolean(L, bt->subscribed());              lua_setfield(L, -2, "subscribed");
    lua_pushboolean(L, bt->ready());                   lua_setfield(L, -2, "ready");
    lua_pushboolean(L, bt->wanted());                  lua_setfield(L, -2, "enabled");
    lua_pushstring(L,  bt->stateText());               lua_setfield(L, -2, "status");
    return 1;
  }

  // sys.media.send(action) -> true, or nil + why.
  inline int l_mediaSend(lua_State *L) {
    Bt *bt = btFor();
    if (!bt) return mediaFail(L, "not granted");
    const char *cmd = luaL_checkstring(L, 1);

    struct Action { const char *name; Bt::Media hid; Ams::Command ams; };
    static const Action ACTIONS[] = {
      {"play_pause", Bt::Media::PlayPause, Ams::Command::TogglePlayPause},
      {"next",       Bt::Media::Next,      Ams::Command::NextTrack},
      {"prev",       Bt::Media::Prev,      Ams::Command::PreviousTrack},
      {"vol_up",     Bt::Media::VolUp,     Ams::Command::VolumeUp},
      {"vol_down",   Bt::Media::VolDown,   Ams::Command::VolumeDown},
      // AMS has no mute command, so this one stays HID forever.
      {"mute",       Bt::Media::Mute,      Ams::Command::None},
    };
    // Deliberately no "play" or "pause": AMS distinguishes them but HID has
    // only a toggle, so the fallback would silently do the opposite of what
    // was asked. A toggle that is always a toggle beats a command that lies.

    const Action *a = nullptr;
    for (size_t i = 0; i < sizeof(ACTIONS) / sizeof(ACTIONS[0]); i++) {
      if (!strcmp(cmd, ACTIONS[i].name)) { a = &ACTIONS[i]; break; }
    }
    if (!a) return mediaFail(L, "bad command");

    Ams *ams = amsFor();
    if (ams && ams->available() && a->ams != Ams::Command::None) {
      if (ams->sendCommand(a->ams)) { lua_pushboolean(L, 1); return 1; }
      // AMS said no - fall through and try the dumb path rather than give up.
    }
    if (bt->sendMedia(a->hid)) { lua_pushboolean(L, 1); return 1; }

    // The same triage the native app put on screen, resolved here so that
    // every script does not reimplement it and get it subtly different.
    return mediaFail(L, !bt->wanted()    ? "bluetooth off"
                      : !bt->connected() ? "not connected"
                                         : "not subscribed");
  }

  // ---- sys.alarm ---------------------------------------------------------
  // Schedule-only access to the system alarm table, gated by "alarm" in
  // app.json's needs (without it, sys.alarm is nil — see installBindings).
  //
  // SCOPED TO THE CALLING APP. Every call passes ctx().appId as the owner, so
  // a script can only see, change or cancel alarms it created itself.
  //
  // SCHEDULE ONLY. There is deliberately no "ring now": the soonest a script
  // can make noise is ALARM_LUA_MIN_AFTER seconds out, so a buggy loop cannot
  // turn the buzzer into a siren. There are no callbacks either — the VM is
  // gone when the app is not on screen — so outcomes are read back later
  // through sys.alarm.events().
  //
  // Errors a script can reasonably hit (full, clock not set, bad time) come
  // back as nil, "reason" rather than raising, same spirit as the rest of sys.

  inline Alarms *alarmsFor(lua_State *L) {
    (void)L;
    return granted(G_ALARM) ? ctx().services->alarms : nullptr;
  }

  inline int alarmFail(lua_State *L, const char *why) {
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
  }

  // days: nil (once), a mask integer, "daily" / "weekdays" / "weekends",
  // or a list like {"mon", "wed", "fri"}. Returns false on anything else.
  inline bool alarmDays(lua_State *L, int idx, uint8_t &out) {
    out = 0;
    int t = lua_type(L, idx);
    if (t == LUA_TNIL) return true;
    if (t == LUA_TNUMBER) {
      lua_Integer m = lua_tointeger(L, idx);
      if (m < 0 || m > AlarmSchedule::DAYS_ALL) return false;
      out = (uint8_t)m;
      return true;
    }
    static const char *names[] = {"sun","mon","tue","wed","thu","fri","sat"};
    if (t == LUA_TSTRING) {
      const char *s = lua_tostring(L, idx);
      if (!strcmp(s, "daily"))    { out = AlarmSchedule::DAYS_ALL;      return true; }
      if (!strcmp(s, "weekdays")) { out = AlarmSchedule::DAYS_WEEKDAYS; return true; }
      if (!strcmp(s, "weekends")) { out = AlarmSchedule::DAYS_WEEKENDS; return true; }
      if (!strcmp(s, "once"))     { out = 0;                            return true; }
      return false;
    }
    if (t != LUA_TTABLE) return false;
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    if (n > 7) return false;
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(L, idx, i);
      const char *s = lua_tostring(L, -1);
      bool found = false;
      for (uint8_t d = 0; s && d < 7; d++) {
        if (!strcmp(s, names[d])) { out |= (uint8_t)(1u << d); found = true; }
      }
      lua_pop(L, 1);
      if (!found) return false;
    }
    return true;
  }

  inline void alarmLabel(lua_State *L, int idx, Alarms::Alarm &a) {
    const char *s = luaL_optstring(L, idx, "");
    strlcpy(a.label, s, sizeof(a.label));
  }

  inline bool alarmCreate(lua_State *L, Alarms *al, Alarms::Alarm &a) {
    strlcpy(a.owner, ctx().appId, sizeof(a.owner));
    uint8_t id = 0;
    if (al->countFor(a.owner) >= ALARM_MAX_PER_APP) { alarmFail(L, "limit"); return false; }
    if (!al->create(a, &id)) { alarmFail(L, "full"); return false; }
    lua_pushinteger(L, id);
    return true;
  }

  // sys.alarm.set{hour=7, minute=30, days=..., label="...", snooze=9}
  inline int l_alarmSet(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    luaL_checktype(L, 1, LUA_TTABLE);

    Alarms::Alarm a;
    lua_getfield(L, 1, "hour");   lua_Integer h = luaL_optinteger(L, -1, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "minute"); lua_Integer m = luaL_optinteger(L, -1, 0);  lua_pop(L, 1);
    if (!AlarmSchedule::validTime((int)h, (int)m)) return alarmFail(L, "bad time");
    a.hour = (uint8_t)h;
    a.minute = (uint8_t)m;

    lua_getfield(L, 1, "days");
    bool daysOk = alarmDays(L, lua_gettop(L), a.days);
    lua_pop(L, 1);
    if (!daysOk) return alarmFail(L, "bad days");

    lua_getfield(L, 1, "snooze");
    lua_Integer sn = luaL_optinteger(L, -1, ALARM_SNOOZE_DEFAULT);
    lua_pop(L, 1);
    if (sn < 1 || sn > ALARM_SNOOZE_MAX) return alarmFail(L, "bad snooze");
    a.snoozeMin = (uint8_t)sn;

    lua_getfield(L, 1, "label");
    alarmLabel(L, lua_gettop(L), a);
    lua_pop(L, 1);

    return alarmCreate(L, al, a) ? 1 : 2;
  }

  // One-shot at an absolute unix-local time (what sys.time() describes).
  inline int alarmAbsolute(lua_State *L, Alarms *al, uint32_t when, int labelIdx) {
    Clock *c = ctx().services->clock;
    if (!c || !c->valid()) return alarmFail(L, "clock not set");
    if (when < c->unixLocal() + ALARM_LUA_MIN_AFTER) return alarmFail(L, "too soon");
    Alarms::Alarm a;
    a.absolute = true;
    a.nextAt = when;
    WallTime t = Clock::fromUnix(when);
    a.hour = t.hour;
    a.minute = t.minute;
    alarmLabel(L, labelIdx, a);
    return alarmCreate(L, al, a) ? 1 : 2;
  }

  // sys.alarm.after(seconds, label) — a timer.
  inline int l_alarmAfter(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    lua_Integer sec = luaL_checkinteger(L, 1);
    if (sec < ALARM_LUA_MIN_AFTER) return alarmFail(L, "too soon");
    if (sec > 7L * 86400L) return alarmFail(L, "too far");
    Clock *c = ctx().services->clock;
    if (!c || !c->valid()) return alarmFail(L, "clock not set");
    return alarmAbsolute(L, al, c->unixLocal() + (uint32_t)sec, 2);
  }

  // sys.alarm.at(unix_local, label)
  inline int l_alarmAt(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    lua_Integer when = luaL_checkinteger(L, 1);
    if (when <= 0) return alarmFail(L, "bad time");
    return alarmAbsolute(L, al, (uint32_t)when, 2);
  }

  // Own alarms only, or nil if the id is someone else's.
  inline const Alarms::Alarm *alarmOwned(Alarms *al, lua_Integer id) {
    if (id <= 0 || id > 255) return nullptr;
    const Alarms::Alarm *a = al->find((uint8_t)id);
    return (a && a->ownedBy(ctx().appId)) ? a : nullptr;
  }

  inline int l_alarmList(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) { lua_pushnil(L); return 1; }
    lua_newtable(L);
    int n = 0;
    for (uint8_t i = 0; i < al->capacity(); i++) {
      const Alarms::Alarm &a = al->slot(i);
      if (!a.used() || !a.ownedBy(ctx().appId)) continue;
      lua_createtable(L, 0, 8);
      lua_pushinteger(L, a.id);          lua_setfield(L, -2, "id");
      lua_pushinteger(L, a.hour);        lua_setfield(L, -2, "hour");
      lua_pushinteger(L, a.minute);      lua_setfield(L, -2, "minute");
      lua_pushinteger(L, a.days);        lua_setfield(L, -2, "days");
      lua_pushstring(L, a.label);        lua_setfield(L, -2, "label");
      lua_pushboolean(L, a.enabled);     lua_setfield(L, -2, "enabled");
      lua_pushboolean(L, a.snoozed);     lua_setfield(L, -2, "snoozed");
      lua_pushinteger(L, (lua_Integer)a.nextAt); lua_setfield(L, -2, "next");
      lua_rawseti(L, -2, ++n);
    }
    return 1;
  }

  inline int l_alarmEnable(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    const Alarms::Alarm *a = alarmOwned(al, luaL_checkinteger(L, 1));
    if (!a) return alarmFail(L, "no such alarm");
    bool on = lua_isnoneornil(L, 2) ? true : lua_toboolean(L, 2);
    if (on && a->absolute) {
      Clock *c = ctx().services->clock;
      if (!c || !c->valid() || a->nextAt <= c->unixLocal()) return alarmFail(L, "expired");
    }
    if (!al->setEnabled(a->id, on)) return alarmFail(L, "busy");
    lua_pushboolean(L, 1);
    return 1;
  }

  inline int l_alarmCancel(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    const Alarms::Alarm *a = alarmOwned(al, luaL_checkinteger(L, 1));
    if (!a) return alarmFail(L, "no such alarm");
    al->remove(a->id);
    lua_pushboolean(L, 1);
    return 1;
  }

  // Removes this app's alarms. Its unread events stay — cancel_all() is not
  // the same as "forget what happened".
  inline int l_alarmCancelAll(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) return alarmFail(L, "not granted");
    int n = 0;
    for (uint8_t i = 0; i < al->capacity(); i++) {
      const Alarms::Alarm &a = al->slot(i);
      if (a.used() && a.ownedBy(ctx().appId)) { al->remove(a.id); n++; }
    }
    lua_pushinteger(L, n);
    return 1;
  }

  // What happened to this app's alarms since it last asked, oldest first.
  // Reading drains them. { {id=, result="dismissed"|"snoozed"|"timeout", at=}, ... }
  inline int l_alarmEvents(lua_State *L) {
    Alarms *al = alarmsFor(L);
    if (!al) { lua_pushnil(L); return 1; }
    lua_newtable(L);
    int n = 0;
    al->drainEvents(ctx().appId, [L, &n](const Alarms::Event &e) {
      lua_createtable(L, 0, 3);
      lua_pushinteger(L, e.id);                          lua_setfield(L, -2, "id");
      lua_pushstring(L, Alarms::outcomeName(e.outcome)); lua_setfield(L, -2, "result");
      lua_pushinteger(L, (lua_Integer)e.at);             lua_setfield(L, -2, "at");
      lua_rawseti(L, -2, ++n);
    });
    return 1;
  }

  // ---- sys.notify --------------------------------------------------------
  // Read access to the phone's recent notifications, gated by "notify" in
  // app.json's needs (without it, sys.notify is nil — see installBindings).
  //
  // THE STORE IS THE ONLY SOURCE. Notifications land in the system store
  // (Notifications.h) whether or not any app is running; this binding reads
  // it back. A script never sees an ANCS UID — `id` is the store's own id,
  // which stops resolving rather than changing meaning after a reconnect.
  //
  // NO WRITES BUT TWO. A script can mark an entry read, and ask the phone to
  // perform the positive/negative action the phone itself offered. It cannot
  // add, edit or delete a notification, and cannot name any other action.
  //
  // A store that failed to allocate reads as empty, not as an error: the app
  // still has a screen to draw.

  inline Notifications *notifyFor() {
    Notifications *n = granted(G_NOTIFY) ? ctx().services->notifications : nullptr;
    return (n && n->ready()) ? n : nullptr;
  }
  inline Ancs *ancsFor() { return granted(G_NOTIFY) ? ctx().services->ancs : nullptr; }

  // ANCS CategoryID -> the string a script compares against. Anything newer
  // than the spec reads as "other" rather than leaking a bare number.
  inline const char *notifyCategory(uint8_t c) {
    static const char *const NAMES[] = {
      "other", "incoming_call", "missed_call", "voicemail", "social", "schedule",
      "email", "news", "health", "business", "location", "entertainment",
    };
    return (size_t)c < sizeof(NAMES) / sizeof(NAMES[0]) ? NAMES[c] : "other";
  }

  // The fields list() and get() share. Leaves the table on the stack.
  inline void notifySummary(lua_State *L, const Notification &e, int extra) {
    lua_createtable(L, 0, 7 + extra);
    lua_pushinteger(L, (lua_Integer)e.id);           lua_setfield(L, -2, "id");
    lua_pushstring(L, e.app);                        lua_setfield(L, -2, "app");
    lua_pushstring(L, e.title);                      lua_setfield(L, -2, "title");
    lua_pushstring(L, e.subtitle);                   lua_setfield(L, -2, "subtitle");
    lua_pushstring(L, e.date);                       lua_setfield(L, -2, "date");
    lua_pushboolean(L, e.read);                      lua_setfield(L, -2, "read");
    lua_pushstring(L, notifyCategory(e.category));   lua_setfield(L, -2, "category");
  }

  // sys.notify.count() -> total, unread
  inline int l_notifyCount(lua_State *L) {
    Notifications *n = notifyFor();
    lua_pushinteger(L, n ? n->count()  : 0);
    lua_pushinteger(L, n ? n->unread() : 0);
    return 2;
  }

  // sys.notify.list() -> { {id, app, title, subtitle, date, read, category}, ... }
  // Newest first, the store's own order.
  inline int l_notifyList(lua_State *L) {
    Notifications *n = notifyFor();
    const uint8_t count = n ? n->count() : 0;
    lua_createtable(L, count, 0);
    for (uint8_t i = 0; i < count; i++) {
      const Notification *e = n->at(i);
      if (!e) break;
      notifySummary(L, *e, 0);
      lua_rawseti(L, -2, i + 1);
    }
    return 1;
  }

  // sys.notify.get(id) -> the summary fields plus message, posLabel, negLabel
  // and the flags as booleans; nil if the id no longer resolves.
  inline int l_notifyGet(lua_State *L) {
    Notifications *n = notifyFor();
    const uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    const Notification *e = n ? n->get(id) : nullptr;
    if (!e) { lua_pushnil(L); return 1; }
    notifySummary(L, *e, 7);
    lua_pushstring(L, e->message);   lua_setfield(L, -2, "message");
    lua_pushstring(L, e->posLabel);  lua_setfield(L, -2, "posLabel");
    lua_pushstring(L, e->negLabel);  lua_setfield(L, -2, "negLabel");
    lua_pushboolean(L, (e->flags & Notifications::F_SILENT)    != 0); lua_setfield(L, -2, "silent");
    lua_pushboolean(L, (e->flags & Notifications::F_IMPORTANT) != 0); lua_setfield(L, -2, "important");
    lua_pushboolean(L, (e->flags & Notifications::F_POSITIVE)  != 0); lua_setfield(L, -2, "positive");
    lua_pushboolean(L, (e->flags & Notifications::F_NEGATIVE)  != 0); lua_setfield(L, -2, "negative");
    return 1;
  }

  // sys.notify.markRead(id) -> true, or false if the id no longer resolves.
  inline int l_notifyMarkRead(lua_State *L) {
    Notifications *n = notifyFor();
    const uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    lua_pushboolean(L, n && n->markRead(id));
    return 1;
  }

  // sys.notify.action(id, "positive" | "negative") -> whether the request was
  // sent. Anything else raises: a misspelled action is a bug in the app, and
  // guessing which one was meant could decline a call someone wanted.
  // Refused locally when the entry is gone or the phone did not offer that
  // action, so a script cannot fish for actions the phone never showed.
  inline int l_notifyAction(lua_State *L) {
    static const char *const WHICH[] = {"positive", "negative", nullptr};
    const uint32_t id  = (uint32_t)luaL_checkinteger(L, 1);
    const bool positive = luaL_checkoption(L, 2, nullptr, WHICH) == 0;
    Notifications *n = notifyFor();
    Ancs *ancs = ancsFor();
    const Notification *e = n ? n->get(id) : nullptr;
    // Casts, not the bare constants: a ?: of two lvalues odr-uses the static
    // const members, which have no out-of-class definition to link against.
    const uint8_t need = positive ? (uint8_t)Notifications::F_POSITIVE
                                  : (uint8_t)Notifications::F_NEGATIVE;
    lua_pushboolean(L, e && (e->flags & need) && ancs && ancs->available() &&
                       ancs->performAction(id, positive));
    return 1;
  }

  // sys.notify.available() -> is the phone's notification service connected?
  inline int l_notifyAvailable(lua_State *L) {
    Ancs *ancs = ancsFor();
    lua_pushboolean(L, ancs && ancs->available());
    return 1;
  }

  // sys.notify.focus() -> the id a banner tap asked to open, or nil. Reading
  // clears it, so the app calls it once from on_enter().
  inline int l_notifyFocus(lua_State *L) {
    Notifications *n = notifyFor();
    const uint32_t id = n ? n->takeFocus() : 0;
    if (id) lua_pushinteger(L, (lua_Integer)id); else lua_pushnil(L);
    return 1;
  }

  // sys.notify.generation() -> a number that changes whenever the store does.
  // Compare it in update() and repaint on a difference; no polling of list().
  inline int l_notifyGeneration(lua_State *L) {
    Notifications *n = notifyFor();
    lua_pushinteger(L, n ? (lua_Integer)n->generation() : 0);
    return 1;
  }

  // ---- sound -------------------------------------------------------------
  // The buzzer, for apps that declared "sound". Every call plays on
  // Buzzer::Voice::App, which means:
  //   - an alarm (or Settings' test tone) always wins; play() returns false
  //     while one is sounding, rather than raising;
  //   - the user's "App sounds" switch mutes it without the app noticing,
  //     except through sound.enabled();
  //   - it stops when the app leaves the screen or the watch sleeps
  //     (AppManager's switch hook / enterSleep), and a loop stops after
  //     SOUND_LOOP_MAX_MS.
  // Patterns are validated by SoundPattern and COPIED by Buzzer::play(), so
  // nothing points into Lua memory once the VM closes.
  //
  // Bad input raises: an unknown note or a 9 kHz tone is a bug in the app.

  inline Buzzer *soundBuzzer() {
    return granted(G_SOUND) ? ctx().services->buzzer : nullptr;
  }

  inline int soundRaise(lua_State *L, SoundPattern::Error e) {
    return luaL_error(L, "sound: %s", SoundPattern::errorText(e));
  }

  inline int soundPlaySteps(lua_State *L, Buzzer *bz,
                            const SoundPattern::Step *steps, uint8_t n, bool loop) {
    SoundPattern::Error e = SoundPattern::validate(steps, n);
    if (e != SoundPattern::Error::Ok) return soundRaise(L, e);
    lua_pushboolean(L, bz->play(steps, n, loop, Buzzer::Voice::App));
    return 1;
  }

  // sound.tone(hz, ms)
  inline int l_soundTone(lua_State *L) {
    Buzzer *bz = soundBuzzer();
    lua_Integer hz = luaL_checkinteger(L, 1);
    lua_Integer ms = luaL_checkinteger(L, 2);
    if (!bz) { lua_pushboolean(L, 0); return 1; }
    if (hz < 0 || hz > 65535 || ms < 0 || ms > 65535)
      return soundRaise(L, hz < 0 || hz > 65535 ? SoundPattern::Error::TooHigh
                                                : SoundPattern::Error::TooLong);
    const SoundPattern::Step one{(uint16_t)hz, (uint16_t)ms};
    return soundPlaySteps(L, bz, &one, 1, false);
  }

  // sound.play("C5:100 E5:100", loop?)  or  sound.play({ {523, 100}, ... }, loop?)
  inline int l_soundPlay(lua_State *L) {
    Buzzer *bz = soundBuzzer();
    bool loop = lua_toboolean(L, 2);
    SoundPattern::Step steps[SoundPattern::MAX_STEPS];
    uint8_t n = 0;

    if (lua_type(L, 1) == LUA_TSTRING) {
      SoundPattern::Error e =
          SoundPattern::parse(lua_tostring(L, 1), steps, SoundPattern::MAX_STEPS, n);
      if (e != SoundPattern::Error::Ok) return soundRaise(L, e);
    } else {
      luaL_checktype(L, 1, LUA_TTABLE);
      lua_Integer len = (lua_Integer)lua_rawlen(L, 1);
      if (len == 0) return soundRaise(L, SoundPattern::Error::Empty);
      if (len > SoundPattern::MAX_STEPS) return soundRaise(L, SoundPattern::Error::TooMany);
      for (lua_Integer i = 1; i <= len; i++) {
        lua_rawgeti(L, 1, i);
        if (!lua_istable(L, -1)) return luaL_error(L, "sound: note %d is not {hz, ms}", (int)i);
        lua_rawgeti(L, -1, 1);
        lua_rawgeti(L, -2, 2);
        int okHz = 0, okMs = 0;
        lua_Integer hz = lua_tointegerx(L, -2, &okHz);
        lua_Integer ms = lua_tointegerx(L, -1, &okMs);
        lua_pop(L, 3);
        if (!okHz || !okMs) return luaL_error(L, "sound: note %d is not {hz, ms}", (int)i);
        if (hz < 0 || hz > 65535) return soundRaise(L, SoundPattern::Error::TooHigh);
        if (ms < 0 || ms > 65535) return soundRaise(L, SoundPattern::Error::TooLong);
        steps[n].hz = (uint16_t)hz;
        steps[n].ms = (uint16_t)ms;
        n++;
      }
    }
    if (!bz) { lua_pushboolean(L, 0); return 1; }
    return soundPlaySteps(L, bz, steps, n, loop);
  }

  // sound.cue("click" | "tick" | "success" | "error" | "notify")
  inline int l_soundCue(lua_State *L) {
    Buzzer *bz = soundBuzzer();
    const char *name = luaL_checkstring(L, 1);
    uint8_t n = 0;
    const SoundPattern::Step *steps = SoundPattern::cue(name, n);
    if (!steps) return luaL_error(L, "sound: unknown cue '%s'", name);
    if (!bz) { lua_pushboolean(L, 0); return 1; }
    return soundPlaySteps(L, bz, steps, n, false);
  }

  // sound.note("A4") -> 440, or nil
  inline int l_soundNote(lua_State *L) {
    uint16_t hz = SoundPattern::noteHz(luaL_checkstring(L, 1));
    if (hz) lua_pushinteger(L, hz); else lua_pushnil(L);
    return 1;
  }

  inline int l_soundStop(lua_State *L) {
    (void)L;
    if (Buzzer *bz = soundBuzzer()) bz->stop(Buzzer::Voice::App);
    return 0;
  }

  inline int l_soundPlaying(lua_State *L) {
    Buzzer *bz = soundBuzzer();
    lua_pushboolean(L, bz && bz->voice() == Buzzer::Voice::App);
    return 1;
  }

  // False when the user switched app sounds off, so an app can show a muted
  // icon instead of wondering why nothing happens.
  inline int l_soundEnabled(lua_State *L) {
    Buzzer *bz = soundBuzzer();
    Settings *cfg = ctx().services ? ctx().services->settings : nullptr;
    bool on = bz && bz->ok() && !bz->muted(Buzzer::Voice::App) &&
              (!cfg || cfg->effectiveVolume() > 0);
    lua_pushboolean(L, on);
    return 1;
  }

  // ---- misc --------------------------------------------------------------

  inline int l_dirty(lua_State *L) {
    (void)L;
    if (ctx().display) ctx().display->markDirty();
    return 0;
  }

  // Leave the app, as if the user had swiped up.
  //
  // Needed because an app is allowed to CONSUME swipe-up — a game steering
  // with swipes has to. The moment it does, the system's only exit route is
  // gone, and without this the user would be trapped with no way out but the
  // power button. Any app that takes swipe-up owes the user another way to
  // leave; this is it.
  //
  // Takes effect after the current callback returns, not during it.
  inline int l_quit(lua_State *L) {
    (void)L;
    ctx().quit = true;
    return 0;
  }
  // Serial as before, plus the dev server console, prefixed there with the
  // app id — the console shows every app's output, and "[hello] 3" is only
  // useful if you can tell it from "[timer] 3".
  inline int l_print(lua_State *L) {
    int n = lua_gettop(L);
    Serial.print("[lua] ");
    DevLog::printf("[%s] ", ctx().appId[0] ? ctx().appId : "lua");
    for (int i = 1; i <= n; i++) {
      if (i > 1) { Serial.print('\t'); DevLog::write("\t", 1); }
      const char *s = luaL_tolstring(L, i, nullptr);
      Serial.print(s);
      DevLog::write(s);
      lua_pop(L, 1);
    }
    Serial.println();
    DevLog::write("\n", 1);
    return 0;
  }

} // namespace LuaVmDetail

// ---------------------------------------------------------------------------
// LuaVm — one Lua state, created when an app is entered and destroyed when it
// leaves. Per-visit rather than persistent because it bounds memory exactly
// (one app's worth, never N), and because App::onEnter() is already defined as
// the point where state resets. Anything that must survive goes through
// store, which is NVS.
// ---------------------------------------------------------------------------
class LuaVm {
public:
  ~LuaVm() { close(); }

  // `appId` is passed explicitly rather than reusing `chunkName`, even though
  // ScriptApp happens to pass the same string for both today. chunkName is a
  // DEBUG LABEL — it names the chunk in error messages and nothing depends on
  // its contents. Resolving filesystem paths from it would quietly promote a
  // cosmetic string into a security boundary, and the next person to pass
  // "main.lua" or "<eval>" as a nicer label would have no way to know they had
  // just broken sprite.load's sandbox.
  bool open(const char *source, size_t len, const char *chunkName,
            Display *display, Preferences *store, size_t memCapBytes,
            const SystemServices *services = nullptr, uint16_t grants = 0,
            const char *appId = nullptr) {
    close();

    // Clear the failure state. Without this, an app that errored once is dead
    // for the rest of the boot: ok() stays false, so every later call returns
    // immediately and the app shows a stale error while appearing to load
    // normally — its "peak memory" is just the cost of the state that then did
    // nothing. Reinstalling does not help either, because a recycled slot
    // brings the same poisoned LuaVm with it.
    _failed   = false;
    _error[0] = 0;

    _alloc.used = _alloc.peak = 0;
    _alloc.cap  = memCapBytes;

    // The registry is shared context, not per-object, so a new app must not
    // inherit the last one's committed frame — otherwise its first tap could
    // be answered against widgets belonging to the app the user just left.
    LuaVmDetail::ctx().hits.reset();
    LuaVmDetail::ctx().hasEvent = false;
    _hitOverflowWarned = false;

    _lua = lua_newstate(LuaVmDetail::allocFn, &_alloc);
    if (!_lua) { setError("out of memory creating VM"); return false; }

    openSafeLibs();
    installBindings(display, store, services, grants, appId);

    // "t" = text only. Precompiled bytecode is unverified and crashes the VM
    // on malformed input, so it is simply not accepted.
    beginBudget(500);   // parsing a few KB is far quicker; this is a backstop
    if (luaL_loadbufferx(_lua, source, len, chunkName, "t") != LUA_OK) {
      captureError();
      close();
      return false;
    }
    if (lua_pcall(_lua, 0, 0, 0) != LUA_OK) {   // run the chunk body
      captureError();
      close();
      return false;
    }
    return true;
  }

  void close() {
    if (_lua) { lua_close(_lua); _lua = nullptr; }
    // Same reasoning as the hit registry reset in open(): the context is shared
    // between apps, so a stale id left behind here would be the folder the NEXT
    // script's sprite.load resolves against if anything ever read it before
    // open() rewrote it. Cheap to make that impossible rather than argue it.
    LuaVmDetail::ctx().appId[0] = 0;
  }

  bool ok() const { return _lua != nullptr && !_failed; }
  bool failed() const { return _failed; }
  const char *error() const { return _error; }

  size_t peakBytes() const { return _alloc.peak; }
  size_t usedBytes() const { return _alloc.used; }

  // Must be set before render(); the drawing bindings read it.
  void setGfx(Arduino_GFX *g) { LuaVmDetail::ctx().gfx = g; }

  // ---- retained hit-testing frame ----------------------------------------
  // Bracket the render() call. Anything drawn with an id between these two
  // becomes tappable once commitHitFrame() runs — and NOT before, which is
  // why commit is the caller's decision rather than something begin() undoes
  // automatically: ScriptApp skips it when the script faulted mid-frame, so a
  // half-drawn screen never gets to answer taps.
  void beginHitFrame() { LuaVmDetail::ctx().hits.beginFrame(); }

  void commitHitFrame(const char *appId) {
    LuaVmDetail::Ctx &c = LuaVmDetail::ctx();
    if (c.hits.overflowed() && !_hitOverflowWarned) {
      _hitOverflowWarned = true;   // once per app visit, not once per frame
      Serial.printf("[lua] %s: more than %u ui ids in one frame; the extras "
                    "will not respond to taps\n",
                    appId, (unsigned)UI::HitRegistry::MAX);
    }
    c.hits.commit();
  }

  // Did the script ask to leave? Checked by ScriptApp once the call has
  // returned — see the note on Ctx::quit.
  bool wantsQuit() const { return LuaVmDetail::ctx().quit; }
  void clearQuit()       { LuaVmDetail::ctx().quit = false; }

  bool hasFunction(const char *name) {
    if (!_lua) return false;
    lua_getglobal(_lua, name);
    bool is = lua_isfunction(_lua, -1);
    lua_pop(_lua, 1);
    return is;
  }

  void callVoid(const char *name, uint32_t budgetMs = 50) {
    if (!ok()) return;
    lua_getglobal(_lua, name);
    if (!lua_isfunction(_lua, -1)) { lua_pop(_lua, 1); return; }
    beginBudget(budgetMs);
    if (lua_pcall(_lua, 0, 0, 0) != LUA_OK) captureError();
  }

  void callUpdate(uint32_t now, uint32_t budgetMs = 20) {
    if (!ok()) return;
    lua_getglobal(_lua, "update");
    if (!lua_isfunction(_lua, -1)) { lua_pop(_lua, 1); return; }
    lua_pushinteger(_lua, (lua_Integer)now);
    beginBudget(budgetMs);
    if (lua_pcall(_lua, 1, 0, 0) != LUA_OK) captureError();
  }

  bool callEvent(const char *kind, int16_t x, int16_t y, uint32_t budgetMs = 30) {
    if (!ok()) return false;
    lua_getglobal(_lua, "on_event");
    if (!lua_isfunction(_lua, -1)) { lua_pop(_lua, 1); return false; }
    lua_pushstring(_lua, kind);
    lua_pushinteger(_lua, x);
    lua_pushinteger(_lua, y);

    // Publish the point for ui.tapped(), and take it back down on EVERY exit
    // path below — including the error one. Left set, a later ui.tapped() from
    // render() or update() would quietly answer against a stale coordinate
    // from whenever the user last touched the screen.
    LuaVmDetail::Ctx &c = LuaVmDetail::ctx();
    c.hasEvent = true;
    c.evX = x;
    c.evY = y;

    beginBudget(budgetMs);
    if (lua_pcall(_lua, 3, 1, 0) != LUA_OK) {
      c.hasEvent = false;
      captureError();
      return false;
    }
    c.hasEvent = false;
    bool handled = lua_toboolean(_lua, -1);
    lua_pop(_lua, 1);
    return handled;
  }

private:
  void beginBudget(uint32_t limitMs) {
    LuaVmDetail::Budget &b = LuaVmDetail::budget();
    b.startMs  = millis();
    b.limitMs  = limitMs;
    b.tripped  = false;
    b.credited = 0;   // I/O forgiveness is per call, not per app
    lua_sethook(_lua, LuaVmDetail::hook, LUA_MASKCOUNT, LuaVmDetail::HOOK_EVERY);
  }

  void openSafeLibs() {
    // Everything absent from this list is absent on purpose. io and os would
    // hand out the filesystem and the clock, package would allow loading code
    // off disk, debug can rewrite the interpreter's own internals, and
    // coroutine escapes the instruction hook — see the header note.
    static const luaL_Reg libs[] = {
      {LUA_GNAME,       luaopen_base},
      {LUA_TABLIBNAME,  luaopen_table},
      {LUA_STRLIBNAME,  luaopen_string},
      {LUA_MATHLIBNAME, luaopen_math},
      {nullptr, nullptr}
    };
    for (const luaL_Reg *lib = libs; lib->func; lib++) {
      luaL_requiref(_lua, lib->name, lib->func, 1);
      lua_pop(_lua, 1);
    }

    // Base ships several functions that reopen what the library list closed.
    // load() would accept bytecode; dofile/loadfile/require reach the
    // filesystem; collectgarbage lets a script retune the collector against
    // the memory cap.
    static const char *strip[] = {
      "load", "dofile", "loadfile", "require", "collectgarbage", nullptr
    };
    for (int i = 0; strip[i]; i++) {
      lua_pushnil(_lua);
      lua_setglobal(_lua, strip[i]);
    }

    seedRandom();
  }

  // math.random needs entropy, and the usual source is os.time() — which is
  // exactly what the sandbox removes. Left alone, every app would produce the
  // same "random" sequence on every launch, which for a game is not a subtle
  // bug: the food lands in the same place every single time.
  //
  // esp_random() is the hardware RNG and needs no seeding of its own.
  void seedRandom() {
    lua_getglobal(_lua, "math");
    if (!lua_istable(_lua, -1)) { lua_pop(_lua, 1); return; }
    lua_getfield(_lua, -1, "randomseed");
    if (lua_isfunction(_lua, -1)) {
      lua_pushinteger(_lua, (lua_Integer)esp_random());
      lua_pushinteger(_lua, (lua_Integer)esp_random());
      if (lua_pcall(_lua, 2, 0, 0) != LUA_OK) lua_pop(_lua, 1);
    } else {
      lua_pop(_lua, 1);
    }
    lua_pop(_lua, 1);   // math
  }

  void installBindings(Display *display, Preferences *store,
                       const SystemServices *services, uint16_t grants,
                       const char *appId) {
    using namespace LuaVmDetail;
    ctx().display  = display;
    ctx().store    = store;
    ctx().gfx      = nullptr;
    ctx().services = services;
    ctx().grants   = grants;
    strlcpy(ctx().appId, appId ? appId : "", sizeof(ctx().appId));

    static const luaL_Reg gfxLib[] = {
      {"clear",           l_clear},
      {"text",            l_text},
      {"fill_rect",       l_fillRect},
      {"fill_round_rect", l_fillRoundRect},
      {"rect",            l_rect},
      {"circle",    l_circle},
      {"line",      l_line},
      {"fill_triangle", l_fillTriangle},
      {"sprite",    l_sprite},
      {nullptr, nullptr}
    };
    luaL_newlib(_lua, gfxLib);
    lua_setglobal(_lua, "gfx");

    static const luaL_Reg uiLib[] = {
      {"header",       l_header},
      {"hint",         l_hint},
      {"center_text",  l_centerText},
      {"right_text",   l_rightText},
      {"text_in",      l_textIn},
      {"button",       l_button},
      {"card",         l_card},
      {"progress_bar", l_progressBar},
      {"toggle",       l_toggle},
      {"hit",          l_hit},
      {"tapped",       l_tapped},
      {"panel",        l_panel},
      {"text_width",   l_textWidth},
      {"list",         l_list},
      {"rows",         l_rows},
      {"row_at",       l_rowAt},
      {"page_count",   l_pageCount},
      {"pager",        l_pager},
      {"page",         l_page},
      {nullptr, nullptr}
    };
    luaL_newlib(_lua, uiLib);
    lua_setglobal(_lua, "ui");

    static const luaL_Reg sysLib[] = {
      {"time",    l_sysTime},
      {"battery", l_sysBattery},
      {"imu",     l_sysImu},
      {"steps",   l_sysSteps},
      {"wifi",    l_sysWifi},
      {"uptime",  l_sysUptime},
      {nullptr, nullptr}
    };
    luaL_newlib(_lua, sysLib);

    // sys.alarm exists only for apps that asked for it — an ungranted app
    // sees nil, the same answer as a watch without the service.
    if ((grants & G_ALARM) && services && services->alarms) {
      static const luaL_Reg alarmLib[] = {
        {"set",        l_alarmSet},
        {"after",      l_alarmAfter},
        {"at",         l_alarmAt},
        {"list",       l_alarmList},
        {"enable",     l_alarmEnable},
        {"cancel",     l_alarmCancel},
        {"cancel_all", l_alarmCancelAll},
        {"events",     l_alarmEvents},
        {nullptr, nullptr}
      };
      luaL_newlib(_lua, alarmLib);
      lua_setfield(_lua, -2, "alarm");
    }

    // sys.media, likewise, only for apps that declared "media". Gated on bt
    // rather than ams: AMS comes and goes with the phone, and an app that
    // loses it still has a working HID remote to draw.
    if ((grants & G_MEDIA) && services && services->bt) {
      static const luaL_Reg mediaLib[] = {
        {"state", l_mediaState},
        {"send",  l_mediaSend},
        {nullptr, nullptr}
      };
      luaL_newlib(_lua, mediaLib);
      lua_setfield(_lua, -2, "media");
    }

    // sys.notify only for apps that declared "notify". Gated on the store,
    // not on ANCS: the phone comes and goes, and an app without it still has
    // "iPhone not connected" to draw.
    if ((grants & G_NOTIFY) && services && services->notifications) {
      static const luaL_Reg notifyLib[] = {
        {"count",      l_notifyCount},
        {"list",       l_notifyList},
        {"get",        l_notifyGet},
        {"markRead",   l_notifyMarkRead},
        {"action",     l_notifyAction},
        {"available",  l_notifyAvailable},
        {"focus",      l_notifyFocus},
        {"generation", l_notifyGeneration},
        {nullptr, nullptr}
      };
      luaL_newlib(_lua, notifyLib);
      lua_setfield(_lua, -2, "notify");
    }
    lua_setglobal(_lua, "sys");

    // `sound` exists only for apps that declared "sound".
    if ((grants & G_SOUND) && services && services->buzzer) {
      static const luaL_Reg soundLib[] = {
        {"tone",    l_soundTone},
        {"play",    l_soundPlay},
        {"cue",     l_soundCue},
        {"note",    l_soundNote},
        {"stop",    l_soundStop},
        {"playing", l_soundPlaying},
        {"enabled", l_soundEnabled},
        {nullptr, nullptr}
      };
      luaL_newlib(_lua, soundLib);
      lua_setglobal(_lua, "sound");
    }

    static const luaL_Reg storeLib[] = {
      {"get", l_storeGet},
      {"set", l_storeSet},
      {nullptr, nullptr}
    };
    luaL_newlib(_lua, storeLib);
    lua_setglobal(_lua, "store");

    static const luaL_Reg spriteLib[] = {
      {"decode", l_spriteDecode},
      {"load",   l_spriteLoad},
      {nullptr, nullptr}
    };
    luaL_newlib(_lua, spriteLib);
    lua_setglobal(_lua, "sprite");

    lua_createtable(_lua, 0, 8);
    pushConst("BG",       Theme::BG);
    pushConst("SURFACE",  Theme::SURFACE);
    pushConst("TEXT",     Theme::TEXT);
    pushConst("TEXT_DIM", Theme::TEXT_DIM);
    pushConst("ACCENT",   Theme::ACCENT);
    pushConst("WARN",     Theme::WARN);
    pushConst("GOOD",     Theme::GOOD);
    pushConst("PAD",      Theme::PAD);
    lua_setglobal(_lua, "theme");

    lua_createtable(_lua, 0, 3);
    pushConst("w", SCREEN_W);
    pushConst("h", SCREEN_H);
    // The width of a full-bleed element inset by theme.PAD on both sides —
    // screen.w - theme.PAD * 2, which nearly every script writes out by hand.
    // A constant rather than a function because that is what it is; nothing
    // about it can change while a script runs.
    pushConst("content_w", UI::contentW());
    lua_setglobal(_lua, "screen");

    lua_pushcfunction(_lua, l_dirty);
    lua_setglobal(_lua, "dirty");

    lua_pushcfunction(_lua, l_quit);
    lua_setglobal(_lua, "quit");
    ctx().quit = false;

    lua_pushcfunction(_lua, l_print);   // Serial, not stdout
    lua_setglobal(_lua, "print");
  }

  void pushConst(const char *name, lua_Integer v) {
    lua_pushinteger(_lua, v);
    lua_setfield(_lua, -2, name);
  }

  // A script that errors is not called again — it renders an error screen
  // instead. Retrying every frame would just reprint the same failure sixty
  // times a second and hide whatever caused it.
  void captureError() {
    const char *msg = lua_tostring(_lua, -1);
    setError(msg ? msg : "unknown error");
    // The dev server console, BEFORE the pop: this is the one place the full
    // message is guaranteed alive, and _error is cut at 128 bytes for the
    // error screen. (DevLog::printf still caps a line at 192.)
    DevLog::printf("[%s] error: %s\n",
                   LuaVmDetail::ctx().appId[0] ? LuaVmDetail::ctx().appId : "lua",
                   msg ? msg : "unknown error");
    lua_pop(_lua, 1);
    _failed = true;
    Serial.printf("[lua] error: %s\n", _error);
    // Repaint, so ScriptApp::render() swaps in the error screen. Without this
    // an error raised from on_event() or update() left the last good frame on
    // the panel — buttons that looked live but no longer took taps.
    if (LuaVmDetail::ctx().display) LuaVmDetail::ctx().display->markDirty();
  }

  void setError(const char *msg) { strlcpy(_error, msg, sizeof(_error)); }

  lua_State         *_lua = nullptr;
  LuaVmDetail::Alloc _alloc;
  bool               _failed = false;
  bool               _hitOverflowWarned = false;
  char               _error[128] = {0};
};
