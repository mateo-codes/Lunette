#pragma once
#include <Wire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
// Vendored into the sketch rather than installed globally — see
// src/CST816_TouchLib/VENDORED.md. Quoted and relative, because angle brackets
// search only the compiler's include paths and this now lives inside the
// project.
#include "src/CST816_TouchLib/CST816_TouchLib.h"
#include "Config.h"
#include "I2cBus.h"

using namespace MDO;

// ---------------------------------------------------------------------------
// Input
//
// Verified against this board (CST816T, firmware 0x01):
//
//  - The chip runs in FAST / NotifyReleaseOnly mode, so a touch is reported
//    once, on release, with the release coordinates. There is no press or
//    drag stream to watch, which is why swipes can't be derived by hand.
//  - The chip DOES emit hardware gestures, but only once it is set to
//    notify on motion. In release-only mode the IRQ fires on press and
//    release, and the gesture register is empty at both moments.
//  - GestureFactory must NOT be used here: it intercepts hardware gestures,
//    turns each into a fake touch, and reports them as fully handled, so
//    they never reach the event cache and the UI never sees a swipe.
//
// Taps firing on release is correct behaviour, not a workaround.
//
// ORIENTATION
//
// The chip's coordinates and gesture directions are in the touch panel's own
// fixed physical frame. LCD_ROTATION does not affect them — it only rotates
// the framebuffer. correctPoint() and correctDirection() below are the entire
// bridge between the two frames, and they apply the SAME transform, built
// from the three TOUCH_* flags in Config.h.
//
// Directions are corrected as vectors rather than by swapping enum cases.
// That is deliberate: the old pairwise-swap version could only express 0 or
// 180 degrees, so a panel mounted a quarter turn off was uncorrectable.
// ---------------------------------------------------------------------------

enum class EventType : uint8_t {
  None,
  Tap,
  LongPress,
  SwipeUp,
  SwipeDown,
  SwipeLeft,
  SwipeRight
};

struct InputEvent {
  EventType type = EventType::None;
  int16_t   x = 0;
  int16_t   y = 0;
  explicit operator bool() const { return type != EventType::None; }
};

// The chip only delivers hardware gestures when it also notifies on motion:
// in release-only mode the IRQ fires too late and the gesture register reads
// empty. The two calls that enable this are protected, so expose them.
class WatchTouch : public CST816Touch_SWMode {
public:
  using CST816Touch_SWMode::setNotificationsOnAllEvents;
  using CST816Touch_SWMode::setNotifyOnMovement;
};

class Input {
public:
  bool begin() {
    Wire.begin(PIN_TP_SDA, PIN_TP_SCL);
    Wire.setClock(800000); // 400000 was default
    I2cBus::begin();   // must exist before the touch task below can run

    // The known-good sketch waited here before talking to the chip. Once the
    // watch is stable, walk this down (500, 200, 100) to find the real floor.
    delay(TOUCH_BOOT_DELAY_MS);

    if (!_touch.begin(Wire, PIN_TP_INT, PIN_TP_RST)) return false;

    // Always false. The axis swap is done in correctPoint()/correctDirection()
    // so that coordinates and gesture directions get identical treatment —
    // the library's setSwapXY only touches coordinates, which would leave
    // swipes pointing somewhere else entirely.
    _touch.setSwapXY(false);

    // Nothing else is sent to the chip. In particular: no setAutoSleep().
    // The chip wakes on physical touch, and the interrupt path works without
    // it — an unnecessary register write broke touch entirely once already.

    // Use the chip's OWN gestures. Do not enable GestureFactory here: it
    // intercepts every hardware gesture, converts it to a fake touch, and
    // returns "handled", so the event never reaches the cache and the UI
    // never sees a swipe. These two calls are what the factory was really
    // buying us — they make the chip report during movement, which is when
    // the gesture register is actually populated.
    _touch.setNotificationsOnAllEvents();
    _touch.setNotifyOnMovement();

    startTouchTask();

    return true;
  }

