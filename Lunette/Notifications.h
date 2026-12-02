#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef ARDUINO
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#endif

// ---------------------------------------------------------------------------
// Notifications — the system store of the phone's recent notifications, and
// the policy that decides which of them banner and buzz.
//
// A SERVICE, NOT AN APP, for the same reason as Alarms.h: a Lua VM only exists
// while its app is on screen, so a notification lands here and the
// Notifications app reads it back. The ANCS client (Ancs.h) is the only
// writer, from the main loop; NotifyOverlay takes alerts; `sys.notify` reads.
//
// ARDUINO-FREE CORE. Everything but the PSRAM allocation and the RTC home of
// the seen-key ring builds with a plain host compiler, so
// tools/test_notifications.cpp covers the policy, eviction and the batched
// summary the way test_alarms.cpp covers AlarmSchedule.h.
//
// TWO IDS, ON PURPOSE. `uid` is the ANCS NotificationUID: only valid for one
// connection, and iOS hands the same numbers out again after a reconnect.
// `id` is ours: monotonic from 1, never reused within a boot, never 0. It is
// the only id a script or the overlay ever holds, so a stale one simply stops
// resolving instead of silently pointing at a different notification.
//
// KEY. `key` = keyOf(bundle id, date, title) — the same notification hashes
// the same on every reconnect, which is how a batched wake tells new from
// already-seen. The caller computes it from the BUNDLE ID, never the display
// name in `app`, which changes once Get App Attributes resolves.
//
// NO PERSISTENCE except the seen-key ring. Notifications are private and iOS
// re-sends the current set on every connect; see docs/notifications.md.
// ---------------------------------------------------------------------------

struct Notification {
  uint32_t id;           // store id (see above); 0 = empty. Set by the store.
  uint32_t uid;          // ANCS UID — valid for this connection only
  uint32_t key;          // hash(app, date, title) — stable across reconnects
  uint8_t  category;     // ANCS CategoryID (Notifications::CAT_*)
  uint8_t  flags;        // Notifications::F_* — ANCS EventFlags verbatim
  bool     read;         // set by the store; ignored on upsert
  char     app[24];      // display name (bundle id until resolved)
  char     title[64];
  char     subtitle[64];
  char     message[256];
  char     date[16];     // ANCS "yyyyMMdd'T'HHmmSS"
  char     posLabel[16], negLabel[16];
};

class Notifications {
public:
  static const uint8_t MAX_NOTIFICATIONS = 20;

  // EventFlags bits, exactly as ANCS sends them, so `flags` is the raw byte.
  static const uint8_t F_SILENT       = 1 << 0;
  static const uint8_t F_IMPORTANT    = 1 << 1;
  static const uint8_t F_PRE_EXISTING = 1 << 2;
  static const uint8_t F_POSITIVE     = 1 << 3;   // has a positive action
  static const uint8_t F_NEGATIVE     = 1 << 4;   // has a negative action

  // ANCS CategoryID.
  static const uint8_t CAT_OTHER         = 0;
  static const uint8_t CAT_INCOMING_CALL = 1;
  static const uint8_t CAT_MISSED_CALL   = 2;
  static const uint8_t CAT_VOICEMAIL     = 3;
  static const uint8_t CAT_SOCIAL        = 4;
  static const uint8_t CAT_SCHEDULE      = 5;
  static const uint8_t CAT_EMAIL         = 6;
  static const uint8_t CAT_NEWS          = 7;
  static const uint8_t CAT_HEALTH        = 8;
  static const uint8_t CAT_BUSINESS      = 9;
  static const uint8_t CAT_LOCATION      = 10;
  static const uint8_t CAT_ENTERTAINMENT = 11;

  // A reconnect burst arrives one attribute fetch at a time, so "the burst is
  // over" can only mean "nothing new for a while". SETTLE is longer than the
  // ANCS client's ~2 s request timeout, so one slow fetch does not split a
  // burst into two buzzes; BURST_MAX caps how long the first one waits.
  static const uint32_t BURST_SETTLE_MS = 2500;
  static const uint32_t BURST_MAX_MS    = 8000;

  // What the policy needs from Settings.h. The integrator copies it in with
  // setPrefs() whenever Settings changes. `previewMessage` is not policy — it
  // rides along so the overlay has one place to ask.
  struct Prefs {
    bool enabled        = true;    // off: notifications are dropped outright
    bool buzz           = true;
    bool dnd            = false;
    bool previewMessage = false;   // banner shows message text, not just title
  };

