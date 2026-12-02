#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include "Config.h"
#include "Notifications.h"

// ---------------------------------------------------------------------------
// Settings — everything the watch must remember across a power cycle.
//
// Backed by NVS (the ESP32's key-value store in flash), via the Preferences
// library. Values live in RAM while running; save() is called explicitly at
// the moment the user commits a change, never per-frame — NVS flash has a
// finite erase budget and writing it from a render loop will eventually
// wear it out.
//
// The WiFi password is stored in plain text. NVS is not encrypted unless
// flash encryption is enabled on the chip, so anyone with physical access and
// esptool can read it back. That is the normal trade-off for a hobby device;
// it's called out here so it's a decision rather than an accident.
// ---------------------------------------------------------------------------

// ---- timezone default -----------------------------------------------------
// There is no Settings UI for the timezone yet, so this is the one place it
// gets set. Offset is STANDARD time, minutes from UTC; the DST flag adds the
// extra hour on top. US Pacific: -480 standard (PST), +60 in summer (PDT).
//
//   Pacific -480 | Mountain -420 | Central -360 | Eastern -300
//
// TZ_DEFAULT_DST has to be flipped by hand at the March/November changeover —
// nothing here tracks the calendar. Bump TZ_SETTINGS_VERSION whenever you
// change either value, otherwise the copy already saved in NVS wins and the
// edit appears to do nothing.
#define TZ_DEFAULT_MINUTES   (-480)   // PST
#define TZ_DEFAULT_DST       (true)   // PDT (Mar-Nov)
#define TZ_SETTINGS_VERSION  (1)

// Same mechanism, same trap, different value. RUN_STEP_METERS_DEFAULT in
// Config.h loses to the "stepm" copy in NVS on any watch that has ever saved
// settings, so editing the default there does nothing on real hardware unless
// this is bumped alongside it. Bump it ONLY when you intend to discard every
// watch's calibration — a user who has run the CALIBRATE screen has a better
// number than the default, and this throws it away.
#define RUN_SETTINGS_VERSION (1)

class Settings {
public:
  // ---- persisted values --------------------------------------------------
  char    wifiSsid[63] = {}; //3 2 chars max per 802.11
  char    wifiPass[33] = {};   // 63 chars max for WPA2-PSK
  bool    wifiAuto     = true;  // reconnect on boot
  // Defaults true: unlike Bluetooth, WiFi has been on unconditionally since
  // the very first version of this watch, and a saved network + wifiAuto
  // already governs whether it associates automatically. This flag is only
  // about the radio itself — off means WiFi.mode(WIFI_OFF), no scanning, no
  // association attempts at all — so defaulting it off would silently change
  // behavior for every watch already in the field.
  bool    wifiEnabled  = true;
  // Local offset from UTC in minutes, DST excluded. Always the STANDARD-time
  // offset; the dst flag below supplies the extra hour. -480 = PST (US Pacific).
  int16_t tzMinutes    = TZ_DEFAULT_MINUTES;
  bool    dst          = TZ_DEFAULT_DST;   // adds +60 min when set
  uint8_t backlight    = BACKLIGHT_DEFAULT;
  bool    btEnabled    = false; // advertise over BLE on boot

  // ---- sleep timing -------------------------------------------------------
  // User-adjustable versions of what used to be the fixed INACTIVITY_SLEEP_MS
  // / DEEP_SLEEP_AFTER_MS defines in Config.h. Stored in whole seconds, not
  // ms — NVS getShort/putShort is plenty of range (max ~9 hours) and seconds
  // are what the Display > Sleep screen shows, so there's no unit conversion
  // to get wrong between what's on screen and what's persisted.
  //
  // The *Enabled flags are separate from "timeout == 0" on purpose: a 0
  // timeout reads as "sleep immediately", which is a real, if useless, state
  // a stepper could land on by mistake, whereas "off" has to be an explicit,
  // unambiguous choice — especially for deep sleep, which pauses radios.
  uint16_t sleepTimeoutSec      = (INACTIVITY_SLEEP_MS / 1000);
  uint16_t deepSleepTimeoutSec  = (uint16_t)(DEEP_SLEEP_AFTER_MS / 1000);
  bool     sleepEnabled         = true;
  bool     deepSleepEnabled     = true;
  // Distance per step for AppRun.h's distance/pace math — see
  // RUN_STEP_METERS_DEFAULT in Config.h for what it means and how to
  // calibrate it. No Settings UI for this yet, so edit the default there
  // (same situation as the timezone above) until one exists.
  float   runStepMeters = RUN_STEP_METERS_DEFAULT;

