#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include "Config.h"
#include "Clock.h"
#include "Buzzer.h"
#include "AlarmSchedule.h"

// ---------------------------------------------------------------------------
// Alarms — the system alarm table, and the one thing that decides to ring.
//
// A SERVICE, NOT AN APP. A Lua app's VM only exists while it is on screen
// (ScriptApp::onExit closes it), so nothing could call back into Lua when an
// alarm fires. Alarms are therefore data owned here: apps create them and read
// back what happened (events), and the ring itself is AlarmOverlay's job.
//
// OWNERSHIP. `owner` is "" for alarms made in the Alarm app, or the Lua app's
// id. Lua bindings only ever see their own; the Alarm app sees everything and
// can delete anything, so no app can create an alarm the user cannot kill.
//
// PERSISTENCE. One versioned blob in NVS namespace "alarms". Written only when
// something changes — create/edit/delete, fire, snooze, dismiss — never on a
// timer. A snoozed alarm survives a deep-sleep reboot because the snooze is
// just its `nextAt`.
//
// WHEN THE WATCH IS OFF, NOTHING RINGS. That is deliberate: shutdown drops the
// power latch and there is no wake path from there.
// ---------------------------------------------------------------------------
class Alarms {
public:
  static const uint8_t LABEL_LEN = 20;   // incl. NUL
  static const uint8_t OWNER_LEN = 12;   // app ids are <= 11 chars

  struct Alarm {
    uint8_t  id        = 0;              // 0 = empty slot
    char     owner[OWNER_LEN] = {0};
    char     label[LABEL_LEN] = {0};
    uint8_t  hour      = 7;
    uint8_t  minute    = 0;
    uint8_t  days      = 0;              // AlarmSchedule mask; 0 = once
    uint8_t  snoozeMin = ALARM_SNOOZE_DEFAULT;
    bool     enabled   = true;
    bool     snoozed   = false;
    bool     absolute  = false;          // one-shot at a fixed time (Lua at/after)
    uint32_t nextAt    = 0;              // unix-local; 0 = not scheduled

    bool used() const { return id != 0; }
    bool ownedBy(const char *o) const { return strncmp(owner, o ? o : "", OWNER_LEN) == 0; }
  };

  enum class Outcome : uint8_t { Dismissed = 1, Snoozed = 2, Timeout = 3 };

  struct Event {
    uint8_t  id = 0;
    char     owner[OWNER_LEN] = {0};
    uint8_t  outcome = 0;                // Outcome, 0 = empty
    uint32_t at = 0;
  };

  static const uint8_t MAX_EVENTS = 8;

  void begin(Clock *clock, Buzzer *buzzer) {
    _clock = clock;
    _buzzer = buzzer;
    load();
    _clockWasValid = _clock && _clock->valid();
    if (_clockWasValid) rescheduleAll();
  }

  // ---- the tick -----------------------------------------------------------
  // Returns true on the tick an alarm STARTS ringing, so loop() can wake the
  // screen. Cheap: real work only when the clock second changes.
  bool update(uint32_t nowMs) {
    if (_ringing && (int32_t)(nowMs - _ringStartMs) >= (int32_t)ALARM_RING_MAX_MS) {
      finish(Outcome::Timeout);
    }
    if (!_clock) return false;
    const uint32_t now = _clock->unixLocal();
    if (now == _lastSec) return false;
    _lastSec = now;

    // Never ring on a guessed time. The first time the clock becomes real,
    // schedule everything against it.
    if (!_clock->valid()) { _clockWasValid = false; return false; }
    if (!_clockWasValid) { _clockWasValid = true; rescheduleAll(); }

    // Clock pulled backward since last tick: pull repeating alarms back too.
    if (_prevNow && now + 1 < _prevNow) {
      for (auto &a : _table) {
        if (!a.used() || !a.enabled || a.snoozed || a.absolute) continue;
        a.nextAt = AlarmSchedule::clampBackward(now, a.nextAt, a.hour, a.minute, a.days);
      }
    }
    _prevNow = now;

    if (_ringing) return false;         // due alarms wait their turn

    bool dirty = false;
    Alarm *due = nullptr;
    for (auto &a : _table) {
      if (!a.used() || !a.enabled) continue;
      switch (AlarmSchedule::check(now, a.nextAt)) {
        case AlarmSchedule::Due::NotYet:
          break;
        case AlarmSchedule::Due::Missed:
          Serial.printf("[alarm] #%u missed (due %lus ago), skipping\n",
                        a.id, (unsigned long)(now - a.nextAt));
          advance(a, now);
          dirty = true;
          break;
        case AlarmSchedule::Due::Fire:
          if (!due || a.nextAt < due->nextAt) due = &a;
          break;
      }
    }
    if (dirty) save();
    if (!due) return false;

    _ringing = due->id;
    _ringStartMs = nowMs;
    Serial.printf("[alarm] #%u ringing \"%s\" owner=\"%s\"\n",
                  due->id, due->label, due->owner);
    if (_buzzer) {
      uint8_t n;
      const Buzzer::Step *p = Buzzer::alarmPattern(n);
      _buzzer->play(p, n, true, Buzzer::Voice::Alarm);
    }
    return true;
  }

