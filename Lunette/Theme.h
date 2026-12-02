#pragma once
#include <Arduino.h>

// RGB565 palette. Keep every color the UI uses in here so restyling the whole
// watch is a one-file change.
namespace Theme {
  const uint16_t BG        = 0x0000;  // black
  const uint16_t SURFACE   = 0x18E3;  // dark grey panel
  const uint16_t TEXT      = 0xFFFF;  // white
  const uint16_t TEXT_DIM  = 0x8410;  // grey
  const uint16_t ACCENT    = 0x07FF;  // cyan
  const uint16_t WARN      = 0xFD20;  // orange
  const uint16_t GOOD      = 0x07E0;  // green

  const int16_t PAD        = 24;      // standard screen edge padding
}