  // ---- sound (Settings > Sound) --------------------------------------------
  // One volume for the whole buzzer. The on/off switches are per kind of
  // sound and separate from the stepper, which floors at BUZZER_VOLUME_MIN, so
  // silence is only ever an explicit choice (same rule as sleepEnabled).
  // They map onto Buzzer::setMuted(): soundEnabled -> Voice::Alarm,
  // appSoundEnabled -> Voice::App. Settings' own Test tone is never muted.
  uint8_t buzzerVolume    = BUZZER_VOLUME_DEFAULT;
  bool    soundEnabled    = true;   // alarms
  bool    appSoundEnabled = true;   // sounds apps play (Lua `sound`, native Voice::App)

  // What the buzzer volume should be set to. Muting is per voice, not here.
  uint8_t effectiveVolume() const { return buzzerVolume; }

  // ---- notifications (Settings > Notifications) ----------------------------
  // The first four are the store's policy, handed to it through notifyPrefs()
  // whenever any of them changes. The last two are the power mode, read live
  // by Lunette.ino's sleep code — see NOTIFY_BATCH_CHOICES in Config.h.
  // Preview defaults OFF: a banner over whatever is on screen is readable by
  // anyone near the wrist, so message text on it is an explicit choice.
  bool    notifyEnabled  = true;
  bool    notifyBuzz     = true;
  bool    notifyDnd      = false;   // manual Do Not Disturb: store, never alert
  bool    notifyPreview  = false;   // banner shows message text, not just title
  bool    notifyInstant  = false;   // false = Batched (the default)
  uint8_t notifyBatchMin = NOTIFY_BATCH_DEFAULT_MIN;

  Notifications::Prefs notifyPrefs() const {
    Notifications::Prefs p;
    p.enabled        = notifyEnabled;
    p.buzz           = notifyBuzz;
    p.dnd            = notifyDnd;
    p.previewMessage = notifyPreview;
    return p;
  }

  // The batch intervals the watch offers, in minutes. One list for the
  // on-watch picker, NVS validation and the web page.
  static const uint8_t *batchChoices(uint8_t &n) {
    static const uint8_t CHOICES[] = NOTIFY_BATCH_CHOICES;
    n = (uint8_t)sizeof(CHOICES);
    return CHOICES;
  }
  static bool validBatchMin(uint8_t m) {
    uint8_t n;
    const uint8_t *c = batchChoices(n);
    for (uint8_t i = 0; i < n; i++) if (c[i] == m) return true;
    return false;
  }
  // The choice after `m`, wrapping; the first one if `m` is not a choice.
  static uint8_t nextBatchMin(uint8_t m) {
    uint8_t n;
    const uint8_t *c = batchChoices(n);
    for (uint8_t i = 0; i < n; i++) if (c[i] == m) return c[(i + 1) % n];
    return c[0];
  }

  void begin() {
    _prefs.begin(NVS_NAMESPACE, false);
    load();
  }