  // ---------------------------------------------------------------------
  // Touch servicing task
  //
  // CONFIRMED FIXED ON HARDWARE (2026-08-09): re-ran the isoanim/isoboth/
  // spritedemo spam-tap test after flashing this change — taps are no
  // longer dropped. Kept as running commentary below because the "why" is
  // easy to accidentally regress (e.g. someone "simplifying" poll() back
  // into calling control() directly) without realizing what it re-breaks.
  //
  // History: taps were being dropped by any app with an active update()
  // loop (e.g. one animating every ~16ms) — real, deliberate taps a few
  // hundred ms apart, with no error anywhere and no single loop() pass ever
  // running slow. Root cause, traced into the vendored driver:
  //
  //   CST816Touch::hadPhysicalEvent() [CST816Touch.cpp] gates on
  //   g_bTouchInterrupt, a plain bool set by the hardware IRQ pin. It is
  //   read and immediately cleared on the very next control() call:
  //
  //     if (g_bTouchInterrupt) { g_bTouchInterrupt = false; ... }
  //
  //   A bool has no queue depth, and read() [CST816Touch.cpp] only ever
  //   fetches the chip's CURRENT register snapshot, not a FIFO of past
  //   touches — so there is no way to recover a tap after the fact no
  //   matter how the flag is stored. The only thing that actually helps is
  //   shrinking the time between a real edge and the next control() call.
  //
  //   The first fix tried here was TOUCH_POLL_BURST: calling control()
  //   several times inside Input::poll(), so a pending IRQ got drained
  //   within one call instead of waiting a full loop() iteration. That
  //   still wasn't enough on hardware, because it only ran once per
  //   loop() pass, and loop() itself was still gated behind
  //   display.flush()'s blocking SPI transfer (~13ms at TARGET_FPS-driven
  //   cadence). A burst inside poll() can't help if poll() itself is being
  //   called too rarely.
  //
  // FIX (this version): give touch its own FreeRTOS task, independent of
  // loop()/flush() entirely. It calls _touch.control() on a short fixed
  // period (TOUCH_TASK_PERIOD_MS) regardless of what the render loop is
  // doing, so a pending edge is drained on the order of a couple of
  // milliseconds after it fires, not whenever loop() next gets to
  // input.poll(). Pinned to core 0 (APP_CPU) so it also can't be starved
  // by whatever is running on core 1 (loop() lives on core 1 under
  // Arduino-ESP32's default arduino_loop task).
  //
  // Lives here, not in the vendored library — see
  // src/CST816_TouchLib/VENDORED.md: edits inside that folder are silently
  // discarded on the next re-vendor, and this project's own convention is
  // that vendored code stays untouched except for the two documented
  // include-path fixes.
  //
  // I2cBus::Guard around the control() call matters now in a way it didn't
  // before: Wire is shared with Rtc.h and Imu.h, both called from loop()
  // on the other core. Without the lock, this task's I2C transaction could
  // interleave with theirs and both would come back with garbage.
  //
  // TouchScreenEventCache itself is still a single overwritable slot per
  // event type (not a queue) — see TouchScreenEventCache.cpp. Two real
  // taps close enough together will still collapse into one even with this
  // fix; what this fixes is a tap being missed because nobody looked in
  // time, not the chip's own single-point-snapshot ceiling.
  static const uint32_t TOUCH_TASK_PERIOD_MS = 2;
  static const uint32_t TOUCH_TASK_STACK     = 4096;

  void startTouchTask() {
    xTaskCreatePinnedToCore(
        touchTaskFn,
        "touch_svc",
        TOUCH_TASK_STACK,
        this,
        // Above loopTask's default priority (1) so a busy render loop can't
        // delay this task's wakeup even when both happen to share a core.
        2,
        &_touchTaskHandle,
        0 /* APP_CPU */);
  }

  static void touchTaskFn(void *arg) {
    Input *self = static_cast<Input *>(arg);
    const TickType_t period = pdMS_TO_TICKS(TOUCH_TASK_PERIOD_MS);
    TickType_t lastWake = xTaskGetTickCount();
    for (;;) {
      {
        I2cBus::Guard lock;
        self->_touch.control();
      }
      vTaskDelayUntil(&lastWake, period);
    }
  }

