#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Buzzer.h"
#include "../../SoundPattern.h"
#include <Preferences.h>
#include <esp_random.h>   // hardware RNG — no seeding, so no identical first game

// ---------------------------------------------------------------------------
// SnakeApp
//
// Classic snake on an 18x19 grid of 12px cells, steered by the four hardware
// swipes. Edges wrap: on a 1.69" panel a wall death is over before you've seen
// it coming, and wrapping keeps a run alive long enough to be worth playing.
//
// LAYOUT
//
// Everything is inset by Theme::PAD, and the board is inset again on top of
// that. The panel's corners are rounded, so the far corners of a full-bleed
// 240x280 rectangle are not actually on the glass — that is what was clipping
// the score readout. Treat PAD as the safe area, not decoration.
//
// GESTURES
//
// All four swipes are consumed while playing, which means swipe-up cannot be
// the way out — AppManager only falls through to back() on an UNHANDLED
// SwipeUp, and here it's a turn. So a long press pauses, and the pause card
// carries the exit button. Swipe-up is still released back to the system in
// every state where the game isn't actually running.
//
// STATE
//
// The snake is a ring buffer of cells plus an occupancy grid. The grid is the
// point: self-collision and "is this square free for food" both become one
// array read instead of a walk down a 300-segment body, which matters when
// this has to finish inside a 33ms frame alongside WiFi and BLE.
//
// Nothing here allocates, so a long game can't fragment the heap the
// framebuffer is living in.
// ---------------------------------------------------------------------------
class SnakeApp : public App {
public:
  const char *id()   const override { return "snake"; }
  const char *name() const override { return "Snake"; }

  void attach(const SystemServices &sys) override { _bz = sys.buzzer; }

  void onEnter() override {
    // Was _prefs.begin("snake", false) — a namespace this file picked for
    // itself, with nothing stopping a second app from picking the same one
    // (or picking "lunette" and landing on the WiFi password). storage() puts
    // it in "app_snake", derived from the id the catalog already guarantees
    // is unique. Same data, same key, no way to collide.
    //
    // Existing high scores DO NOT carry over: they live in the old "snake"
    // namespace and nothing reads that any more. One deliberate reset, once.
    if (!_prefsOpen) {
      _hiScore = storage().getUShort("hi", 0);
      _prefsOpen = true;
    }
    _state = State::Ready;
    display->markDirty();
  }

  void onExit() override {
    // Leaving mid-run counts as ending it. Coming back to a half-eaten board
    // you'd forgotten the direction of is worse than just starting over.
    if (_state == State::Playing || _state == State::Paused) _state = State::Ready;
  }

  void update(uint32_t now) override {
    if (_state != State::Playing) return;
    if ((int32_t)(now - _lastTick) < (int32_t)tickInterval()) return;
    _lastTick = now;
    step();
    display->markDirty();
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    drawHeader(g);

    switch (_state) {
      case State::Ready:   drawReady(g);                    break;
      case State::Playing: drawBoard(g);                    break;
      case State::Paused:  drawBoard(g); drawPaused(g);     break;
      case State::Over:    drawBoard(g); drawGameOver(g);   break;
    }
  }

