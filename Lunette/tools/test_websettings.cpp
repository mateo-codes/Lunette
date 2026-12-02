// ---------------------------------------------------------------------------
// test_websettings.cpp — host test for WebSettings.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_websettings tools/test_websettings.cpp && /tmp/test_websettings
//
// Run by tools/preflight.sh. The property that matters most is all-or-nothing:
// a request with one bad field must change nothing at all.
// ---------------------------------------------------------------------------
#include "../WebSettings.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace WebSettings;

static int failures = 0;
static int cases    = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    cases++;                                                                   \
    if (!(cond)) {                                                             \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, (msg));            \
      failures++;                                                              \
    }                                                                          \
  } while (0)

// The same numbers Config.h carries. Kept literal here on purpose: the test
// checks the MECHANISM against known bounds; WebEdit.h is what wires the real
// constants in.
static const uint8_t BATCH[] = {5, 15, 30, 60};   // NOTIFY_BATCH_CHOICES
static const Limits L = { -720, 840, 15,  10, 255,  5, 300,  15, 1800,
                          1, 10,  0.30f, 1.60f,  BATCH, 4 };

static Values base() {
  Values v{};
  v.tzMinutes = -480; v.dst = true; v.backlight = 200;
  v.sleepEnabled = true; v.sleepTimeoutSec = 60;
  v.deepSleepEnabled = true; v.deepSleepTimeoutSec = 60;
  v.buzzerVolume = 8; v.soundEnabled = true; v.appSoundEnabled = true;
  v.runStepMeters = 0.90f; v.btEnabled = false; v.wifiAuto = true;
  v.notifyEnabled = true; v.notifyBuzz = true; v.notifyDnd = false;
  v.notifyPreview = false; v.notifyInstant = false; v.notifyBatchMin = 15;
  return v;
}

static bool same(const Values &a, const Values &b) {
  return a.tzMinutes == b.tzMinutes && a.dst == b.dst && a.backlight == b.backlight &&
         a.sleepEnabled == b.sleepEnabled && a.sleepTimeoutSec == b.sleepTimeoutSec &&
         a.deepSleepEnabled == b.deepSleepEnabled &&
         a.deepSleepTimeoutSec == b.deepSleepTimeoutSec &&
         a.buzzerVolume == b.buzzerVolume && a.soundEnabled == b.soundEnabled &&
         a.appSoundEnabled == b.appSoundEnabled && a.runStepMeters == b.runStepMeters &&
         a.btEnabled == b.btEnabled && a.wifiAuto == b.wifiAuto &&
         a.notifyEnabled == b.notifyEnabled && a.notifyBuzz == b.notifyBuzz &&
         a.notifyDnd == b.notifyDnd && a.notifyPreview == b.notifyPreview &&
         a.notifyInstant == b.notifyInstant && a.notifyBatchMin == b.notifyBatchMin;
}

// One request. Returns ok; fills changed/err.
static bool req(Values &v, std::initializer_list<const char *> kv,
                uint32_t &changed, char *err, size_t errSize) {
  const char *names[32], *vals[32];
  size_t n = 0;
  const char *const *p = kv.begin();
  for (size_t i = 0; i + 1 < kv.size() && n < 32; i += 2, n++) {
    names[n] = p[i]; vals[n] = p[i + 1];
  }
  return apply(v, L, names, vals, n, changed, err, errSize);
}

