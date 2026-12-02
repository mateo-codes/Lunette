#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "Config.h"
#include "I2cBus.h"

// ---------------------------------------------------------------------------
// Rtc — PCF85063A real-time clock (the chip next to the ESP32 on this board)
//
// Why bother: without it, time restarts at boot every single time. The RTC
// keeps counting on the backup cap / battery, so the watch knows what time it
// is the moment it wakes up, with no WiFi and no user input.
//
// It sits on the SAME I2C bus as the CST816 touch controller (PIN_TP_SDA /
// PIN_TP_SCL), so Wire is already up by the time this runs — begin() below
// deliberately does NOT call Wire.begin() again. Re-initialising the bus
// underneath a working touch driver is exactly the kind of thing that broke
// touch before.
//
// Everything is BCD. The chip stores "42" as 0x42, not 0x2A, which is the
// single most common source of nonsense timestamps when writing one of these
// drivers from scratch.
//
// The OS (Oscillator Stop) flag in bit 7 of the seconds register is the
// important one: the chip sets it whenever the oscillator has stopped, which
// means the stored time is garbage. We treat it as "time not trustworthy" and
// let the UI prompt for an NTP sync or a manual set.
// ---------------------------------------------------------------------------

// A plain calendar timestamp. Deliberately not called DateTime — that name
// collides with RTClib if it ever gets pulled in as a dependency.
struct WallTime {
  uint16_t year   = 2026;   // full year, e.g. 2026
  uint8_t  month  = 1;      // 1-12
  uint8_t  day    = 1;      // 1-31
  uint8_t  hour   = 0;      // 0-23
  uint8_t  minute = 0;      // 0-59
  uint8_t  second = 0;      // 0-59
  uint8_t  weekday = 0;     // 0 = Sunday
};

class Pcf85063 {
public:
  // Probes the bus. Returns false if the chip isn't there, which is a normal
  // outcome — the rest of the OS falls back to a millis() clock.
  bool begin() {
    if (!probe()) return false;

    // Control_1 = 0x00: run, 24-hour mode, no interrupts, default cap select.
    // If the watch gains or loses a few minutes a day, the crystal load cap
    // is the thing to look at (bit 0: 0 = 7pF, 1 = 12.5pF).
    writeReg(REG_CONTROL_1, 0x00);
    _present = true;
    return true;
  }

  bool present() const { return _present; }

  // True when the oscillator has stopped since the last set(), i.e. the time
  // in the chip is meaningless.
  bool lostPower() {
    uint8_t s;
    if (!readReg(REG_SECONDS, s)) return true;
    return (s & 0x80) != 0;
  }

  bool read(WallTime &t) {
    if (!_present) return false;
    I2cBus::Guard lock;

    Wire.beginTransmission(RTC_I2C_ADDR);
    Wire.write(REG_SECONDS);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((uint8_t)RTC_I2C_ADDR, (uint8_t)7) != 7) return false;

    uint8_t sec  = Wire.read();
    uint8_t min  = Wire.read();
    uint8_t hour = Wire.read();
    uint8_t day  = Wire.read();
    uint8_t wday = Wire.read();
    uint8_t mon  = Wire.read();
    uint8_t year = Wire.read();

    if (sec & 0x80) return false;   // OS flag set: don't hand back junk

    t.second  = bcdToDec(sec  & 0x7F);
    t.minute  = bcdToDec(min  & 0x7F);
    t.hour    = bcdToDec(hour & 0x3F);
    t.day     = bcdToDec(day  & 0x3F);
    t.weekday = wday & 0x07;
    t.month   = bcdToDec(mon  & 0x1F);
    t.year    = 2000 + bcdToDec(year);

    // Cheap sanity gate. A chip that has browned out mid-write can hand back
    // month 0 or hour 30, and a bad value here corrupts the whole date chain.
    if (t.month < 1 || t.month > 12) return false;
    if (t.day   < 1 || t.day   > 31) return false;
    if (t.hour > 23 || t.minute > 59 || t.second > 59) return false;

    return true;
  }

  bool write(const WallTime &t) {
    if (!_present) return false;
    I2cBus::Guard lock;

    Wire.beginTransmission(RTC_I2C_ADDR);
    Wire.write(REG_SECONDS);
    Wire.write(decToBcd(t.second) & 0x7F);   // bit 7 clear = clears the OS flag
    Wire.write(decToBcd(t.minute));
    Wire.write(decToBcd(t.hour));
    Wire.write(decToBcd(t.day));
    Wire.write(t.weekday & 0x07);
    Wire.write(decToBcd(t.month));
    Wire.write(decToBcd((uint8_t)(t.year % 100)));
    return Wire.endTransmission() == 0;
  }

private:
  static const uint8_t REG_CONTROL_1 = 0x00;
  static const uint8_t REG_SECONDS   = 0x04;

  bool probe() {
    I2cBus::Guard lock;
    Wire.beginTransmission(RTC_I2C_ADDR);
    return Wire.endTransmission() == 0;
  }

  bool readReg(uint8_t reg, uint8_t &out) {
    I2cBus::Guard lock;
    Wire.beginTransmission(RTC_I2C_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((uint8_t)RTC_I2C_ADDR, (uint8_t)1) != 1) return false;
    out = Wire.read();
    return true;
  }

  bool writeReg(uint8_t reg, uint8_t val) {
    I2cBus::Guard lock;
    Wire.beginTransmission(RTC_I2C_ADDR);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
  }

  static uint8_t bcdToDec(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
  static uint8_t decToBcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

  bool _present = false;
};
