#pragma once
#include <Arduino_GFX_Library.h>
#include "Config.h"
#include "Theme.h"

// ---------------------------------------------------------------------------
// Display
//
// Owns the SPI bus, the ST7789 panel, and an off-screen framebuffer (canvas).
//
// Everything in the OS draws into the canvas, which lives in RAM. Nothing
// reaches the panel until flush() is called, so the user never sees a
// half-drawn frame. That is the entire fix for the black-flash problem.
//
// Cost: 240 * 280 * 2 bytes = 131 KB. It lands in PSRAM if the board has it,
// otherwise in internal SRAM (which the S3 can afford, but keep an eye on it).
// ---------------------------------------------------------------------------
class Display {
public:
  bool begin() {
    backlightInit();
    setBacklight(0);  // stay dark until the first frame is ready

    _bus = new Arduino_HWSPI(PIN_LCD_DC, PIN_LCD_CS, PIN_LCD_SCK,
                             PIN_LCD_MOSI, GFX_NOT_DEFINED);

    _panel = new Arduino_ST7789(_bus, PIN_LCD_RST, LCD_ROTATION,
                                true /* IPS */, SCREEN_W, SCREEN_H,
                                PANEL_COL_OFF, PANEL_ROW_OFF,
                                PANEL_COL_OFF2, PANEL_ROW_OFF2);

    _canvas = new Arduino_Canvas(SCREEN_W, SCREEN_H, _panel);

    // Canvas begin() allocates the framebuffer and inits the panel.
    // It returns false if the allocation failed — worth checking, since a
    // fragmented heap is the most likely thing to break as the OS grows.
    if (!_canvas->begin(SPI_SPEED)) return false;

    _canvas->fillScreen(Theme::BG);
    flush();
    setBacklight(BACKLIGHT_DEFAULT);
    return true;
  }

  Arduino_GFX *gfx() { return _canvas; }

  // Mark the frame as needing a repaint. If nothing calls this, the OS skips
  // both rendering and the SPI transfer — which is most of the battery win.
  void markDirty() { _dirty = true; }
  bool isDirty() const { return _dirty; }

  void flush() {
    _canvas->flush();
    _dirty = false;
  }

  void setBacklight(uint8_t level) {
    _brightness = level;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcWrite(PIN_LCD_BL, level);
#else
    ledcWrite(BL_CHANNEL, level);
#endif
  }

  uint8_t brightness() const { return _brightness; }

  // ST7789 SLPIN — drops the panel to its sleep current before deep sleep.
  // No matching wake call: waking from deep sleep reboots, and begin()
  // hardware-resets the panel.
  void sleepPanel() {
    if (_panel) static_cast<Arduino_ST7789 *>(_panel)->displayOff();
  }

private:
  static const uint8_t BL_CHANNEL = 0;

  void backlightInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttach(PIN_LCD_BL, 5000 /* Hz */, 8 /* bits */);
#else
    ledcSetup(BL_CHANNEL, 5000, 8);
    ledcAttachPin(PIN_LCD_BL, BL_CHANNEL);
#endif
  }

  Arduino_DataBus *_bus    = nullptr;
  Arduino_G       *_panel  = nullptr;
  Arduino_Canvas  *_canvas = nullptr;
  bool             _dirty  = true;
  uint8_t          _brightness = 0;
};
