#pragma once
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <new>
#include "Config.h"
#include "Bt.h"
#include "Alarms.h"
#include "Notifications.h"
#include "AncsParse.h"

// ---------------------------------------------------------------------------
// Ancs — Apple Notification Center Service client.
//
// The phone's notifications, with no app on the phone. Same connection and
// same role reversal as Ams.h: the iPhone is the GATT server, we are its
// client through bt.server()->getClient(connHandle). Discovery blocks, so it
// runs from update() with the same settle / attempt / back-off loop.
//
// SPLIT OF WORK. AncsParse.h owns every byte: event parsing, request building
// and the Data Source reassembler. This file only moves bytes between NimBLE
// and the Notifications store, and decides what to ask for next.
//
// GRACEFUL DEGRADATION. No ANCS (Android, a Mac, or the user said no to
// "Share System Notifications") means available() stays false and the store
// stays empty. Nothing else notices.
//
// THREADING. Both notify callbacks run on the NimBLE host task and only
// record; the main loop is the only thing that writes the Control Point or
// touches the store.
//   Notification Source -> parseEvent -> _events queue (8 bytes each)
//   Data Source         -> Reassembler::feed -> on completion, the finished
//                          record -> _results queue
//
// THE REASSEMBLER HANDOFF is the one piece of state both sides touch: the
// main loop arms it (expectNotification/expectApp) and resets it on timeout,
// the host task feeds it. Arming is several stores (state, command, uid,
// memset of the record), and a stray late packet landing half-way through
// would be parsed against a half-armed machine. "Arm, then only the callback
// touches it" is not enough on its own, because the timeout has to reset it
// from the main loop while a packet may be mid-feed. So every access — arm,
// reset, and the callback's feed + copy-out — happens inside one portMUX
// critical section. Each is short and bounded: a feed is at most one MTU of
// byte-steps, the copy-out ~500 bytes, the arm a ~600-byte memset. Nothing
// inside it calls FreeRTOS (not allowed in a critical section): the callback
// copies the result into a staging record only it uses, leaves the lock, and
// THEN queues it. A sequence number armed with each request and stamped on
// each result lets the main loop recognise a reply that finished just as it
// timed the request out.
//
// MEMORY. BT_MIN_HEAP is the tightest budget on the board, so everything of
// any size — reassembler, queue storage, app-name cache, scratch records,
// ~6 KB in all — lives in one PSRAM block allocated in begin(). The object
// itself is a .bss global and keeps only small fields.
//
// LOGGING. Every fetched record is one "[ancs]" line; set ANCS_VERBOSE to 0
// to keep only errors and the connect/give-up lines.
// ---------------------------------------------------------------------------

#ifndef ANCS_VERBOSE
#define ANCS_VERBOSE 1
#endif

#define ANCS_NOTIFICATION_SOURCE_UUID "9FBF120D-6301-42D9-8C58-25E699A21DBD"
#define ANCS_CONTROL_POINT_UUID       "69D1D8F3-45E1-49A8-9821-9BBDFDAAD9D9"
#define ANCS_DATA_SOURCE_UUID         "22EAC6E9-24D6-4BB5-BE44-B36ACE7C7BFB"

// After AMS's settle, so the two discovery hitches don't land in one frame.
// More attempts than AMS: the service only answers once the user has allowed
// "Share System Notifications", which can take a while at first pairing.
#define ANCS_SETTLE_MS     2500
#define ANCS_RETRY_MS      5000
#define ANCS_MAX_ATTEMPTS  8

#define ANCS_REQUEST_TIMEOUT_MS 2000   // drop a half-assembled reply and move on
#define ANCS_REQ_PER_TICK       2      // each is a blocking write-with-response

