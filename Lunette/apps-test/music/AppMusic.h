#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Bt.h"
#include "../../Ams.h"

// ---------------------------------------------------------------------------
// MusicApp — Now Playing plus transport controls.
//
// Two sources, one screen. AMS supplies what is playing and drives the richer
// commands; HID is the fallback that works on anything. The button geometry is
// identical either way — only the header above it changes — so the layout never
// jumps around as AMS comes and goes.
//
// Six controls, not eight. The seek row went away because SkipForward/Backward
// is a coarse, app-defined jump rather than real scrubbing, which made it the
// least useful thing on screen while taking up the most awkward space. What it
// bought is room: the transport row is now round and centred with the
// play/pause as a proper hero button, and everything has 20-odd pixels of air
// around it instead of 6.
//
// Still no artwork and still no draggable scrubber — AMS provides neither. The
// progress bar is real though: Apple sends elapsed time plus a playback rate,
// and Ams::elapsed() extrapolates between updates, so it moves smoothly without
// polling anything.
// ---------------------------------------------------------------------------
class MusicApp : public App {
public:
  const char *id()   const override { return "music"; }
  const char *name() const override { return "Music"; }

  void attach(const SystemServices &sys) override { _bt = sys.bt; _ams = sys.ams; }

  void onEnter() override {
    _flash = -1;
    _msg[0] = 0;
    display->markDirty();
  }