  struct Decision {
    bool store  = false;
    bool banner = false;           // queue an alert for the overlay
    bool buzz   = false;
    bool call   = false;           // incoming call: call pattern + action buttons
  };

  // One banner for the overlay. count > 1 is a summary ("N new"); `id` is
  // then the newest of them, and the tap target.
  struct Alert {
    uint32_t id    = 0;
    uint8_t  count = 0;
    bool     buzz  = false;
    bool     call  = false;
    bool summary() const { return count > 1; }
  };

  // ---- seen-key ring ------------------------------------------------------
  // The keys of recently stored notifications, newest last. Lives in RTC
  // memory on the device so it survives deep sleep (a batched wake is a
  // reboot); `magic` rejects whatever is there after a cold boot or a build
  // with a different size.
  //
  // 64, not 32: iOS re-sends EVERY notification in Notification Center on
  // connect, not just the 20 we keep. If more of those exist than the ring
  // holds, the oldest fall out and re-alert on every wake. 64 keys is 264 B
  // of the 8 KB RTC slow memory. A re-seen key moves to newest, so anything
  // still on the phone stays in.
  static const uint8_t  SEEN_KEYS  = 64;
  static const uint32_t SEEN_MAGIC = 0x4E4B5900u + SEEN_KEYS;   // "NKY" + size

  struct SeenKeys {
    uint32_t magic;
    uint32_t count;
    uint32_t keys[SEEN_KEYS];
  };

  class SeenRing {
  public:
    // Adopts `mem`, resetting it if it does not hold a valid ring.
    void attach(SeenKeys *mem) {
      _m = mem;
      if (_m && !valid()) reset();
    }
    bool valid() const {
      return _m && _m->magic == SEEN_MAGIC && _m->count <= SEEN_KEYS;
    }
    void reset() {
      if (!_m) return;
      memset(_m, 0, sizeof(*_m));
      _m->magic = SEEN_MAGIC;
    }
    uint8_t count() const { return valid() ? (uint8_t)_m->count : 0; }

    bool contains(uint32_t key) const { return indexOf(key) >= 0; }

    // Appends `key` as newest, dropping the oldest when full. An existing key
    // moves to newest instead of being added twice.
    void add(uint32_t key) {
      if (!valid()) return;
      int i = indexOf(key);
      uint32_t n = _m->count;
      if (i >= 0) {
        memmove(&_m->keys[i], &_m->keys[i + 1], (n - (uint32_t)i - 1) * sizeof(uint32_t));
        n--;
      } else if (n == SEEN_KEYS) {
        memmove(&_m->keys[0], &_m->keys[1], (n - 1) * sizeof(uint32_t));
        n--;
      }
      _m->keys[n++] = key;
      _m->count = n;
    }

  private:
    int indexOf(uint32_t key) const {
      if (!valid()) return -1;
      for (uint32_t i = 0; i < _m->count; i++) if (_m->keys[i] == key) return (int)i;
      return -1;
    }
    SeenKeys *_m = nullptr;
  };