// Sized for a reconnect burst: iOS re-sends every notification in
// Notification Center, easily 30-60 events inside a second.
#define ANCS_EVENT_QUEUE   64
#define ANCS_RESULT_QUEUE  4      // one request in flight, plus stragglers
#define ANCS_PENDING       32     // UIDs waiting for an attribute fetch
#define ANCS_APP_CACHE     12     // bundle id -> display name, per connection
#define ANCS_UID_APPS      24     // stored uids waiting for their app's name
#define ANCS_ACTIONS       4

class Ancs {
public:
  void begin(Bt *bt, Notifications *store, Alarms *alarms) {
    _bt = bt;
    _store = store;
    _alarms = alarms;
    if (_m) return;

    void *raw = heap_caps_malloc(sizeof(Mem), MALLOC_CAP_SPIRAM);
    if (!raw) {
      Serial.println("[ancs] no PSRAM; buffers on the internal heap");
      raw = malloc(sizeof(Mem));
    }
    if (!raw) {
      Serial.println("[ancs] FATAL: no memory; notifications disabled");
      return;
    }
    // Placement-new so the Reassembler's member initialisers run —
    // heap_caps_malloc returns raw bytes, not constructed objects.
    _m = new (raw) Mem();
    _events = xQueueCreateStatic(ANCS_EVENT_QUEUE, sizeof(AncsParse::Event),
                                 _m->eventStore, &_eventsQ);
    _results = xQueueCreateStatic(ANCS_RESULT_QUEUE, sizeof(Result),
                                  _m->resultStore, &_resultsQ);
    Serial.printf("[ancs] buffers: %u B\n", (unsigned)sizeof(Mem));
  }

  bool available() const { return _ready; }

  // Perform Notification Action on a STORE id (not a UID). Queued; update()
  // sends it. False if not connected, the id is gone, the notification has no
  // such action, or the small action queue is full.
  bool performAction(uint32_t storeId, bool positive) {
    if (!_ready || !_store || !_m) return false;
    const Notification *e = _store->get(storeId);
    if (!e) return false;
    const uint8_t need = positive ? Notifications::F_POSITIVE : Notifications::F_NEGATIVE;
    if (!(e->flags & need)) return false;
    if (_actionCount >= ANCS_ACTIONS) return false;
    Action &a = _m->actions[_actionCount++];
    a.uid = e->uid;
    a.action = (uint8_t)(positive ? AncsParse::ActionId::Positive
                                  : AncsParse::ActionId::Negative);
    return true;
  }

  // ---- pump (main loop only) -----------------------------------------------
  void update(uint32_t now) {
    if (!_bt || !_m || !_events || !_results) return;

    // Same gate as AMS: iOS only exposes ANCS on an encrypted link. A changed
    // connection handle means we missed a disconnect between two ticks —
    // every UID is from the old connection, so it is a reset all the same.
    const bool linkUp = _bt->connected() && _bt->paired();
    if (!linkUp || (_ready && _bt->connHandle() != _connHandle)) {
      if (_ready || _client || _attempts) reset();
      return;
    }

    if (!_ready) {
      if (_attempts >= ANCS_MAX_ATTEMPTS) return;
      if (_nextTry == 0) {
        _nextTry = now + ANCS_SETTLE_MS;
        return;
      }
      if (now < _nextTry) return;
      _attempts++;
      if (!discover()) {
        _nextTry = now + ANCS_RETRY_MS;
        if (_attempts >= ANCS_MAX_ATTEMPTS) {
          Serial.println("[ancs] giving up - no ANCS (not an iPhone, or notifications not shared)");
        }
      }
      return;
    }

    reportDrops();
    drainEvents();
    sendActions();

    for (uint8_t i = 0; i < ANCS_REQ_PER_TICK; i++) {
      drainResults(now);   // before the timeout check: a reply may have just landed
      if (_busy) {
        if ((int32_t)(now - _busySince) < (int32_t)ANCS_REQUEST_TIMEOUT_MS) break;
        timeout();
      }
      if (!issueNext(now)) break;
    }
  }

private:
  // ---- types ----------------------------------------------------------------
  enum Kind : uint8_t { K_NOTIF = 0, K_APP = 1, K_FAILED = 2 };

