#pragma once
#include <stdint.h>
#include <string.h>

// ---------------------------------------------------------------------------
// SoundPattern — notes, tunes and the built-in cues, with no Arduino in sight.
//
// Arduino-free for the same reason as AlarmSchedule.h and UiGeom.h:
// tools/test_sound.cpp builds it with a host compiler. Buzzer.h plays what
// this produces; LuaVm.h's `sound` binding validates through it.
//
// A pattern is a list of Steps: a frequency (0 = rest) held for some
// milliseconds. Durations are milliseconds, not note lengths — exact, and
// nothing to get wrong about tempo.
//
// Text form, for tunes written by hand:
//     "C5:120 E5:120 G5:240 R:60 C6:400"
//   NOTE:MS, whitespace-separated. NOTE is a letter A-G, an optional # or b,
//   and an octave 3-8 ("C#5", "Bb4"); or R / - for a rest; or a plain
//   frequency in Hz ("440:100").
// ---------------------------------------------------------------------------
namespace SoundPattern {

  struct Step {
    uint16_t hz;    // 0 = silence
    uint16_t ms;
  };

  // Limits every app pattern is held to. Native code may exceed them (the
  // Buzzer app's sweep is 6s) but nothing from a script can.
  static const uint16_t MIN_HZ    = 100;
  static const uint16_t MAX_HZ    = 8000;
  static const uint16_t MIN_MS    = 10;
  static const uint16_t MAX_MS    = 2000;
  static const uint8_t  MAX_STEPS = 32;
  static const uint32_t MAX_TOTAL_MS = 10000;   // one pass of a pattern

  enum class Error : uint8_t {
    Ok = 0, Empty, TooMany, BadNote, BadDuration, TooLow, TooHigh,
    TooShort, TooLong, TotalTooLong, Syntax
  };

  inline const char *errorText(Error e) {
    switch (e) {
      case Error::Ok:           return "ok";
      case Error::Empty:        return "empty pattern";
      case Error::TooMany:      return "more than 32 notes";
      case Error::BadNote:      return "unknown note";
      case Error::BadDuration:  return "bad duration";
      case Error::TooLow:       return "frequency below 100 Hz";
      case Error::TooHigh:      return "frequency above 8000 Hz";
      case Error::TooShort:     return "note shorter than 10 ms";
      case Error::TooLong:      return "note longer than 2000 ms";
      case Error::TotalTooLong: return "pattern longer than 10 s";
      case Error::Syntax:       return "expected NOTE:MS";
    }
    return "?";
  }

  // "A4" -> 440, "C#5" -> 554, "Bb3" -> 233. 0 for anything else, including
  // rests (callers check for R themselves). Octaves 3-8: octave 2 is mostly
  // under the buzzer's 100 Hz floor anyway.
  //
  // Integer maths from octave 8 down, so host and device agree exactly.
  inline uint16_t noteHz(const char *s, size_t len) {
    if (!s || len < 2 || len > 3) return 0;
    static const int8_t base[] = {9, 11, 0, 2, 4, 5, 7};   // A B C D E F G
    char L = s[0];
    if (L >= 'a' && L <= 'g') L = (char)(L - 'a' + 'A');
    if (L < 'A' || L > 'G') return 0;
    int semi = base[L - 'A'];
    size_t i = 1;
    if (len == 3) {
      if (s[1] == '#')      semi += 1;
      else if (s[1] == 'b') semi -= 1;
      else return 0;
      i = 2;
    }
    char o = s[i];
    if (o < '3' || o > '8') return 0;
    int oct = o - '0';
    // Cb / B# cross the octave line.
    if (semi < 0)  { semi += 12; oct -= 1; }
    if (semi > 11) { semi -= 12; oct += 1; }
    if (oct < 3 || oct > 8) return 0;
    // C8..B8, rounded.
    static const uint16_t oct8[] = {4186, 4435, 4699, 4978, 5274, 5588,
                                    5920, 6272, 6645, 7040, 7459, 7902};
    uint32_t div = 1u << (8 - oct);
    return (uint16_t)((oct8[semi] + div / 2) / div);
  }

  inline uint16_t noteHz(const char *s) {
    return s ? noteHz(s, strlen(s)) : 0;
  }

  // One step against the app limits.
  inline Error checkStep(const Step &st) {
    if (st.hz != 0 && st.hz < MIN_HZ) return Error::TooLow;
    if (st.hz > MAX_HZ)               return Error::TooHigh;
    if (st.ms < MIN_MS)               return Error::TooShort;
    if (st.ms > MAX_MS)               return Error::TooLong;
    return Error::Ok;
  }

