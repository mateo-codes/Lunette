#pragma once
#include <Arduino_GFX_Library.h>
#include "Config.h"
#include "Theme.h"
#include "UI.h"
#include "Input.h"
#include "Display.h"
#include "Alarms.h"
#include "App.h"
#include "Buzzer.h"
#include "SoundPattern.h"
#include "Notifications.h"
#include "Ancs.h"

// ---------------------------------------------------------------------------
// NotifyOverlay — the banner a new notification drops over the current app.
//
// Not an App, for the same reason as AlarmOverlay: switching apps would run
// the foreground app's onExit() and throw a Lua app's state away. loop()
// draws the app, then this on top; the app keeps running underneath.
//
// PRIORITY: alarm > banner > app. Nothing is taken from the store while an
// alarm rings — it waits there, folded, until the alarm overlay is gone — and
// an alarm that starts under a banner closes it (and silences a call).
//
// WHAT CLOSES A BANNER: a swipe, BANNER_MS, a tap (which opens the
// Notifications app), an action button, or its notification vanishing from
// the store (removed on the phone, a call answered there, a disconnect). A
// call does not time out while it is present, but is capped at CALL_MAX_MS.
// Closing the banner never removes the notification.
//
// THE CALL RING LOOPS ON THE SYSTEM VOICE, which Buzzer does not cap the way
// it caps App loops. Every path through close() stops it; nothing else will.
//
// ACTION BUTTONS are for calls only (Accept / Decline, from the phone's own
// labels). Other notifications' actions are in the Notifications app — a
// Clear button on every banner would double its height for little use.
//
// TEXT. The built-in 6x8 font is ASCII, and ANCS strings are UTF-8, so every
// field goes through toAscii(): accented Latin-1 folds to its base letter,
// smart punctuation to the plain kind, pictographs are dropped, anything else
// is '?'. After that one char is one glyph and UI::textWidth() is exact.
//
// Taps and swipes are ignored for ARM_MS after the banner opens, same trap as
// AlarmOverlay: touch reports on release, so a gesture begun on the app would
// otherwise land on a banner that appeared under the finger.
// ---------------------------------------------------------------------------
class NotifyOverlay {
public:
  void begin(Display *d, Notifications *store, Alarms *alarms, Buzzer *buzzer,
             AppManager *apps, Ancs *ancs) {
    _display = d; _store = store; _alarms = alarms; _buzzer = buzzer;
    _apps = apps; _ancs = ancs;
  }

  bool active() const { return _id != 0; }

  // Call every tick, outside the sleep guards: this is what wakes the watch.
  // Returns true on the tick a banner opens (or replaces another), so the
  // caller can wake the screen, the way it does for Alarms::update().
  bool update(uint32_t nowMs) {
    if (!_store || !_store->ready()) return false;
    if (_alarms && _alarms->ringing()) {
      if (_id) close();
      return false;
    }

    if (_id) {
      if (_store->generation() != _gen) {
        _gen = _store->generation();
        if (!_store->get(_id)) close();
        else if (_display) _display->markDirty();   // content may have changed
      }
      if (_id) {
        const uint32_t age = nowMs - _openedMs;
        if (age >= (_call ? (uint32_t)CALL_MAX_MS : (uint32_t)BANNER_MS)) close();
      }
      // A call keeps the screen; whatever arrives meanwhile waits in the store.
      if (_id && _call) return false;
    }

    // A new alert replaces a plain banner already up, as on the phone.
    Notifications::Alert a;
    if (!_store->takeAlert(a, nowMs)) return false;
    if (!_store->get(a.id)) return false;
    open(a, nowMs);
    return true;
  }

  // Closes the banner (and silences a call) without touching the store. For
  // enterSleep(): a PWR tap during a call means "quiet", as on a phone.
  void dismiss() { if (_id) close(); }

  // Returns true if the event was the banner's; false means pass it to the app.
  bool handle(const InputEvent &e, uint32_t nowMs) {
    if (!_id || !e) return false;
    const bool armed = (int32_t)(nowMs - _openedMs) >= (int32_t)ARM_MS;

    if (e.type == EventType::SwipeUp || e.type == EventType::SwipeDown ||
        e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      if (!armed) return false;   // the app's gesture, begun before the banner
      close();
      return true;
    }

    if (!_drawn || !UI::hit(e.x, e.y, _card)) return false;
    if (e.type != EventType::Tap || !armed) return true;   // swallowed

    if (_hasPos && UI::hit(e.x, e.y, _pos, 4))      act(true);
    else if (_hasNeg && UI::hit(e.x, e.y, _neg, 4)) act(false);
    else                                            openApp();
    return true;
  }