  // One finished Data Source reply, as it crosses from the host task.
  struct Result {
    uint8_t  kind;
    uint32_t seq;
    union {
      AncsParse::NotificationAttrs n;
      AncsParse::AppAttrs          a;
    };
  };

  struct Pending { uint32_t uid; uint8_t flags; uint8_t category; bool retried; };

  enum AppState : uint8_t { A_EMPTY = 0, A_WANTED, A_ASKED, A_RESOLVED };
  struct AppSlot {
    char    appId[AncsParse::APP_ID_LEN];
    char    name[AncsParse::DISPLAY_NAME_LEN];   // "" when resolved = use appId
    uint8_t state;
  };

  // A stored notification whose app name was not known yet; patched when it is.
  struct UidApp { uint32_t uid; uint8_t slot; bool used; };

  struct Action { uint32_t uid; uint8_t action; };

  // Everything big, in PSRAM. `re` and `stage` are the only members the host
  // task touches: `re` under _mux, `stage` only ever from the host task.
  struct Mem {
    AncsParse::Reassembler re;
    Result       stage;                         // host task only
    Result       rx;                            // main loop only
    Notification build;                         // main loop only
    Pending      pending[ANCS_PENDING];         // FIFO, oldest first
    AppSlot      apps[ANCS_APP_CACHE];
    UidApp       uidApps[ANCS_UID_APPS];
    Action       actions[ANCS_ACTIONS];
    uint8_t      eventStore[ANCS_EVENT_QUEUE * sizeof(AncsParse::Event)];
    uint8_t      resultStore[ANCS_RESULT_QUEUE * sizeof(Result)];
  };

  // ---- discovery ------------------------------------------------------------
  // Blocks, like Ams::discover(): a few hundred ms, once per connection.
  bool discover() {
    const uint32_t t0 = millis();
    // Bt::peerClient(), never server()->getClient(): a second getClient() on
    // this connection would delete AMS's remote characteristics (see Bt.h).
    _client = _bt->peerClient();
    if (!_client) {
      Serial.println("[ancs] no client handle for this connection");
      return false;
    }

    NimBLERemoteService *svc = _client->getService(NimBLEUUID(ANCS_SERVICE_UUID));
    if (!svc) {
      Serial.printf("[ancs] service not found (attempt %u/%u)\n",
                    _attempts, (unsigned)ANCS_MAX_ATTEMPTS);
      return false;
    }

    _ns = svc->getCharacteristic(NimBLEUUID(ANCS_NOTIFICATION_SOURCE_UUID));
    _cp = svc->getCharacteristic(NimBLEUUID(ANCS_CONTROL_POINT_UUID));
    _ds = svc->getCharacteristic(NimBLEUUID(ANCS_DATA_SOURCE_UUID));
    if (!_ns || !_cp || !_ds) {
      Serial.println("[ancs] characteristic missing");
      return false;
    }

    // Data Source FIRST. Subscribing to Notification Source is what makes
    // iOS start sending events (the whole pre-existing set, at once), and we
    // must already be listening for the replies to the fetches they trigger.
    // A refused subscribe is usually iOS saying "not shared yet".
    if (!_ds->subscribe(true, [this](NimBLERemoteCharacteristic *, uint8_t *d,
                                     size_t n, bool) { onData(d, n); })) {
      Serial.printf("[ancs] data source subscribe refused (attempt %u/%u)\n",
                    _attempts, (unsigned)ANCS_MAX_ATTEMPTS);
      return false;
    }
    if (!_ns->subscribe(true, [this](NimBLERemoteCharacteristic *, uint8_t *d,
                                     size_t n, bool) { onEvent(d, n); })) {
      Serial.printf("[ancs] notification source subscribe refused (attempt %u/%u)\n",
                    _attempts, (unsigned)ANCS_MAX_ATTEMPTS);
      return false;
    }

    _connHandle = _bt->connHandle();
    _ready = true;
    Serial.printf("[ancs] ready in %ums\n", (unsigned)(millis() - t0));
    return true;
  }