  bool onEvent(const InputEvent &e) override {
    switch (_state) {

      case State::Ready:
        if (e.type == EventType::Tap)       { reset(); return true; }
        if (e.type == EventType::LongPress) { manager->back(); return true; }
        return false;   // swipe up bubbles to system back

      case State::Playing:
        switch (e.type) {
          // Left/right are crossed relative to the naive mapping on purpose —
          // this is the correction Mateo verified on the hardware. The touch
          // chip reports in its own physical frame, and Input.h's transform
          // gets the axis right but not the handedness for this rotation.
          case EventType::SwipeUp:    turn( 0, -1); return true;
          case EventType::SwipeDown:  turn( 0,  1); return true;
          case EventType::SwipeLeft:  turn( 1,  0); return true;
          case EventType::SwipeRight: turn(-1,  0); return true;

          case EventType::LongPress:
            _state = State::Paused;
            display->markDirty();
            return true;

          // A bare tap does nothing mid-run. Pausing on a stray touch while
          // threading a gap is worse than not pausing at all.
          default: return true;
        }

      case State::Paused:
        if (e.type == EventType::Tap) {
          if (hit(_btnA, e)) { resume(); return true; }
          if (hit(_btnB, e)) { manager->back(); return true; }
          return true;    // swallow misses so a fat tap can't restart the run
        }
        if (e.type == EventType::LongPress) { resume(); return true; }
        return false;

      case State::Over:
        if (e.type == EventType::Tap) {
          if (hit(_btnA, e)) { reset(); return true; }
          if (hit(_btnB, e)) { manager->back(); return true; }
          return true;
        }
        if (e.type == EventType::LongPress) { manager->back(); return true; }
        return false;
    }
    return false;
  }

private:
  // ---- layout -------------------------------------------------------------
  // The header is one line so the board gets the vertical space, and it sits
  // below the top corner arc rather than inside it.
  static const int16_t HEADER_Y = 14;
  static const int16_t HEADER_H = 34;

  // The board is inset from Theme::PAD rather than sitting on it: a wrapping
  // snake spends real time in the extreme corner cells, and those are exactly
  // the pixels the corner radius eats.
  static const int16_t CELL    = 12;
  static const int16_t COLS    = 18;
  static const int16_t ROWS    = 19;
  static const int16_t BOARD_X = (SCREEN_W - COLS * CELL) / 2;   // 12
  static const int16_t BOARD_Y = HEADER_H;                       // 34 .. 262
  static const uint16_t MAX_LEN = COLS * ROWS;                   // 342

  // ---- pacing -------------------------------------------------------------
  // 170ms is about as slow as feels deliberate rather than sluggish; 70ms is
  // the floor where a swipe still lands in the right cell. The step down is
  // per apple eaten, so the ramp is earned rather than timed.
  static const uint16_t TICK_START = 170;
  static const uint16_t TICK_MIN   = 70;
  static const uint16_t TICK_STEP  = 4;

  enum class State : uint8_t { Ready, Playing, Paused, Over };

  uint16_t tickInterval() const {
    uint16_t drop = _score * TICK_STEP;
    return (drop >= TICK_START - TICK_MIN) ? TICK_MIN : (TICK_START - drop);
  }

  // ---- game ---------------------------------------------------------------
  void resume() {
    _state = State::Playing;
    _lastTick = millis();   // don't burn a tick on the pause gap
    display->markDirty();
  }

  void reset() {
    memset(_grid, 0, sizeof(_grid));
    _len   = 3;
    _score = 0;
    _dirX = 1; _dirY = 0;
    _pendX = 1; _pendY = 0;
    _pendingTurn = false;

    // Start mid-board facing right, tail trailing behind the head.
    const int16_t cx = COLS / 2, cy = ROWS / 2;
    _head = 0;
    for (uint16_t i = 0; i < _len; i++) {
      uint16_t idx = (uint16_t)((MAX_LEN - i) % MAX_LEN);   // head at 0
      _bufX[idx] = (uint8_t)(cx - i);
      _bufY[idx] = (uint8_t)cy;
      _grid[cx - i][cy] = 1;
    }

    placeFood();
    _state = State::Playing;
    _lastTick = millis();
    display->markDirty();
  }

  // Queue a turn. Validated against the PENDING direction, not the live one:
  // two swipes inside a single tick would otherwise let you fold back into
  // your own neck (right, then up, then left before the snake has moved).
  void turn(int8_t dx, int8_t dy) {
    if (_pendX == -dx && _pendY == -dy) return;   // no 180s
    if (_pendX ==  dx && _pendY ==  dy) return;   // no-op
    _pendX = dx; _pendY = dy;
    _pendingTurn = true;
  }