  // Draws over whatever the app just rendered. Nothing when idle.
  void render(Arduino_GFX *g) {
    _drawn = false;
    if (!_id || !_store) return;
    const Notification *n = _store->get(_id);
    if (!n) return;

    char app[sizeof(n->app)], line[LINE_CAP];
    char title[sizeof(n->title)], body[MSG_CAP];
    toAscii(app, sizeof(app), n->app);
    toAscii(title, sizeof(title), n->title[0] ? n->title : n->subtitle);
    if (!title[0]) snprintf(title, sizeof(title), "%s", _call ? "Unknown caller" : "New notification");

    // Title: one line at size 2 if it fits, else up to two at size 1.
    const bool bigTitle = UI::textWidth(title, 2) <= TEXT_W;
    char tl[2][LINE_CAP];
    const uint8_t titleLines = bigTitle ? 0 : wrap(title, COLS, tl, 2);
    const int16_t titleH = bigTitle ? 16 : (int16_t)(titleLines * LINE_H - 2);

    char ml[MSG_LINES][LINE_CAP];
    uint8_t msgLines = 0;
    if (!_call && _store->prefs().previewMessage && n->message[0]) {
      toAscii(body, sizeof(body), n->message);
      msgLines = wrap(body, COLS, ml, MSG_LINES);
    }

    const bool live = _call && _ancs && _ancs->available();
    _hasPos = live && (n->flags & Notifications::F_POSITIVE);
    _hasNeg = live && (n->flags & Notifications::F_NEGATIVE);

    int16_t h = INSET + 8 + GAP + titleH;
    if (msgLines) h += GAP + (int16_t)(msgLines * LINE_H - 2);
    if (_hasPos || _hasNeg) h += GAP + 4 + BTN_H;
    h += INSET;

    _card = UI::Rect{CARD_X, CARD_Y, CARD_W, h};
    // A BG ring first, so the card reads as floating over app cards that are
    // SURFACE-coloured too.
    g->drawRoundRect(CARD_X - 1, CARD_Y - 1, CARD_W + 2, h + 2, RADIUS + 1, Theme::BG);
    UI::outlinedPanel(g, _card, Theme::SURFACE, _call ? Theme::GOOD : Theme::TEXT_DIM, RADIUS);

    const int16_t x = CARD_X + INSET;
    int16_t y = CARD_Y + INSET;

    // Top line: who, and how many.
    g->setTextSize(1);
    if (_call) {
      g->setTextColor(Theme::GOOD);
      fit(line, "Incoming call", COLS);
    } else {
      g->setTextColor(Theme::ACCENT);
      fit(line, app[0] ? app : "Notification", _count > 1 ? COLS - 8 : COLS);
    }
    g->setCursor(x, y);
    g->print(line);
    if (_count > 1) {
      snprintf(line, sizeof(line), "%u new", (unsigned)_count);
      g->setTextColor(Theme::TEXT_DIM);
      UI::rightText(g, CARD_X + CARD_W - INSET, y, line, 1);
    }
    y += 8 + GAP;

    g->setTextColor(Theme::TEXT);
    if (bigTitle) {
      g->setTextSize(2);
      g->setCursor(x, y);
      g->print(title);
    } else {
      g->setTextSize(1);
      for (uint8_t i = 0; i < titleLines; i++) {
        g->setCursor(x, (int16_t)(y + i * LINE_H));
        g->print(tl[i]);
      }
    }
    y += titleH;

    if (msgLines) {
      y += GAP;
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT);
      for (uint8_t i = 0; i < msgLines; i++) {
        g->setCursor(x, (int16_t)(y + i * LINE_H));
        g->print(ml[i]);
      }
      y += (int16_t)(msgLines * LINE_H - 2);
    }

    if (_hasPos || _hasNeg) {
      y += GAP + 4;
      const bool both = _hasPos && _hasNeg;
      const int16_t bw = both ? (int16_t)((TEXT_W - 8) / 2) : TEXT_W;
      int16_t bx = x;
      if (_hasNeg) {
        _neg = actionButton(g, bx, y, bw, n->negLabel, "Decline", Theme::WARN);
        bx = (int16_t)(bx + bw + 8);
      }
      if (_hasPos) _pos = actionButton(g, bx, y, bw, n->posLabel, "Accept", Theme::GOOD);
    }
    _drawn = true;
  }

