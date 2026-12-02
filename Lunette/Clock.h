#pragma once
#include <Arduino.h>
#include "Rtc.h"
#include "Config.h"

// ---------------------------------------------------------------------------
// Clock — the one place in the OS that knows what time it is.
//
// Design:
//
//  - Unix seconds are the canonical form internally. Calendar fields are a
//    derived view. This keeps arithmetic (adding a timezone offset, comparing
//    two times, rolling over midnight) trivial and correct, instead of the
//    usual mess of carrying day/month overflow by hand.
//
//  - The RTC is the source of truth, but it is only READ once per second.
//    Reading it in every loop iteration would put 30-500 extra transactions
//    per second on the I2C bus that the touch controller is also using.
//    Between reads we advance from millis(), which cannot drift more than a
//    few milliseconds inside a one-second window.
//
//  - If there is no RTC (or the chip's oscillator has stopped), everything
//    still works — the clock just runs entirely off millis() and reports
//    valid() == false so the UI can nudge for a sync. Nothing else in the OS
//    has to care which mode is active.
//
//  - The RTC stores LOCAL time, matching how consumer watches behave: pull
//    the battery and it comes back on the same wall clock, not UTC. The
//    timezone offset only exists to convert NTP's UTC into local time.
// ---------------------------------------------------------------------------
class Clock {
public:
  bool begin() {
    _hasRtc = _rtc.begin();
    if (_hasRtc) {
      WallTime t;
      if (_rtc.read(t)) {
        _unix = toUnix(t);
        _valid = true;
      }
    }
    _anchorMs = millis();
    _anchorUnix = _unix;
    return _hasRtc;
  }

  bool hasRtc() const { return _hasRtc; }

  // False means "this is a guess" — nothing has ever set the clock. The
  // watch face dims the time and Settings shows a prompt when this is false.
  bool valid() const { return _valid; }

  // Advances the clock. Returns true when the displayed second changed, so
  // callers can markDirty() only on a real tick instead of every frame.
  bool tick(uint32_t nowMs) {
    uint32_t prev = _unix;

    // millis() between RTC reads. Unsigned subtraction handles the 49-day
    // rollover correctly without any special case.
    _unix = _anchorUnix + (nowMs - _anchorMs) / 1000UL;

    // Re-anchor against the RTC once a second so millis() drift can never
    // accumulate over hours.
    if (_hasRtc && (nowMs - _lastRtcReadMs) >= 1000UL) {
      _lastRtcReadMs = nowMs;
      WallTime t;
      if (_rtc.read(t)) {
        _unix = toUnix(t);
        _anchorUnix = _unix;
        _anchorMs = nowMs;
        _valid = true;
      }
    }

    return _unix != prev;
  }

  // Current local time as calendar fields.
  WallTime now() const { return fromUnix(_unix); }
  uint32_t unixLocal() const { return _unix; }

  // Manual set (Settings > Date & Time) or restore. Writes through to the RTC
  // so it survives a reboot.
  void set(const WallTime &t) {
    WallTime fixed = t;
    fixed.weekday = weekdayOf(t.year, t.month, t.day);
    _unix = toUnix(fixed);
    _anchorUnix = _unix;
    _anchorMs = millis();
    _valid = true;
    if (_hasRtc) _rtc.write(fixed);
  }

  // NTP hands back UTC. tzMinutes is the local offset (e.g. -300 for EST,
  // -240 for EDT) and is applied here, once, at the boundary.
  void setFromUtc(uint32_t utcSeconds, int16_t tzMinutes) {
    set(fromUnix((uint32_t)((int32_t)utcSeconds + (int32_t)tzMinutes * 60)));
  }

  // ---- calendar <-> unix -------------------------------------------------
  // Howard Hinnant's civil calendar algorithms. Branch-free, correct for any
  // year, and about ten lines each — worth having verbatim rather than
  // hand-rolling leap-year logic that breaks in 2100.

  static uint32_t toUnix(const WallTime &t) {
    int32_t days = daysFromCivil(t.year, t.month, t.day);
    return (uint32_t)(days * 86400L) + t.hour * 3600UL + t.minute * 60UL + t.second;
  }

  static WallTime fromUnix(uint32_t secs) {
    WallTime t;
    int32_t days = (int32_t)(secs / 86400UL);
    uint32_t rem = secs % 86400UL;
    t.hour   = (uint8_t)(rem / 3600);
    t.minute = (uint8_t)((rem / 60) % 60);
    t.second = (uint8_t)(rem % 60);
    civilFromDays(days, t.year, t.month, t.day);
    // 1970-01-01 was a Thursday; Sunday = 0.
    t.weekday = (uint8_t)(((days % 7) + 11) % 7);
    return t;
  }

  static uint8_t daysInMonth(uint16_t y, uint8_t m) {
    static const uint8_t d[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m < 1 || m > 12) return 31;
    if (m == 2 && isLeap(y)) return 29;
    return d[m - 1];
  }

  static bool isLeap(uint16_t y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
  }

  static uint8_t weekdayOf(uint16_t y, uint8_t m, uint8_t d) {
    int32_t days = daysFromCivil(y, m, d);
    return (uint8_t)(((days % 7) + 11) % 7);
  }

  static const char *monthName(uint8_t m) {
    static const char *n[] = {"Jan","Feb","Mar","Apr","May","Jun",
                              "Jul","Aug","Sep","Oct","Nov","Dec"};
    return (m >= 1 && m <= 12) ? n[m - 1] : "---";
  }

  static const char *dayName(uint8_t w) {
    static const char *n[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    return (w < 7) ? n[w] : "---";
  }

private:
  static int32_t daysFromCivil(int32_t y, uint32_t m, uint32_t d) {
    y -= (m <= 2);
    const int32_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = (uint32_t)(y - era * 400);
    const uint32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
  }

  static void civilFromDays(int32_t z, uint16_t &y, uint8_t &m, uint8_t &d) {
    z += 719468;
    const int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    const uint32_t doe = (uint32_t)(z - era * 146097);
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int32_t yy = (int32_t)yoe + era * 400;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint32_t mp = (5 * doy + 2) / 153;
    d = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
    m = (uint8_t)(mp + (mp < 10 ? 3 : -9));
    y = (uint16_t)(yy + (m <= 2));
  }

  Pcf85063 _rtc;
  bool     _hasRtc = false;
  bool     _valid  = false;
  uint32_t _unix   = 1767225600UL;  // 2026-01-01 00:00, a sane placeholder
  uint32_t _anchorUnix = 1767225600UL;
  uint32_t _anchorMs = 0;
  uint32_t _lastRtcReadMs = 0;
};