  void step() {
    if (_pendingTurn) {
      _dirX = _pendX; _dirY = _pendY;
      _pendingTurn = false;
    }

    int16_t nx = _bufX[_head] + _dirX;
    int16_t ny = _bufY[_head] + _dirY;

    // Wrap, rather than die, at every edge.
    if (nx < 0) nx = COLS - 1; else if (nx >= COLS) nx = 0;
    if (ny < 0) ny = ROWS - 1; else if (ny >= ROWS) ny = 0;

    const bool eating = (nx == _foodX && ny == _foodY);

    // Vacate the tail BEFORE testing the new head. Chasing your own tail into
    // the square it is leaving this same tick is legal, and checking in the
    // other order would kill you for it.
    if (!eating) {
      uint16_t tail = (uint16_t)((_head + MAX_LEN - (_len - 1)) % MAX_LEN);
      _grid[_bufX[tail]][_bufY[tail]] = 0;
      _len--;
    }

    if (_grid[nx][ny]) {
      gameOver();
      return;
    }

    _head = (uint16_t)((_head + 1) % MAX_LEN);
    _bufX[_head] = (uint8_t)nx;
    _bufY[_head] = (uint8_t)ny;
    _grid[nx][ny] = 1;
    _len++;

    if (eating) {
      _score++;
      if (_len >= MAX_LEN) { gameOver(); return; }   // board filled — a win
      cue("success");
      placeFood();
    }
  }

  void gameOver() {
    _state = State::Over;
    cue(_len >= MAX_LEN ? "success" : "error");
    if (_score > _hiScore) {
      _hiScore = _score;
      // One NVS write per game, and only on a genuine record. Writing the
      // score every death would grind the flash for nothing.
      storage().putUShort("hi", _hiScore);
    }
    display->markDirty();
  }

  // Picks uniformly among the FREE cells rather than retrying random squares.
  // Retrying is fine early and pathological late, when the snake owns most of
  // the board and a blind guess almost always lands on a body segment.
  void placeFood() {
    uint16_t freeCells = (uint16_t)(MAX_LEN - _len);
    if (freeCells == 0) return;
    uint16_t pick = (uint16_t)(esp_random() % freeCells);
    for (int16_t x = 0; x < COLS; x++) {
      for (int16_t y = 0; y < ROWS; y++) {
        if (_grid[x][y]) continue;
        if (pick-- == 0) { _foodX = x; _foodY = y; return; }
      }
    }
  }

  // ---- drawing ------------------------------------------------------------
  void drawHeader(Arduino_GFX *g) {
    char buf[20];
    g->setTextSize(1);

    g->setTextColor(Theme::TEXT);
    snprintf(buf, sizeof(buf), "SCORE %u", (unsigned)_score);
    g->setCursor(Theme::PAD, HEADER_Y);
    g->print(buf);

    g->setTextColor(Theme::TEXT_DIM);
    snprintf(buf, sizeof(buf), "BEST %u", (unsigned)_hiScore);
    UI::rightText(g, SCREEN_W - Theme::PAD, HEADER_Y, buf);

    g->drawFastHLine(Theme::PAD, HEADER_H - 6,
                     SCREEN_W - Theme::PAD * 2, Theme::SURFACE);
  }

  void drawBoard(Arduino_GFX *g) {
    // Food first, so a head landing on it this frame paints over it cleanly.
    g->fillCircle(BOARD_X + _foodX * CELL + CELL / 2,
                  BOARD_Y + _foodY * CELL + CELL / 2,
                  CELL / 2 - 1, Theme::WARN);

    for (uint16_t i = 0; i < _len; i++) {
      uint16_t idx = (uint16_t)((_head + MAX_LEN - i) % MAX_LEN);
      int16_t px = BOARD_X + _bufX[idx] * CELL;
      int16_t py = BOARD_Y + _bufY[idx] * CELL;
      if (i == 0) {
        g->fillRoundRect(px, py, CELL - 1, CELL - 1, 3, Theme::ACCENT);
      } else {
        g->fillRect(px + 1, py + 1, CELL - 3, CELL - 3, Theme::GOOD);
      }
    }
  }