  // ---- ringing ------------------------------------------------------------
  bool ringing() const { return _ringing != 0; }
  const Alarm *ringingAlarm() const { return find(_ringing); }

  void snooze()  { if (_ringing) finish(Outcome::Snoozed); }
  void dismiss() { if (_ringing) finish(Outcome::Dismissed); }

  // ---- queries ------------------------------------------------------------
  uint8_t capacity() const { return ALARM_MAX; }
  const Alarm &slot(uint8_t i) const { return _table[i]; }

  const Alarm *find(uint8_t id) const {
    if (!id) return nullptr;
    for (auto &a : _table) if (a.id == id) return &a;
    return nullptr;
  }

  uint8_t count() const {
    uint8_t n = 0;
    for (auto &a : _table) if (a.used()) n++;
    return n;
  }

  uint8_t countFor(const char *owner) const {
    uint8_t n = 0;
    for (auto &a : _table) if (a.used() && a.ownedBy(owner)) n++;
    return n;
  }

  // Earliest scheduled alarm, 0 if none. Used for deep sleep and the face.
  uint32_t nextFire() const {
    uint32_t best = 0;
    for (auto &a : _table) {
      if (!a.used() || !a.enabled || !a.nextAt) continue;
      if (!best || a.nextAt < best) best = a.nextAt;
    }
    return best;
  }

  // ---- edits --------------------------------------------------------------
  // All return false (and change nothing) on bad input or a full table.
  // `a.id` is assigned here; the stored copy's id is returned via outId.
  bool create(const Alarm &in, uint8_t *outId = nullptr) {
    if (!validate(in)) return false;
    if (in.owner[0] && countFor(in.owner) >= ALARM_MAX_PER_APP) return false;
    Alarm *slotp = nullptr;
    for (auto &a : _table) if (!a.used()) { slotp = &a; break; }
    if (!slotp) return false;
    *slotp = in;
    slotp->owner[OWNER_LEN - 1] = 0;
    slotp->label[LABEL_LEN - 1] = 0;
    slotp->id = newId();
    slotp->snoozed = false;
    schedule(*slotp);
    save();
    if (outId) *outId = slotp->id;
    return true;
  }

  // Replaces time/days/label/snooze/enabled. Owner and id are kept.
  bool edit(uint8_t id, const Alarm &in) {
    Alarm *a = findMut(id);
    if (!a || !validate(in) || id == _ringing) return false;
    a->hour = in.hour; a->minute = in.minute; a->days = in.days & AlarmSchedule::DAYS_ALL;
    a->snoozeMin = in.snoozeMin; a->enabled = in.enabled;
    a->absolute = in.absolute;
    if (in.absolute) a->nextAt = in.nextAt;
    memcpy(a->label, in.label, LABEL_LEN);
    a->label[LABEL_LEN - 1] = 0;
    a->snoozed = false;
    schedule(*a);
    save();
    return true;
  }

  bool setEnabled(uint8_t id, bool on) {
    Alarm *a = findMut(id);
    if (!a || id == _ringing) return false;
    if (a->enabled == on) return true;
    a->enabled = on;
    a->snoozed = false;
    schedule(*a);
    save();
    return true;
  }