  // UIDs are only valid for one connection, so everything goes: in-flight
  // request, queues, name cache, and the store's entries.
  void reset() {
    const bool wasReady = _ready;
    _ready = false;
    _client = nullptr;
    _ns = _cp = _ds = nullptr;
    _attempts = 0;
    _nextTry = 0;
    _connHandle = BLE_HS_CONN_HANDLE_NONE;

    portENTER_CRITICAL(&_mux);
    _m->re.reset();
    portEXIT_CRITICAL(&_mux);
    xQueueReset(_events);
    xQueueReset(_results);

    _busy = false;
    _pendingCount = 0;
    _actionCount = 0;
    memset(_m->apps, 0, sizeof(_m->apps));
    memset(_m->uidApps, 0, sizeof(_m->uidApps));
    _appEvict = 0;

    if (_store) _store->clearConnection();
    if (wasReady) Serial.println("[ancs] link down, cleared");
  }

  // ---- host task (NimBLE callbacks) -----------------------------------------
  void onEvent(const uint8_t *d, size_t n) {
    AncsParse::Event ev;
    if (!AncsParse::parseEvent(d, n, ev)) {
      _badEvents = _badEvents + 1;
      return;
    }
    if (xQueueSend(_events, &ev, 0) != pdTRUE) _eventsLost = _eventsLost + 1;
  }

  void onData(const uint8_t *d, size_t n) {
    if (!_m) return;
    bool finished = false;
    size_t used;

    portENTER_CRITICAL(&_mux);
    AncsParse::Reassembler &re = _m->re;
    used = re.feed(d, n);
    if (re.done() || re.failed()) {
      Result &s = _m->stage;
      s.seq = _armedSeq;
      if (re.failed()) {
        s.kind = K_FAILED;
      } else if (re.command() == AncsParse::Command::GetAppAttributes) {
        s.kind = K_APP;
        memcpy(&s.a, &re.app(), sizeof(s.a));
      } else {
        s.kind = K_NOTIF;
        memcpy(&s.n, &re.notification(), sizeof(s.n));
      }
      re.reset();
      finished = true;
    }
    portEXIT_CRITICAL(&_mux);

    // Bytes past the end of a reply (or a reply nobody armed for, e.g. one
    // that arrives after its timeout) are not ours to parse. Counted, and
    // reported from the main loop.
    if (used < n) _dsDropped = _dsDropped + (uint32_t)(n - used);
    if (finished && xQueueSend(_results, &_m->stage, 0) != pdTRUE) {
      _resultsLost = _resultsLost + 1;
    }
  }

  // ---- main loop: events ----------------------------------------------------
  void drainEvents() {
    AncsParse::Event ev;
    while (xQueueReceive(_events, &ev, 0) == pdTRUE) {
      if (ev.id == AncsParse::EventId::Removed) {
        dropPending(ev.uid);
        if (_busy && _busyKind == K_NOTIF && _busyUid == ev.uid) _busyCancelled = true;
        forgetUidApp(ev.uid);
        const bool had = _store && _store->removeUid(ev.uid);
        if (ANCS_VERBOSE) Serial.printf("[ancs] -%u%s\n", (unsigned)ev.uid, had ? "" : " (not stored)");
      } else if (ev.id == AncsParse::EventId::Added ||
                 ev.id == AncsParse::EventId::Modified) {
        queueUid(ev);
      }
    }
  }

