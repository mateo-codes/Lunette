#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// ---------------------------------------------------------------------------
// I2cBus — one mutex guarding every transaction on the shared Wire bus
// (touch, RTC, IMU — see Config.h, they all sit on PIN_TP_SDA/PIN_TP_SCL).
//
// Why this exists: touch servicing moved off the main loop() and onto its
// own FreeRTOS task (see Input.h / TouchTask) so that display.flush()'s
// blocking SPI window can no longer starve the touch chip's I2C read. That
// task now runs concurrently with loop(), which still does its own I2C
// traffic — Clock::tick() reads the RTC once a second, and Imu.h reads the
// QMI8658. TwoWire is not safe to call from two tasks at once: without a
// lock, a touch-task read and a loop() RTC/IMU read could interleave their
// beginTransmission/write/requestFrom/read sequences on the bus and both
// come back with garbage. Every I2C call site (CST816Touch's vendored
// control(), Rtc.h, Imu.h) takes this lock for the duration of its
// transaction.
//
// Kept as a tiny RAII guard rather than scattered take/give calls so a stray
// early "return false" inside a driver method can't leak the lock — the
// destructor always releases it.
// ---------------------------------------------------------------------------

class I2cBus {
public:
  // Must be called once, before any task (including the touch task) touches
  // Wire. Called from Input::begin(), which already owns Wire.begin() — see
  // the comment there on init order.
  static void begin() {
    if (_mutex == nullptr) _mutex = xSemaphoreCreateMutex();
  }

  class Guard {
  public:
    Guard() {
      if (_mutex != nullptr) xSemaphoreTake(_mutex, portMAX_DELAY);
    }
    ~Guard() {
      if (_mutex != nullptr) xSemaphoreGive(_mutex);
    }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
  };

private:
  static SemaphoreHandle_t _mutex;
};
