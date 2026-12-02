#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---------------------------------------------------------------------------
// AncsParse — the byte-level half of the Apple Notification Center Service.
//
// Arduino-free on purpose, the same way AlarmSchedule.h is:
// tools/test_ancs.cpp builds this with a plain host compiler. Ancs.h owns the
// BLE side (discovery, subscribe, the Control Point write); everything that
// decides what those bytes MEAN lives here, because that is the part that
// looks right on the bench and breaks on a long message from a real phone.
//
// THREE CHARACTERISTICS, THREE JOBS.
//   Notification Source  8-byte events: something was added, changed, removed.
//                        parseEvent().
//   Control Point        our requests: "send me the attributes of UID n",
//                        "what is this app called", "press Dismiss".
//                        buildGetNotificationAttributes() and friends.
//   Data Source          the replies to those requests. Reassembler.
//
// THE HARD PART is Data Source. A reply is one logical message, but the phone
// sends it as however many notifications the MTU needs, and it splits wherever
// the MTU runs out — in the middle of a value, of a 2-byte length, or of the
// null-terminated bundle id in an app reply. Nothing in the reply says how
// long it is either: it is simply finished once every attribute we asked for
// has arrived. So the Reassembler is a byte-at-a-time state machine that is
// told what to expect when the request goes out, and never assumes a packet
// boundary means anything.
//
// All integers on the wire are little-endian. Strings are UTF-8, not
// terminated, preceded by a 2-byte length (except the bundle id in an app
// reply, which is null-terminated). Output fields are always NUL-terminated;
// oversized values are truncated to fit (at a UTF-8 boundary) and the rest of
// their bytes are still consumed.
// ---------------------------------------------------------------------------
namespace AncsParse {

  // ---- protocol constants (Apple ANCS reference) ------------------------
  enum class EventId : uint8_t { Added = 0, Modified = 1, Removed = 2 };

  static const uint8_t FLAG_SILENT          = 1 << 0;
  static const uint8_t FLAG_IMPORTANT       = 1 << 1;
  static const uint8_t FLAG_PRE_EXISTING    = 1 << 2;
  static const uint8_t FLAG_POSITIVE_ACTION = 1 << 3;
  static const uint8_t FLAG_NEGATIVE_ACTION = 1 << 4;

  enum class Category : uint8_t {
    Other = 0, IncomingCall = 1, MissedCall = 2, Voicemail = 3, Social = 4,
    Schedule = 5, Email = 6, News = 7, HealthAndFitness = 8,
    BusinessAndFinance = 9, Location = 10, Entertainment = 11
  };

  enum class Command : uint8_t {
    GetNotificationAttributes = 0, GetAppAttributes = 1,
    PerformNotificationAction = 2
  };

  enum class ActionId : uint8_t { Positive = 0, Negative = 1 };

  // NotificationAttributeID. Title, Subtitle and Message take a max-length
  // parameter in the request; the others must not have one.
  static const uint8_t ATTR_APP_IDENTIFIER = 0;
  static const uint8_t ATTR_TITLE          = 1;
  static const uint8_t ATTR_SUBTITLE       = 2;
  static const uint8_t ATTR_MESSAGE        = 3;
  static const uint8_t ATTR_MESSAGE_SIZE   = 4;
  static const uint8_t ATTR_DATE           = 5;
  static const uint8_t ATTR_POSITIVE_LABEL = 6;
  static const uint8_t ATTR_NEGATIVE_LABEL = 7;

  // AppAttributeID. DisplayName is the only one there is.
  static const uint8_t APP_ATTR_DISPLAY_NAME = 0;

  // Attribute sets are bitmasks: bit n = attribute id n. Eight ids, one byte.
  inline uint8_t attrBit(uint8_t attr) { return (uint8_t)(1u << attr); }

  // What the watch asks for. Everything except MessageSize, which only
  // matters to something that would fetch the message in pieces.
  static const uint8_t ATTRS_DEFAULT =
      (1 << ATTR_APP_IDENTIFIER) | (1 << ATTR_TITLE) | (1 << ATTR_SUBTITLE) |
      (1 << ATTR_MESSAGE) | (1 << ATTR_DATE) | (1 << ATTR_POSITIVE_LABEL) |
      (1 << ATTR_NEGATIVE_LABEL);