  void drawReady(Arduino_GFX *g) {
    g->setTextColor(Theme::GOOD);
    UI::centerText(g, "SNAKE", 96, 3);

    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, "tap to start",      146, 1);
    UI::centerText(g, "swipe to steer",    172, 1);
    UI::centerText(g, "edges wrap around", 190, 1);
    UI::centerText(g, "hold to pause",     216, 1);
  }

  void drawPaused(Arduino_GFX *g) {
    const int16_t top = 86, h = 124;
    panel(g, top, h);

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, "PAUSED", top + 16, 2);

    _btnA = button(g, top + 46, "RESUME", Theme::ACCENT);
    _btnB = button(g, top + 84, "EXIT",   Theme::SURFACE);
  }

  void drawGameOver(Arduino_GFX *g) {
    const int16_t top = 62, h = 158;
    panel(g, top, h);

    const bool won    = (_len >= MAX_LEN);
    const bool record = (_score == _hiScore && _score > 0);

    g->setTextColor(won ? Theme::GOOD : Theme::WARN);
    UI::centerText(g, won ? "YOU WIN" : "GAME OVER", top + 14, 2);

    char buf[8];
    snprintf(buf, sizeof(buf), "%u", (unsigned)_score);
    g->setTextColor(Theme::TEXT);
    UI::centerText(g, buf, top + 42, 3);

    g->setTextColor(record ? Theme::ACCENT : Theme::TEXT_DIM);
    UI::centerText(g, record ? "NEW BEST" : "", top + 72, 1);

    _btnA = button(g, top + 84,  "PLAY AGAIN", Theme::ACCENT);
    _btnB = button(g, top + 120, "EXIT",       Theme::SURFACE);
  }

  // Full-width buttons rather than a side-by-side pair: the CST816 reports a
  // tap at the release point, which drifts a few pixels off where you aimed,
  // and a 168x30 target absorbs that where a half-width one wouldn't.
  UI::Rect button(Arduino_GFX *g, int16_t y, const char *label, uint16_t fill) {
    return UI::button(g, Theme::PAD + 12, y, SCREEN_W - (Theme::PAD + 12) * 2, 30,
                      label, fill == Theme::ACCENT, 1);
  }

  // Hit test with a little slop for the same reason the buttons are wide.
  static bool hit(const UI::Rect &r, const InputEvent &e) {
    return UI::hit(e.x, e.y, r, 6);
  }

  void panel(Arduino_GFX *g, int16_t y, int16_t h) {
    UI::outlinedPanel(g, Theme::PAD, y, SCREEN_W - Theme::PAD * 2, h);
  }

  // ---- state --------------------------------------------------------------
  State    _state = State::Ready;
  uint32_t _lastTick = 0;

  uint8_t  _bufX[MAX_LEN];
  uint8_t  _bufY[MAX_LEN];
  uint16_t _head = 0;
  uint16_t _len  = 0;
  uint8_t  _grid[COLS][ROWS];

  int8_t   _dirX = 1,  _dirY = 0;
  int8_t   _pendX = 1, _pendY = 0;
  bool     _pendingTurn = false;

  int16_t  _foodX = 0, _foodY = 0;
  uint16_t _score = 0;
  uint16_t _hiScore = 0;

  // Written by render(), read by onEvent(). Safe because the loop renders
  // before it can deliver the next event, and both run on the same task —
  // but it does mean the buttons aren't tappable until one frame has drawn.
  UI::Rect _btnA{0,0,0,0};
  UI::Rect _btnB{0,0,0,0};

  // App voice: never interrupts an alarm, muted by Settings > Sound > App
  // sounds, and stopped by the system when Snake leaves the screen.
  void cue(const char *name) {
    uint8_t n;
    const Buzzer::Step *p = SoundPattern::cue(name, n);
    if (_bz && p) _bz->play(p, n, false, Buzzer::Voice::App);
  }

  Buzzer *_bz = nullptr;

  // The Preferences object itself now lives in App (see storage()); this flag
  // only remembers that the high score has already been read once.
  bool        _prefsOpen = false;
};
