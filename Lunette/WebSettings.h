#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ---------------------------------------------------------------------------
// WebSettings — what the dev server's Settings tab may change, and how a
// request is checked before any of it reaches NVS.
//
// ARDUINO-FREE, like WebPaths.h: tools/test_websettings.cpp compiles it on the
// host. It works on a plain Values struct rather than Settings (which needs
// Preferences); WebEdit.h copies Settings in, calls apply(), and copies the
// result back out.
//
// ALL OR NOTHING. apply() works on a copy and only hands it back when every
// key in the request parsed and was in range. A request that sets the volume
// correctly and the timezone to nonsense changes neither — half a settings
// change is harder to reason about than none, and the error names the field.
//
// THE BOUNDS ARE NOT DEFINED HERE. They arrive in a Limits filled by WebEdit.h
// from the same Config.h constants the on-watch steppers constrain() to, so
// the browser can never store a value the watch itself would refuse. Limits
// is also sent to the page, so its inputs are bounded by the same numbers.
//
// NOT HERE, ON PURPOSE: the Wi-Fi password is never serialised by toJson().
// It can be replaced (checkWifi()), not read back — see docs/hotspot.md.
// ---------------------------------------------------------------------------
namespace WebSettings {

  struct Limits {
    int16_t  tzMin, tzMax, tzStep;          // minutes, standard time
    uint8_t  backlightMin, backlightMax;
    uint16_t sleepMin, sleepMax;            // seconds
    uint16_t deepSleepMin, deepSleepMax;    // seconds
    uint8_t  volumeMin, volumeMax;
    float    strideMin, strideMax;          // metres
    // Not a range: the batch interval is one of a short list (minutes).
    const uint8_t *batchChoices;
    uint8_t  batchChoiceCount;
  };

  struct Values {
    int16_t  tzMinutes;
    bool     dst;
    uint8_t  backlight;
    bool     sleepEnabled;
    uint16_t sleepTimeoutSec;
    bool     deepSleepEnabled;
    uint16_t deepSleepTimeoutSec;
    uint8_t  buzzerVolume;
    bool     soundEnabled;
    bool     appSoundEnabled;
    float    runStepMeters;
    bool     btEnabled;
    bool     wifiAuto;
    bool     notifyEnabled;
    bool     notifyBuzz;
    bool     notifyDnd;
    bool     notifyPreview;
    bool     notifyInstant;
    uint8_t  notifyBatchMin;
  };

  // One bit per field, so the sketch's apply hook does only the side effects
  // that a request actually needs (a volume change must not bounce Bluetooth).
  // CH_-prefixed because bare names like BT and TZ are one stray #define away
  // from a baffling compile error in the Arduino build.
  enum : uint32_t {
    CH_TZ         = 1u << 0,
    CH_DST        = 1u << 1,
    CH_BACKLIGHT  = 1u << 2,
    CH_SLEEP_EN   = 1u << 3,
    CH_SLEEP_SEC  = 1u << 4,
    CH_DSLEEP_EN  = 1u << 5,
    CH_DSLEEP_SEC = 1u << 6,
    CH_VOLUME     = 1u << 7,
    CH_SOUND      = 1u << 8,
    CH_APP_SOUND  = 1u << 9,
    CH_STRIDE     = 1u << 10,
    CH_BT         = 1u << 11,
    CH_WIFI_AUTO  = 1u << 12,
    CH_NOTIFY     = 1u << 13,
    CH_NTF_BUZZ   = 1u << 14,
    CH_NTF_DND    = 1u << 15,
    CH_NTF_PREV   = 1u << 16,
    CH_NTF_INST   = 1u << 17,
    CH_NTF_BATCH  = 1u << 18,
    // The ones the notification store's policy reads (Settings::notifyPrefs).
    // The power mode is read live by the sleep code and needs no push.
    CH_NTF_PREFS  = CH_NOTIFY | CH_NTF_BUZZ | CH_NTF_DND | CH_NTF_PREV,
  };