  // ---- pure helpers -------------------------------------------------------
  // FNV-1a 32 over the three fields, each followed by a 0 byte so ("ab","c")
  // and ("a","bc") differ. nullptr hashes like "".
  static uint32_t keyOf(const char *appId, const char *date, const char *title) {
    uint32_t h = 2166136261u;
    const char *parts[3] = {appId, date, title};
    for (const char *p : parts) {
      if (p) for (; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
      h *= 16777619u;                          // the 0 separator
    }
    return h;
  }

  // The whole policy, in order:
  //   1. notifications disabled   -> dropped, not even stored
  //   2. pre-existing, key seen   -> stored only (already alerted before)
  //   3. silent, NOT pre-existing -> stored only. A pre-existing one ignores
  //      the flag: on reconnect iOS marks everything it re-sends silent
  //      (seen on hardware 2026-09-27, fl 0x15 on an email that arrived
  //      during deep sleep), so honouring it would mean a batched wake never
  //      alerts. Whether the key is new is the only signal left.
  //   4. Do Not Disturb           -> stored only. IMPORTANT DOES NOT BREAK
  //      THROUGH, calls included: DND is a promise the watch stays still, and
  //      iOS Focus already filters what the phone itself lets through.
  //   5. otherwise banner; buzz if the Buzz setting is on and no alarm is
  //      ringing. During an alarm the banner is still queued — the overlay
  //      simply does not take it until the alarm overlay is gone — but it
  //      never buzzes over the alarm.
  // A per-category quiet filter would slot in after 4, and F_IMPORTANT is what
  // exempts a notification from it; there is no such filter yet.
  static Decision decide(uint8_t flags, uint8_t category, bool keySeen,
                         const Prefs &prefs, bool alarmRinging) {
    Decision d;
    if (!prefs.enabled) return d;
    d.store = true;
    if ((flags & F_PRE_EXISTING) && keySeen) return d;
    if ((flags & F_SILENT) && !(flags & F_PRE_EXISTING)) return d;
    if (prefs.dnd) return d;
    d.banner = true;
    d.buzz   = prefs.buzz && !alarmRinging;
    d.call   = category == CAT_INCOMING_CALL;
    return d;
  }

  // ---- lifecycle ----------------------------------------------------------
  ~Notifications() { free(_items); }

  // Allocates the table (PSRAM on the device, internal heap if there is none)
  // and adopts the seen-key storage. On the device `seenMem` defaults to the
  // RTC ring; on the host to one owned by this object. In begin(), not the
  // constructor: a global's constructor runs before PSRAM is up.
  //
  // Two rings, both surviving deep sleep: `seenMem` is what has already
  // alerted, `readMem` what the user has actually read. They differ: a
  // notification that buzzed on one batched wake and was never opened must
  // still be unread on the next, when iOS re-sends it as pre-existing.
  bool begin(SeenKeys *seenMem = nullptr, SeenKeys *readMem = nullptr) {
    if (!_items) {
      const size_t bytes = sizeof(Notification) * MAX_NOTIFICATIONS;
#ifdef ARDUINO
      _items = (Notification *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
      if (!_items) {
        Serial.println("[notify] no PSRAM; table on the internal heap");
        _items = (Notification *)malloc(bytes);
      }
      if (!_items) {
        Serial.println("[notify] FATAL: no memory for the table; disabled");
        return false;
      }
      Serial.printf("[notify] table: %u B (%u B/entry)\n",
                    (unsigned)bytes, (unsigned)sizeof(Notification));
#else
      _items = (Notification *)malloc(bytes);
      if (!_items) return false;
#endif
      memset(_items, 0, bytes);
    }
    if (!seenMem) {
#ifdef ARDUINO
      seenMem = &rtcSeen();
#else
      seenMem = &_ownSeen;
#endif
    }
    if (!readMem) {
#ifdef ARDUINO
      readMem = &rtcRead();
#else
      readMem = &_ownRead;
#endif
    }
    _seen.attach(seenMem);
    _readKeys.attach(readMem);
    return true;
  }

  bool ready() const { return _items != nullptr; }

  void setPrefs(const Prefs &p) { _prefs = p; }
  const Prefs &prefs() const { return _prefs; }

  // ---- writes (main loop only) --------------------------------------------
  // Added or Modified. Returns the store id, or 0 if the policy dropped it.
  //
  // A Modified event whose key is unchanged is a quiet in-place update. One
  // whose key changed (new title or date) is new content: it goes back
  // through the policy and is re-placed by date, keeping its id.
  //
  // Full table: the oldest entry is evicted — unless the newcomer is older
  // still, in which case it is not stored (returns 0) but its key is seen.
  uint32_t upsert(const Notification &n, uint32_t nowMs, bool alarmRinging) {
    if (!_items) return 0;
    const bool seenBefore = _seen.contains(n.key);
    int pos = posOfUid(n.uid);
    Notification *e = nullptr;

    if (pos >= 0) {
      e = &_items[_order[pos]];
      if (e->key == n.key) {
        const uint32_t id = e->id;
        const bool read = e->read;
        copyIn(*e, n, id, read);
        _gen++;
        return id;
      }
    }

    const Decision d = decide(n.flags, n.category, seenBefore, _prefs, alarmRinging);
    if (!d.store) {
      if (pos >= 0) removeAt((uint8_t)pos);
      return 0;
    }

    // Any pre-existing arrival, alerting or not, means the burst is still
    // coming in, so it pushes the settle time out.
    if ((n.flags & F_PRE_EXISTING) && _held) _lastArrival = nowMs;

    const bool read = _readKeys.contains(n.key);
    uint32_t id;
    uint8_t slot;
    if (pos >= 0) {
      id = e->id;
      slot = _order[pos];
      unlink((uint8_t)pos);
    } else {
      uint8_t at = placeFor(n.date);
      if (_count == MAX_NOTIFICATIONS) {
        // Older than everything we keep: remembered as seen, not stored.
        if (at >= _count) { _seen.add(n.key); return 0; }
        removeAt((uint8_t)(_count - 1));
      }
      slot = freeSlot();
      id = _nextId++;
    }
    copyIn(_items[slot], n, id, read);
    link(placeFor(_items[slot].date), slot);
    _seen.add(n.key);
    if (d.banner) queueAlert(id, d, (n.flags & F_PRE_EXISTING) != 0, nowMs);
    _gen++;
    return id;
  }

  // Removed event. Returns false if the uid is not here.
  bool removeUid(uint32_t uid) {
    int pos = posOfUid(uid);
    if (pos < 0) return false;
    removeAt((uint8_t)pos);
    return true;
  }

  // The connection dropped: every uid is now meaningless, so everything goes.
  // Store ids keep counting; the seen-key ring is kept on purpose.
  void clearConnection() {
    if (_items) memset(_items, 0, sizeof(Notification) * MAX_NOTIFICATIONS);
    _count = 0;
    _pending = Alert();
    _held = false;
    _gen++;
  }

  bool markRead(uint32_t id) {
    Notification *e = findMut(id);
    if (!e) return false;
    if (!e->read) { e->read = true; _gen++; }
    _readKeys.add(e->key);
    return true;
  }

  void markAllRead() {
    bool changed = false;
    for (uint8_t i = 0; i < _count; i++) {
      Notification &e = _items[_order[i]];
      if (!e.read) { e.read = true; changed = true; }
      _readKeys.add(e.key);
    }
    if (changed) _gen++;
  }

  // ---- reads --------------------------------------------------------------
  uint8_t count() const { return _count; }

  uint8_t unread() const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < _count; i++) if (!_items[_order[i]].read) n++;
    return n;
  }