  bool remove(uint8_t id) {
    Alarm *a = findMut(id);
    if (!a) return false;
    if (id == _ringing) { stopRinging(); }
    *a = Alarm();
    a->id = 0;
    save();
    return true;
  }

  // Everything an app owns, plus its unread events. Called on uninstall.
  void removeAllFor(const char *owner) {
    if (!owner || !owner[0]) return;
    bool dirty = false;
    for (auto &a : _table) {
      if (a.used() && a.ownedBy(owner)) {
        if (a.id == _ringing) stopRinging();
        a = Alarm(); a.id = 0; dirty = true;
      }
    }
    for (auto &e : _events) {
      if (e.outcome && strncmp(e.owner, owner, OWNER_LEN) == 0) { e = Event(); dirty = true; }
    }
    if (dirty) save();
  }

  // ---- events -------------------------------------------------------------
  // Hands each of `owner`'s events to fn, oldest first, then forgets them.
  template <typename Fn>
  void drainEvents(const char *owner, Fn fn) {
    bool dirty = false;
    // _eventHead is the next write slot, so reading from it is oldest-first.
    for (uint8_t k = 0; k < MAX_EVENTS; k++) {
      Event &e = _events[(_eventHead + k) % MAX_EVENTS];
      if (!e.outcome || strncmp(e.owner, owner ? owner : "", OWNER_LEN) != 0) continue;
      fn(e);
      e = Event();
      dirty = true;
    }
    if (dirty) save();
  }

  static const char *outcomeName(uint8_t o) {
    switch ((Outcome)o) {
      case Outcome::Dismissed: return "dismissed";
      case Outcome::Snoozed:   return "snoozed";
      case Outcome::Timeout:   return "timeout";
    }
    return "?";
  }

private:
  static const uint16_t BLOB_VERSION = 1;

  struct Blob {
    uint16_t version;
    uint16_t alarmSize;
    uint16_t eventSize;
    uint8_t  eventHead;
    uint8_t  nextId;
    Alarm    table[ALARM_MAX];
    Event    events[MAX_EVENTS];
  };

  static bool validate(const Alarm &a) {
    if (!AlarmSchedule::validTime(a.hour, a.minute)) return false;
    if (a.snoozeMin < 1 || a.snoozeMin > ALARM_SNOOZE_MAX) return false;
    if (a.absolute && a.nextAt == 0) return false;
    return true;
  }

  Alarm *findMut(uint8_t id) {
    if (!id) return nullptr;
    for (auto &a : _table) if (a.id == id) return &a;
    return nullptr;
  }

  uint8_t newId() {
    // Ids are handed to Lua and must not collide with a live one; 0 is "none".
    for (uint16_t tries = 0; tries < 256; tries++) {
      uint8_t id = _nextId++;
      if (_nextId == 0) _nextId = 1;
      if (id != 0 && !find(id)) return id;
    }
    return 0;   // unreachable: ALARM_MAX < 255
  }

  uint32_t nowOrZero() const {
    return (_clock && _clock->valid()) ? _clock->unixLocal() : 0;
  }

  // Set nextAt from the alarm's own rule. Absolute alarms keep theirs.
  void schedule(Alarm &a) {
    if (!a.enabled) { a.nextAt = a.absolute ? a.nextAt : 0; return; }
    if (a.absolute) return;
    uint32_t now = nowOrZero();
    a.nextAt = now ? AlarmSchedule::nextOccurrence(now, a.hour, a.minute, a.days) : 0;
  }

  void rescheduleAll() {
    uint32_t now = nowOrZero();
    bool dirty = false;
    for (auto &a : _table) {
      if (!a.used() || !a.enabled || a.snoozed || a.absolute) continue;
      // Unscheduled (clock was unset when it was made): schedule now.
      // Still ahead: keep it, but pull it back if the clock went backward
      // while the watch was off. Already due or missed: leave it alone, so
      // update() rings it (due during a reboot) or logs and skips it.
      uint32_t was = a.nextAt;
      if (a.nextAt == 0)
        a.nextAt = AlarmSchedule::nextOccurrence(now, a.hour, a.minute, a.days);
      else if (a.nextAt > now)
        a.nextAt = AlarmSchedule::clampBackward(now, a.nextAt, a.hour, a.minute, a.days);
      if (a.nextAt != was) dirty = true;
    }
    if (dirty) save();
  }