  // Deduped: a Modified for a UID still waiting just refreshes its flags.
  // Full: the OLDEST waiting UID goes. iOS sends the reconnect set oldest
  // first and the store keeps the newest 20, so the old end is the one to lose.
  void queueUid(const AncsParse::Event &ev) {
    for (uint8_t i = 0; i < _pendingCount; i++) {
      Pending &p = _m->pending[i];
      if (p.uid == ev.uid) { p.flags = ev.flags; p.category = ev.category; return; }
    }
    if (_pendingCount == ANCS_PENDING) {
      memmove(&_m->pending[0], &_m->pending[1], (ANCS_PENDING - 1) * sizeof(Pending));
      _pendingCount--;
      _pendingDropped++;
    }
    Pending &p = _m->pending[_pendingCount++];
    p.uid = ev.uid;
    p.flags = ev.flags;
    p.category = ev.category;
    p.retried = false;
  }

  // A bad reply is usually not ours: a late reply to a request that timed out
  // lands on the next one armed, fails its UID check, and would cost that
  // notification for good. So a failed fetch goes to the back once more.
  void retryPending() {
    if (_busyRetried || _pendingCount == ANCS_PENDING) return;
    for (uint8_t i = 0; i < _pendingCount; i++) {
      if (_m->pending[i].uid == _busyUid) return;   // a fresher event queued it
    }
    Pending &p = _m->pending[_pendingCount++];
    p.uid = _busyUid;
    p.flags = _busyFlags;
    p.category = _busyCategory;
    p.retried = true;
  }

  void dropPending(uint32_t uid) {
    for (uint8_t i = 0; i < _pendingCount; i++) {
      if (_m->pending[i].uid != uid) continue;
      memmove(&_m->pending[i], &_m->pending[i + 1],
              (size_t)(_pendingCount - i - 1) * sizeof(Pending));
      _pendingCount--;
      return;
    }
  }

  // Counters bumped by the host task. Only ever read here, compared with what
  // was last reported, so there is a single writer and no reset race.
  void reportDrops() {
    const uint32_t ev = _eventsLost, bad = _badEvents, ds = _dsDropped, res = _resultsLost;
    if (ev != _seenEventsLost) {
      Serial.printf("[ancs] event queue overflow: %u event(s) lost\n", (unsigned)(ev - _seenEventsLost));
      _seenEventsLost = ev;
    }
    if (bad != _seenBadEvents) {
      Serial.printf("[ancs] %u malformed event(s)\n", (unsigned)(bad - _seenBadEvents));
      _seenBadEvents = bad;
    }
    if (ds != _seenDsDropped) {
      Serial.printf("[ancs] %u unexpected data source byte(s) dropped\n", (unsigned)(ds - _seenDsDropped));
      _seenDsDropped = ds;
    }
    if (res != _seenResultsLost) {
      Serial.printf("[ancs] result queue overflow: %u reply(ies) lost\n", (unsigned)(res - _seenResultsLost));
      _seenResultsLost = res;
    }
    if (_pendingDropped) {
      Serial.printf("[ancs] fetch queue full: %u oldest uid(s) skipped\n", (unsigned)_pendingDropped);
      _pendingDropped = 0;
    }
  }

  // ---- main loop: requests --------------------------------------------------
  // Actions have no Data Source reply, so they don't wait for the request
  // slot. The phone usually follows one with a Removed event.
  void sendActions() {
    for (uint8_t i = 0; i < _actionCount; i++) {
      uint8_t buf[8];
      const Action &a = _m->actions[i];
      const size_t len = AncsParse::buildPerformAction(buf, sizeof(buf), a.uid,
                                                       (AncsParse::ActionId)a.action);
      const bool ok = len && _cp->writeValue(buf, len, true);
      Serial.printf("[ancs] action %s on %u%s\n", a.action ? "negative" : "positive",
                    (unsigned)a.uid, ok ? "" : " REJECTED");
    }
    _actionCount = 0;
  }

  // App names first: there are few, and each one resolved makes every later
  // record for that app arrive with its name instead of needing a patch.
  bool issueNext(uint32_t now) {
    for (uint8_t s = 0; s < ANCS_APP_CACHE; s++) {
      if (_m->apps[s].state == A_WANTED) return askApp(s, now);
    }
    if (!_pendingCount) return false;
    const Pending p = _m->pending[0];
    dropPending(p.uid);
    return askNotification(p, now);
  }

