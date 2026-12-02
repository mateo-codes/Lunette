#pragma once
#include "../../App.h"
#include "../../Theme.h"
#include "../../UI.h"
#include "../../Clock.h"
#include "../../Keyboard.h"
#include "../../Settings.h"
#include "../../Alarms.h"
#include "../../AlarmSchedule.h"

// ---------------------------------------------------------------------------
// AlarmApp — the user's view of the system alarm table (Alarms.h).
//
// Four screens:
//   List   every alarm, sorted by time of day, plus a "+ New alarm" row.
//          Tap the switch on the right to turn one on/off, anywhere else on
//          the row to open it. Left/right swipes page.
//   Edit   time, weekdays, label, snooze; Save / Cancel / Delete.
//          Tap +/- for one step, long-press for ten minutes / three hours.
//   Label  on-screen keyboard.
//   Info   an alarm another app created — it can be switched off or deleted
//          here, but not edited, because its app owns what it means.
//
// Swipe up goes back one screen, and leaves the app from the list.
//
// Nothing here rings. That is Alarms + AlarmOverlay, which run whether or not
// this app is open.
// ---------------------------------------------------------------------------
class AlarmApp : public App {
public:
  const char *id()   const override { return "alarm"; }
  const char *name() const override { return "Alarms"; }

  void attach(const SystemServices &sys) override {
    _alarms = sys.alarms;
    _clock  = sys.clock;
    _cfg    = sys.settings;
  }

  void onEnter() override {
    _screen = Screen::List;
    _msg = nullptr;
    _rows.page = 0;
  }

  void update(uint32_t now) override {
    (void)now;
    if (!_alarms) return;
    // Alarms change behind our back (a one-shot switches itself off after it
    // rings), so repaint when the table's shape changes.
    uint32_t sig = signature();
    if (sig != _sig) { _sig = sig; display->markDirty(); }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    if (!_alarms) {
      UI::header(g, "ALARMS");
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "alarm service missing", 120, 1);
      return;
    }
    switch (_screen) {
      case Screen::List:  renderList(g);  break;
      case Screen::Edit:  renderEdit(g);  break;
      case Screen::Label: renderLabel(g); break;
      case Screen::Info:  renderInfo(g);  break;
    }
  }

  bool onEvent(const InputEvent &e) override {
    if (!_alarms) return false;
    switch (_screen) {
      case Screen::List:  return eventList(e);
      case Screen::Edit:  return eventEdit(e);
      case Screen::Label: return eventLabel(e);
      case Screen::Info:  return eventInfo(e);
    }
    return false;
  }