  // Newest first: at(0) is the most recent. nullptr past the end.
  const Notification *at(uint8_t i) const {
    return i < _count ? &_items[_order[i]] : nullptr;
  }

  const Notification *get(uint32_t id) const {
    int pos = posOfId(id);
    return pos >= 0 ? &_items[_order[pos]] : nullptr;
  }

  const Notification *findUid(uint32_t uid) const {
    int pos = posOfUid(uid);
    return pos >= 0 ? &_items[_order[pos]] : nullptr;
  }

  // Bumps on every change. A list screen repaints when it differs from the
  // value it last drew.
  uint32_t generation() const { return _gen; }

  bool seen(uint32_t key) const { return _seen.contains(key); }

  // ---- alerts -------------------------------------------------------------
  // At most one alert waits. Another arriving before it is taken folds into
  // it (count++, id = newest, buzz OR-ed), which is what turns a batched
  // wake's burst into one buzz and an "N new" banner. An incoming call
  // replaces whatever waits, and nothing folds into a waiting call — it keeps
  // its action buttons; the others are still in the list, unread.
  //
  // A pre-existing arrival holds the alert until the burst settles (see
  // BURST_SETTLE_MS); a live notification or a call alone is ready at once.
  // The overlay does not call takeAlert while the alarm overlay is up.
  bool alertPending() const { return _pending.count != 0; }

  bool takeAlert(Alert &out, uint32_t nowMs) {
    if (!_pending.count) return false;
    if (_held && (int32_t)(nowMs - _lastArrival) < (int32_t)BURST_SETTLE_MS &&
        (int32_t)(nowMs - _burstStart) < (int32_t)BURST_MAX_MS) {
      return false;
    }
    out = _pending;
    _pending = Alert();
    _held = false;
    return true;
  }

  // ---- focus --------------------------------------------------------------
  // Tapping a banner opens the Notifications app on that entry. The overlay
  // sets the id here; the app reads it once at start (sys.notify.focus()).
  void setFocus(uint32_t id) { _focus = id; }
  uint32_t takeFocus() { uint32_t id = _focus; _focus = 0; return id; }

private:
  uint32_t _focus = 0;

  static void copyStr(char *dst, const char *src, size_t cap) {
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
  }