  InputEvent poll(uint32_t now) {
    // Touch servicing itself now happens continuously on _touchTaskHandle
    // (see startTouchTask()/touchTaskFn above) — this call just drains
    // whatever that task has already deposited into the shared cache.
    //
    // TouchScreenEventCache (vendored, TouchScreenEventCache.cpp) is a set
    // of plain fields, not atomics, and it's written from the touch task's
    // core while this runs on loop()'s core. Reusing I2cBus's mutex here
    // isn't about I2C at all — it just needs to be the SAME lock the touch
    // task holds while it writes the cache (see touchTaskFn: the whole
    // control() call, including its synchronous notifyObservers() ->
    // cache write, happens under I2cBus::Guard), so a read here can't land
    // mid-write and see a torn x/y/consumed-flag combination.
    TouchScreenEventCache *cache = TouchScreenEventCache::getInstance();
    InputEvent ev;
    I2cBus::Guard lock;

    // Gestures first — a swipe must never be delivered as a tap.
    if (cache->hadGesture()) {
      TouchScreenController::gesture_t g = TouchScreenController::gesture_t::GESTURE_NONE;
      int x = 0, y = 0;
      cache->getLastGesture(g, x, y);
      ev.x = (int16_t)x;
      ev.y = (int16_t)y;

      switch (g) {
        case TouchScreenController::GESTURE_UP:         ev.type = EventType::SwipeLeft;    break;
        case TouchScreenController::GESTURE_DOWN:       ev.type = EventType::SwipeRight;  break;
        case TouchScreenController::GESTURE_LEFT:       ev.type = EventType::SwipeDown;  break;
        case TouchScreenController::GESTURE_RIGHT:      ev.type = EventType::SwipeUp; break;
        case TouchScreenController::GESTURE_LONG_PRESS: ev.type = EventType::LongPress;  break;
        default: break;   // TOUCH_BUTTON / DOUBLE_CLICK fall through to tap
      }

#if TOUCH_GESTURE_DEBUG
      EventType raw = ev.type;
#endif
      ev.type = correctDirection(ev.type);
      correctPoint(ev.x, ev.y);
#if TOUCH_GESTURE_DEBUG
      if (raw != EventType::None) {
        Serial.printf("[touch] raw=%-11s -> %-11s  (swap=%d invX=%d invY=%d)\n",
                      nameOf(raw), nameOf(ev.type),
                      TOUCH_SWAP_XY, TOUCH_INVERT_X, TOUCH_INVERT_Y);
      }
#endif

      if (ev.type != EventType::None) {
        // Arm the guard. Lifting your finger at the end of a swipe produces a
        // release event that is indistinguishable from a tap — same register,
        // same coordinates — so every gesture was being followed by a phantom
        // tap wherever the finger happened to leave the glass. Nothing
        // consumed that release, so it surfaced as a real event one poll later.
        _swallowTap = true;
        _lastGestureMs = now;
        return ev;
      }
    }

    // Tap — reported once, on release, with the release coordinates.
    if (cache->hadTouch()) {
      int x = 0, y = 0;
      cache->getLastTouchPosition(x, y);

      // Swallow exactly one release, and only if it lands soon after the
      // gesture. One-shot rather than a blanket time window: if the release
      // somehow never arrives, the guard must not eat the next real tap.
      // The deadline is the backstop for the same reason.
      if (_swallowTap) {
        _swallowTap = false;
        if ((int32_t)(now - _lastGestureMs) < (int32_t)TOUCH_TAP_GUARD_MS) {
#if TOUCH_GESTURE_DEBUG
          Serial.printf("[touch] swallowed release tap at (%d,%d), %ums after gesture\n",
                        x, y, (unsigned)(now - _lastGestureMs));
#endif
          return ev;   // still EventType::None
        }
      }

      ev.type = EventType::Tap;
      ev.x = (int16_t)x;
      ev.y = (int16_t)y - 20; // slight offset for taps?
      correctPoint(ev.x, ev.y);
#if TOUCH_GESTURE_DEBUG
      Serial.printf("[touch] tap raw=(%d,%d) -> (%d,%d)\n", x, y, ev.x, ev.y);
#endif
    }

    return ev;
  }

  static const char *nameOf(EventType t) {
    switch (t) {
      case EventType::Tap:        return "tap";
      case EventType::LongPress:  return "long-press";
      case EventType::SwipeUp:    return "swipe-up";
      case EventType::SwipeDown:  return "swipe-down";
      case EventType::SwipeLeft:  return "swipe-left";
      case EventType::SwipeRight: return "swipe-right";
      default:                    return "none";
    }
  }

private:
  // ---- the one transform, applied to points -------------------------------
  static void correctPoint(int16_t &x, int16_t &y) {
#if TOUCH_SWAP_XY
    { int16_t t = x; x = y; y = t; }
#endif
#if TOUCH_INVERT_X
    x = (SCREEN_W - 1) - x;
#endif
#if TOUCH_INVERT_Y
    y = (SCREEN_H - 1) - y;
#endif
    // After a swap the chip's ranges no longer match the screen's, so clamp
    // rather than letting a stray value draw off-canvas.
    if (x < 0) x = 0; else if (x > SCREEN_W - 1) x = SCREEN_W - 1;
    if (y < 0) y = 0; else if (y > SCREEN_H - 1) y = SCREEN_H - 1;
  }

  // ---- the same transform, applied to directions --------------------------
  // Screen convention: +x is right, +y is down.
  static EventType correctDirection(EventType t) {
    int8_t dx = 0, dy = 0;
    switch (t) {
      case EventType::SwipeUp:    dy = -1; break;
      case EventType::SwipeDown:  dy =  1; break;
      case EventType::SwipeLeft:  dx = -1; break;
      case EventType::SwipeRight: dx =  1; break;
      default: return t;                    // tap / long press / none
    }

#if TOUCH_SWAP_XY
    { int8_t s = dx; dx = dy; dy = s; }
#endif
#if TOUCH_INVERT_X
    dx = -dx;
#endif
#if TOUCH_INVERT_Y
    dy = -dy;
#endif

    if (dx < 0) return EventType::SwipeLeft;
    if (dx > 0) return EventType::SwipeRight;
    if (dy < 0) return EventType::SwipeUp;
    return EventType::SwipeDown;
  }

  WatchTouch   _touch;
  TaskHandle_t _touchTaskHandle = nullptr;

  // Gesture -> release-tap guard. See poll().
  bool     _swallowTap    = false;
  uint32_t _lastGestureMs = 0;
};