int main() {
  char err[96];
  uint32_t ch;

  // ---- parsers -------------------------------------------------------------
  bool b; long l; float f;
  CHECK(parseBool("true", b) && b, "true");
  CHECK(parseBool("0", b) && !b, "0");
  CHECK(parseBool("off", b) && !b, "off");
  CHECK(!parseBool("yes", b), "yes is not a bool");
  CHECK(!parseBool("", b), "empty is not a bool");
  CHECK(!parseBool(nullptr, b), "null is not a bool");
  CHECK(parseLong("-480", l) && l == -480, "negative long");
  CHECK(!parseLong("12abc", l), "trailing junk refused");
  CHECK(!parseLong("", l), "empty refused");
  CHECK(!parseLong(" ", l), "space refused");
  CHECK(parseFloat("0.85", f) && f > 0.849f && f < 0.851f, "float");
  CHECK(!parseFloat("nan", f), "nan refused");
  CHECK(!parseFloat("inf", f), "inf refused");
  CHECK(!parseFloat("1.2m", f), "unit suffix refused");

  // ---- a good request ------------------------------------------------------
  {
    Values v = base();
    CHECK(req(v, {"volume", "5", "tz", "-420", "dst", "false"}, ch, err, sizeof(err)), err);
    CHECK(v.buzzerVolume == 5 && v.tzMinutes == -420 && !v.dst, "values applied");
    CHECK(ch == (CH_VOLUME | CH_TZ | CH_DST), "exactly the three bits");
  }
  // ---- setting a value to itself is not a change ---------------------------
  {
    Values v = base();
    CHECK(req(v, {"volume", "8", "bt", "false"}, ch, err, sizeof(err)), err);
    CHECK(ch == 0, "no-op request changes no bits");
  }
  // ---- empty request -------------------------------------------------------
  {
    Values v = base();
    CHECK(apply(v, L, nullptr, nullptr, 0, ch, err, sizeof(err)) && ch == 0, "empty ok");
  }

  // ---- all or nothing ------------------------------------------------------
  {
    Values v = base();
    const Values before = v;
    CHECK(!req(v, {"volume", "5", "tz", "9999"}, ch, err, sizeof(err)), "bad tz fails");
    CHECK(same(v, before), "the good field before the bad one did NOT land");
    CHECK(ch == 0, "no bits on failure");
    CHECK(std::strstr(err, "tz") != nullptr, "error names the field");

    CHECK(!req(v, {"tz", "-420", "volume", "0"}, ch, err, sizeof(err)), "bad volume fails");
    CHECK(same(v, before), "...and the tz before it did not land either");
  }

  // ---- bounds, each field --------------------------------------------------
  {
    Values v = base();
    CHECK(!req(v, {"tz", "-735"}, ch, err, sizeof(err)), "tz below min");
    CHECK(!req(v, {"tz", "855"}, ch, err, sizeof(err)), "tz above max");
    CHECK(!req(v, {"tz", "-470"}, ch, err, sizeof(err)), "tz not a multiple of 15");
    CHECK(std::strstr(err, "multiple") != nullptr, "says why");
    CHECK(req(v, {"tz", "345"}, ch, err, sizeof(err)) && v.tzMinutes == 345, "Nepal +5:45");
    CHECK(req(v, {"tz", "-720"}, ch, err, sizeof(err)), "tz min inclusive");
    CHECK(req(v, {"tz", "840"}, ch, err, sizeof(err)), "tz max inclusive");

    CHECK(!req(v, {"backlight", "9"}, ch, err, sizeof(err)), "backlight 9: a black screen");
    CHECK(!req(v, {"backlight", "256"}, ch, err, sizeof(err)), "backlight 256 would wrap to 0");
    CHECK(req(v, {"backlight", "10"}, ch, err, sizeof(err)) && v.backlight == 10, "backlight floor");

    CHECK(!req(v, {"sleepSec", "4"}, ch, err, sizeof(err)), "sleep below min");
    CHECK(!req(v, {"sleepSec", "301"}, ch, err, sizeof(err)), "sleep above max");
    CHECK(!req(v, {"deepSleepSec", "14"}, ch, err, sizeof(err)), "deep sleep below min");
    CHECK(!req(v, {"deepSleepSec", "70000"}, ch, err, sizeof(err)), "deep sleep would wrap uint16");
    CHECK(req(v, {"deepSleepSec", "1800"}, ch, err, sizeof(err)), "deep sleep max inclusive");

    CHECK(!req(v, {"volume", "11"}, ch, err, sizeof(err)), "volume above max");
    CHECK(!req(v, {"volume", "-1"}, ch, err, sizeof(err)), "negative volume");

    CHECK(!req(v, {"stride", "0.29"}, ch, err, sizeof(err)), "stride below min");
    CHECK(!req(v, {"stride", "1.61"}, ch, err, sizeof(err)), "stride above max");
    CHECK(req(v, {"stride", "0.75"}, ch, err, sizeof(err)) && ch == CH_STRIDE, "stride ok");

    // The batch interval is a list, not a range: 20 is inside 5..60 and
    // still refused, because the watch's picker could never produce it.
    CHECK(!req(v, {"notifyBatch", "20"}, ch, err, sizeof(err)), "batch 20 is not a choice");
    CHECK(std::strstr(err, "notifyBatch") != nullptr, "error names the field");
    CHECK(!req(v, {"notifyBatch", "0"}, ch, err, sizeof(err)), "batch 0 refused");
    CHECK(!req(v, {"notifyBatch", "271"}, ch, err, sizeof(err)), "batch 271 would wrap to 15");
    CHECK(req(v, {"notifyBatch", "60"}, ch, err, sizeof(err)) && v.notifyBatchMin == 60 &&
          ch == CH_NTF_BATCH, "batch 60 ok");
    CHECK(req(v, {"notifyBatch", "5"}, ch, err, sizeof(err)) && v.notifyBatchMin == 5, "batch 5 ok");
  }

  // ---- malformed -----------------------------------------------------------
  {
    Values v = base();
    const Values before = v;
    CHECK(!req(v, {"volume", "loud"}, ch, err, sizeof(err)), "word for a number");
    CHECK(!req(v, {"bt", "maybe"}, ch, err, sizeof(err)), "word for a bool");
    CHECK(!req(v, {"volume", nullptr}, ch, err, sizeof(err)), "missing value");
    CHECK(!req(v, {"volumee", "5"}, ch, err, sizeof(err)), "typo'd key fails");
    CHECK(std::strstr(err, "unknown") != nullptr, "says unknown");
    // The password is not a setting here, so it cannot sneak in this way.
    CHECK(!req(v, {"wifiPass", "hunter22"}, ch, err, sizeof(err)), "password is not a setting");
    CHECK(!req(v, {"wifiSsid", "x"}, ch, err, sizeof(err)), "ssid is not a setting");
    CHECK(same(v, before), "nothing landed");
  }

  // ---- every field has a bit, and the bits are distinct ---------------------
  {
    Values v = base();
    CHECK(req(v, {"tz","-420","dst","0","backlight","100","sleep","0","sleepSec","30",
                  "deepSleep","0","deepSleepSec","30","volume","3","sound","0",
                  "appSound","0","stride","1.00","bt","1","wifiAuto","0",
                  "notify","0","notifyBuzz","0","notifyDnd","1","notifyPreview","1",
                  "notifyInstant","1","notifyBatch","30"},
              ch, err, sizeof(err)), err);
    CHECK(ch == 0x7FFFFu, "all nineteen bits set");
    CHECK((CH_NTF_PREFS & (CH_NTF_INST | CH_NTF_BATCH)) == 0,
          "power mode is not part of the store's prefs");
  }

  // ---- json ----------------------------------------------------------------
  {
    char out[800];
    const size_t n = toJson(base(), L, out, sizeof(out));
    CHECK(n > 0, "toJson fits");
    CHECK(std::strstr(out, "\"tz\":-480") != nullptr, "tz in json");
    CHECK(std::strstr(out, "\"stride\":0.90") != nullptr, "stride in json");
    CHECK(std::strstr(out, "\"limits\":{\"tz\":[-720,840,15]") != nullptr, "limits in json");
    CHECK(std::strstr(out, "\"notifyBatch\":15,") != nullptr, "batch value in json");
    CHECK(std::strstr(out, "\"notifyBatch\":[5,15,30,60]}") != nullptr, "batch choices in json");
    CHECK(std::strstr(out, "\"notifyPreview\":false") != nullptr, "preview in json");
    CHECK(std::strstr(out, "ass") == nullptr, "no password field of any kind");
    char tiny[16];
    CHECK(toJson(base(), L, tiny, sizeof(tiny)) == 0 && tiny[0] == 0, "refuses to truncate");

    char e[64];
    CHECK(jsonEscape("plain", e, sizeof(e)) && !std::strcmp(e, "plain"), "plain");
    CHECK(jsonEscape("a\"b\\c", e, sizeof(e)) && !std::strcmp(e, "a\\\"b\\\\c"), "quote and backslash");
    CHECK(jsonEscape("a\nb", e, sizeof(e)) && !std::strcmp(e, "a\\u000ab"), "control char");
    CHECK(jsonEscape("caf\xc3\xa9", e, sizeof(e)) && !std::strcmp(e, "caf\xc3\xa9"), "utf-8 passes through");
    char t4[4];
    CHECK(!jsonEscape("\"\"", t4, sizeof(t4)) && t4[0] == 0, "escape that will not fit is refused");
  }

  // ---- wi-fi ---------------------------------------------------------------
  CHECK(checkWifi("Home", "correcthorse", 63, 33) == nullptr, "normal network");
  CHECK(checkWifi("Cafe", "", 63, 33) == nullptr, "open network");
  CHECK(checkWifi("Cafe", nullptr, 63, 33) == nullptr, "open network, null pass");
  CHECK(checkWifi("", "x", 63, 33) != nullptr, "empty ssid");
  CHECK(checkWifi("012345678901234567890123456789012", "", 63, 33) != nullptr, "33-byte ssid");
  CHECK(checkWifi("01234567890123456789012345678901", "", 63, 33) == nullptr, "32-byte ssid");
  CHECK(checkWifi("a\nb", "", 63, 33) != nullptr, "control char in ssid");
  CHECK(checkWifi("Home", "short", 63, 33) != nullptr, "7-char password");
  CHECK(checkWifi("Home", "12345678", 63, 33) == nullptr, "8-char password");
  CHECK(checkWifi("Home", "012345678901234567890123456789012", 63, 33) != nullptr,
        "33-char password does not fit a 33-byte buffer");
  CHECK(checkWifi("Home", "01234567890123456789012345678901", 63, 33) == nullptr,
        "32 chars fits");
  CHECK(checkWifi("Home", "pass\x01word", 63, 33) != nullptr, "unprintable password");

  if (failures) {
    std::printf("%d of %d websettings cases FAILED\n", failures, cases);
    return 1;
  }
  std::printf("%d websettings cases passed\n", cases);
  return 0;
}