private:
  static const uint32_t BANNER_MS   = 6000;
  static const uint32_t CALL_MAX_MS = 30000;
  static const uint32_t ARM_MS      = 500;

  // Inset from the panel's rounded corners, not Theme::PAD: the banner is
  // meant to cover the app's header, and at 10px the text (at +12) still
  // clears a ~40px corner radius.
  static const int16_t CARD_X = 10;
  static const int16_t CARD_Y = 10;
  static const int16_t CARD_W = SCREEN_W - 2 * CARD_X;
  static const int16_t RADIUS = 14;
  static const int16_t INSET  = 12;
  static const int16_t GAP    = 6;
  static const int16_t LINE_H = 10;       // size-1 text plus 2px leading
  static const int16_t BTN_H  = 36;
  static const int16_t TEXT_W = CARD_W - 2 * INSET;
  static const uint8_t COLS   = (uint8_t)(TEXT_W / 6);   // size-1 chars per line
  static const uint8_t MSG_LINES = 3;
  static const size_t  LINE_CAP  = COLS + 1;
  // More than MSG_LINES * COLS, so wrap() can tell the preview was cut.
  static const size_t  MSG_CAP   = 160;

  void open(const Notifications::Alert &a, uint32_t nowMs) {
    stopRing();
    _id = a.id;
    _count = a.count;
    _call = a.call;
    _openedMs = nowMs;
    _gen = _store->generation();
    _drawn = false;
    _hasPos = _hasNeg = false;

    if (_buzzer && a.buzz) {
      uint8_t n = 0;
      if (_call) {
        const Buzzer::Step *p = SoundPattern::callPattern(n);
        _ringing = _buzzer->play(p, n, true, Buzzer::Voice::System);
      } else {
        const Buzzer::Step *p = SoundPattern::notificationPattern(n);
        _buzzer->play(p, n, false, Buzzer::Voice::System);
      }
    }
    if (_display) _display->markDirty();
  }

  void close() {
    stopRing();
    _id = 0;
    _count = 0;
    _call = false;
    _drawn = false;
    _hasPos = _hasNeg = false;
    if (_display) _display->markDirty();   // repaint the app without us
  }

  // Only stops the System voice: an alarm (higher) is left alone, and if the
  // ring was already cut off by one, stop() is a no-op.
  void stopRing() {
    if (!_ringing) return;
    _ringing = false;
    if (_buzzer && _buzzer->voice() == Buzzer::Voice::System)
      _buzzer->stop(Buzzer::Voice::System);
  }

  void act(bool positive) {
    const uint32_t id = _id;
    close();
    _store->markRead(id);
    if (_ancs && _ancs->available()) _ancs->performAction(id, positive);
  }

  // A single banner opens the app on that entry; a summary opens the list,
  // where all N are waiting unread.
  void openApp() {
    const uint32_t id = _id;
    const bool summary = _count > 1;
    close();
    if (!_apps) return;
    const int8_t idx = _apps->indexOf(NOTIFY_APP_ID);
    if (idx < 0) return;
    if (!summary) {
      _store->setFocus(id);
      _store->markRead(id);
    }
    // relaunch, not switchTo: if the app is already on screen it has to
    // re-enter to read the new focus.
    _apps->relaunch(idx);
  }

  UI::Rect actionButton(Arduino_GFX *g, int16_t x, int16_t y, int16_t w,
                        const char *label, const char *fallback, uint16_t color) {
    char txt[sizeof(Notification::posLabel)], cut[LINE_CAP];
    toAscii(txt, sizeof(txt), label);
    if (!txt[0]) snprintf(txt, sizeof(txt), "%s", fallback);
    UI::Rect r{x, y, w, BTN_H};
    g->fillRoundRect(x, y, w, BTN_H, 8, color);
    g->setTextColor(Theme::BG);
    if (UI::textWidth(txt, 2) <= w - 8) {
      UI::textIn(g, r, txt, 2);
    } else {
      fit(cut, txt, (uint8_t)((w - 8) / 6));
      UI::textIn(g, r, cut, 1);
    }
    return r;
  }

  // ---- text ---------------------------------------------------------------
  // UTF-8 -> the font's ASCII, one line: control chars and newlines become
  // spaces, runs of spaces collapse, and the ends are trimmed. A malformed
  // byte is '?', never a lead byte left for the font to draw as garbage.
  static void toAscii(char *dst, size_t cap, const char *src) {
    // U+00C0..U+00FF folded to a base letter; x and / for the two operators.
    static const char LATIN1[] =
        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
    size_t o = 0;
    if (!cap) return;
    const uint8_t *p = (const uint8_t *)(src ? src : "");
    while (*p && o + 1 < cap) {
      uint32_t cp;
      const uint8_t c = p[0];
      if (c < 0x80) {
        cp = c; p += 1;
      } else if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F); p += 2;
      } else if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        p += 3;
      } else if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 &&
                 (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
             ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        p += 4;
      } else {
        cp = '?'; p += 1;
      }

      char one[2] = {'?', 0};
      const char *out = one;
      if (cp < 0x20 || cp == 0x7F || cp == 0xA0 || cp == 0x2028 || cp == 0x2029) {
        one[0] = ' ';
      } else if (cp < 0x7F) {
        one[0] = (char)cp;
      } else if (cp >= 0xC0 && cp <= 0xFF) {
        one[0] = LATIN1[cp - 0xC0];
      } else if (cp == 0x2018 || cp == 0x2019 || cp == 0x201A || cp == 0xB4 || cp == 0x2032) {
        one[0] = '\'';
      } else if (cp == 0x201C || cp == 0x201D || cp == 0x201E || cp == 0xAB || cp == 0xBB) {
        one[0] = '"';
      } else if (cp == 0x2010 || cp == 0x2011 || cp == 0x2013 || cp == 0x2014 || cp == 0x2212) {
        one[0] = '-';
      } else if (cp == 0x2022 || cp == 0xB7) {
        one[0] = '*';
      } else if (cp == 0x2026) {
        out = "...";
      } else if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2060 && cp <= 0x206F) ||
                 (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF ||
                 (cp >= 0x2600 && cp <= 0x27BF) || cp >= 0x1F000) {
        continue;   // zero-width, variation selectors, emoji and pictographs
      }

      for (; *out && o + 1 < cap; out++) {
        if (*out == ' ' && (o == 0 || dst[o - 1] == ' ')) continue;
        dst[o++] = *out;
      }
    }
    while (o > 0 && dst[o - 1] == ' ') o--;
    dst[o] = 0;
  }

  // `src` cut to `cols` chars, ending in "..." when it did not fit.
  static void fit(char *dst, const char *src, uint8_t cols) {
    const size_t len = strlen(src);
    if (len <= cols) { memcpy(dst, src, len + 1); return; }
    const size_t keep = cols > 3 ? (size_t)(cols - 3) : 0;
    memcpy(dst, src, keep);
    size_t k = keep;
    while (k > 0 && dst[k - 1] == ' ') k--;
    memcpy(dst + k, "...", 4);
  }

  // Greedy word wrap of ASCII `s` into at most `maxLines` lines of `cols`
  // chars. A word longer than a line is broken; the last line ends in "..."
  // if text remains. Returns the number of lines written.
  static uint8_t wrap(const char *s, uint8_t cols, char (*lines)[LINE_CAP], uint8_t maxLines) {
    uint8_t n = 0;
    while (*s && n < maxLines) {
      while (*s == ' ') s++;
      if (!*s) break;
      const size_t len = strlen(s);
      if (len <= cols || n + 1 == maxLines) {
        fit(lines[n++], s, cols);
        break;
      }
      size_t cut = cols;
      while (cut > 0 && s[cut] != ' ') cut--;
      if (cut == 0) cut = cols;
      size_t k = cut;
      while (k > 0 && s[k - 1] == ' ') k--;
      memcpy(lines[n], s, k);
      lines[n][k] = 0;
      n++;
      s += cut;
    }
    return n;
  }

  // lua/notify — app ids are capped at 11 chars; the display name is
  // "Notifications".
  static constexpr const char *NOTIFY_APP_ID = "notify";

  Display       *_display = nullptr;
  Notifications *_store   = nullptr;
  Alarms        *_alarms  = nullptr;
  Buzzer        *_buzzer  = nullptr;
  AppManager    *_apps    = nullptr;
  Ancs          *_ancs    = nullptr;

  uint32_t _id       = 0;       // store id on screen; 0 = no banner
  uint8_t  _count    = 0;       // > 1: summary
  bool     _call     = false;
  bool     _ringing  = false;   // our call loop is (or was) on the buzzer
  uint32_t _openedMs = 0;
  uint32_t _gen      = 0;       // store generation last checked

  bool     _drawn  = false;     // rects below are from a finished frame
  bool     _hasPos = false;
  bool     _hasNeg = false;
  UI::Rect _card{0, 0, 0, 0};
  UI::Rect _pos{0, 0, 0, 0};
  UI::Rect _neg{0, 0, 0, 0};
};
