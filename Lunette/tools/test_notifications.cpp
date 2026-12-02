// ---------------------------------------------------------------------------
// test_notifications.cpp — host test for Notifications.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_notifications tools/test_notifications.cpp && /tmp/test_notifications
//
// Run by tools/preflight.sh. Covers the store (add/modify/remove, eviction,
// ids that never change meaning, unread, disconnect), the key hash, every
// policy rule, the seen-key ring surviving a "deep sleep", and a batched
// wake's burst collapsing into one alert.
// ---------------------------------------------------------------------------
#include "../Notifications.h"
#include <cstdio>
#include <cstring>

static int failures = 0;
static int cases    = 0;

#define CHECK(expr, expected)                                                  \
  do {                                                                         \
    cases++;                                                                    \
    long long got_ = (long long)(expr);                                         \
    long long want_ = (long long)(expected);                                    \
    if (got_ != want_) {                                                        \
      std::printf("  FAIL %s:%d  %s == %lld, expected %lld\n",                  \
                  __FILE__, __LINE__, #expr, got_, want_);                      \
      failures++;                                                               \
    }                                                                           \
  } while (0)

#define CHECK_STR(expr, expected)                                              \
  do {                                                                         \
    cases++;                                                                    \
    const char *got_ = (expr);                                                  \
    if (std::strcmp(got_, expected) != 0) {                                     \
      std::printf("  FAIL %s:%d  %s == \"%s\", expected \"%s\"\n",              \
                  __FILE__, __LINE__, #expr, got_, expected);                   \
      failures++;                                                               \
    }                                                                           \
  } while (0)

using N = Notifications;

// A notification as the ANCS client would hand it over. Dates count up with
// `n` so a higher n is newer.
static Notification make(uint32_t uid, int n, uint8_t flags = 0,
                         uint8_t cat = N::CAT_SOCIAL, const char *title = nullptr) {
  Notification x;
  std::memset(&x, 0, sizeof(x));
  x.uid = uid;
  x.flags = flags;
  x.category = cat;
  std::snprintf(x.app, sizeof(x.app), "com.example.chat");
  if (title) std::snprintf(x.title, sizeof(x.title), "%s", title);
  else       std::snprintf(x.title, sizeof(x.title), "msg %d", n);
  std::snprintf(x.message, sizeof(x.message), "body %d", n);
  std::snprintf(x.date, sizeof(x.date), "20260927T%06d", 100000 + n);
  x.key = N::keyOf("com.example.chat", x.date, x.title);
  return x;
}

static N::Prefs prefs(bool enabled, bool buzz, bool dnd) {
  N::Prefs p;
  p.enabled = enabled; p.buzz = buzz; p.dnd = dnd;
  return p;
}

// Decision packed as bits, so one CHECK covers all four fields:
// store=8 banner=4 buzz=2 call=1.
static int dec(uint8_t flags, uint8_t cat, bool seen, const N::Prefs &p, bool alarm) {
  N::Decision d = N::decide(flags, cat, seen, p, alarm);
  return (d.store ? 8 : 0) | (d.banner ? 4 : 0) | (d.buzz ? 2 : 0) | (d.call ? 1 : 0);
}

int main() {
  const N::Prefs on = prefs(true, true, false);

  // ---- key hash -----------------------------------------------------------
  {
    const uint32_t k = N::keyOf("com.apple.MobileSMS", "20260927T101500", "Ana");
    CHECK(k, N::keyOf("com.apple.MobileSMS", "20260927T101500", "Ana"));  // stable
    CHECK(N::keyOf("", "", ""), N::keyOf(nullptr, nullptr, nullptr));
    CHECK(k != N::keyOf("com.apple.MobileSMS", "20260927T101501", "Ana"), 1);
    CHECK(k != N::keyOf("com.apple.mobilemail", "20260927T101500", "Ana"), 1);
    CHECK(k != N::keyOf("com.apple.MobileSMS", "20260927T101500", "Ann"), 1);
    // Field boundaries count: ("ab","c") is not ("a","bc").
    CHECK(N::keyOf("ab", "c", "") != N::keyOf("a", "bc", ""), 1);
    // Pinned value: FNV-1a of "\0\0\0" from the standard basis. A change here
    // would make every batched wake re-alert everything once.
    CHECK(N::keyOf("", "", ""), 0x4AB0F7B7u);
  }

  // ---- policy -------------------------------------------------------------
  {
    const N::Prefs off   = prefs(false, true, false);
    const N::Prefs quiet = prefs(true, false, false);
    const N::Prefs dnd   = prefs(true, true, true);
    const uint8_t S = N::CAT_SOCIAL, C = N::CAT_INCOMING_CALL;

    CHECK(dec(0, S, false, on, false), 8 | 4 | 2);            // plain: all
    CHECK(dec(0, S, true,  on, false), 8 | 4 | 2);            // seen only matters if pre-existing
    CHECK(dec(0, C, false, on, false), 8 | 4 | 2 | 1);        // call
    CHECK(dec(0, S, false, off, false), 0);                   // disabled: dropped
    CHECK(dec(N::F_IMPORTANT, C, false, off, false), 0);      // ...whatever it is
    CHECK(dec(N::F_SILENT, S, false, on, false), 8);          // silent: stored only
    CHECK(dec(N::F_SILENT | N::F_IMPORTANT, S, false, on, false), 8);
    // iOS marks everything it re-sends on reconnect silent, so a pre-existing
    // one ignores the flag: new since the last wake alerts, seen stays quiet.
    CHECK(dec(N::F_SILENT | N::F_PRE_EXISTING, S, false, on, false), 8 | 4 | 2);
    CHECK(dec(N::F_SILENT | N::F_PRE_EXISTING, S, true,  on, false), 8);
    CHECK(dec(N::F_SILENT | N::F_PRE_EXISTING, S, false, dnd, false), 8);
    CHECK(dec(N::F_PRE_EXISTING, S, true,  on, false), 8);    // old news
    CHECK(dec(N::F_PRE_EXISTING, S, false, on, false), 8 | 4 | 2);  // unseen: alerts
    CHECK(dec(0, S, false, dnd, false), 8);                   // DND
    CHECK(dec(N::F_IMPORTANT, S, false, dnd, false), 8);      // important does not break DND
    CHECK(dec(0, C, false, dnd, false), 8);                   // nor does a call
    CHECK(dec(0, S, false, quiet, false), 8 | 4);             // buzz off: banner only
    CHECK(dec(0, C, false, quiet, false), 8 | 4 | 1);
    CHECK(dec(0, S, false, on, true), 8 | 4);                 // alarm: banner queued, no buzz
    CHECK(dec(0, C, false, on, true), 8 | 4 | 1);
    CHECK(dec(N::F_IMPORTANT, S, false, on, false), 8 | 4 | 2);
    CHECK(dec(N::F_IMPORTANT, S, false, on, true), 8 | 4);    // never over an alarm
    // Flags are ANCS EventFlags verbatim.
    CHECK(N::F_SILENT, 1); CHECK(N::F_IMPORTANT, 2); CHECK(N::F_PRE_EXISTING, 4);
    CHECK(N::F_POSITIVE, 8); CHECK(N::F_NEGATIVE, 16);
  }

  // ---- add / modify / remove ----------------------------------------------
  {
    N s;
    CHECK(s.ready(), 0);
    CHECK(s.upsert(make(1, 1), 0, false), 0);                 // before begin: no-op
    CHECK(s.begin(), 1);
    CHECK(s.ready(), 1);
    CHECK(s.count(), 0);
    CHECK(s.at(0) == nullptr, 1);

    const uint32_t g0 = s.generation();
    const uint32_t a = s.upsert(make(100, 1), 0, false);
    const uint32_t b = s.upsert(make(101, 2), 0, false);
    CHECK(a, 1);
    CHECK(b, 2);
    CHECK(s.count(), 2);
    CHECK(s.unread(), 2);
    CHECK(s.generation() != g0, 1);
    CHECK(s.at(0)->id, b);                                    // newest first
    CHECK(s.at(1)->id, a);
    CHECK(s.at(2) == nullptr, 1);
    CHECK_STR(s.get(a)->title, "msg 1");
    CHECK(s.findUid(101)->id, b);
    CHECK(s.get(0) == nullptr, 1);
    CHECK(s.get(99) == nullptr, 1);

    // Modified, same key: quiet in-place update, read state and id kept.
    CHECK(s.markRead(a), 1);
    CHECK(s.unread(), 1);
    N::Alert al;
    CHECK(s.takeAlert(al, 0), 1);                             // drain the arrivals
    Notification m = make(100, 1);
    std::snprintf(m.message, sizeof(m.message), "edited");
    m.read = false;                                           // ignored
    uint32_t g1 = s.generation();
    CHECK(s.upsert(m, 0, false), a);
    CHECK(s.count(), 2);
    CHECK_STR(s.get(a)->message, "edited");
    CHECK(s.get(a)->read, 1);
    CHECK(s.generation() != g1, 1);
    CHECK(s.alertPending(), 0);

    // Modified, new key (newer date): new content — unread, re-placed, alerts.
    Notification m2 = make(100, 5);
    CHECK(s.upsert(m2, 0, false), a);
    CHECK(s.count(), 2);
    CHECK(s.get(a)->read, 0);
    CHECK(s.at(0)->id, a);
    CHECK(s.alertPending(), 1);
    CHECK(s.takeAlert(al, 0), 1);
    CHECK(al.id, a);

    // Strings longer than the field are cut and terminated.
    Notification lng = make(102, 6);
    std::memset(lng.title, 'x', sizeof(lng.title));           // no NUL at all
    uint32_t c = s.upsert(lng, 0, false);
    CHECK(std::strlen(s.get(c)->title), sizeof(lng.title) - 1);

    // Removed.
    CHECK(s.removeUid(101), 1);
    CHECK(s.removeUid(101), 0);
    CHECK(s.get(b) == nullptr, 1);
    CHECK(s.count(), 2);

    // markRead / markAllRead.
    CHECK(s.markRead(b), 0);                                  // gone
    CHECK(s.unread(), 2);
    uint32_t g2 = s.generation();
    s.markAllRead();
    CHECK(s.unread(), 0);
    CHECK(s.generation() != g2, 1);
    g2 = s.generation();
    s.markAllRead();                                          // nothing to do
    CHECK(s.generation(), g2);
    CHECK(s.markRead(a), 1);                                  // already read
    CHECK(s.generation(), g2);
  }

  // ---- eviction, ids ------------------------------------------------------
  {
    N s;
    s.begin();
    uint32_t ids[N::MAX_NOTIFICATIONS + 3];
    for (int i = 0; i < N::MAX_NOTIFICATIONS; i++) ids[i] = s.upsert(make(200 + i, 10 + i), 0, false);
    CHECK(s.count(), N::MAX_NOTIFICATIONS);
    // Full: the oldest (by date) goes.
    ids[20] = s.upsert(make(300, 50), 0, false);
    CHECK(s.count(), N::MAX_NOTIFICATIONS);
    CHECK(s.get(ids[0]) == nullptr, 1);
    CHECK(s.get(ids[1]) != nullptr, 1);
    CHECK(s.at(0)->id, ids[20]);
    CHECK(s.at(N::MAX_NOTIFICATIONS - 1)->id, ids[1]);
    ids[21] = s.upsert(make(301, 51), 0, false);
    CHECK(s.get(ids[1]) == nullptr, 1);
    // Older than everything kept: not stored, but seen.
    Notification old = make(302, 0);
    CHECK(s.upsert(old, 0, false), 0);
    CHECK(s.seen(old.key), 1);
    CHECK(s.findUid(302) == nullptr, 1);
    // An older one that still fits goes in its date place, evicting the oldest.
    ids[22] = s.upsert(make(303, 13), 0, false);
    CHECK(ids[22] != 0, 1);
    CHECK(s.get(ids[2]) == nullptr, 1);                       // date 12 was oldest
    CHECK(s.at(N::MAX_NOTIFICATIONS - 1)->id, ids[3]);        // date 13 (arrived first)
    CHECK(s.at(N::MAX_NOTIFICATIONS - 2)->id, ids[22]);       // equal date: newer arrival first
    // Every id distinct, increasing, never 0.
    for (int i = 1; i < N::MAX_NOTIFICATIONS + 3; i++) CHECK(ids[i] > ids[i - 1], 1);
    // Newest-first holds across the whole table.
    for (uint8_t i = 1; i < s.count(); i++) CHECK(std::strcmp(s.at(i - 1)->date, s.at(i)->date) >= 0, 1);
  }

  // A burst that arrives newest-first must keep the newest, not the last in.
  {
    N s;
    s.begin();
    for (int i = 30; i > 0; i--) s.upsert(make(400 + i, i, N::F_PRE_EXISTING), 0, false);
    CHECK(s.count(), N::MAX_NOTIFICATIONS);
    CHECK_STR(s.at(0)->title, "msg 30");
    CHECK_STR(s.at(N::MAX_NOTIFICATIONS - 1)->title, "msg 11");
  }

  // ---- disconnect ---------------------------------------------------------
  {
    N s;
    s.begin();
    const uint32_t a = s.upsert(make(1, 1), 0, false);
    s.upsert(make(2, 2), 0, false);
    CHECK(s.alertPending(), 1);
    const uint32_t g = s.generation();
    s.clearConnection();
    CHECK(s.count(), 0);
    CHECK(s.unread(), 0);
    CHECK(s.get(a) == nullptr, 1);
    CHECK(s.findUid(1) == nullptr, 1);
    CHECK(s.alertPending(), 0);
    CHECK(s.generation() != g, 1);
    // The same uid on the next connection is a different notification with
    // a new id; the old id never comes back.
    const uint32_t a2 = s.upsert(make(1, 3), 0, false);
    CHECK(a2 > a, 1);
    CHECK(a2 != a, 1);
    CHECK(s.get(a) == nullptr, 1);
    CHECK(s.count(), 1);
  }

  // ---- policy through the store -------------------------------------------
  {
    N s;
    s.begin();
    N::Alert al;
    // Disabled: nothing stored.
    s.setPrefs(prefs(false, true, false));
    CHECK(s.upsert(make(1, 1), 0, false), 0);
    CHECK(s.count(), 0);
    CHECK(s.prefs().enabled, 0);
    s.setPrefs(on);
    // Silent: stored, unread, no alert.
    uint32_t id = s.upsert(make(2, 2, N::F_SILENT), 0, false);
    CHECK(id != 0, 1);
    CHECK(s.get(id)->read, 0);
    CHECK(s.alertPending(), 0);
    // DND: stored, no alert.
    s.setPrefs(prefs(true, true, true));
    s.upsert(make(3, 3, N::F_IMPORTANT), 0, false);
    CHECK(s.count(), 2);
    CHECK(s.alertPending(), 0);
    s.setPrefs(on);
    // Alarm ringing: alert queued without buzz.
    id = s.upsert(make(4, 4), 0, true);
    CHECK(s.takeAlert(al, 0), 1);
    CHECK(al.id, id);
    CHECK(al.buzz, 0);
    CHECK(al.count, 1);
    CHECK(al.summary(), 0);
    CHECK(s.takeAlert(al, 0), 0);                             // taken once
    // Pre-existing and already seen: no alert, but still unread — alerting is
    // not reading. Only markRead survives a reconnect as read.
    Notification again = make(40, 4);                         // same key as uid 4
    s.clearConnection();
    id = s.upsert(again, 0, false);
    CHECK(s.alertPending(), 1);                               // not pre-existing: alerts
    s.takeAlert(al, 0);
    s.clearConnection();
    again.flags = N::F_PRE_EXISTING;
    id = s.upsert(again, 0, false);
    CHECK(id != 0, 1);
    CHECK(s.get(id)->read, 0);
    CHECK(s.alertPending(), 0);
    CHECK(s.markRead(id), 1);
    s.clearConnection();
    id = s.upsert(again, 0, false);
    CHECK(s.get(id)->read, 1);                                // read survives
    CHECK(s.unread(), 0);
    CHECK(s.alertPending(), 0);
    // Pre-existing, never seen: alerts, unread.
    id = s.upsert(make(41, 41, N::F_PRE_EXISTING), 1000, false);
    CHECK(s.get(id)->read, 0);
    CHECK(s.alertPending(), 1);
  }

  // ---- calls --------------------------------------------------------------
  {
    N s;
    s.begin();
    N::Alert al;
    const uint32_t m = s.upsert(make(1, 1), 0, false);
    const uint32_t c = s.upsert(make(2, 2, N::F_POSITIVE | N::F_NEGATIVE,
                                     N::CAT_INCOMING_CALL, "Mum"), 0, false);
    (void)m;
    // A call replaces the waiting alert rather than folding into it...
    s.upsert(make(3, 3), 0, false);                           // ...and nothing folds into a call
    CHECK(s.takeAlert(al, 0), 1);
    CHECK(al.id, c);
    CHECK(al.call, 1);
    CHECK(al.count, 1);
    CHECK(al.buzz, 1);
    CHECK((int)(s.get(c)->flags & N::F_POSITIVE), N::F_POSITIVE);
    // The call ends before the banner is taken: the alert goes with it.
    const uint32_t c2 = s.upsert(make(4, 4, 0, N::CAT_INCOMING_CALL), 0, false);
    CHECK(s.alertPending(), 1);
    CHECK(s.removeUid(4), 1);
    CHECK(s.alertPending(), 0);
    CHECK(s.get(c2) == nullptr, 1);
  }

  // ---- live alerts fold while waiting -------------------------------------
  {
    N s;
    s.begin();
    N::Alert al;
    s.upsert(make(1, 1), 0, true);                            // during an alarm: no buzz
    const uint32_t b = s.upsert(make(2, 2), 10, false);       // after it: buzz
    CHECK(s.takeAlert(al, 10), 1);                            // live: no settle wait
    CHECK(al.count, 2);
    CHECK(al.summary(), 1);
    CHECK(al.id, b);
    CHECK(al.buzz, 1);
    // Removing a summary's target re-points it; removing the last clears it.
    s.upsert(make(3, 3), 0, false);
    const uint32_t d = s.upsert(make(4, 4), 0, false);
    (void)d;
    CHECK(s.removeUid(4), 1);
    CHECK(s.alertPending(), 1);
    CHECK(s.takeAlert(al, 0), 1);
    CHECK(al.count, 1);
    CHECK(al.id, s.at(0)->id);
  }

  // ---- batched wake: burst collapses to one alert --------------------------
  {
    N::SeenKeys rtc, rtcRead;                                 // "RTC memory"
    std::memset(&rtc, 0, sizeof(rtc));
    std::memset(&rtcRead, 0, sizeof(rtcRead));
    N::Alert al;

    // Before sleep: two notifications seen live.
    {
      N s;
      s.begin(&rtc, &rtcRead);
      s.upsert(make(1, 1), 0, false);
      const uint32_t two = s.upsert(make(2, 2), 0, false);
      CHECK(s.takeAlert(al, 0), 1);
      s.markRead(two);                                        // only this one opened
    }
    // Deep sleep, wake, reconnect: iOS re-sends both as pre-existing, plus
    // three that arrived while asleep. Fetches trickle in 300 ms apart.
    {
      N s;                                                    // fresh boot
      s.begin(&rtc, &rtcRead);
      uint32_t t = 5000;
      s.upsert(make(11, 1, N::F_PRE_EXISTING), t, false);  t += 300;
      CHECK(s.alertPending(), 0);                             // seen: quiet
      uint32_t last = 0;
      for (int i = 3; i <= 5; i++) {
        last = s.upsert(make(10 + i, i, N::F_PRE_EXISTING), t, false);
        CHECK(s.takeAlert(al, t), 0);                         // burst still arriving
        t += 300;
      }
      s.upsert(make(12, 2, N::F_PRE_EXISTING), t, false);     // seen, mid-burst
      CHECK(s.takeAlert(al, t + N::BURST_SETTLE_MS - 1), 0);
      CHECK(s.takeAlert(al, t + N::BURST_SETTLE_MS), 1);      // settled: one alert
      CHECK(al.count, 3);
      CHECK(al.summary(), 1);
      CHECK(al.buzz, 1);
      CHECK(al.call, 0);
      CHECK(al.id, last);
      CHECK(s.takeAlert(al, t + 10000), 0);                   // and only one
      CHECK(s.count(), 5);
      CHECK(s.unread(), 4);                                   // only the opened one is read
    }
    // A burst that never goes quiet is still cut off at BURST_MAX_MS.
    {
      N s;
      s.begin(&rtc);
      uint32_t t = 0;
      bool got = false;
      for (int i = 0; i < 40 && !got; i++) {
        s.upsert(make(100 + i, 100 + i, N::F_PRE_EXISTING), t, false);
        got = s.takeAlert(al, t);
        t += 1000;
      }
      CHECK(got, 1);
      CHECK(al.count, N::BURST_MAX_MS / 1000 + 1);
    }
    // A live notification during a burst joins it.
    {
      N s;
      s.begin(&rtc);
      s.upsert(make(500, 500, N::F_PRE_EXISTING), 0, false);
      s.upsert(make(501, 501), 100, false);
      CHECK(s.takeAlert(al, 200), 0);
      CHECK(s.takeAlert(al, 100 + N::BURST_SETTLE_MS), 1);
      CHECK(al.count, 2);
    }
  }

  // ---- seen-key ring ------------------------------------------------------
  {
    N::SeenKeys mem;
    std::memset(&mem, 0xA5, sizeof(mem));                     // cold-boot garbage
    N::SeenRing r;
    CHECK(r.valid(), 0);
    CHECK(r.contains(1), 0);
    r.add(1);                                                 // unattached: ignored
    r.attach(&mem);
    CHECK(r.valid(), 1);
    CHECK(mem.magic, N::SEEN_MAGIC);
    CHECK(r.count(), 0);
    CHECK(r.contains(0xA5A5A5A5u), 0);                        // garbage was not adopted

    for (uint32_t k = 1; k <= N::SEEN_KEYS; k++) r.add(k);
    CHECK(r.count(), N::SEEN_KEYS);
    CHECK(r.contains(1), 1);
    // Wrap: the oldest go first.
    for (uint32_t k = N::SEEN_KEYS + 1; k <= N::SEEN_KEYS + 5; k++) r.add(k);
    CHECK(r.count(), N::SEEN_KEYS);
    CHECK(r.contains(1), 0);
    CHECK(r.contains(5), 0);
    CHECK(r.contains(6), 1);
    CHECK(r.contains(N::SEEN_KEYS + 5), 1);
    // Re-seeing a key refreshes it instead of duplicating it.
    r.add(6);
    CHECK(r.count(), N::SEEN_KEYS);
    r.add(1000);
    CHECK(r.contains(6), 1);                                  // survived: it was refreshed
    CHECK(r.contains(7), 0);                                  // the next oldest went

    // Surviving a "deep sleep": a new ring over the same memory keeps it.
    N::SeenRing r2;
    r2.attach(&mem);
    CHECK(r2.count(), N::SEEN_KEYS);
    CHECK(r2.contains(1000), 1);

    // A bad count or a different-size build's magic is rejected.
    mem.count = N::SEEN_KEYS + 1;
    N::SeenRing r3;
    r3.attach(&mem);
    CHECK(r3.count(), 0);
    CHECK(r3.contains(1000), 0);
    mem.magic = N::SEEN_MAGIC - 1;
    r3.attach(&mem);
    CHECK(mem.magic, N::SEEN_MAGIC);
    CHECK(r3.count(), 0);
    r3.reset();
    CHECK(r3.count(), 0);
  }

  if (failures) {
    std::printf("%d of %d failed\n", failures, cases);
    return 1;
  }
  std::printf("%d cases pass\n", cases);
  return 0;
}