  // After a fire (or a skip): move on. One-shots switch off, repeaters roll.
  void advance(Alarm &a, uint32_t now) {
    a.snoozed = false;
    if (a.absolute || a.days == 0) {
      a.enabled = false;
      if (!a.absolute) a.nextAt = 0;
      return;
    }
    // From the later of now and the old due time, so a ring that ended past
    // midnight still skips to the NEXT occurrence rather than today's.
    uint32_t from = (a.nextAt > now) ? a.nextAt : now;
    a.nextAt = AlarmSchedule::nextOccurrence(from, a.hour, a.minute, a.days);
  }

  void finish(Outcome o) {
    Alarm *a = findMut(_ringing);
    const uint32_t now = _clock ? _clock->unixLocal() : 0;
    if (a) {
      Serial.printf("[alarm] #%u %s\n", a->id, outcomeName((uint8_t)o));
      if (o == Outcome::Snoozed) {
        a->snoozed = true;
        a->nextAt  = now + (uint32_t)a->snoozeMin * 60UL;
      } else {
        // Timeout is handled exactly like Dismiss.
        advance(*a, now);
      }
      if (a->owner[0]) pushEvent(*a, o, now);
    }
    stopRinging();
    save();
  }

  void stopRinging() {
    _ringing = 0;
    if (_buzzer) _buzzer->stop(Buzzer::Voice::Alarm);
  }

  void pushEvent(const Alarm &a, Outcome o, uint32_t now) {
    Event &e = _events[_eventHead];
    e.id = a.id;
    memcpy(e.owner, a.owner, OWNER_LEN);
    e.outcome = (uint8_t)o;
    e.at = now;
    _eventHead = (uint8_t)((_eventHead + 1) % MAX_EVENTS);
  }

  void load() {
    Preferences p;
    if (!p.begin("alarms", true)) return;       // first boot: nothing stored
    Blob *b = (Blob *)calloc(1, sizeof(Blob));
    if (b) {
      size_t n = p.getBytes("tbl", b, sizeof(Blob));
      if (n == sizeof(Blob) && b->version == BLOB_VERSION &&
          b->alarmSize == sizeof(Alarm) && b->eventSize == sizeof(Event)) {
        memcpy(_table, b->table, sizeof(_table));
        memcpy(_events, b->events, sizeof(_events));
        _eventHead = b->eventHead % MAX_EVENTS;
        _nextId = b->nextId ? b->nextId : 1;
        Serial.printf("[alarm] loaded %u alarm(s)\n", count());
      } else if (n) {
        // A layout change would otherwise read as garbage alarms.
        Serial.println("[alarm] stored table has a different layout, ignoring");
      }
      free(b);
    }
    p.end();
  }

  void save() {
    Blob *b = (Blob *)calloc(1, sizeof(Blob));
    if (!b) return;
    b->version = BLOB_VERSION;
    b->alarmSize = sizeof(Alarm);
    b->eventSize = sizeof(Event);
    b->eventHead = _eventHead;
    b->nextId = _nextId;
    memcpy(b->table, _table, sizeof(_table));
    memcpy(b->events, _events, sizeof(_events));
    Preferences p;
    if (p.begin("alarms", false)) {
      p.putBytes("tbl", b, sizeof(Blob));
      p.end();
    }
    free(b);
  }

  Clock   *_clock  = nullptr;
  Buzzer  *_buzzer = nullptr;
  Alarm    _table[ALARM_MAX];
  Event    _events[MAX_EVENTS];
  uint8_t  _eventHead = 0;
  uint8_t  _nextId = 1;
  uint8_t  _ringing = 0;
  uint32_t _ringStartMs = 0;
  uint32_t _lastSec = 0;
  uint32_t _prevNow = 0;
  bool     _clockWasValid = false;
};