  void load() {
    _prefs.getString("ssid", wifiSsid, sizeof(wifiSsid));
    _prefs.getString("pass", wifiPass, sizeof(wifiPass));
    wifiAuto  = _prefs.getBool("auto", true);
    wifiEnabled = _prefs.getBool("wifien", true);
    tzMinutes = _prefs.getShort("tz", TZ_DEFAULT_MINUTES);
    dst       = _prefs.getBool("dst", TZ_DEFAULT_DST);
    runStepMeters = _prefs.getFloat("stepm", RUN_STEP_METERS_DEFAULT);

    // save() persists "tz" alongside the Wi-Fi credentials, so any watch that
    // has ever saved settings is carrying the old hardcoded EST value and would
    // ignore the default above. Stamp a version and rewrite the timezone once
    // so the new default actually lands on already-provisioned hardware.
    if (_prefs.getUChar("tzver", 0) < TZ_SETTINGS_VERSION) {
      tzMinutes = TZ_DEFAULT_MINUTES;
      dst       = TZ_DEFAULT_DST;
      _prefs.putShort("tz", tzMinutes);
      _prefs.putBool("dst", dst);
      _prefs.putUChar("tzver", TZ_SETTINGS_VERSION);
    }

    // Ditto for the stride constant — see RUN_SETTINGS_VERSION above.
    if (_prefs.getUChar("runver", 0) < RUN_SETTINGS_VERSION) {
      runStepMeters = RUN_STEP_METERS_DEFAULT;
      _prefs.putFloat("stepm", runStepMeters);
      _prefs.putUChar("runver", RUN_SETTINGS_VERSION);
    }

    // Whatever came out of NVS, refuse to hand the Run app a stride that
    // isn't anatomically possible. A corrupt or badly-calibrated value here
    // scales every distance and pace number the app will ever show, and there
    // is no GPS to notice.
    if (!(runStepMeters >= RUN_STEP_METERS_MIN && runStepMeters <= RUN_STEP_METERS_MAX)) {
      Serial.printf("[settings] stride %.3fm out of range, reverting to %.2fm\n",
                    runStepMeters, RUN_STEP_METERS_DEFAULT);
      runStepMeters = RUN_STEP_METERS_DEFAULT;
    }
    backlight = _prefs.getUChar("bl", BACKLIGHT_DEFAULT);
    // Defaults off. Bluetooth is a radio the user opted into, so it should not
    // come up by itself on a watch that has never had it switched on.
    btEnabled = _prefs.getBool("bt", false);

    sleepTimeoutSec     = _prefs.getUShort("slpsec", (uint16_t)(INACTIVITY_SLEEP_MS / 1000));
    deepSleepTimeoutSec = _prefs.getUShort("dslpsec", (uint16_t)(DEEP_SLEEP_AFTER_MS / 1000));
    sleepEnabled         = _prefs.getBool("slpen", true);
    deepSleepEnabled     = _prefs.getBool("dslpen", true);

    buzzerVolume = _prefs.getUChar("vol", BUZZER_VOLUME_DEFAULT);
    soundEnabled = _prefs.getBool("snden", true);
    appSoundEnabled = _prefs.getBool("appsnd", true);
    if (buzzerVolume < BUZZER_VOLUME_MIN || buzzerVolume > BUZZER_VOLUME_MAX)
      buzzerVolume = BUZZER_VOLUME_DEFAULT;

    notifyEnabled  = _prefs.getBool("ntfen", true);
    notifyBuzz     = _prefs.getBool("ntfbuzz", true);
    notifyDnd      = _prefs.getBool("ntfdnd", false);
    notifyPreview  = _prefs.getBool("ntfprev", false);
    notifyInstant  = _prefs.getBool("ntfinst", false);
    notifyBatchMin = _prefs.getUChar("ntfbatch", NOTIFY_BATCH_DEFAULT_MIN);
    if (!validBatchMin(notifyBatchMin)) notifyBatchMin = NOTIFY_BATCH_DEFAULT_MIN;
  }

  // Persist ONLY the stride, for the Run app's CALIBRATE screen. Deliberately
  // not save(): that rewrites every key including the Wi-Fi credentials, and
  // NVS is flash with a finite erase budget. Calibrating a stride has no
  // business touching a password.
  //
  // Returns false and changes nothing if the value is outside the anatomical
  // bounds — the caller is expected to have said why already, but this is the
  // check that actually holds, since it also covers a bad value arriving from
  // anywhere else later.
  bool saveStepMeters(float meters) {
    if (!(meters >= RUN_STEP_METERS_MIN && meters <= RUN_STEP_METERS_MAX)) return false;
    runStepMeters = meters;
    _prefs.putFloat("stepm", runStepMeters);
    // Stamp the current version too. Without this, a calibration performed on
    // a watch still carrying an older runver would be wiped by the migration
    // block in load() on the very next boot.
    _prefs.putUChar("runver", RUN_SETTINGS_VERSION);
    return true;
  }