  bool askNotification(const Pending &p, uint32_t now) {
    uint8_t buf[32];
    const size_t len = AncsParse::buildGetNotificationAttributes(buf, sizeof(buf), p.uid);
    if (!len) return false;

    arm(K_NOTIF, now);
    _busyUid = p.uid;
    _busyFlags = p.flags;
    _busyCategory = p.category;
    _busyRetried = p.retried;
    portENTER_CRITICAL(&_mux);
    _m->re.expectNotification(p.uid);
    _armedSeq = _busySeq;
    portEXIT_CRITICAL(&_mux);

    // With response: ANCS reports a bad request (typically a UID removed
    // since its event) as an ATT error, which saves waiting out the timeout.
    if (!_cp->writeValue(buf, len, true)) {
      disarm();
      Serial.printf("[ancs] get attributes for %u rejected\n", (unsigned)p.uid);
    }
    return true;
  }

  bool askApp(uint8_t slot, uint32_t now) {
    AppSlot &a = _m->apps[slot];
    uint8_t buf[AncsParse::APP_ID_LEN + 3];
    const size_t len = AncsParse::buildGetAppAttributes(buf, sizeof(buf), a.appId);
    if (!len) { appFailed(slot); return false; }

    arm(K_APP, now);
    _busySlot = slot;
    a.state = A_ASKED;
    portENTER_CRITICAL(&_mux);
    _m->re.expectApp(a.appId);
    _armedSeq = _busySeq;
    portEXIT_CRITICAL(&_mux);

    if (!_cp->writeValue(buf, len, true)) {
      disarm();
      appFailed(slot);
      Serial.printf("[ancs] get app attributes for %s rejected\n", a.appId);
    }
    return true;
  }

  // Main-loop bookkeeping for a new request. The caller then arms the
  // reassembler and publishes _busySeq as _armedSeq in ONE critical section,
  // so the callback never sees a sequence number without its reassembler.
  void arm(Kind kind, uint32_t now) {
    _busy = true;
    _busyKind = kind;
    _busyCancelled = false;
    _busySince = now;
    _busySeq = ++_seq;
  }

  void disarm() {
    portENTER_CRITICAL(&_mux);
    _m->re.reset();
    portEXIT_CRITICAL(&_mux);
    _busy = false;
  }

  void timeout() {
    disarm();
    if (_busyKind == K_APP) {
      Serial.printf("[ancs] app name for %s timed out\n", _m->apps[_busySlot].appId);
      appFailed(_busySlot);
    } else {
      Serial.printf("[ancs] attributes for %u timed out\n", (unsigned)_busyUid);
    }
  }

  // ---- main loop: results ---------------------------------------------------
  void drainResults(uint32_t now) {
    while (xQueueReceive(_results, &_m->rx, 0) == pdTRUE) {
      const Result &r = _m->rx;
      if (!_busy || r.seq != _busySeq) {
        Serial.println("[ancs] late reply ignored");
        continue;
      }
      _busy = false;
      if (r.kind == K_FAILED) {
        if (_busyKind == K_APP) {
          Serial.printf("[ancs] bad app reply for %s\n", _m->apps[_busySlot].appId);
          appFailed(_busySlot);
        } else {
          Serial.printf("[ancs] bad reply for %u%s\n", (unsigned)_busyUid,
                        _busyRetried ? ", giving up" : ", retrying");
          if (!_busyCancelled) retryPending();
        }
      } else if (r.kind == K_APP) {
        onAppName(_busySlot, r.a, now);
      } else if (_busyCancelled) {
        if (ANCS_VERBOSE) Serial.printf("[ancs] %u removed while fetching\n", (unsigned)_busyUid);
      } else {
        onNotification(r.n, now);
      }
    }
  }

