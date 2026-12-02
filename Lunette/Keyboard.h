#pragma once
#include <Arduino_GFX_Library.h>
#include "Config.h"
#include "Theme.h"

// ---------------------------------------------------------------------------
// Keyboard — on-screen text entry for a 240px-wide screen.
//
// Sizing is the whole design problem. A phone-style 10-column QWERTY gives
// 24px keys, which is below the roughly 30px a fingertip can reliably hit,
// and the CST816 only reports a tap once on release — there's no preview or
// drag-to-correct to soften a near miss. So: 7 columns, 33x36px keys, laid
// out ALPHABETICALLY rather than QWERTY. Nobody has muscle memory for a
// 7-wide keyboard, so findability beats familiarity here.
//
// Three pages: lowercase, uppercase, symbols. 26 letters fit in 4 rows of 7
// with two blanks; the last two cells of the letter pages are left empty
// rather than crammed, because a mis-sized key is worse than no key.
//
// The typed text is shown in the clear. On a watch there's no shoulder-surfing
// threat worth the cost of typing a 20-character WPA2 key blind.
// ---------------------------------------------------------------------------
class Keyboard {
public:
  enum class Result : uint8_t { None, Changed, Accept, Cancel };

  void reset(const char *initial = nullptr) {
    _len = 0;
    _buf[0] = 0;
    _page = 0;
    if (initial) {
      strncpy(_buf, initial, sizeof(_buf) - 1);
      _buf[sizeof(_buf) - 1] = 0;
      _len = strlen(_buf);
    }
  }

  const char *text() const { return _buf; }
  uint8_t length() const { return _len; }

  // top is where the key grid starts; the caller owns everything above it.
  void render(Arduino_GFX *g, int16_t top) const {
    const char *keys = pageChars();

    for (uint8_t i = 0; i < COLS * ROWS; i++) {
      char c = keys[i];
      if (c == ' ') continue;   // blank cell, draw nothing

      int16_t x = originX() + (i % COLS) * KEY_W;
      int16_t y = top + (i / COLS) * KEY_H;

      g->fillRoundRect(x + 1, y + 1, KEY_W - 2, KEY_H - 2, 4, Theme::SURFACE);
      g->setTextSize(2);
      g->setTextColor(Theme::TEXT);
      g->setCursor(x + (KEY_W - 12) / 2, y + (KEY_H - 16) / 2);
      g->print(c);
    }

    // Function row
    int16_t fy = top + ROWS * KEY_H;
    drawFn(g, FN_X[0], fy, FN_W[0], _page == 1 ? "abc" : "ABC", _page == 1);
    drawFn(g, FN_X[1], fy, FN_W[1], _page == 2 ? "abc" : "123", _page == 2);
    drawFn(g, FN_X[2], fy, FN_W[2], "space", false);
    drawFn(g, FN_X[3], fy, FN_W[3], "del", false);
    drawFn(g, FN_X[4], fy, FN_W[4], "OK", true);
  }

  Result tap(int16_t tx, int16_t ty, int16_t top) {
    // Function row first — it sits below the grid.
    int16_t fy = top + ROWS * KEY_H;
    if (ty >= fy && ty < fy + KEY_H) {
      for (uint8_t i = 0; i < 5; i++) {
        if (tx >= FN_X[i] && tx < FN_X[i] + FN_W[i]) {
          switch (i) {
            case 0: _page = (_page == 1) ? 0 : 1; return Result::Changed;
            case 1: _page = (_page == 2) ? 0 : 2; return Result::Changed;
            case 2: return append(' ');
            case 3:
              if (_len > 0) { _buf[--_len] = 0; return Result::Changed; }
              return Result::None;
            case 4: return Result::Accept;
          }
        }
      }
      return Result::None;
    }

    if (ty < top || ty >= fy) return Result::None;
    if (tx < originX()) return Result::None;

    uint8_t col = (uint8_t)((tx - originX()) / KEY_W);
    uint8_t row = (uint8_t)((ty - top) / KEY_H);
    if (col >= COLS || row >= ROWS) return Result::None;

    char c = pageChars()[row * COLS + col];
    if (c == ' ') return Result::None;

    // Shift is one-shot, like a phone: type a capital, fall back to lowercase.
    Result r = append(c);
    if (_page == 1) _page = 0;
    return r;
  }

  // Height the widget needs below `top`.
  static int16_t height() { return (ROWS + 1) * KEY_H; }

private:
  static const uint8_t COLS = 7;
  static const uint8_t ROWS = 4;
  static const int16_t KEY_W = 33;
  static const int16_t KEY_H = 36;

  static int16_t originX() { return (SCREEN_W - COLS * KEY_W) / 2; }

  // Function-row geometry, laid out to fill 240px exactly.
  static constexpr int16_t FN_X[5] = {2, 48, 94, 158, 200};
  static constexpr int16_t FN_W[5] = {44, 44, 62, 40, 38};

  const char *pageChars() const {
    // 28 cells per page (4 rows x 7). Trailing spaces are blank keys.
    switch (_page) {
      case 1:  return "ABCDEFGHIJKLMNOPQRSTUVWXYZ  ";
      case 2:  return "0123456789!@#$%^&*()-_=+.,?/";
      default: return "abcdefghijklmnopqrstuvwxyz  ";
    }
  }

  Result append(char c) {
    if (_len >= sizeof(_buf) - 1) return Result::None;
    _buf[_len++] = c;
    _buf[_len] = 0;
    return Result::Changed;
  }

  static void drawFn(Arduino_GFX *g, int16_t x, int16_t y, int16_t w,
                     const char *label, bool active) {
    g->fillRoundRect(x, y + 1, w, KEY_H - 2, 4,
                     active ? Theme::ACCENT : Theme::SURFACE);
    g->setTextSize(1);
    g->setTextColor(active ? Theme::BG : Theme::TEXT);
    int16_t tw = (int16_t)strlen(label) * 6;
    g->setCursor(x + (w - tw) / 2, y + KEY_H / 2 - 4);
    g->print(label);
  }

  char    _buf[65] = {0};   // WPA2-PSK is 63 chars max
  uint8_t _len = 0;
  uint8_t _page = 0;        // 0 lower, 1 upper, 2 symbols
};

// Out-of-line definitions for the constexpr arrays (needed pre-C++17, and the
// ESP32 Arduino core is not always built with -std=c++17).
constexpr int16_t Keyboard::FN_X[5];
constexpr int16_t Keyboard::FN_W[5];