  void save() {
    _prefs.putString("ssid", wifiSsid);
    _prefs.putString("pass", wifiPass);
    _prefs.putBool("auto", wifiAuto);
    _prefs.putBool("wifien", wifiEnabled);
    _prefs.putShort("tz", tzMinutes);
    _prefs.putBool("dst", dst);
    _prefs.putUChar("bl", backlight);
    _prefs.putBool("bt", btEnabled);
    _prefs.putFloat("stepm", runStepMeters);
    _prefs.putUShort("slpsec", sleepTimeoutSec);
    _prefs.putUShort("dslpsec", deepSleepTimeoutSec);
    _prefs.putBool("slpen", sleepEnabled);
    _prefs.putBool("dslpen", deepSleepEnabled);
    _prefs.putUChar("vol", buzzerVolume);
    _prefs.putBool("snden", soundEnabled);
    _prefs.putBool("appsnd", appSoundEnabled);
    _prefs.putBool("ntfen", notifyEnabled);
    _prefs.putBool("ntfbuzz", notifyBuzz);
    _prefs.putBool("ntfdnd", notifyDnd);
    _prefs.putBool("ntfprev", notifyPreview);
    _prefs.putBool("ntfinst", notifyInstant);
    _prefs.putUChar("ntfbatch", notifyBatchMin);
  }

  void forgetWifi() {
    wifiSsid[0] = 0;
    wifiPass[0] = 0;
    save();
  }

  bool hasWifi() const { return wifiSsid[0] != 0; }

  // ---- BLE boot breadcrumb -----------------------------------------------
  // Bringing the BLE stack up is the riskiest thing the watch does at boot, and
  // if it panics while btEnabled is set the result is a reboot loop you cannot
  // escape — the Settings screen that would turn it off never renders.
  //
  // So: set the flag before touching the radio, clear it once the radio is up.
  // A flag still set at boot means the last attempt didn't survive, and Bt.h
  // declines to auto-start. Turning Bluetooth on by hand still works, so this
  // costs a tap after a genuine one-off glitch and saves a reflash after a real
  // one. Two NVS writes per BLE start, both user-initiated.
  void setBtStarting(bool v) { _prefs.putBool("btboot", v); }
  bool btStarting()          { return _prefs.getBool("btboot", false); }

  // ---- OTA boot breadcrumb -----------------------------------------------
  // The same idea as the BLE flag above, applied to the whole firmware image,
  // and for a sharper reason: after Phase 3 the image contains third-party app
  // code, so "the update installed and the watch no longer boots" stops being
  // hypothetical.
  //
  // Worth knowing before relying on esp_ota_mark_app_valid_cancel_rollback()
  // alone: the ESP-IDF bootloader can revert a bad image by itself, but only
  // when it was BUILT with CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE, and the
  // stock Arduino-ESP32 core does not enable it. On this board that call is
  // effectively a no-op. So the breadcrumb below is not belt-and-braces, it
  // is the actual mechanism.
  //
  // States:
  //   0  nothing pending — normal boot, nothing to do
  //   1  freshly flashed, this is its first boot
  //   2  first boot didn't confirm, this is the second and last attempt
  //
  // Ota::begin() advances 1 -> 2, and at 2 gives up and flips the boot
  // partition back. Ota::update() clears it to 0 once OTA_CONFIRM_MS of live
  // loop have gone by. One crash costs a reboot; two roll you back.
  void    setOtaBootState(uint8_t v) { _prefs.putUChar("otast", v); }
  uint8_t otaBootState()             { return _prefs.getUChar("otast", 0); }

  // The offset actually applied to UTC, DST included.
  int16_t effectiveTzMinutes() const {
    return (int16_t)(tzMinutes + (dst ? 60 : 0));
  }

  // "UTC-7:00" — for the Settings row. Reports the EFFECTIVE offset, DST
  // included, because that is the number that has to agree with the wall clock;
  // a label reading UTC-8:00 next to a clock an hour off it is just confusing.
  // Buffer is static so the caller can print it straight away without owning
  // storage; not re-entrant, which is fine for a single-threaded render pass.
  const char *tzLabel() const {
    static char buf[12];
    int16_t off = effectiveTzMinutes();
    char sign = (off < 0) ? '-' : '+';
    if (off < 0) off = -off;
    snprintf(buf, sizeof(buf), "UTC%c%d:%02d", sign, off / 60, off % 60);
    return buf;
  }

private:
  static constexpr const char *NVS_NAMESPACE = "lunette";
  Preferences _prefs;
};