  inline Error validate(const Step *steps, uint8_t n) {
    if (!steps || n == 0) return Error::Empty;
    if (n > MAX_STEPS)    return Error::TooMany;
    uint32_t total = 0;
    for (uint8_t i = 0; i < n; i++) {
      Error e = checkStep(steps[i]);
      if (e != Error::Ok) return e;
      total += steps[i].ms;
    }
    return total > MAX_TOTAL_MS ? Error::TotalTooLong : Error::Ok;
  }

  // Parses the text form into `out`. Returns Error::Ok and sets `count`, or
  // the first problem found. The result is validated.
  inline Error parse(const char *text, Step *out, uint8_t max, uint8_t &count) {
    count = 0;
    if (!text) return Error::Empty;
    const char *p = text;
    while (true) {
      while (*p == ' ' || *p == '\t' || *p == '\n' || *p == ',') p++;
      if (!*p) break;
      const char *tok = p;
      while (*p && *p != ':' && *p != ' ' && *p != '\t' && *p != '\n' && *p != ',') p++;
      size_t tlen = (size_t)(p - tok);
      if (*p != ':' || tlen == 0) return Error::Syntax;
      p++;                                            // ':'
      if (*p < '0' || *p > '9') return Error::BadDuration;
      uint32_t ms = 0;
      while (*p >= '0' && *p <= '9') {
        ms = ms * 10 + (uint32_t)(*p - '0');
        if (ms > 65535) return Error::TooLong;
        p++;
      }
      if (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != ',') return Error::BadDuration;

      uint32_t hz;
      if (tlen == 1 && (tok[0] == 'R' || tok[0] == 'r' || tok[0] == '-')) {
        hz = 0;
      } else if (tok[0] >= '0' && tok[0] <= '9') {
        hz = 0;
        for (size_t k = 0; k < tlen; k++) {
          if (tok[k] < '0' || tok[k] > '9') return Error::BadNote;
          hz = hz * 10 + (uint32_t)(tok[k] - '0');
          if (hz > 65535) return Error::TooHigh;
        }
        if (hz == 0) return Error::TooLow;
      } else {
        hz = noteHz(tok, tlen);
        if (!hz) return Error::BadNote;
      }

      if (count >= max || count >= MAX_STEPS) return Error::TooMany;
      out[count].hz = (uint16_t)hz;
      out[count].ms = (uint16_t)ms;
      count++;
    }
    return validate(out, count);
  }

  // The built-in cues. Shared so every app's "success" sounds the same.
  inline const Step *cue(const char *name, uint8_t &n) {
    static const Step click[]   = {{2000, 15}};
    static const Step tick[]    = {{1500, 10}};
    static const Step success[] = {{1047, 80}, {1319, 80}, {1568, 140}};
    static const Step error[]   = {{400, 120}, {0, 60}, {400, 180}};
    static const Step notify[]  = {{880, 90}, {0, 60}, {1319, 140}};
    struct Entry { const char *name; const Step *steps; uint8_t n; };
    static const Entry table[] = {
      {"click",   click,   1},
      {"tick",    tick,    1},
      {"success", success, 3},
      {"error",   error,   3},
      {"notify",  notify,  3},
    };
    n = 0;
    if (!name) return nullptr;
    for (const Entry &e : table) {
      if (strcmp(e.name, name) == 0) { n = e.n; return e.steps; }
    }
    return nullptr;
  }

  // System notification alerts (Notifications.h, played by NotifyOverlay).
  // Not in the cue table: an app should not be able to sound exactly like a
  // phone notification. Both sit near the buzzer's loud 2.7 kHz resonance,
  // unlike the "notify" cue, and neither is the alarm's single-pitch triple.

  // A new notification: two rising blips, once. Short enough to ignore.
  inline const Step *notificationPattern(uint8_t &count) {
    static const Step p[] = {{2349, 60}, {0, 50}, {2794, 110}};   // D7, F7
    count = sizeof(p) / sizeof(p[0]);
    return p;
  }

  // An incoming call: two bursts of a fast two-tone trill, like a phone
  // ringing, then a pause. One ring is ~2 s; the overlay loops it while the
  // call banner is up and stops it when the banner goes.
  inline const Step *callPattern(uint8_t &count) {
    static const Step p[] = {
      {2400, 40}, {2800, 40}, {2400, 40}, {2800, 40}, {2400, 40},
      {2800, 40}, {2400, 40}, {2800, 40}, {2400, 40}, {2800, 40},
      {0, 200},
      {2400, 40}, {2800, 40}, {2400, 40}, {2800, 40}, {2400, 40},
      {2800, 40}, {2400, 40}, {2800, 40}, {2400, 40}, {2800, 40},
      {0, 1000},
    };
    count = sizeof(p) / sizeof(p[0]);
    return p;
  }
}