  // Field sizes, matching the Notification store. Each includes the NUL.
  static const size_t APP_ID_LEN       = 64;   // bundle id, e.g. com.apple.MobileSMS
  static const size_t DISPLAY_NAME_LEN = 24;
  static const size_t TITLE_LEN        = 64;
  static const size_t SUBTITLE_LEN     = 64;
  static const size_t MESSAGE_LEN      = 256;
  static const size_t DATE_LEN         = 16;   // "yyyyMMdd'T'HHmmSS" is 15
  static const size_t LABEL_LEN        = 16;

  // The max length we request is one short of the field, so the PHONE does
  // the truncating — it cuts on a character and adds an ellipsis. Local
  // truncation below is only the safety net for a phone that ignores it.
  static const uint16_t TITLE_MAX    = TITLE_LEN - 1;
  static const uint16_t SUBTITLE_MAX = SUBTITLE_LEN - 1;
  static const uint16_t MESSAGE_MAX  = MESSAGE_LEN - 1;

  inline uint32_t readLe32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
  }

  inline void writeLe32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
  }

  // Length of the longest prefix of s[0..n) that does not end inside a
  // multi-byte UTF-8 sequence. Used after a byte-count truncation, so a cut
  // emoji never reaches the font renderer as a stray lead byte.
  inline size_t utf8Prefix(const char *s, size_t n) {
    size_t i = n, cont = 0;
    while (i > 0 && cont < 3 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) { i--; cont++; }
    if (i == 0) return n;                        // not UTF-8 we understand
    const uint8_t lead = (uint8_t)s[i - 1];
    size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    if (need == 1) return n;                     // ASCII (or stray bytes)
    return (cont + 1 < need) ? i - 1 : n;
  }

  // ---- Notification Source ----------------------------------------------
  struct Event {
    EventId  id;
    uint8_t  flags;          // FLAG_*
    uint8_t  category;       // Category, kept raw: iOS may add new ones
    uint8_t  categoryCount;  // how many active notifications in that category
    uint32_t uid;            // valid for this connection only
  };

  // Always exactly 8 bytes. Anything else is not an event we understand.
  inline bool parseEvent(const uint8_t *d, size_t n, Event &out) {
    if (!d || n != 8) return false;
    out.id            = (EventId)d[0];
    out.flags         = d[1];
    out.category      = d[2];
    out.categoryCount = d[3];
    out.uid           = readLe32(d + 4);
    return true;
  }

  // ---- Control Point requests -------------------------------------------
  // Each writes into `out` and returns the length, or 0 if `cap` is too small
  // (nothing useful is left in `out` then).

  // [0][UID x4][attr id [max len x2]]... in ascending attribute order.
  inline size_t buildGetNotificationAttributes(uint8_t *out, size_t cap,
                                               uint32_t uid,
                                               uint8_t attrs = ATTRS_DEFAULT) {
    size_t w = 0;
    if (cap < 5) return 0;
    out[w++] = (uint8_t)Command::GetNotificationAttributes;
    writeLe32(out + w, uid);
    w += 4;
    for (uint8_t a = 0; a < 8; a++) {
      if (!(attrs & attrBit(a))) continue;
      uint16_t max = a == ATTR_TITLE ? TITLE_MAX
                   : a == ATTR_SUBTITLE ? SUBTITLE_MAX
                   : a == ATTR_MESSAGE ? MESSAGE_MAX : 0;
      size_t need = max ? 3 : 1;
      if (w + need > cap) return 0;
      out[w++] = a;
      if (max) {
        out[w++] = (uint8_t)max;
        out[w++] = (uint8_t)(max >> 8);
      }
    }
    return w;
  }

  // [1][bundle id][0][DisplayName]. DisplayName takes no max length.
  inline size_t buildGetAppAttributes(uint8_t *out, size_t cap,
                                      const char *bundleId) {
    if (!bundleId) return 0;
    const size_t len = strlen(bundleId);
    if (len == 0 || cap < len + 3) return 0;
    out[0] = (uint8_t)Command::GetAppAttributes;
    memcpy(out + 1, bundleId, len);
    out[1 + len] = 0;
    out[2 + len] = APP_ATTR_DISPLAY_NAME;
    return len + 3;
  }

  // [2][UID x4][ActionID]. Only valid when the event carried the matching
  // FLAG_POSITIVE_ACTION / FLAG_NEGATIVE_ACTION.
  inline size_t buildPerformAction(uint8_t *out, size_t cap, uint32_t uid,
                                   ActionId action) {
    if (cap < 6) return 0;
    out[0] = (uint8_t)Command::PerformNotificationAction;
    writeLe32(out + 1, uid);
    out[5] = (uint8_t)action;
    return 6;
  }

  // ---- Data Source replies ----------------------------------------------
  struct NotificationAttrs {
    uint32_t uid;
    uint16_t messageSize;             // only if ATTR_MESSAGE_SIZE was asked for
    char appId[APP_ID_LEN];
    char title[TITLE_LEN];
    char subtitle[SUBTITLE_LEN];
    char message[MESSAGE_LEN];
    char date[DATE_LEN];
    char posLabel[LABEL_LEN];
    char negLabel[LABEL_LEN];
  };

  struct AppAttrs {
    char appId[APP_ID_LEN];
    char displayName[DISPLAY_NAME_LEN];
  };

  // Reassembles ONE reply at a time — the client keeps one request in flight,
  // so there is never a second one to interleave with.
  //
  //   r.expectNotification(uid);         // just before the Control Point write
  //   used = r.feed(data, len);          // from every Data Source notification
  //   if (r.done())   -> r.notification() is complete; copy it out, reset()
  //   if (r.failed()) -> not the reply we asked for; reset()
  //
  // feed() returns how many bytes it consumed. Fewer than `n` means the reply
  // finished (or failed) part-way through the packet: the rest belongs to
  // something else and is NOT parsed, so it can never corrupt the next reply.
  // Fed while idle (a late reply after a timeout), it consumes nothing.
  //
  // reset() is the whole recovery story: the ~2 s timeout, a disconnect, an
  // error, or simply "done, next". No allocation; the object is ~600 bytes.
  class Reassembler {
  public:
    enum class State : uint8_t { Idle, Busy, Done, Error };

    void reset() {
      _state = State::Idle;
      _phase = Phase::Command;
      _pos = 0;
    }

    void expectNotification(uint32_t uid, uint8_t attrs = ATTRS_DEFAULT) {
      begin(Command::GetNotificationAttributes, attrs);
      _uid = uid;
      memset(&_notif, 0, sizeof _notif);
      _notif.uid = uid;
    }

    void expectApp(const char *bundleId) {
      begin(Command::GetAppAttributes, attrBit(APP_ATTR_DISPLAY_NAME));
      memset(&_app, 0, sizeof _app);
      copyStr(_app.appId, sizeof _app.appId, bundleId);
      _expectIdLen = strlen(_app.appId);
    }

    size_t feed(const uint8_t *d, size_t n) {
      size_t i = 0;
      while (i < n && _state == State::Busy) {
        if (!step(d[i])) { _state = State::Error; break; }
        i++;
      }
      return i;
    }

    State state()  const { return _state; }
    bool  idle()   const { return _state == State::Idle; }
    bool  busy()   const { return _state == State::Busy; }
    bool  done()   const { return _state == State::Done; }
    bool  failed() const { return _state == State::Error; }

    // Which kind of reply this is/was — decides which accessor is valid.
    Command command() const { return _cmd; }

    const NotificationAttrs &notification() const { return _notif; }
    const AppAttrs          &app()          const { return _app; }

  private:
    enum class Phase : uint8_t { Command, Uid, AppId, AttrId, LenLo, LenHi, Value };

    void begin(Command c, uint8_t attrs) {
      _cmd = c;
      _want = attrs;
      _got = 0;
      _state = State::Busy;
      _phase = Phase::Command;
      _pos = 0;
    }

    // One byte. False means "this is not the reply we are waiting for".
    bool step(uint8_t b) {
      switch (_phase) {
        case Phase::Command:
          if (b != (uint8_t)_cmd) return false;
          _pos = 0;
          _phase = _cmd == Command::GetAppAttributes ? Phase::AppId : Phase::Uid;
          return true;

        case Phase::Uid:
          if (b != (uint8_t)(_uid >> (8 * _pos))) return false;
          if (++_pos == 4) headerDone();
          return true;

        // The reply echoes our bundle id, null-terminated. Compare as it
        // streams in; a longer id than our buffer compares only its prefix.
        case Phase::AppId:
          if (b == 0) {
            if (_pos != _expectIdLen && _pos < APP_ID_LEN - 1) return false;
            headerDone();
            return true;
          }
          if (_pos < APP_ID_LEN - 1 &&
              (_pos >= _expectIdLen || b != (uint8_t)_app.appId[_pos]))
            return false;
          if (_pos < APP_ID_LEN - 1) _pos++;
          return true;

        case Phase::AttrId:
          _attr = b;
          _phase = Phase::LenLo;
          return true;

        case Phase::LenLo:
          _len = b;
          _phase = Phase::LenHi;
          return true;

        case Phase::LenHi:
          _len |= (uint16_t)b << 8;
          _pos = 0;
          target(_dst, _cap);
          if (_dst) _dst[0] = 0;
          if (_len == 0) attrDone();
          else _phase = Phase::Value;
          return true;

        case Phase::Value:
          // Always NUL-terminated, even mid-value: whatever is in the field
          // at any moment is a valid (if partial) string.
          if (_dst && (size_t)_pos + 1 < _cap) {
            _dst[_pos] = (char)b;
            _dst[_pos + 1] = 0;
          }
          if (++_pos == _len) attrDone();
          return true;
      }
      return false;
    }

    void headerDone() {
      _phase = Phase::AttrId;
      if ((_got & _want) == _want) _state = State::Done;
    }

    void attrDone() {
      if (_dst && _len >= _cap) {
        size_t kept = utf8Prefix(_dst, _cap - 1);
        _dst[kept] = 0;
      }
      if (_cmd == Command::GetNotificationAttributes &&
          _attr == ATTR_MESSAGE_SIZE) {
        uint32_t v = 0;
        for (const char *p = _scratch; *p >= '0' && *p <= '9'; p++)
          v = v * 10 + (uint32_t)(*p - '0');
        _notif.messageSize = v > 0xFFFF ? 0xFFFF : (uint16_t)v;
      }
      if (_attr < 8) _got |= attrBit(_attr);
      _phase = Phase::AttrId;
      if ((_got & _want) == _want) _state = State::Done;
    }

    // Where the current attribute's value goes. Unknown ids get no target:
    // their bytes are counted and dropped.
    void target(char *&dst, size_t &cap) {
      dst = nullptr;
      cap = 0;
      if (_cmd == Command::GetAppAttributes) {
        if (_attr == APP_ATTR_DISPLAY_NAME) {
          dst = _app.displayName; cap = sizeof _app.displayName;
        }
        return;
      }
      switch (_attr) {
        case ATTR_APP_IDENTIFIER: dst = _notif.appId;    cap = sizeof _notif.appId;    break;
        case ATTR_TITLE:          dst = _notif.title;    cap = sizeof _notif.title;    break;
        case ATTR_SUBTITLE:       dst = _notif.subtitle; cap = sizeof _notif.subtitle; break;
        case ATTR_MESSAGE:        dst = _notif.message;  cap = sizeof _notif.message;  break;
        case ATTR_MESSAGE_SIZE:   dst = _scratch;        cap = sizeof _scratch;        break;
        case ATTR_DATE:           dst = _notif.date;     cap = sizeof _notif.date;     break;
        case ATTR_POSITIVE_LABEL: dst = _notif.posLabel; cap = sizeof _notif.posLabel; break;
        case ATTR_NEGATIVE_LABEL: dst = _notif.negLabel; cap = sizeof _notif.negLabel; break;
        default: break;
      }
    }

    static void copyStr(char *dst, size_t cap, const char *src) {
      size_t n = src ? strlen(src) : 0;
      if (n > cap - 1) n = cap - 1;
      if (n) memcpy(dst, src, n);
      dst[n] = 0;
    }

    State    _state = State::Idle;
    Phase    _phase = Phase::Command;
    Command  _cmd   = Command::GetNotificationAttributes;
    uint8_t  _want  = 0;       // attribute bits requested
    uint8_t  _got   = 0;       // attribute bits fully received
    uint8_t  _attr  = 0;       // attribute being received
    uint16_t _len   = 0;       // its declared length
    uint16_t _pos   = 0;       // bytes of the current header field / value seen
    uint32_t _uid   = 0;
    size_t   _expectIdLen = 0;
    char    *_dst   = nullptr;
    size_t   _cap   = 0;
    char     _scratch[8] = {0};

    NotificationAttrs _notif = {};
    AppAttrs          _app   = {};
  };
}