  void onNotification(const AncsParse::NotificationAttrs &a, uint32_t now) {
    Notification &n = _m->build;
    memset(&n, 0, sizeof(n));
    n.uid = a.uid;
    n.category = _busyCategory;
    n.flags = _busyFlags;   // ANCS EventFlags == Notifications::F_*, bit for bit
    copyStr(n.title,    a.title,    sizeof(n.title));
    copyStr(n.subtitle, a.subtitle, sizeof(n.subtitle));
    copyStr(n.message,  a.message,  sizeof(n.message));
    copyStr(n.date,     a.date,     sizeof(n.date));
    copyStr(n.posLabel, a.posLabel, sizeof(n.posLabel));
    copyStr(n.negLabel, a.negLabel, sizeof(n.negLabel));
    // The BUNDLE id, never the display name: the name changes once it
    // resolves, and the key has to be the same on every reconnect.
    n.key = Notifications::keyOf(a.appId, a.date, a.title);

    const int slot = appSlot(a.appId);
    const bool named = slot >= 0 && _m->apps[slot].state == A_RESOLVED && _m->apps[slot].name[0];
    copyStr(n.app, named ? _m->apps[slot].name : a.appId, sizeof(n.app));

    const uint32_t id = _store ? _store->upsert(n, now, ringing()) : 0;
    if (id && slot >= 0 && _m->apps[slot].state != A_RESOLVED) rememberUidApp(n.uid, (uint8_t)slot);

    if (ANCS_VERBOSE) {
      Serial.printf("[ancs] +%u %s cat %u fl 0x%02X %s \"%s\" msg %uB -> %s%u\n",
                    (unsigned)n.uid, a.appId, (unsigned)n.category, (unsigned)n.flags,
                    n.date, n.title, (unsigned)strlen(n.message),
                    id ? "#" : "dropped", (unsigned)id);
    }
  }

  // The name is in: patch every stored entry that was waiting for it. Same
  // uid and same key, so upsert() takes its quiet in-place path — no banner,
  // no buzz, read state kept.
  void onAppName(uint8_t slot, const AncsParse::AppAttrs &a, uint32_t now) {
    AppSlot &s = _m->apps[slot];
    if (strcmp(s.appId, a.appId) != 0) {   // reassembler matched a prefix only
      appFailed(slot);
      return;
    }
    copyStr(s.name, a.displayName, sizeof(s.name));
    s.state = A_RESOLVED;
    if (ANCS_VERBOSE) Serial.printf("[ancs] app %s = \"%s\"\n", s.appId, s.name);
    if (!s.name[0]) { dropUidApps(slot); return; }

    for (uint8_t i = 0; i < ANCS_UID_APPS; i++) {
      UidApp &u = _m->uidApps[i];
      if (!u.used || u.slot != slot) continue;
      u.used = false;
      const Notification *e = _store ? _store->findUid(u.uid) : nullptr;
      if (!e) continue;
      _m->build = *e;
      copyStr(_m->build.app, s.name, sizeof(_m->build.app));
      _store->upsert(_m->build, now, ringing());
    }
  }

  // No name to be had: entries keep the bundle id, and we don't ask again.
  void appFailed(uint8_t slot) {
    _m->apps[slot].state = A_RESOLVED;
    _m->apps[slot].name[0] = 0;
    dropUidApps(slot);
  }

  // ---- app-name cache -------------------------------------------------------
  // Finds the slot for a bundle id, creating it (A_WANTED) if new. A full
  // cache recycles a resolved slot, round-robin; slots still waiting for an
  // answer are never taken. -1 if every slot is waiting.
  int appSlot(const char *appId) {
    if (!appId[0]) return -1;
    int empty = -1;
    for (uint8_t i = 0; i < ANCS_APP_CACHE; i++) {
      const AppSlot &s = _m->apps[i];
      if (s.state == A_EMPTY) { if (empty < 0) empty = i; continue; }
      if (strcmp(s.appId, appId) == 0) return i;
    }
    if (empty < 0) {
      for (uint8_t k = 0; k < ANCS_APP_CACHE && empty < 0; k++) {
        const uint8_t i = (uint8_t)((_appEvict + k) % ANCS_APP_CACHE);
        if (_m->apps[i].state == A_RESOLVED) {
          empty = i;
          _appEvict = (uint8_t)((i + 1) % ANCS_APP_CACHE);
        }
      }
      if (empty < 0) return -1;
      dropUidApps((uint8_t)empty);
    }
    AppSlot &s = _m->apps[empty];
    copyStr(s.appId, appId, sizeof(s.appId));
    s.name[0] = 0;
    s.state = A_WANTED;
    return empty;
  }