private:
  enum class Screen : uint8_t { List, Edit, Label, Info };

  // =========================================================================
  // List
  // =========================================================================
  // Three alarm rows a page, then "+ New alarm" PINNED below them on every
  // page, then the pager. The button used to be the list's last row, which
  // put it alone on a page of its own whenever the alarm count was a multiple
  // of three — leaving an empty slot on the page before.
  //   rows    40..176  (3 x pitch 48, card 40)
  //   new     184..224
  //   pager   236..256, hint 262
  static const int16_t LIST_TOP   = 40;
  static const int16_t LIST_PITCH = 48;
  static const int16_t LIST_ROWS  = 3;
  static const int16_t NEW_Y      = LIST_TOP + LIST_ROWS * LIST_PITCH;
  static const int16_t NEW_H      = 40;
  static const int16_t PAGER_Y    = UI::HINT_Y - UI::PAGER_H - 6;
  static const int16_t SWITCH_ZONE = 64;   // right edge of a row = the toggle

  // Slot indices of used alarms, sorted by time of day.
  void rebuild() {
    _n = 0;
    for (uint8_t i = 0; i < _alarms->capacity(); i++) {
      if (_alarms->slot(i).used()) _order[_n++] = i;
    }
    for (uint8_t i = 1; i < _n; i++) {            // insertion sort, n <= 16
      uint8_t v = _order[i];
      int16_t j = (int16_t)i - 1;
      while (j >= 0 && minuteOf(_order[j]) > minuteOf(v)) {
        _order[j + 1] = _order[j];
        j--;
      }
      _order[j + 1] = v;
    }
    // Keep the page. rebuild() runs on every tap as well as every frame, and
    // a fresh list starts on page 0 — so a tap on page 2 used to be resolved
    // against page 1's rows, opening (and overwriting) the wrong alarm.
    const uint16_t keepPage = _rows.page;
    _rows = UI::list(LIST_TOP, LIST_PITCH, 8, NEW_Y);
    _rows.page = keepPage;
    _rows.setCount(_n);                           // alarms only; clamps page
  }

  uint16_t minuteOf(uint8_t slot) const {
    const Alarms::Alarm &a = _alarms->slot(slot);
    return (uint16_t)(a.hour * 60 + a.minute);
  }

  uint32_t signature() const {
    uint32_t h = 2166136261UL;
    for (uint8_t i = 0; i < _alarms->capacity(); i++) {
      const Alarms::Alarm &a = _alarms->slot(i);
      h = (h ^ a.id) * 16777619UL;
      h = (h ^ (a.enabled ? 1U : 0U)) * 16777619UL;
      h = (h ^ a.nextAt) * 16777619UL;
    }
    return h;
  }

  void renderList(Arduino_GFX *g) {
    rebuild();

    UI::header(g, "ALARMS");
    // One warning at a time; a clock that isn't set is the bigger problem.
    const char *warn = (_clock && !_clock->valid())      ? "clock not set"
                     : (_cfg && !_cfg->soundEnabled)      ? "sound off"
                     : nullptr;
    if (warn) {
      g->setTextColor(Theme::WARN);
      UI::rightText(g, SCREEN_W - Theme::PAD, Theme::PAD, warn, 1);
    }

    char t[8], d[10];
    for (uint16_t i = _rows.first(); i < _rows.end(); i++) {
      UI::Rect r = UI::card(g, _rows.rectFor(i));

      const Alarms::Alarm &a = _alarms->slot(_order[i]);
      g->setTextColor(a.enabled ? Theme::TEXT : Theme::TEXT_DIM);
      g->setTextSize(2);
      g->setCursor(r.x + 10, r.y + 6);
      g->print(AlarmSchedule::formatTime(a.hour, a.minute, t, sizeof(t)));

      // Second line: days, then the label or the owning app.
      char line[32];
      const char *days = AlarmSchedule::describeDays(a.days, d, sizeof(d));
      if (a.owner[0])      snprintf(line, sizeof(line), "%s  [%s]", days, ownerName(a));
      else if (a.label[0]) snprintf(line, sizeof(line), "%s  %s", days, a.label);
      else                 snprintf(line, sizeof(line), "%s", days);
      line[24] = 0;                                // fits beside the switch
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(r.x + 10, r.y + 26);
      g->print(line);

      if (a.snoozed) {
        g->setTextColor(Theme::WARN);
        g->setCursor(r.x + 76, r.y + 10);
        g->print("zz");
      }

      UI::toggleSwitch(g, r.x + r.w - UI::TOGGLE_W - 8,
                       r.y + (r.h - UI::TOGGLE_H) / 2, a.enabled);
    }

    if (_n == 0) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "no alarms yet", 80, 2);
      UI::centerText(g, "alarms ring only while", 120, 1);
      UI::centerText(g, "the watch is on", 132, 1);
    }

    // "+ New alarm", same place on every page.
    const bool room = _n < _alarms->capacity();
    _newRect = UI::card(g, UI::content(NEW_Y, NEW_H));
    g->setTextColor(room ? Theme::ACCENT : Theme::TEXT_DIM);
    UI::textIn(g, _newRect, room ? "+ New alarm" : "table full", 2);

    _pager = UI::listPager(g, _rows, PAGER_Y);

    if (_msg) {
      g->setTextColor(Theme::WARN);
      UI::centerText(g, _msg, UI::HINT_Y, 1);
    } else {
      UI::hint(g, "swipe up to go back");
    }
  }

  bool eventList(const InputEvent &e) {
    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      if (_rows.pageBy(e.type == EventType::SwipeRight ? 1 : -1)) display->markDirty();
      return true;
    }
    if (e.type != EventType::Tap) return false;    // swipe-up leaves the app

    _msg = nullptr;
    rebuild();
    if (_rows.pages() > 1) {
      if (UI::hit(e.x, e.y, _pager.prev, 4)) { _rows.pageBy(-1); display->markDirty(); return true; }
      if (UI::hit(e.x, e.y, _pager.next, 4)) { _rows.pageBy(1);  display->markDirty(); return true; }
    }

    if (UI::hit(e.x, e.y, _newRect)) {             // new
      if (_n >= _alarms->capacity()) return true;
      _draft = Alarms::Alarm();
      if (_clock && _clock->valid()) {             // start at the next whole hour
        WallTime now = _clock->now();
        _draft.hour = (uint8_t)((now.hour + 1) % 24);
      }
      _editId = 0;
      _confirmDelete = false;
      _screen = Screen::Edit;
      display->markDirty();
      return true;
    }

    int32_t row = _rows.indexAt(e.y);
    if (row < 0 || row >= _n) { display->markDirty(); return true; }

    const Alarms::Alarm &a = _alarms->slot(_order[row]);
    UI::Rect r = _rows.rectFor((uint16_t)row);
    if (e.x >= r.x + r.w - SWITCH_ZONE) {
      if (!_alarms->setEnabled(a.id, !a.enabled)) _msg = "can't change a ringing alarm";
      display->markDirty();
      return true;
    }

    _editId = a.id;
    _draft = a;
    _confirmDelete = false;
    _screen = a.owner[0] ? Screen::Info : Screen::Edit;
    display->markDirty();
    return true;
  }

  const char *ownerName(const Alarms::Alarm &a) const {
    int8_t i = manager ? manager->indexOf(a.owner) : -1;
    App *app = (i >= 0) ? manager->at((uint8_t)i) : nullptr;
    return app ? app->name() : a.owner;
  }

  // =========================================================================
  // Edit
  // =========================================================================
  // Two stepper columns (hour, minute), weekday chips, label, snooze, actions.
  static const int16_t STEP_W  = 88;
  static const int16_t STEP_BH = 26;
  static const int16_t PLUS_Y  = 32;
  static const int16_t DIGIT_Y = 64;
  static const int16_t MINUS_Y = 102;
  static const int16_t DAYS_Y  = 136;
  static const int16_t DAY_W   = 26;
  static const int16_t DAY_GAP = 1;
  static const int16_t LABEL_Y = 170;
  static const int16_t SNOOZE_Y = 204;
  static const int16_t ACTION_Y = 240;
  static const int16_t ROW_H   = 28;

  int16_t hourX() const { return Theme::PAD; }
  int16_t minX()  const { return (int16_t)(SCREEN_W - Theme::PAD - STEP_W); }

  // Screen order Mon..Sun -> mask bit.
  static uint8_t dayBitAt(uint8_t col) { return (uint8_t)(1u << ((col + 1) % 7)); }

  void renderEdit(Arduino_GFX *g) {
    UI::header(g, _editId ? "EDIT ALARM" : "NEW ALARM");

    char buf[24];
    // Steppers
    _hPlus  = UI::button(g, hourX(), PLUS_Y,  STEP_W, STEP_BH, "+", false, 2);
    _hMinus = UI::button(g, hourX(), MINUS_Y, STEP_W, STEP_BH, "-", false, 2);
    _mPlus  = UI::button(g, minX(),  PLUS_Y,  STEP_W, STEP_BH, "+", false, 2);
    _mMinus = UI::button(g, minX(),  MINUS_Y, STEP_W, STEP_BH, "-", false, 2);

    g->setTextColor(Theme::TEXT);
    snprintf(buf, sizeof(buf), "%02u", _draft.hour);
    UI::textIn(g, UI::Rect{hourX(), DIGIT_Y, STEP_W, 32}, buf, 4);
    snprintf(buf, sizeof(buf), "%02u", _draft.minute);
    UI::textIn(g, UI::Rect{minX(), DIGIT_Y, STEP_W, 32}, buf, 4);
    UI::textIn(g, UI::Rect{0, DIGIT_Y, SCREEN_W, 32}, ":", 4);

    // Weekday chips, Monday first. None lit = once.
    static const char *letters = "MTWTFSS";
    const int16_t daysW = (int16_t)(7 * DAY_W + 6 * DAY_GAP);
    const int16_t dx = (int16_t)((SCREEN_W - daysW) / 2);
    for (uint8_t c = 0; c < 7; c++) {
      bool on = _draft.days & dayBitAt(c);
      UI::Rect r{(int16_t)(dx + c * (DAY_W + DAY_GAP)), DAYS_Y, DAY_W, ROW_H};
      UI::card(g, r, on ? Theme::ACCENT : Theme::SURFACE, 6);
      char s[2] = {letters[c], 0};
      g->setTextColor(on ? Theme::BG : Theme::TEXT_DIM);
      UI::textIn(g, r, s, 1);
    }
    _daysRect = UI::Rect{dx, DAYS_Y, daysW, ROW_H};

    // Label
    _labelRect = UI::card(g, UI::content(LABEL_Y, ROW_H), Theme::SURFACE, 6);
    char d[10];
    snprintf(buf, sizeof(buf), "%s", _draft.label[0] ? _draft.label : "Label...");
    g->setTextColor(_draft.label[0] ? Theme::TEXT : Theme::TEXT_DIM);
    UI::textIn(g, _labelRect, buf, 1, UI::Align::Left, 8);
    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, _labelRect, AlarmSchedule::describeDays(_draft.days, d, sizeof(d)),
               1, UI::Align::Right, 8);

    // Snooze stepper
    UI::Rect sn = UI::card(g, UI::content(SNOOZE_Y, ROW_H), Theme::SURFACE, 6);
    snprintf(buf, sizeof(buf), "Snooze %u min", _draft.snoozeMin);
    g->setTextColor(Theme::TEXT);
    UI::textIn(g, sn, buf, 1, UI::Align::Center);
    _sMinus = UI::button(g, sn.x, sn.y, 40, ROW_H, "-", false, 2);
    _sPlus  = UI::button(g, sn.x + sn.w - 40, sn.y, 40, ROW_H, "+", false, 2);

    // Actions
    const int16_t bw = (int16_t)((UI::contentW() - 8) / 2);
    if (_editId) {
      _left = UI::card(g, Theme::PAD, ACTION_Y, bw, 32,
                       _confirmDelete ? Theme::WARN : Theme::SURFACE);
      g->setTextColor(_confirmDelete ? Theme::BG : Theme::WARN);
      UI::textIn(g, _left, _confirmDelete ? "Sure?" : "Delete", 2);
    } else {
      _left = UI::button(g, Theme::PAD, ACTION_Y, bw, 32, "Cancel", false, 2);
    }
    _save = UI::button(g, Theme::PAD + bw + 8, ACTION_Y, bw, 32, "Save", true, 2);
  }

  bool eventEdit(const InputEvent &e) {
    if (e.type == EventType::SwipeUp) { back(); return true; }
    bool lng = (e.type == EventType::LongPress);
    if (e.type != EventType::Tap && !lng) return true;

    const int8_t hStep = lng ? 3 : 1;
    const int8_t mStep = lng ? 10 : 1;
    if      (UI::hit(e.x, e.y, _hPlus))  stepHour(hStep);
    else if (UI::hit(e.x, e.y, _hMinus)) stepHour((int8_t)-hStep);
    else if (UI::hit(e.x, e.y, _mPlus))  stepMinute(mStep);
    else if (UI::hit(e.x, e.y, _mMinus)) stepMinute((int8_t)-mStep);
    else if (lng) return true;             // long press only means "big step"
    else if (UI::hit(e.x, e.y, _daysRect)) {
      int16_t c = (int16_t)((e.x - _daysRect.x) / (DAY_W + DAY_GAP));
      if (c >= 0 && c < 7) _draft.days ^= dayBitAt((uint8_t)c);
    }
    else if (UI::hit(e.x, e.y, _sMinus)) {
      if (_draft.snoozeMin > 1) _draft.snoozeMin--;
    }
    else if (UI::hit(e.x, e.y, _sPlus)) {
      if (_draft.snoozeMin < ALARM_SNOOZE_MAX) _draft.snoozeMin++;
    }
    else if (UI::hit(e.x, e.y, _labelRect)) {
      _kb.reset(_draft.label);
      _screen = Screen::Label;
    }
    else if (UI::hit(e.x, e.y, _left)) {
      if (!_editId) { back(); return true; }
      if (!_confirmDelete) { _confirmDelete = true; display->markDirty(); return true; }
      _alarms->remove(_editId);
      back();
      return true;
    }
    else if (UI::hit(e.x, e.y, _save)) {
      save();
      return true;
    }
    else return true;

    _confirmDelete = false;
    display->markDirty();
    return true;
  }

  void stepHour(int8_t d) {
    _draft.hour = (uint8_t)(((int)_draft.hour + d + 24) % 24);
  }
  void stepMinute(int8_t d) {
    _draft.minute = (uint8_t)(((int)_draft.minute + d + 60) % 60);
  }

  void save() {
    _draft.enabled = true;       // saving an alarm means you want it
    _draft.absolute = false;
    bool ok = _editId ? _alarms->edit(_editId, _draft)
                      : _alarms->create(_draft);
    _msg = ok ? nullptr : "couldn't save alarm";
    back();
  }

  void back() {
    _screen = Screen::List;
    _confirmDelete = false;
    display->markDirty();
  }

  // =========================================================================
  // Label
  // =========================================================================
  static const int16_t KB_TOP = 92;

  void renderLabel(Arduino_GFX *g) {
    UI::header(g, "ALARM LABEL");
    UI::card(g, Theme::PAD, 58, UI::contentW(), 24, Theme::SURFACE, 6);
    g->setTextSize(1);
    g->setTextColor(_kb.length() ? Theme::ACCENT : Theme::TEXT_DIM);
    g->setCursor(Theme::PAD + 6, 66);
    g->print(_kb.length() ? _kb.text() : "tap keys to type");
    _kb.render(g, KB_TOP);
  }

  bool eventLabel(const InputEvent &e) {
    if (e.type == EventType::SwipeUp) {           // cancel
      _screen = Screen::Edit;
      display->markDirty();
      return true;
    }
    if (e.type != EventType::Tap) return true;
    switch (_kb.tap(e.x, e.y, KB_TOP)) {
      case Keyboard::Result::Accept:
        strlcpy(_draft.label, _kb.text(), sizeof(_draft.label));
        _screen = Screen::Edit;
        display->markDirty();
        break;
      case Keyboard::Result::Changed:
        // The label field holds 19 characters; stop there rather than
        // silently cutting it on save.
        if (_kb.length() >= sizeof(_draft.label)) {
          char tmp[sizeof(_draft.label)];
          strlcpy(tmp, _kb.text(), sizeof(tmp));
          _kb.reset(tmp);
        }
        display->markDirty();
        break;
      default:
        break;
    }
    return true;
  }

  // =========================================================================
  // Info (an app's alarm)
  // =========================================================================
  void renderInfo(Arduino_GFX *g) {
    UI::header(g, "APP ALARM");
    const Alarms::Alarm *a = _alarms->find(_editId);
    if (!a) { back(); return; }

    char buf[32], d[10];
    g->setTextColor(a->enabled ? Theme::TEXT : Theme::TEXT_DIM);
    UI::centerText(g, AlarmSchedule::formatTime(a->hour, a->minute, buf, sizeof(buf)), 48, 5);

    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, a->label[0] ? a->label : "(no label)", 104, 1);
    g->setTextColor(Theme::TEXT_DIM);
    snprintf(buf, sizeof(buf), "%s", a->absolute ? "Once" :
             AlarmSchedule::describeDays(a->days, d, sizeof(d)));
    UI::centerText(g, buf, 122, 1);
    snprintf(buf, sizeof(buf), "set by %s", ownerName(*a));
    UI::centerText(g, buf, 140, 1);

    _toggle = UI::button(g, UI::content(166, 30), a->enabled ? "Turn off" : "Turn on", false, 2);
    _left = UI::card(g, UI::content(204, 30), _confirmDelete ? Theme::WARN : Theme::SURFACE);
    g->setTextColor(_confirmDelete ? Theme::BG : Theme::WARN);
    UI::textIn(g, _left, _confirmDelete ? "Sure?" : "Delete", 2);

    UI::hint(g, "swipe up to go back");
  }

  bool eventInfo(const InputEvent &e) {
    if (e.type == EventType::SwipeUp) { back(); return true; }
    if (e.type != EventType::Tap) return true;
    const Alarms::Alarm *a = _alarms->find(_editId);
    if (!a) { back(); return true; }

    if (UI::hit(e.x, e.y, _toggle)) {
      _alarms->setEnabled(a->id, !a->enabled);
      _confirmDelete = false;
    } else if (UI::hit(e.x, e.y, _left)) {
      if (!_confirmDelete) _confirmDelete = true;
      else { _alarms->remove(a->id); back(); return true; }
    } else {
      _confirmDelete = false;
    }
    display->markDirty();
    return true;
  }

  // =========================================================================
  Alarms  *_alarms = nullptr;
  Clock   *_clock  = nullptr;
  Settings *_cfg   = nullptr;
  Screen   _screen = Screen::List;
  UI::List _rows;
  UI::Pager _pager;
  UI::Rect _newRect{0,0,0,0};
  uint8_t  _order[ALARM_MAX] = {0};
  uint8_t  _n = 0;
  uint32_t _sig = 0;
  const char *_msg = nullptr;

  Alarms::Alarm _draft;
  uint8_t  _editId = 0;
  bool     _confirmDelete = false;
  Keyboard _kb;

  UI::Rect _hPlus{0,0,0,0}, _hMinus{0,0,0,0}, _mPlus{0,0,0,0}, _mMinus{0,0,0,0};
  UI::Rect _daysRect{0,0,0,0}, _labelRect{0,0,0,0};
  UI::Rect _sPlus{0,0,0,0}, _sMinus{0,0,0,0};
  UI::Rect _left{0,0,0,0}, _save{0,0,0,0}, _toggle{0,0,0,0};
};