  static void copyIn(Notification &dst, const Notification &src, uint32_t id, bool read) {
    dst.id       = id;
    dst.uid      = src.uid;
    dst.key      = src.key;
    dst.category = src.category;
    dst.flags    = src.flags;
    dst.read     = read;
    copyStr(dst.app,      src.app,      sizeof(dst.app));
    copyStr(dst.title,    src.title,    sizeof(dst.title));
    copyStr(dst.subtitle, src.subtitle, sizeof(dst.subtitle));
    copyStr(dst.message,  src.message,  sizeof(dst.message));
    copyStr(dst.date,     src.date,     sizeof(dst.date));
    copyStr(dst.posLabel, src.posLabel, sizeof(dst.posLabel));
    copyStr(dst.negLabel, src.negLabel, sizeof(dst.negLabel));
  }

  void queueAlert(uint32_t id, const Decision &d, bool preExisting, uint32_t nowMs) {
    if (d.call) {
      _pending.id = id; _pending.count = 1;
      _pending.buzz = d.buzz; _pending.call = true;
      _held = false;
      return;
    }
    if (_pending.call) return;
    _pending.id = id;
    _pending.count = (uint8_t)(_pending.count < 255 ? _pending.count + 1 : 255);
    _pending.buzz = _pending.buzz || d.buzz;
    if (preExisting) {
      if (!_held) _burstStart = nowMs;
      _held = true;
      _lastArrival = nowMs;
    }
  }

  int posOfUid(uint32_t uid) const {
    if (!_items) return -1;
    for (uint8_t i = 0; i < _count; i++) if (_items[_order[i]].uid == uid) return i;
    return -1;
  }

  int posOfId(uint32_t id) const {
    if (!_items || !id) return -1;
    for (uint8_t i = 0; i < _count; i++) if (_items[_order[i]].id == id) return i;
    return -1;
  }

  Notification *findMut(uint32_t id) {
    int pos = posOfId(id);
    return pos >= 0 ? &_items[_order[pos]] : nullptr;
  }

  uint8_t freeSlot() const {
    for (uint8_t s = 0; s < MAX_NOTIFICATIONS; s++) if (!_items[s].id) return s;
    return 0;   // unreachable: callers evict first
  }

  // NEWEST FIRST BY DATE, not by arrival: a reconnect burst comes in
  // whatever order iOS likes, and arrival order would let it evict the newest
  // entries for old ones. The ANCS date sorts as text. An entry without a
  // date counts as newest; equal dates keep arrival order (newer first).
  uint8_t placeFor(const char *date) const {
    if (!date[0]) return 0;
    uint8_t i = 0;
    while (i < _count && strncmp(_items[_order[i]].date, date, sizeof(Notification::date)) > 0) i++;
    return i;
  }

  void link(uint8_t pos, uint8_t slot) {
    memmove(&_order[pos + 1], &_order[pos], (size_t)(_count - pos));
    _order[pos] = slot;
    _count++;
  }

  void unlink(uint8_t pos) {
    memmove(&_order[pos], &_order[pos + 1], (size_t)(_count - pos - 1));
    _count--;
  }

  // Removing the entry a waiting alert points at: a single alert goes with
  // it; a summary loses one and re-points at the newest entry left.
  void removeAt(uint8_t pos) {
    uint8_t slot = _order[pos];
    const uint32_t id = _items[slot].id;
    memset(&_items[slot], 0, sizeof(Notification));
    unlink(pos);
    if (_pending.count && _pending.id == id) {
      if (_pending.count <= 1 || !_count) {
        _pending = Alert();
        _held = false;
      } else {
        _pending.count--;
        _pending.id = _items[_order[0]].id;
      }
    }
    _gen++;
  }

#ifdef ARDUINO
  static SeenKeys &rtcSeen() {
    static RTC_DATA_ATTR SeenKeys mem;
    return mem;
  }
  static SeenKeys &rtcRead() {
    static RTC_DATA_ATTR SeenKeys mem;
    return mem;
  }
#else
  SeenKeys _ownSeen = {};
  SeenKeys _ownRead = {};
#endif

  Notification *_items = nullptr;             // MAX_NOTIFICATIONS slots
  uint8_t  _order[MAX_NOTIFICATIONS] = {0};   // slot indices, newest first
  uint8_t  _count  = 0;
  uint32_t _nextId = 1;
  uint32_t _gen    = 0;
  Prefs    _prefs;
  SeenRing _seen;
  SeenRing _readKeys;   // keys the user has read (markRead)
  Alert    _pending;
  bool     _held        = false;             // waiting for a burst to settle
  uint32_t _burstStart  = 0;
  uint32_t _lastArrival = 0;
};
