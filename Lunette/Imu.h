#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "Config.h"
#include "I2cBus.h"

// ---------------------------------------------------------------------------
// Imu — QMI8658 6-axis IMU (3-axis accelerometer + 3-axis gyroscope)
//
// Register map and bit layouts are from the QMI8658C datasheet (QST Corp,
// Rev 0.6). This is a raw register-level driver, same philosophy as Rtc.h:
// no vendor library, just the handful of registers we actually need.
//
// It sits on the SAME I2C bus as the CST816 touch controller and the RTC
// (PIN_TP_SDA / PIN_TP_SCL), so Wire is already up by the time this runs —
// begin() deliberately does NOT call Wire.begin() again, for the same reason
// Rtc.h doesn't: re-initialising the bus underneath a working touch driver
// is exactly the kind of thing that broke touch before.
//
// I2C ADDRESS
// The SA0 pin (package pin 1) has an internal 200k pull-up per the
// datasheet, so with SA0 left floating the chip answers at 0x6B. 0x6A is the
// alternate address if a board revision straps SA0 low. begin() probes both
// and remembers whichever one answers — same "tell you in one line" approach
// as the I2C scan Lunette.ino runs at boot, so a wiring/address surprise
// shows up immediately instead of as a silent "IMU not found".
//
// UNITS
// read() converts raw counts to g (accel) and deg/s (gyro) using the
// LSB-per-unit constants below, which are only correct for the full-scale
// ranges begin() actually configures (CTRL2/CTRL3). If you change aFS/gFS,
// the *_LSB_PER_* constants have to change with them — see the datasheet's
// Accelerometer/Gyroscope Programmable Characteristics tables — or every
// reading will be silently wrong by whatever factor the range changed by.
// ---------------------------------------------------------------------------

struct ImuSample {
  float ax = 0, ay = 0, az = 0;   // g
  float gx = 0, gy = 0, gz = 0;   // deg/s
};

class Qmi8658 {
public:
  // Probes the bus and brings the chip up in Accel+Gyro (IMU) mode. Returns
  // false if neither candidate address answers or WHO_AM_I doesn't read
  // back 0x05 — a normal outcome to handle gracefully, not an assert.
  bool begin() {
    _addr = ADDR_PRIMARY;
    if (!probe()) {
      _addr = ADDR_ALT;
      if (!probe()) return false;
    }

    uint8_t who = 0;
    if (!readReg(REG_WHO_AM_I, who) || who != WHO_AM_I_VALUE) return false;

    // CTRL1: SPI_AI=1 (address auto-increment). Needed so the 12-byte burst
    // read in read() streams AX_L..GZ_H in one transaction instead of six.
    writeReg(REG_CTRL1, 0x40);

    // CTRL2: accelerometer +/-8g, 250 Hz. Running impacts (heel/wrist swing)
    // easily clip +/-2g; 8g leaves headroom without giving up much
    // resolution for step detection later.
    writeReg(REG_CTRL2, 0b00100101);   // aFS=010 (8g), aODR=0101 (250 Hz)

    // CTRL3: gyroscope +/-512 dps, 250 Hz. A fast wrist swing while running
    // can exceed a narrow range; step detection doesn't need gyro
    // precision, just headroom against clipping.
    writeReg(REG_CTRL3, 0b01010101);   // gFS=101 (512dps), gODR=0101 (250 Hz)

    // CTRL7: enable both accel and gyro (datasheet's "Accel + Gyro (IMU)"
    // mode: gSN=0, aEN=1, gEN=1, mEN=0).
    writeReg(REG_CTRL7, 0x03);

    _present = true;
    return true;
  }

  bool    present() const { return _present; }
  uint8_t address() const { return _addr; }

  // Burst-reads all 12 accel+gyro bytes in one I2C transaction and converts
  // to physical units. Returns false (sample left unchanged) if the chip
  // isn't present or the transaction fails.
  bool read(ImuSample &s) {
    if (!_present) return false;
    I2cBus::Guard lock;

    Wire.beginTransmission(_addr);
    Wire.write(REG_AX_L);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((uint8_t)_addr, (uint8_t)12) != 12) return false;

    int16_t ax = readInt16(), ay = readInt16(), az = readInt16();
    int16_t gx = readInt16(), gy = readInt16(), gz = readInt16();

    s.ax = ax / ACCEL_LSB_PER_G;
    s.ay = ay / ACCEL_LSB_PER_G;
    s.az = az / ACCEL_LSB_PER_G;
    s.gx = gx / GYRO_LSB_PER_DPS;
    s.gy = gy / GYRO_LSB_PER_DPS;
    s.gz = gz / GYRO_LSB_PER_DPS;
    return true;
  }

private:
  static const uint8_t ADDR_PRIMARY = 0x6B;
  static const uint8_t ADDR_ALT     = 0x6A;

  static const uint8_t WHO_AM_I_VALUE = 0x05;

  static const uint8_t REG_WHO_AM_I = 0x00;
  static const uint8_t REG_CTRL1    = 0x02;
  static const uint8_t REG_CTRL2    = 0x03;
  static const uint8_t REG_CTRL3    = 0x04;
  static const uint8_t REG_CTRL7    = 0x08;
  static const uint8_t REG_AX_L     = 0x35;  // AX_L..GZ_H: 12 contiguous bytes

  // LSB/unit for the full-scale ranges CTRL2/CTRL3 configure in begin().
  static constexpr float ACCEL_LSB_PER_G  = 4096.0f;  // +/-8g   (datasheet Table 7)
  static constexpr float GYRO_LSB_PER_DPS = 64.0f;    // +/-512dps (datasheet Table 8)

  bool probe() {
    I2cBus::Guard lock;
    Wire.beginTransmission(_addr);
    return Wire.endTransmission() == 0;
  }

  bool readReg(uint8_t reg, uint8_t &out) {
    I2cBus::Guard lock;
    Wire.beginTransmission(_addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((uint8_t)_addr, (uint8_t)1) != 1) return false;
    out = Wire.read();
    return true;
  }

  bool writeReg(uint8_t reg, uint8_t val) {
    I2cBus::Guard lock;
    Wire.beginTransmission(_addr);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
  }

  static int16_t readInt16() {
    uint8_t lo = Wire.read();
    uint8_t hi = Wire.read();
    return (int16_t)((uint16_t)lo | ((uint16_t)hi << 8));
  }

  uint8_t _addr    = ADDR_PRIMARY;
  bool    _present = false;
};