  // ---- parsing -------------------------------------------------------------
  // Whole-string parses only: "12abc" is not 12, and "" is not 0.

  inline bool parseBool(const char *s, bool &out) {
    if (!s) return false;
    if (!strcmp(s, "1") || !strcmp(s, "true")  || !strcmp(s, "on"))  { out = true;  return true; }
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "off")) { out = false; return true; }
    return false;
  }

  inline bool parseLong(const char *s, long &out) {
    if (!s || !s[0]) return false;
    char *end = nullptr;
    const long v = strtol(s, &end, 10);
    if (!end || *end) return false;
    out = v;
    return true;
  }

  inline bool parseFloat(const char *s, float &out) {
    if (!s || !s[0]) return false;
    char *end = nullptr;
    const double v = strtod(s, &end);
    if (!end || *end || !isfinite(v)) return false;
    out = (float)v;
    return true;
  }

  // ---- apply ---------------------------------------------------------------
  // names/vals are the request's key/value pairs. On success, `v` holds the
  // new values and `changed` the bits whose value actually differs (setting a
  // field to what it already was is not a change, so it triggers nothing).
  // On failure, `v` is untouched, `changed` is 0 and `err` says which key.
  inline bool apply(Values &v, const Limits &L,
                    const char *const *names, const char *const *vals, size_t n,
                    uint32_t &changed, char *err, size_t errSize) {
    changed = 0;
    if (err && errSize) err[0] = 0;
    Values w = v;
    uint32_t bits = 0;

#define WS_FAIL(...)  do { if (err && errSize) snprintf(err, errSize, __VA_ARGS__); return false; } while (0)
#define WS_BOOL(key, field, bit)                                               \
    if (!strcmp(k, key)) {                                                     \
      bool b; if (!parseBool(s, b)) WS_FAIL("%s: expected true or false", key);\
      if (b != w.field) bits |= bit;                                           \
      w.field = b; continue;                                                   \
    }
#define WS_INT(key, field, type, lo, hi, bit)                                  \
    if (!strcmp(k, key)) {                                                     \
      long x; if (!parseLong(s, x)) WS_FAIL("%s: expected a whole number", key);\
      if (x < (long)(lo) || x > (long)(hi))                                    \
        WS_FAIL("%s: must be %ld to %ld", key, (long)(lo), (long)(hi));        \
      if ((type)x != w.field) bits |= bit;                                     \
      w.field = (type)x; continue;                                             \
    }

    for (size_t i = 0; i < n; i++) {
      const char *k = names ? names[i] : nullptr;
      const char *s = vals  ? vals[i]  : nullptr;
      if (!k || !k[0]) continue;

      if (!strcmp(k, "tz")) {
        long x; if (!parseLong(s, x)) WS_FAIL("tz: expected a whole number of minutes");
        if (x < L.tzMin || x > L.tzMax) WS_FAIL("tz: must be %d to %d", L.tzMin, L.tzMax);
        // Real offsets are all quarter hours (Nepal +5:45, Chatham +12:45),
        // and the watch's stepper walks in L.tzStep, so anything else is a
        // value the watch could never have produced.
        if (L.tzStep > 0 && (x % L.tzStep) != 0)
          WS_FAIL("tz: must be a multiple of %d minutes", L.tzStep);
        if ((int16_t)x != w.tzMinutes) bits |= CH_TZ;
        w.tzMinutes = (int16_t)x; continue;
      }
      WS_BOOL("dst", dst, CH_DST)
      WS_INT ("backlight", backlight, uint8_t, L.backlightMin, L.backlightMax, CH_BACKLIGHT)
      WS_BOOL("sleep", sleepEnabled, CH_SLEEP_EN)
      WS_INT ("sleepSec", sleepTimeoutSec, uint16_t, L.sleepMin, L.sleepMax, CH_SLEEP_SEC)
      WS_BOOL("deepSleep", deepSleepEnabled, CH_DSLEEP_EN)
      WS_INT ("deepSleepSec", deepSleepTimeoutSec, uint16_t, L.deepSleepMin, L.deepSleepMax, CH_DSLEEP_SEC)
      WS_INT ("volume", buzzerVolume, uint8_t, L.volumeMin, L.volumeMax, CH_VOLUME)
      WS_BOOL("sound", soundEnabled, CH_SOUND)
      WS_BOOL("appSound", appSoundEnabled, CH_APP_SOUND)
      if (!strcmp(k, "stride")) {
        float f; if (!parseFloat(s, f)) WS_FAIL("stride: expected metres, e.g. 0.85");
        if (!(f >= L.strideMin && f <= L.strideMax))
          WS_FAIL("stride: must be %.2f to %.2f m", (double)L.strideMin, (double)L.strideMax);
        if (f != w.runStepMeters) bits |= CH_STRIDE;
        w.runStepMeters = f; continue;
      }
      WS_BOOL("bt", btEnabled, CH_BT)
      WS_BOOL("wifiAuto", wifiAuto, CH_WIFI_AUTO)
      WS_BOOL("notify", notifyEnabled, CH_NOTIFY)
      WS_BOOL("notifyBuzz", notifyBuzz, CH_NTF_BUZZ)
      WS_BOOL("notifyDnd", notifyDnd, CH_NTF_DND)
      WS_BOOL("notifyPreview", notifyPreview, CH_NTF_PREV)
      WS_BOOL("notifyInstant", notifyInstant, CH_NTF_INST)
      if (!strcmp(k, "notifyBatch")) {
        long x; if (!parseLong(s, x)) WS_FAIL("notifyBatch: expected whole minutes");
        bool ok = false;
        for (uint8_t c = 0; c < L.batchChoiceCount && L.batchChoices; c++)
          if (x == (long)L.batchChoices[c]) ok = true;
        if (!ok) WS_FAIL("notifyBatch: not one of the offered intervals");
        if ((uint8_t)x != w.notifyBatchMin) bits |= CH_NTF_BATCH;
        w.notifyBatchMin = (uint8_t)x; continue;
      }

      // A typo must not look like a successful save of nothing.
      WS_FAIL("unknown setting: %.24s", k);
    }
#undef WS_INT
#undef WS_BOOL
#undef WS_FAIL

    v = w;
    changed = bits;
    return true;
  }

  // ---- json ----------------------------------------------------------------

  // Escapes for a JSON string body (no surrounding quotes). SSIDs are arbitrary
  // bytes and can hold quotes, backslashes and control characters. Returns
  // false, with dst empty, if the escaped form will not fit.
  inline bool jsonEscape(const char *src, char *dst, size_t dstSize) {
    if (!dst || dstSize == 0) return false;
    dst[0] = 0;
    if (!src) return true;
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
      char tmp[8];
      const char *add;
      if (*p == '"')       add = "\\\"";
      else if (*p == '\\') add = "\\\\";
      else if (*p < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", *p); add = tmp; }
      else { tmp[0] = (char)*p; tmp[1] = 0; add = tmp; }
      const size_t l = strlen(add);
      if (o + l >= dstSize) { dst[0] = 0; return false; }
      memcpy(dst + o, add, l);
      o += l;
    }
    dst[o] = 0;
    return true;
  }

  // Values and Limits as JSON members, WITHOUT the surrounding braces, so the
  // caller can add fields of its own (the SSID, "wifiPassSet"). Returns the
  // length written, or 0 if it did not fit.
  inline size_t toJson(const Values &v, const Limits &L, char *dst, size_t dstSize) {
    if (!dst || dstSize == 0) return 0;
    // The batch choices as a JSON array body: "5,15,30,60".
    char batch[48];
    size_t b = 0;
    batch[0] = 0;
    for (uint8_t c = 0; c < L.batchChoiceCount && L.batchChoices; c++) {
      const int k = snprintf(batch + b, sizeof(batch) - b, "%s%u", c ? "," : "",
                             (unsigned)L.batchChoices[c]);
      if (k <= 0 || (size_t)k >= sizeof(batch) - b) { dst[0] = 0; return 0; }
      b += (size_t)k;
    }
    const int n = snprintf(dst, dstSize,
      "\"tz\":%d,\"dst\":%s,\"backlight\":%u,"
      "\"sleep\":%s,\"sleepSec\":%u,\"deepSleep\":%s,\"deepSleepSec\":%u,"
      "\"volume\":%u,\"sound\":%s,\"appSound\":%s,"
      "\"stride\":%.2f,\"bt\":%s,\"wifiAuto\":%s,"
      "\"notify\":%s,\"notifyBuzz\":%s,\"notifyDnd\":%s,\"notifyPreview\":%s,"
      "\"notifyInstant\":%s,\"notifyBatch\":%u,"
      "\"limits\":{\"tz\":[%d,%d,%d],\"backlight\":[%u,%u],"
      "\"sleepSec\":[%u,%u],\"deepSleepSec\":[%u,%u],"
      "\"volume\":[%u,%u],\"stride\":[%.2f,%.2f],\"notifyBatch\":[%s]}",
      v.tzMinutes, v.dst ? "true" : "false", (unsigned)v.backlight,
      v.sleepEnabled ? "true" : "false", (unsigned)v.sleepTimeoutSec,
      v.deepSleepEnabled ? "true" : "false", (unsigned)v.deepSleepTimeoutSec,
      (unsigned)v.buzzerVolume, v.soundEnabled ? "true" : "false",
      v.appSoundEnabled ? "true" : "false",
      (double)v.runStepMeters, v.btEnabled ? "true" : "false",
      v.wifiAuto ? "true" : "false",
      v.notifyEnabled ? "true" : "false", v.notifyBuzz ? "true" : "false",
      v.notifyDnd ? "true" : "false", v.notifyPreview ? "true" : "false",
      v.notifyInstant ? "true" : "false", (unsigned)v.notifyBatchMin,
      L.tzMin, L.tzMax, L.tzStep, (unsigned)L.backlightMin, (unsigned)L.backlightMax,
      (unsigned)L.sleepMin, (unsigned)L.sleepMax,
      (unsigned)L.deepSleepMin, (unsigned)L.deepSleepMax,
      (unsigned)L.volumeMin, (unsigned)L.volumeMax,
      (double)L.strideMin, (double)L.strideMax, batch);
    if (n <= 0 || (size_t)n >= dstSize) { dst[0] = 0; return 0; }
    return (size_t)n;
  }

  // ---- wi-fi ---------------------------------------------------------------
  // nullptr if these credentials can be stored in buffers of ssidCap/passCap
  // bytes (including the terminator), otherwise why not.
  //   SSID: 1..32 bytes (802.11), no control characters.
  //   Password: empty for an open network, else WPA2's 8..63 printable
  //   characters — and no longer than the buffer, which on this watch is
  //   shorter than 63 (see Settings.h). Refused rather than truncated: a
  //   truncated password is one that silently never works.
  inline const char *checkWifi(const char *ssid, const char *pass,
                               size_t ssidCap, size_t passCap) {
    if (!ssid || !ssid[0]) return "network name is empty";
    const size_t sl = strlen(ssid);
    if (sl > 32) return "network name is over 32 bytes";
    if (sl + 1 > ssidCap) return "network name too long for this watch";
    for (const unsigned char *p = (const unsigned char *)ssid; *p; p++)
      if (*p < 0x20 || *p == 0x7f) return "network name has a control character";
    if (!pass) pass = "";
    const size_t pl = strlen(pass);
    if (pl == 0) return nullptr;                       // open network
    if (pl < 8)  return "password must be at least 8 characters";
    if (pl > 63) return "password is over 63 characters";
    if (pl + 1 > passCap) return "password too long for this watch";
    for (const unsigned char *p = (const unsigned char *)pass; *p; p++)
      if (*p < 0x20 || *p > 0x7e) return "password must be printable ASCII";
    return nullptr;
  }
}
