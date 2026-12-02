#pragma once
#include <stdint.h>
#include <stdio.h>

// ---------------------------------------------------------------------------
// AlarmSchedule — the arithmetic behind alarms, and nothing else.
//
// Arduino-free on purpose, the same way UiGeom.h is: tools/test_alarms.cpp
// builds this with a plain host compiler. Everything that decides WHEN an
// alarm rings lives here, because that is the part that reads correctly and is
// wrong anyway — midnight, the Saturday -> Sunday wrap, a clock that jumps.
//
// TIME IS UNIX-LOCAL SECONDS, the same value Clock::unixLocal() returns. The
// RTC stores local time, so there is no timezone conversion anywhere in here,
// and an alarm set for 07:00 stays 07:00 on the wall across a DST change.
//
// THE MODEL. Every alarm carries one number, `nextAt`: the second it is due.
// It is computed when the alarm is created or edited, and recomputed after it
// fires. The service only ever asks "is now >= nextAt?". That makes a missed
// alarm (clock jumped forward, watch booted late) visible instead of silently
// skipped, which a "does now match hh:mm?" test could never do.
//
// Days mask: bit 0 = Sunday ... bit 6 = Saturday, matching WallTime::weekday.
// A mask of 0 means "once" — the next hh:mm, then the alarm disables itself.
// ---------------------------------------------------------------------------
namespace AlarmSchedule {

  static const uint32_t DAY = 86400UL;

  // How late an alarm may still ring. Later than this it is skipped, not rung
  // — an alarm going off at 11:40 for 07:00 because the clock only just got
  // set is worse than no alarm. Ten minutes also covers an alarm queued
  // behind another one that is ringing (AlarmRing max is five).
  static const uint32_t MISSED_WINDOW = 10 * 60UL;

  // Deep sleep: never sleep if the alarm is closer than this. Waking is a
  // multi-second reboot, and the timer wake needs room to land early.
  static const uint32_t MIN_DEEP_SLEEP = 2 * 60UL;

  static const uint8_t DAYS_ALL      = 0x7F;
  static const uint8_t DAYS_WEEKDAYS = 0x3E;   // Mon..Fri
  static const uint8_t DAYS_WEEKENDS = 0x41;   // Sun + Sat

  // 1970-01-01 was a Thursday; Sunday = 0. Same formula as Clock::fromUnix.
  inline uint8_t weekdayOf(uint32_t t) {
    int32_t days = (int32_t)(t / DAY);
    return (uint8_t)(((days % 7) + 11) % 7);
  }

  inline bool validTime(int hour, int minute) {
    return hour >= 0 && hour < 24 && minute >= 0 && minute < 60;
  }

  // The first moment STRICTLY AFTER `after` that is hh:mm:00 on an allowed day
  // (any day when days == 0). Strictly after, so calling it with the time an
  // alarm just fired at moves on to the next occurrence rather than returning
  // the same second.
  inline uint32_t nextOccurrence(uint32_t after, uint8_t hour, uint8_t minute,
                                 uint8_t days) {
    days &= DAYS_ALL;
    const uint32_t tod = (uint32_t)hour * 3600UL + (uint32_t)minute * 60UL;
    uint32_t dayStart = after - (after % DAY);
    // Eight candidates: today plus seven more, which always contains every
    // weekday at least once past `after`.
    for (uint8_t i = 0; i < 8; i++) {
      uint32_t t = dayStart + (uint32_t)i * DAY + tod;
      if (t <= after) continue;
      if (days == 0 || (days & (1u << weekdayOf(t)))) return t;
    }
    return 0;   // unreachable with a valid mask
  }

  enum class Due : uint8_t { NotYet, Fire, Missed };

  // nextAt == 0 means "not scheduled".
  inline Due check(uint32_t now, uint32_t nextAt) {
    if (nextAt == 0 || now < nextAt) return Due::NotYet;
    return (now - nextAt <= MISSED_WINDOW) ? Due::Fire : Due::Missed;
  }

  // The clock can move BACKWARD (a manual set, an NTP correction). A repeating
  // alarm scheduled for tomorrow 07:00 must come back to today 07:00 if the
  // clock was pulled back a day, or it silently skips a morning. Returns the
  // earlier of the stored time and the true next occurrence. Snoozed alarms
  // should not be passed through this — a snooze is not an hh:mm.
  inline uint32_t clampBackward(uint32_t now, uint32_t nextAt, uint8_t hour,
                                uint8_t minute, uint8_t days) {
    uint32_t fresh = nextOccurrence(now, hour, minute, days);
    if (nextAt == 0 || (fresh != 0 && fresh < nextAt)) return fresh;
    return nextAt;
  }

  // How long a deep sleep may last before an alarm due at `nextAt`, in
  // seconds. 0 means "do not deep sleep at all". The RTC slow clock that
  // times the wake drifts by a few percent, so the wake lands early by a
  // minute plus 2% of the gap, and the watch waits out the rest in light
  // sleep against the real RTC.
  inline uint32_t deepSleepFor(uint32_t now, uint32_t nextAt) {
    if (nextAt == 0) return UINT32_MAX;          // no alarm: sleep freely
    if (nextAt <= now) return 0;
    uint32_t gap = nextAt - now;
    if (gap < MIN_DEEP_SLEEP) return 0;
    uint32_t lead = 60UL + gap / 50UL;
    return (gap > lead) ? gap - lead : 0;
  }

  // "Once", "Daily", "Weekdays", "Weekends", or "MTWTFSS" with dashes for off
  // days — Monday first, which is how people read a week on a watch.
  inline const char *describeDays(uint8_t days, char *buf, size_t n) {
    days &= DAYS_ALL;
    if (days == 0)             return "Once";
    if (days == DAYS_ALL)      return "Daily";
    if (days == DAYS_WEEKDAYS) return "Weekdays";
    if (days == DAYS_WEEKENDS) return "Weekends";
    static const char letters[] = "SMTWTFS";
    size_t w = 0;
    for (uint8_t k = 0; k < 7 && w + 1 < n; k++) {
      uint8_t d = (uint8_t)((k + 1) % 7);        // Mon..Sat, then Sun
      buf[w++] = (days & (1u << d)) ? letters[d] : '-';
    }
    if (n) buf[w < n ? w : n - 1] = 0;
    return buf;
  }

  // "07:30" — 24-hour, which is what the watch face shows.
  inline const char *formatTime(uint8_t hour, uint8_t minute, char *buf, size_t n) {
    snprintf(buf, n, "%02u:%02u", (unsigned)hour, (unsigned)minute);
    return buf;
  }
}
