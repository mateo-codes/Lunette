// ---------------------------------------------------------------------------
// test_alarms.cpp — host test for AlarmSchedule.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_alarms tools/test_alarms.cpp && /tmp/test_alarms
//
// Run by tools/preflight.sh. Covers the cases that decide whether someone is
// woken up on time: midnight, the week wrap, month/year rollover, a clock that
// jumps either way, and the deep-sleep lead.
// ---------------------------------------------------------------------------
#include "../AlarmSchedule.h"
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

#define CHECK_STR(expr, expected)                                              \
  do {                                                                         \
    cases++;                                                                    \
    const char *got_ = (expr);                                                  \
    if (std::strcmp(got_, expected) != 0) {                                     \
      std::printf("  FAIL %s:%d  %s == \"%s\", expected \"%s\"\n",              \
                  __FILE__, __LINE__, #expr, got_, expected);                   \
      failures++;                                                               \
    }                                                                           \
  } while (0)

using namespace AlarmSchedule;

// Unix seconds for a civil date, same algorithm as Clock::toUnix.
static uint32_t at(int y, int m, int d, int hh = 0, int mm = 0, int ss = 0) {
  y -= (m <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097L + (long)doe - 719468L;
  return (uint32_t)(days * 86400L + hh * 3600L + mm * 60L + ss);
}

static const uint8_t SUN = 1 << 0, MON = 1 << 1, WED = 1 << 3,
                     FRI = 1 << 5, SAT = 1 << 6;

int main() {
  // ---- weekday ------------------------------------------------------------
  CHECK(weekdayOf(0), 4);                                 // 1970-01-01 Thu
  CHECK(weekdayOf(at(2026, 9, 16)), 3);                   // Wednesday
  CHECK(weekdayOf(at(2026, 9, 20, 23, 59, 59)), 0);       // Sunday
  CHECK(weekdayOf(at(2026, 9, 21)), 1);                   // Monday

  // ---- once / daily -------------------------------------------------------
  {
    uint32_t now = at(2026, 9, 16, 6, 0);
    CHECK(nextOccurrence(now, 7, 30, 0), at(2026, 9, 16, 7, 30));
    // Already past today -> tomorrow.
    CHECK(nextOccurrence(at(2026, 9, 16, 8, 0), 7, 30, 0), at(2026, 9, 17, 7, 30));
    // Strictly after: the exact second rolls to the next day.
    CHECK(nextOccurrence(at(2026, 9, 16, 7, 30), 7, 30, 0), at(2026, 9, 17, 7, 30));
    // One second before still lands today.
    CHECK(nextOccurrence(at(2026, 9, 16, 7, 29, 59), 7, 30, 0), at(2026, 9, 16, 7, 30));
    CHECK(nextOccurrence(now, 7, 30, DAYS_ALL), at(2026, 9, 16, 7, 30));
    // Midnight alarm.
    CHECK(nextOccurrence(at(2026, 9, 16, 23, 59), 0, 0, 0), at(2026, 9, 17, 0, 0));
  }

  // ---- weekday masks ------------------------------------------------------
  {
    // Wed 2026-09-16 08:00, alarm Mon/Wed/Fri 07:30 -> Fri.
    CHECK(nextOccurrence(at(2026, 9, 16, 8, 0), 7, 30, MON | WED | FRI),
          at(2026, 9, 18, 7, 30));
    // Fri after the alarm -> Mon (week-end skip).
    CHECK(nextOccurrence(at(2026, 9, 18, 9, 0), 7, 30, MON | WED | FRI),
          at(2026, 9, 21, 7, 30));
    // Saturday -> Sunday wrap.
    CHECK(nextOccurrence(at(2026, 9, 19, 12, 0), 9, 0, SUN),
          at(2026, 9, 20, 9, 0));
    // Only Wednesday, asked on Wednesday after it -> next Wednesday, 7 days.
    CHECK(nextOccurrence(at(2026, 9, 16, 8, 0), 7, 30, WED),
          at(2026, 9, 23, 7, 30));
    // Weekends from a Friday.
    CHECK(nextOccurrence(at(2026, 9, 18, 7, 0), 10, 0, DAYS_WEEKENDS),
          at(2026, 9, 19, 10, 0));
    // Stray high bit is ignored, not treated as a day.
    CHECK(nextOccurrence(at(2026, 9, 16, 8, 0), 7, 30, (uint8_t)(0x80 | SAT)),
          at(2026, 9, 19, 7, 30));
  }

  // ---- month / year / leap rollover --------------------------------------
  CHECK(nextOccurrence(at(2026, 9, 30, 22, 0), 6, 0, 0), at(2026, 10, 1, 6, 0));
  CHECK(nextOccurrence(at(2026, 12, 31, 23, 0), 6, 0, 0), at(2027, 1, 1, 6, 0));
  CHECK(nextOccurrence(at(2028, 2, 28, 23, 0), 6, 0, 0), at(2028, 2, 29, 6, 0));
  CHECK(nextOccurrence(at(2027, 2, 28, 23, 0), 6, 0, 0), at(2027, 3, 1, 6, 0));

  // ---- due / missed -------------------------------------------------------
  {
    uint32_t t = at(2026, 9, 16, 7, 30);
    CHECK((int)check(t - 1, t), (int)Due::NotYet);
    CHECK((int)check(t, t), (int)Due::Fire);
    CHECK((int)check(t + MISSED_WINDOW, t), (int)Due::Fire);
    CHECK((int)check(t + MISSED_WINDOW + 1, t), (int)Due::Missed);
    CHECK((int)check(t + 5 * DAY, t), (int)Due::Missed);
    CHECK((int)check(t, 0), (int)Due::NotYet);            // unscheduled
  }

  // ---- clock pulled backward ---------------------------------------------
  {
    uint32_t tomorrow = at(2026, 9, 17, 7, 30);
    // Clock reset to yesterday evening -> today's 07:30 comes first.
    CHECK(clampBackward(at(2026, 9, 16, 6, 0), tomorrow, 7, 30, 0),
          at(2026, 9, 16, 7, 30));
    // Normal case: unchanged.
    CHECK(clampBackward(at(2026, 9, 16, 9, 0), tomorrow, 7, 30, 0), tomorrow);
    // Unscheduled gets scheduled.
    CHECK(clampBackward(at(2026, 9, 16, 9, 0), 0, 7, 30, 0), tomorrow);
  }

  // ---- deep sleep lead ----------------------------------------------------
  {
    uint32_t now = at(2026, 9, 16, 0, 0);
    CHECK(deepSleepFor(now, 0), UINT32_MAX);
    CHECK(deepSleepFor(now, now), 0);
    CHECK(deepSleepFor(now, now + 60), 0);                // too close
    CHECK(deepSleepFor(now, now + MIN_DEEP_SLEEP - 1), 0);
    // 2 min: lead 60 + 2 -> sleep 58.
    CHECK(deepSleepFor(now, now + 120), 58);
    // 7 hours: lead 60 + 504 -> wake ~9.4 min early.
    CHECK(deepSleepFor(now, now + 7 * 3600), 7 * 3600 - 60 - 504);
    // Always wakes BEFORE the alarm.
    for (uint32_t gap = MIN_DEEP_SLEEP; gap < 8 * DAY; gap += 997) {
      uint32_t s = deepSleepFor(now, now + gap);
      if (!(s > 0 && s + 60 <= gap)) { CHECK(s, -1); break; }
    }
  }

  // ---- labels -------------------------------------------------------------
  {
    char b[8];
    CHECK_STR(describeDays(0, b, sizeof b), "Once");
    CHECK_STR(describeDays(DAYS_ALL, b, sizeof b), "Daily");
    CHECK_STR(describeDays(DAYS_WEEKDAYS, b, sizeof b), "Weekdays");
    CHECK_STR(describeDays(DAYS_WEEKENDS, b, sizeof b), "Weekends");
    CHECK_STR(describeDays(MON | WED | FRI, b, sizeof b), "M-W-F--");
    CHECK_STR(describeDays(SUN, b, sizeof b), "------S");
    char t[6];
    CHECK_STR(formatTime(7, 5, t, sizeof t), "07:05");
    CHECK((int)validTime(23, 59), 1);
    CHECK((int)validTime(24, 0), 0);
    CHECK((int)validTime(0, 60), 0);
    CHECK((int)validTime(-1, 0), 0);
  }

  if (failures) {
    std::printf("%d of %d failed\n", failures, cases);
    return 1;
  }
  std::printf("%d cases pass\n", cases);
  return 0;
}