  void rememberUidApp(uint32_t uid, uint8_t slot) {
    UidApp *free = nullptr;
    for (uint8_t i = 0; i < ANCS_UID_APPS; i++) {
      UidApp &u = _m->uidApps[i];
      if (u.used && u.uid == uid) { u.slot = slot; return; }
      if (!u.used && !free) free = &u;
    }
    // Full: the entry keeps its bundle id. Harmless, and bounded.
    if (free) { free->uid = uid; free->slot = slot; free->used = true; }
  }

  void forgetUidApp(uint32_t uid) {
    for (uint8_t i = 0; i < ANCS_UID_APPS; i++) {
      if (_m->uidApps[i].used && _m->uidApps[i].uid == uid) _m->uidApps[i].used = false;
    }
  }

  void dropUidApps(uint8_t slot) {
    for (uint8_t i = 0; i < ANCS_UID_APPS; i++) {
      if (_m->uidApps[i].slot == slot) _m->uidApps[i].used = false;
    }
  }

  bool ringing() const { return _alarms && _alarms->ringing(); }

  static void copyStr(char *dst, const char *src, size_t cap) {
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
  }

  // ---- state ----------------------------------------------------------------
  Bt            *_bt     = nullptr;
  Notifications *_store  = nullptr;
  Alarms        *_alarms = nullptr;
  Mem           *_m      = nullptr;

  NimBLEClient               *_client = nullptr;
  NimBLERemoteCharacteristic *_ns     = nullptr;
  NimBLERemoteCharacteristic *_cp     = nullptr;
  NimBLERemoteCharacteristic *_ds     = nullptr;

  bool     _ready      = false;
  uint8_t  _attempts   = 0;
  uint32_t _nextTry    = 0;
  uint16_t _connHandle = BLE_HS_CONN_HANDLE_NONE;

  QueueHandle_t _events  = nullptr;
  QueueHandle_t _results = nullptr;
  StaticQueue_t _eventsQ;
  StaticQueue_t _resultsQ;

  // The one request in flight (main loop only).
  bool     _busy          = false;
  Kind     _busyKind      = K_NOTIF;
  bool     _busyCancelled = false;   // Removed arrived while fetching it
  uint32_t _busySince     = 0;
  uint32_t _busySeq       = 0;
  uint32_t _busyUid       = 0;
  uint8_t  _busyFlags     = 0;
  uint8_t  _busyCategory  = 0;
  bool     _busyRetried   = false;   // this fetch is already the retry
  uint8_t  _busySlot      = 0;
  uint32_t _seq           = 0;

  uint8_t _pendingCount   = 0;
  uint8_t _actionCount    = 0;
  uint8_t _appEvict       = 0;
  uint32_t _pendingDropped = 0;

  // Shared with the host task. _armedSeq and the reassembler only under _mux.
  portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
  uint32_t _armedSeq = 0;

  // Bumped by the host task only; see reportDrops().
  volatile uint32_t _eventsLost  = 0;
  volatile uint32_t _badEvents   = 0;
  volatile uint32_t _dsDropped   = 0;
  volatile uint32_t _resultsLost = 0;
  uint32_t _seenEventsLost = 0, _seenBadEvents = 0, _seenDsDropped = 0, _seenResultsLost = 0;
};