  void update(uint32_t now) override {
    if (_flash >= 0 && (now - _flashMs) > FLASH_MS) {
      _flash = -1;
      display->markDirty();
    }
    if (_msg[0] && (now - _msgMs) > 2000) {
      _msg[0] = 0;
      display->markDirty();
    }
    if (_bt->consumeChange() || _ams->consumeChange()) display->markDirty();

    // Repaint once a second while playing so the progress bar and elapsed time
    // actually move. Only while playing: a paused screen costs nothing.
    if (_ams->available() && _ams->playing() && (now - _tickMs) >= 1000) {
      _tickMs = now;
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    const uint32_t now = millis();

    if (_ams->available()) renderNowPlaying(g, now);
    else                   renderStatusOnly(g);

    renderButtons(g);

    if (_msg[0]) {
      g->setTextSize(1);
      g->setTextColor(Theme::WARN);
      UI::centerText(g, _msg, UI::HINT_Y, 1);
    }
  }

  bool onEvent(const InputEvent &e) override {
    if (e.type != EventType::Tap) return false;   // swipe up falls through

    const Btn *b = table();
    for (uint8_t i = 0; i < BTN_COUNT; i++) {
      if (e.x < b[i].x || e.x >= b[i].x + b[i].w) continue;
      if (e.y < b[i].y || e.y >= b[i].y + b[i].h) continue;

      if (press(b[i])) {
        _flash = (int8_t)i;
        _flashMs = millis();
        _msg[0] = 0;
      } else {
        note(!_bt->wanted()      ? "turn on bluetooth"
             : !_bt->connected() ? "no phone connected"
                                 : "phone has not subscribed");
      }
      display->markDirty();
      return true;
    }
    return true;
  }

private:
  // ---- layout ------------------------------------------------------------
  //
  // Rects are both the hit area and the drawing bounds. Round buttons are
  // circles inscribed in a square rect, which keeps the touch target slightly
  // larger than the visible circle — forgiving in exactly the right direction
  // on a 240px panel you're prodding with a thumb.
  struct Btn {
    int16_t      x, y, w, h;
    int16_t      s;        // glyph half-size
    bool         round;    // circle, else pill
    bool         primary;  // the accent-filled hero button
    Bt::Media    hid;      // always available
    Ams::Command ams;      // preferred when AMS is up
  };

  static const uint8_t  BTN_COUNT = 6;
  static const uint32_t FLASH_MS  = 140;

  static const Btn *table() {
    static const Btn b[BTN_COUNT] = {
      // Transport, centred on x=120. 50px circles either side of a 68px hero,
      // with 11px between them.
      {  25, 133, 50, 50, 11, true,  false, Bt::Media::Prev,      Ams::Command::PreviousTrack   },
      {  86, 124, 68, 68, 14, true,  true,  Bt::Media::PlayPause, Ams::Command::TogglePlayPause },
      { 165, 133, 50, 50, 11, true,  false, Bt::Media::Next,      Ams::Command::NextTrack       },
      // Volume pills. AMS has no mute command, so that one stays HID forever.
      {  24, 214, 60, 40,  9, false, false, Bt::Media::VolDown,   Ams::Command::VolumeDown      },
      {  90, 214, 60, 40,  9, false, false, Bt::Media::Mute,      Ams::Command::None            },
      { 156, 214, 60, 40,  9, false, false, Bt::Media::VolUp,     Ams::Command::VolumeUp        },
    };
    return b;
  }

  bool press(const Btn &b) {
    if (_ams->available() && b.ams != Ams::Command::None) {
      if (_ams->sendCommand(b.ams)) return true;
      // AMS said no — fall through and try the dumb path rather than give up.
    }
    return _bt->sendMedia(b.hid);
  }

  void note(const char *m) {
    strncpy(_msg, m, sizeof(_msg) - 1);
    _msg[sizeof(_msg) - 1] = 0;
    _msgMs = millis();
  }

  // ---- header: now playing -----------------------------------------------
  void renderNowPlaying(Arduino_GFX *g, uint32_t now) {
    char buf[40];

    // Which app is playing — quiet, and the only thing that isn't about the
    // track itself.
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, _ams->player()[0] ? _ams->player() : "MUSIC", 14, 1);

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, fit(buf, sizeof(buf), _ams->title(), 16), 34, 2);

    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, fit(buf, sizeof(buf), _ams->artist(), 32), 58, 1);

    // Progress. Real, extrapolated locally between phone updates.
    const float   dur  = _ams->duration();
    const float   el   = _ams->elapsed(now);
    const int16_t barW = SCREEN_W - Theme::PAD * 2;

    UI::progressBar(g, Theme::PAD, 82, barW, 6, dur > 0.0f ? el / dur : 0.0f,
                    Theme::ACCENT, Theme::SURFACE, false);

    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    g->setCursor(Theme::PAD, 94);
    g->print(mmss(buf, sizeof(buf), el));
    if (dur > 0.0f) {
      mmss(buf, sizeof(buf), dur);
      UI::rightText(g, SCREEN_W - Theme::PAD, 94, buf);
    }

    // Volume level, sitting just above the buttons that change it. Only drawn
    // when the phone has actually told us a level — an invented one is worse
    // than none.
    if (_ams->haveVolume()) {
      UI::progressBar(g, Theme::PAD, 202, barW, 4, _ams->volume(),
                      Theme::TEXT_DIM, Theme::SURFACE, false);
    }
  }

  // ---- header: no metadata -----------------------------------------------
  void renderStatusOnly(Arduino_GFX *g) {
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, "MUSIC", 14, 1);

    const bool live = _bt->ready();
    const bool sub  = _bt->subscribed();

    g->setTextColor(live && sub ? Theme::TEXT : Theme::WARN);
    UI::centerText(g, live && sub      ? "Remote"
             : live              ? "Not subscribed"
             : _bt->wanted()     ? "Waiting..."
                                 : "Bluetooth off", 40, 2);

    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, (live && sub) ? "no track info from this host" : _bt->stateText(), 66, 1);
  }

  // ---- buttons -----------------------------------------------------------
  void renderButtons(Arduino_GFX *g) {
    const bool live = _bt->ready() || _ams->available();
    const Btn *b = table();

    for (uint8_t i = 0; i < BTN_COUNT; i++) {
      const bool hot = (_flash == (int8_t)i);

      // The hero button is accent-filled at rest, so a press has to go lighter
      // rather than darker to read as a change.
      uint16_t fill;
      uint16_t ink;
      if (b[i].primary) {
        fill = hot ? Theme::TEXT : Theme::ACCENT;
        ink  = Theme::BG;
      } else {
        fill = hot ? Theme::ACCENT : Theme::SURFACE;
        ink  = hot ? Theme::BG : (live ? Theme::TEXT : Theme::TEXT_DIM);
      }

      if (b[i].round) {
        g->fillCircle(b[i].x + b[i].w / 2, b[i].y + b[i].h / 2, b[i].w / 2, fill);
      } else {
        g->fillRoundRect(b[i].x, b[i].y, b[i].w, b[i].h, b[i].h / 2, fill);
      }

      drawGlyph(g, i, b[i].x + b[i].w / 2, b[i].y + b[i].h / 2, b[i].s, ink);
    }
  }

  // ---- text helpers ------------------------------------------------------
  // Truncates with an ellipsis rather than letting a long title run off the
  // panel.
  static const char *fit(char *buf, size_t cap, const char *src, size_t maxChars) {
    if (!src || !src[0]) { buf[0] = 0; return buf; }
    if (maxChars > cap - 1) maxChars = cap - 1;
    if (strlen(src) <= maxChars) { strncpy(buf, src, cap - 1); buf[cap - 1] = 0; return buf; }
    strncpy(buf, src, maxChars);
    buf[maxChars] = 0;
    if (maxChars >= 2) { buf[maxChars - 1] = '.'; buf[maxChars - 2] = '.'; }
    return buf;
  }

  static const char *mmss(char *buf, size_t cap, float seconds) {
    if (seconds < 0.0f) seconds = 0.0f;
    const uint32_t s = (uint32_t)seconds;
    snprintf(buf, cap, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    return buf;
  }

  // ---- glyphs ------------------------------------------------------------
  void drawGlyph(Arduino_GFX *g, uint8_t i, int16_t cx, int16_t cy,
                 int16_t s, uint16_t c) {
    switch (i) {
      case 0: glyphSkip(g, cx, cy, s, c, false); break;
      case 1:
        // With AMS we know the real playback state, so the button shows the
        // action it will perform. Without it we can't know, so it shows both
        // symbols rather than guessing and being wrong half the time.
        if (!_ams->available())   glyphPlayPause(g, cx, cy, s, c);
        else if (_ams->playing()) glyphPause(g, cx, cy, s, c);
        else                      glyphPlay(g, cx, cy, s, c);
        break;
      case 2: glyphSkip(g, cx, cy, s, c, true); break;
      case 3: glyphMinus(g, cx, cy, s, c);      break;
      case 4: glyphMute(g, cx, cy, s, c);       break;
      case 5: glyphPlus(g, cx, cy, s, c);       break;
    }
  }

  // Nudged right by a couple of pixels: a triangle's visual centre of mass sits
  // left of its bounding box, so a mathematically centred play icon looks off.
  static void glyphPlay(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    g->fillTriangle(cx - s + 3, cy - s, cx - s + 3, cy + s, cx + s - 1, cy, c);
  }

  static void glyphPause(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    const int16_t w = (s >= 13) ? 5 : 4;
    g->fillRect(cx - w - 3, cy - s, w, 2 * s, c);
    g->fillRect(cx + 3, cy - s, w, 2 * s, c);
  }

  // Both symbols together: the command is a toggle and we don't know the state.
  static void glyphPlayPause(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    g->fillTriangle(cx - s, cy - s, cx - s, cy + s, cx - 2, cy, c);
    g->fillRect(cx + 2, cy - s, 3, 2 * s, c);
    g->fillRect(cx + 7, cy - s, 3, 2 * s, c);
  }

  static void glyphSkip(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s,
                        uint16_t c, bool forward) {
    const int16_t bar = 3;
    if (forward) {
      g->fillTriangle(cx - s, cy - s, cx - s, cy + s, cx + s - bar - 1, cy, c);
      g->fillRect(cx + s - bar, cy - s, bar, 2 * s, c);
    } else {
      g->fillTriangle(cx + s, cy - s, cx + s, cy + s, cx - s + bar + 1, cy, c);
      g->fillRect(cx - s, cy - s, bar, 2 * s, c);
    }
  }

  static void glyphPlus(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    g->fillRect(cx - s, cy - 2, 2 * s, 4, c);
    g->fillRect(cx - 2, cy - s, 4, 2 * s, c);
  }

  static void glyphMinus(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    g->fillRect(cx - s, cy - 2, 2 * s, 4, c);
  }

  static void glyphMute(Arduino_GFX *g, int16_t cx, int16_t cy, int16_t s, uint16_t c) {
    g->fillRect(cx - s, cy - s / 3, s / 2, (2 * s) / 3, c);
    g->fillTriangle(cx - s / 2, cy, cx - 1, cy - s, cx - 1, cy + s, c);
    g->drawLine(cx + 3, cy - s + 1, cx + s, cy + s - 1, c);
    g->drawLine(cx + 4, cy - s + 1, cx + s + 1, cy + s - 1, c);
  }

  // ---- state -------------------------------------------------------------
  Bt      *_bt  = nullptr;
  Ams     *_ams = nullptr;
  int8_t   _flash = -1;
  uint32_t _flashMs = 0;
  uint32_t _tickMs = 0;
  char     _msg[26] = {0};
  uint32_t _msgMs = 0;
};
