// ---------------------------------------------------------------------------
// test_sound.cpp — host test for SoundPattern.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_sound tools/test_sound.cpp && /tmp/test_sound
//
// Run by tools/preflight.sh. Covers note names, the text form, the limits a
// script is held to, the built-in cues, and the notification alerts.
// ---------------------------------------------------------------------------
#include "../SoundPattern.h"
#include <cstdio>
#include <cstring>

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

using namespace SoundPattern;
#define E(x) ((int)Error::x)

static int parseErr(const char *s) {
  Step b[MAX_STEPS];
  uint8_t n;
  return (int)parse(s, b, MAX_STEPS, n);
}

int main() {
  // ---- notes --------------------------------------------------------------
  CHECK(noteHz("A4"), 440);
  CHECK(noteHz("a4"), 440);
  CHECK(noteHz("A5"), 880);
  CHECK(noteHz("C4"), 262);           // 261.63
  CHECK(noteHz("C8"), 4186);
  CHECK(noteHz("B8"), 7902);
  CHECK(noteHz("C3"), 131);           // 130.81
  CHECK(noteHz("C#5"), 554);          // 554.37
  CHECK(noteHz("Db5"), 554);          // same pitch
  CHECK(noteHz("Bb3"), 233);          // 233.08
  CHECK(noteHz("Cb4"), noteHz("B3")); // crosses the octave down
  CHECK(noteHz("B#4"), noteHz("C5")); // and up
  CHECK(noteHz("B#8"), 0);            // would be octave 9
  CHECK(noteHz("Cb3"), 0);            // would be octave 2
  CHECK(noteHz("C2"), 0);
  CHECK(noteHz("C9"), 0);
  CHECK(noteHz("H4"), 0);
  CHECK(noteHz("A"), 0);
  CHECK(noteHz("A#"), 0);
  CHECK(noteHz("Ax4"), 0);
  CHECK(noteHz(""), 0);
  CHECK(noteHz(nullptr), 0);

  // ---- parse --------------------------------------------------------------
  {
    Step b[MAX_STEPS];
    uint8_t n = 99;
    CHECK((int)parse("C5:120 E5:120 G5:240 R:60 C6:400", b, MAX_STEPS, n), E(Ok));
    CHECK(n, 5);
    CHECK(b[0].hz, 523);  CHECK(b[0].ms, 120);
    CHECK(b[3].hz, 0);    CHECK(b[3].ms, 60);
    CHECK(b[4].hz, 1047); CHECK(b[4].ms, 400);

    CHECK((int)parse("  440:100,-:50\n880:100  ", b, MAX_STEPS, n), E(Ok));
    CHECK(n, 3);
    CHECK(b[0].hz, 440); CHECK(b[1].hz, 0); CHECK(b[2].hz, 880);
  }
  CHECK(parseErr(""), E(Empty));
  CHECK(parseErr("   "), E(Empty));
  CHECK(parseErr(nullptr), E(Empty));
  CHECK(parseErr("C5"), E(Syntax));
  CHECK(parseErr(":100"), E(Syntax));
  CHECK(parseErr("C5 100"), E(Syntax));
  CHECK(parseErr("C5:"), E(BadDuration));
  CHECK(parseErr("C5:1x0"), E(BadDuration));
  CHECK(parseErr("Z5:100"), E(BadNote));
  CHECK(parseErr("44a:100"), E(BadNote));
  CHECK(parseErr("0:100"), E(TooLow));
  CHECK(parseErr("50:100"), E(TooLow));
  CHECK(parseErr("9000:100"), E(TooHigh));
  CHECK(parseErr("99999:100"), E(TooHigh));
  CHECK(parseErr("A4:5"), E(TooShort));
  CHECK(parseErr("A4:2001"), E(TooLong));
  CHECK(parseErr("A4:99999"), E(TooLong));
  CHECK(parseErr("A4:2000 A4:2000 A4:2000 A4:2000 A4:2000"), E(Ok));    // exactly 10 s
  CHECK(parseErr("A4:2000 A4:2000 A4:2000 A4:2000 A4:2000 R:10"), E(TotalTooLong));
  {
    // 33 notes
    char buf[33 * 7 + 1] = {0};
    for (int i = 0; i < 33; i++) std::strcat(buf, "A4:10 ");
    CHECK(parseErr(buf), E(TooMany));
    buf[32 * 6] = 0;                                   // 32 notes
    CHECK(parseErr(buf), E(Ok));
  }
  {
    // A small out-buffer is honoured.
    Step b[2];
    uint8_t n;
    CHECK((int)parse("A4:10 A4:10 A4:10", b, 2, n), E(TooMany));
  }

  // ---- validate -----------------------------------------------------------
  {
    const Step ok[]  = {{440, 100}, {0, 10}};
    const Step low[] = {{99, 100}};
    CHECK((int)validate(ok, 2), E(Ok));
    CHECK((int)validate(low, 1), E(TooLow));
    CHECK((int)validate(ok, 0), E(Empty));
    CHECK((int)validate(nullptr, 1), E(Empty));
    CHECK((int)validate(ok, 33), E(TooMany));
  }

  // ---- cues ---------------------------------------------------------------
  {
    const char *names[] = {"click", "tick", "success", "error", "notify"};
    for (const char *nm : names) {
      uint8_t n = 0;
      const Step *s = cue(nm, n);
      CHECK(s != nullptr, 1);
      CHECK(n > 0, 1);
      CHECK((int)validate(s, n), E(Ok));    // cues obey the app limits too
    }
    uint8_t n = 7;
    CHECK(cue("boom", n) == nullptr, 1);
    CHECK(n, 0);
    CHECK(cue(nullptr, n) == nullptr, 1);
  }

  // ---- notification alerts ------------------------------------------------
  {
    uint8_t nn = 0, nc = 0, nq = 0;
    const Step *note = notificationPattern(nn);
    const Step *call = callPattern(nc);
    const Step *cueN = cue("notify", nq);
    CHECK(nn > 0, 1);
    CHECK(nc > 0, 1);
    CHECK((int)validate(note, nn), E(Ok));   // held to the app limits too
    CHECK((int)validate(call, nc), E(Ok));

    uint32_t noteMs = 0, noteOn = 0, callMs = 0, callOn = 0;
    for (uint8_t i = 0; i < nn; i++) { noteMs += note[i].ms; if (note[i].hz) noteOn += note[i].ms; }
    for (uint8_t i = 0; i < nc; i++) { callMs += call[i].ms; if (call[i].hz) callOn += call[i].ms; }
    CHECK(noteMs <= 400, 1);                 // a blip, not a ring
    CHECK(callOn > noteOn * 2, 1);           // a call is clearly stronger
    CHECK(callMs >= 1500, 1);
    CHECK(call[nc - 1].hz, 0);               // ends on a rest, so it loops cleanly

    // Distinct from the alarm (one pitch, three equal beeps): two pitches.
    CHECK(note[0].hz != note[nn - 1].hz, 1);
    CHECK(note[0].hz != 0, 1);
    // And not the app-reachable "notify" cue.
    bool same = nn == nq;
    for (uint8_t i = 0; same && i < nn; i++) same = note[i].hz == cueN[i].hz && note[i].ms == cueN[i].ms;
    CHECK(same, 0);
    CHECK(cue("notification", nq) == nullptr, 1);
    CHECK(cue("call", nq) == nullptr, 1);
  }

  CHECK(std::strcmp(errorText(Error::TooLow), "frequency below 100 Hz"), 0);

  if (failures) {
    std::printf("%d of %d failed\n", failures, cases);
    return 1;
  }
  std::printf("%d cases pass\n", cases);
  return 0;
}
