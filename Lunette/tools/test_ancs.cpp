// ---------------------------------------------------------------------------
// test_ancs.cpp — host test for AncsParse.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_ancs tools/test_ancs.cpp && /tmp/test_ancs
//
// Run by tools/preflight.sh. The case that earns this most is the split reply:
// every attribute reply is fed cut at every byte position, and byte by byte,
// and must come out identical to the same reply fed whole. The phone splits
// wherever its MTU runs out, so a reassembler that only works for the splits
// you happened to test on the bench fails on the first long message.
// ---------------------------------------------------------------------------
// Arduino.h defines these as macros, and the firmware includes it before
// AncsParse.h. Defining them here makes a name clash fail on the host too
// (a function named bit() once broke every device build and no host test).
#define bit(b) (1UL << (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#include "../AncsParse.h"
#include <cstdio>
#include <cstring>

using namespace AncsParse;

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

#define CHECK_BYTES(buf, len, expected)                                        \
  do {                                                                         \
    cases++;                                                                    \
    if ((len) != sizeof(expected) ||                                            \
        std::memcmp(buf, expected, sizeof(expected)) != 0) {                    \
      std::printf("  FAIL %s:%d  %s bytes differ (len %zu, expected %zu)\n",    \
                  __FILE__, __LINE__, #buf, (size_t)(len), sizeof(expected));   \
      failures++;                                                               \
    }                                                                           \
  } while (0)

// A Data Source reply under construction, the way the phone would send it.
struct Reply {
  uint8_t b[2048];
  size_t  n = 0;

  Reply &u8(uint8_t v) { b[n++] = v; return *this; }
  Reply &uid(uint32_t v) { writeLe32(b + n, v); n += 4; return *this; }
  Reply &cstr(const char *s) {                  // null-terminated
    size_t l = std::strlen(s);
    std::memcpy(b + n, s, l + 1);
    n += l + 1;
    return *this;
  }
  Reply &attr(uint8_t id, const char *s) { return attr(id, s, std::strlen(s)); }
  Reply &attr(uint8_t id, const char *s, size_t l) {
    b[n++] = id;
    b[n++] = (uint8_t)l;
    b[n++] = (uint8_t)(l >> 8);
    std::memcpy(b + n, s, l);
    n += l;
    return *this;
  }
};

static const uint32_t UID = 0x04030201;

// A realistic Messages notification, attributes in request order.
static Reply messageReply() {
  Reply r;
  r.u8(0).uid(UID)
      .attr(ATTR_APP_IDENTIFIER, "com.apple.MobileSMS")
      .attr(ATTR_TITLE, "Alex")
      .attr(ATTR_SUBTITLE, "")
      .attr(ATTR_MESSAGE, "Running 10 min late, save me a seat")
      .attr(ATTR_DATE, "20260927T081500")
      .attr(ATTR_POSITIVE_LABEL, "")
      .attr(ATTR_NEGATIVE_LABEL, "Clear");
  return r;
}

static bool sameNotif(const NotificationAttrs &a, const NotificationAttrs &b) {
  return a.uid == b.uid && a.messageSize == b.messageSize &&
         !std::strcmp(a.appId, b.appId) && !std::strcmp(a.title, b.title) &&
         !std::strcmp(a.subtitle, b.subtitle) &&
         !std::strcmp(a.message, b.message) && !std::strcmp(a.date, b.date) &&
         !std::strcmp(a.posLabel, b.posLabel) &&
         !std::strcmp(a.negLabel, b.negLabel);
}

// Feeds `r` cut into [0, cut) and [cut, n). Returns false if the result
// differs from `want` or the reply did not finish exactly at its last byte.
static bool splitNotif(const Reply &r, size_t cut, const NotificationAttrs &want) {
  Reassembler a;
  a.expectNotification(UID);
  size_t used = a.feed(r.b, cut);
  if (used != cut || a.done() != (cut == r.n)) return false;
  used = a.feed(r.b + cut, r.n - cut);
  return used == r.n - cut && a.done() && sameNotif(a.notification(), want);
}

int main() {
  // ---- Notification Source events ----------------------------------------
  {
    const uint8_t added[] = {0, FLAG_IMPORTANT | FLAG_NEGATIVE_ACTION, 4, 3,
                             0x78, 0x56, 0x34, 0x12};
    Event e{};
    CHECK(parseEvent(added, sizeof added, e), 1);
    CHECK((int)e.id, (int)EventId::Added);
    CHECK(e.flags, FLAG_IMPORTANT | FLAG_NEGATIVE_ACTION);
    CHECK(e.category, (int)Category::Social);
    CHECK(e.categoryCount, 3);
    CHECK(e.uid, 0x12345678);

    const uint8_t removed[] = {2, 0, 1, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(parseEvent(removed, sizeof removed, e), 1);
    CHECK((int)e.id, (int)EventId::Removed);
    CHECK(e.category, (int)Category::IncomingCall);
    CHECK(e.uid, 0xFFFFFFFFu);                           // full 32 bits, unsigned

    CHECK(parseEvent(added, 7, e), 0);                   // short
    CHECK(parseEvent(added, 0, e), 0);
    const uint8_t nine[9] = {0};
    CHECK(parseEvent(nine, 9, e), 0);                    // long
    CHECK(parseEvent(nullptr, 8, e), 0);
  }

  // ---- Control Point requests --------------------------------------------
  {
    uint8_t out[64];
    size_t n = buildGetNotificationAttributes(out, sizeof out, UID);
    const uint8_t wantNotif[] = {
        0, 0x01, 0x02, 0x03, 0x04,
        ATTR_APP_IDENTIFIER,
        ATTR_TITLE, TITLE_MAX, 0,
        ATTR_SUBTITLE, SUBTITLE_MAX, 0,
        ATTR_MESSAGE, (uint8_t)MESSAGE_MAX, MESSAGE_MAX >> 8,
        ATTR_DATE, ATTR_POSITIVE_LABEL, ATTR_NEGATIVE_LABEL};
    CHECK_BYTES(out, n, wantNotif);
    CHECK(TITLE_MAX, 63);
    CHECK(MESSAGE_MAX, 255);
    // Exact fit works; one byte short fails cleanly.
    CHECK(buildGetNotificationAttributes(out, sizeof wantNotif, UID), sizeof wantNotif);
    CHECK(buildGetNotificationAttributes(out, sizeof wantNotif - 1, UID), 0);
    CHECK(buildGetNotificationAttributes(out, 4, UID), 0);

    // A custom set, including MessageSize (no length parameter).
    n = buildGetNotificationAttributes(out, sizeof out, 7,
                                       attrBit(ATTR_MESSAGE) | attrBit(ATTR_MESSAGE_SIZE));
    const uint8_t wantSize[] = {0, 7, 0, 0, 0, ATTR_MESSAGE, 0xFF, 0x00,
                                ATTR_MESSAGE_SIZE};
    CHECK_BYTES(out, n, wantSize);

    n = buildGetAppAttributes(out, sizeof out, "com.apple.MobileSMS");
    const uint8_t wantApp[] = {1, 'c', 'o', 'm', '.', 'a', 'p', 'p', 'l', 'e',
                               '.', 'M', 'o', 'b', 'i', 'l', 'e', 'S', 'M', 'S',
                               0, APP_ATTR_DISPLAY_NAME};
    CHECK_BYTES(out, n, wantApp);
    CHECK(buildGetAppAttributes(out, sizeof wantApp - 1, "com.apple.MobileSMS"), 0);
    CHECK(buildGetAppAttributes(out, sizeof out, ""), 0);
    CHECK(buildGetAppAttributes(out, sizeof out, nullptr), 0);

    n = buildPerformAction(out, sizeof out, 0xA1B2C3D4, ActionId::Negative);
    const uint8_t wantAct[] = {2, 0xD4, 0xC3, 0xB2, 0xA1, 1};
    CHECK_BYTES(out, n, wantAct);
    n = buildPerformAction(out, sizeof out, 1, ActionId::Positive);
    const uint8_t wantPos[] = {2, 1, 0, 0, 0, 0};
    CHECK_BYTES(out, n, wantPos);
    CHECK(buildPerformAction(out, 5, 1, ActionId::Positive), 0);
  }

  // ---- whole reply --------------------------------------------------------
  const Reply msg = messageReply();
  NotificationAttrs whole{};
  {
    Reassembler a;
    CHECK(a.idle(), 1);
    a.expectNotification(UID);
    CHECK(a.busy(), 1);
    CHECK(a.feed(msg.b, msg.n), msg.n);
    CHECK(a.done(), 1);
    CHECK((int)a.command(), (int)Command::GetNotificationAttributes);
    const NotificationAttrs &n = a.notification();
    CHECK(n.uid, UID);
    CHECK_STR(n.appId, "com.apple.MobileSMS");
    CHECK_STR(n.title, "Alex");
    CHECK_STR(n.subtitle, "");                           // empty attribute
    CHECK_STR(n.message, "Running 10 min late, save me a seat");
    CHECK_STR(n.date, "20260927T081500");
    CHECK_STR(n.posLabel, "");
    CHECK_STR(n.negLabel, "Clear");
    whole = n;
    // Done means done: more bytes are refused, not parsed.
    CHECK(a.feed(msg.b, msg.n), 0);
    CHECK(a.done(), 1);
  }

  // ---- split at every position, and byte by byte --------------------------
  {
    int bad = 0;
    for (size_t cut = 0; cut <= msg.n; cut++)
      if (!splitNotif(msg, cut, whole)) bad++;
    CHECK(bad, 0);

    // Every pair of cuts: three packets, so a split inside the 2-byte length
    // AND one inside the value that follows it both happen in one reply.
    bad = 0;
    for (size_t c1 = 0; c1 <= msg.n; c1++)
      for (size_t c2 = c1; c2 <= msg.n; c2++) {
        Reassembler a;
        a.expectNotification(UID);
        a.feed(msg.b, c1);
        a.feed(msg.b + c1, c2 - c1);
        a.feed(msg.b + c2, msg.n - c2);
        if (!a.done() || !sameNotif(a.notification(), whole)) bad++;
      }
    CHECK(bad, 0);

    Reassembler a;
    a.expectNotification(UID);
    size_t used = 0;
    for (size_t i = 0; i < msg.n; i++) {
      CHECK(a.done(), 0);
      used += a.feed(msg.b + i, 1);
    }
    CHECK(used, msg.n);
    CHECK(a.done(), 1);
    CHECK(sameNotif(a.notification(), whole), 1);

    // Empty packets are harmless.
    a.reset();
    a.expectNotification(UID);
    CHECK(a.feed(msg.b, 0), 0);
    CHECK(a.busy(), 1);
  }

  // ---- attributes in a different order, unknown ids -----------------------
  {
    Reply r;
    r.u8(0).uid(UID)
        .attr(ATTR_DATE, "20260927T081500")
        .attr(0x55, "ignored, not ours")                 // unknown: skipped
        .attr(ATTR_NEGATIVE_LABEL, "Clear")
        .attr(ATTR_TITLE, "Alex")
        .attr(ATTR_MESSAGE, "hi")
        .attr(ATTR_SUBTITLE, "")
        .attr(ATTR_POSITIVE_LABEL, "")
        .attr(ATTR_APP_IDENTIFIER, "com.apple.MobileSMS");
    Reassembler a;
    a.expectNotification(UID);
    CHECK(a.feed(r.b, r.n), r.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.notification().message, "hi");
    CHECK_STR(a.notification().appId, "com.apple.MobileSMS");

    // Not done until the LAST requested attribute is complete.
    a.expectNotification(UID);
    CHECK(a.feed(r.b, r.n - 1), r.n - 1);
    CHECK(a.busy(), 1);
  }

  // ---- oversized values ---------------------------------------------------
  {
    char big[600];
    std::memset(big, 'x', sizeof big);
    Reply r;
    r.u8(0).uid(UID)
        .attr(ATTR_APP_IDENTIFIER, big, 100)
        .attr(ATTR_TITLE, big, 300)                      // phone ignored our cap
        .attr(ATTR_SUBTITLE, big, TITLE_LEN - 1)         // exactly fits
        .attr(ATTR_MESSAGE, big, 600)
        .attr(ATTR_DATE, big, 16)                        // one over
        .attr(ATTR_POSITIVE_LABEL, "OK")
        .attr(ATTR_NEGATIVE_LABEL, big, 40);
    Reassembler a;
    a.expectNotification(UID);
    CHECK(a.feed(r.b, r.n), r.n);                        // every byte consumed
    CHECK(a.done(), 1);
    const NotificationAttrs &n = a.notification();
    CHECK(std::strlen(n.appId), APP_ID_LEN - 1);
    CHECK(std::strlen(n.title), TITLE_LEN - 1);
    CHECK(std::strlen(n.subtitle), SUBTITLE_LEN - 1);
    CHECK(std::strlen(n.message), MESSAGE_LEN - 1);
    CHECK(std::strlen(n.date), DATE_LEN - 1);
    CHECK_STR(n.posLabel, "OK");                         // neighbours intact
    CHECK(std::strlen(n.negLabel), LABEL_LEN - 1);

    // The same, split everywhere.
    int bad = 0;
    NotificationAttrs want = n;
    for (size_t cut = 0; cut <= r.n; cut++)
      if (!splitNotif(r, cut, want)) bad++;
    CHECK(bad, 0);

    // A cut that lands inside a UTF-8 character backs off to its start:
    // 62 x's then a 3-byte "…" would leave one byte of it in a 64-byte field.
    char t[70];
    std::memset(t, 'x', 62);
    std::memcpy(t + 62, "\xE2\x80\xA6yz", 5);
    Reply u;
    u.u8(0).uid(UID).attr(ATTR_TITLE, t, 67);
    a.expectNotification(UID, attrBit(ATTR_TITLE));
    a.feed(u.b, u.n);
    CHECK(a.done(), 1);
    CHECK(std::strlen(a.notification().title), 62);
    // ...but a character that fits whole is kept.
    std::memset(t, 'x', 60);
    std::memcpy(t + 60, "\xE2\x80\xA6yz", 5);
    Reply v;
    v.u8(0).uid(UID).attr(ATTR_TITLE, t, 65);
    a.expectNotification(UID, attrBit(ATTR_TITLE));
    a.feed(v.b, v.n);
    CHECK(std::strlen(a.notification().title), 63);
    CHECK((uint8_t)a.notification().title[62], 0xA6);          // last byte of the ellipsis
  }

  // ---- utf8Prefix ---------------------------------------------------------
  {
    CHECK(utf8Prefix("abc", 3), 3);
    CHECK(utf8Prefix("ab\xC3", 3), 2);                   // lone lead byte
    CHECK(utf8Prefix("ab\xC3\xA9", 4), 4);               // é complete
    CHECK(utf8Prefix("a\xF0\x9F\x98", 4), 1);            // emoji cut after 3
    CHECK(utf8Prefix("a\xF0\x9F\x98\x80", 5), 5);        // emoji complete
    CHECK(utf8Prefix("", 0), 0);
  }

  // ---- MessageSize --------------------------------------------------------
  {
    Reply r;
    r.u8(0).uid(UID).attr(ATTR_MESSAGE_SIZE, "1234");
    Reassembler a;
    a.expectNotification(UID, attrBit(ATTR_MESSAGE_SIZE));
    a.feed(r.b, r.n);
    CHECK(a.done(), 1);
    CHECK(a.notification().messageSize, 1234);
  }

  // ---- back-to-back replies, reset between, extra bytes -------------------
  {
    Reply second;
    second.u8(0).uid(UID + 1)
        .attr(ATTR_APP_IDENTIFIER, "com.apple.mobilemail")
        .attr(ATTR_TITLE, "Invoice")
        .attr(ATTR_SUBTITLE, "Re: September")
        .attr(ATTR_MESSAGE, "Attached.")
        .attr(ATTR_DATE, "20260927T090000")
        .attr(ATTR_POSITIVE_LABEL, "")
        .attr(ATTR_NEGATIVE_LABEL, "Clear");

    // Both replies glued into one buffer: the first stops exactly at its end
    // and reports the rest unconsumed.
    uint8_t both[4096];
    std::memcpy(both, msg.b, msg.n);
    std::memcpy(both + msg.n, second.b, second.n);
    Reassembler a;
    a.expectNotification(UID);
    size_t used = a.feed(both, msg.n + second.n);
    CHECK(used, msg.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.notification().negLabel, "Clear");
    CHECK_STR(a.notification().title, "Alex");

    a.reset();
    CHECK(a.idle(), 1);
    CHECK(a.feed(both + used, 4), 0);                    // idle: consumes nothing
    a.expectNotification(UID + 1);
    CHECK(a.feed(both + used, second.n), second.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.notification().title, "Invoice");
    CHECK_STR(a.notification().subtitle, "Re: September");
    CHECK(a.notification().uid, UID + 1);

    // Fields never leak from the previous reply.
    Reply sparse;
    sparse.u8(0).uid(9).attr(ATTR_TITLE, "only");
    a.reset();
    a.expectNotification(9, attrBit(ATTR_TITLE));
    a.feed(sparse.b, sparse.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.notification().message, "");
    CHECK_STR(a.notification().subtitle, "");

    // Timeout mid-reply: reset, then a fresh reply parses cleanly.
    a.reset();
    a.expectNotification(UID);
    a.feed(msg.b, msg.n / 2);
    CHECK(a.busy(), 1);
    a.reset();
    a.expectNotification(UID);
    CHECK(a.feed(msg.b, msg.n), msg.n);
    CHECK(sameNotif(a.notification(), whole), 1);
  }

  // ---- mismatches ---------------------------------------------------------
  {
    Reassembler a;
    // Wrong command id.
    a.expectNotification(UID);
    Reply app;
    app.u8(1).cstr("com.apple.MobileSMS").attr(APP_ATTR_DISPLAY_NAME, "Messages");
    CHECK(a.feed(app.b, app.n), 0);
    CHECK(a.failed(), 1);
    CHECK(a.feed(msg.b, msg.n), 0);                      // stays failed until reset
    a.reset();
    CHECK(a.idle(), 1);

    // Wrong UID, differing only in the top byte: fails on that byte.
    a.expectNotification(UID ^ 0xFF000000);
    CHECK(a.feed(msg.b, msg.n), 4);
    CHECK(a.failed(), 1);

    // Wrong UID across a split.
    a.reset();
    a.expectNotification(UID + 1);
    CHECK(a.feed(msg.b, 1), 1);
    CHECK(a.busy(), 1);
    CHECK(a.feed(msg.b + 1, msg.n - 1), 0);
    CHECK(a.failed(), 1);

    // App reply for a different bundle id.
    a.reset();
    a.expectApp("com.apple.mobilemail");
    CHECK(a.feed(app.b, app.n), 11);                     // "com.apple.m" matches
    CHECK(a.failed(), 1);

    // Reply's id is a prefix of ours, and ours a prefix of the reply's.
    a.reset();
    a.expectApp("com.apple.MobileSMSX");
    a.feed(app.b, app.n);
    CHECK(a.failed(), 1);
    a.reset();
    a.expectApp("com.apple.Mobile");
    a.feed(app.b, app.n);
    CHECK(a.failed(), 1);
  }

  // ---- app attributes -----------------------------------------------------
  {
    Reply app;
    app.u8(1).cstr("com.apple.MobileSMS").attr(APP_ATTR_DISPLAY_NAME, "Messages");

    Reassembler a;
    a.expectApp("com.apple.MobileSMS");
    CHECK(a.feed(app.b, app.n), app.n);
    CHECK(a.done(), 1);
    CHECK((int)a.command(), (int)Command::GetAppAttributes);
    CHECK_STR(a.app().appId, "com.apple.MobileSMS");
    CHECK_STR(a.app().displayName, "Messages");

    // Split everywhere, including inside the bundle id and on its NUL.
    int bad = 0;
    for (size_t cut = 0; cut <= app.n; cut++) {
      a.reset();
      a.expectApp("com.apple.MobileSMS");
      size_t used = a.feed(app.b, cut);
      used += a.feed(app.b + cut, app.n - cut);
      if (used != app.n || !a.done() ||
          std::strcmp(a.app().displayName, "Messages") != 0)
        bad++;
    }
    CHECK(bad, 0);

    a.reset();
    a.expectApp("com.apple.MobileSMS");
    for (size_t i = 0; i < app.n; i++) a.feed(app.b + i, 1);
    CHECK(a.done(), 1);
    CHECK_STR(a.app().displayName, "Messages");

    // Long display name: truncated, bytes still consumed. Empty name: fine.
    Reply lng;
    lng.u8(1).cstr("com.example.app")
        .attr(APP_ATTR_DISPLAY_NAME, "A Rather Long Application Name Indeed");
    a.reset();
    a.expectApp("com.example.app");
    CHECK(a.feed(lng.b, lng.n), lng.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.app().displayName, "A Rather Long Applicati");
    Reply empty;
    empty.u8(1).cstr("com.example.app").attr(APP_ATTR_DISPLAY_NAME, "");
    a.reset();
    a.expectApp("com.example.app");
    CHECK(a.feed(empty.b, empty.n), empty.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.app().displayName, "");

    // A bundle id longer than our buffer still matches on its prefix, and
    // its tail is consumed rather than read as attributes.
    char id[100];
    std::memset(id, 'q', 99);
    id[99] = 0;
    Reply huge;
    huge.u8(1).cstr(id).attr(APP_ATTR_DISPLAY_NAME, "Q");
    a.reset();
    a.expectApp(id);
    CHECK(std::strlen(a.app().appId), APP_ID_LEN - 1);
    CHECK(a.feed(huge.b, huge.n), huge.n);
    CHECK(a.done(), 1);
    CHECK_STR(a.app().displayName, "Q");
  }

  if (failures) {
    std::printf("%d of %d failed\n", failures, cases);
    return 1;
  }
  std::printf("%d cases pass\n", cases);
  return 0;
}
