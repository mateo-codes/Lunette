// ---------------------------------------------------------------------------
// Lunette — Waveshare ESP32-S3-Touch-LCD-1.69
//
// Structure:
//   Config.h    pins and timing
//   I2cBus.h    one mutex guarding the shared Wire bus (touch/RTC/IMU)
//   Theme.h     colors
//   Display.h   framebuffer + panel (this is what kills the flicker)
//   Input.h     touch -> gestures
//   Rtc.h       PCF85063 driver
//   Clock.h     the one source of truth for what time it is
//   Settings.h  everything that survives a reboot (NVS)
//   Net.h       WiFi + NTP, entirely non-blocking
//   Bt.h        BLE HID, so the watch pairs as a media remote
//   Ams.h       reads what the phone is playing back off it (Apple only)
//   Ancs.h      the phone's notifications (Apple only), into Notifications.h
//   Keyboard.h  on-screen text entry
//   Imu.h       QMI8658 driver (raw accel + gyro)
//   StepCounter.h  turns Imu.h samples into step counts + cadence
//   App.h       App base class + AppManager
//   App*.h      individual screens
//
// The loop is: poll input -> tick clock -> update logic -> render if dirty
// -> flush. Nothing touches the panel except Display::flush(), and nothing
// here blocks it: a stalled WiFi call would freeze rendering, but not touch.
//
// TOUCH IS NOT SERVICED FROM THIS LOOP. It runs on its own FreeRTOS task
// (see Input.h: startTouchTask()/touchTaskFn), on a fixed ~2ms period,
// independent of render/flush cadence. This is deliberate and load-bearing:
// an earlier version called _touch.control() from Input::poll() here in
// loop(), and any Lua app with a per-tick update()/dirty() (isoanim,
// isoboth, spritedemo) would silently drop real taps, because
// display.flush()'s blocking SPI transfer widened the gap between
// control() calls past what the touch chip's single-event IRQ flag could
// survive. Confirmed fixed on hardware 2026-08-09 — see the full writeup
// in Input.h before changing anything in this area, especially before
// "simplifying" input.poll() back into something that calls control()
// itself.
//
// Init order matters in exactly one place: Input::begin() owns Wire.begin()
// AND creates the I2cBus mutex (I2cBus::begin()) before starting the touch
// task, so the RTC (Clock::begin()) and IMU must come after it — both share
// that bus and both now lock through I2cBus.h.
// ---------------------------------------------------------------------------

#include <Wire.h>
#include "Config.h"
#include "I2cBus.h"
#include "Display.h"
#include "Input.h"
#include "Clock.h"
#include "Settings.h"
#include "Net.h"
#include "Bt.h"
#include "Ams.h"
#include "Notifications.h"
#include "Ancs.h"
#include "Battery.h"
#include "Imu.h"
#include "StepSampler.h"
#include "Ota.h"
#include "WebEdit.h"
#include "Buzzer.h"
#include "Alarms.h"
#include "App.h"
// Core apps — always present, hand-wired below because they reference each
// other by index (the watch face opens the launcher, Settings opens Update)
// and that is OS plumbing rather than anything a catalog should describe.
#include "AppWatchFace.h"
#include "AppMenu.h"
#include "AppSettings.h"
#include "AppUpdate.h"
// Everything else. GENERATED — see tools/generate_apps.py. Must come after
// AppMenu.h, since registerGeneratedApps() takes a MenuApp& to hide with.
#include "GeneratedApps.h"
// Lua apps, loaded off the filesystem at boot rather than compiled in.
#include "Vfs.h"
#include "AppScript.h"
#include "AppStore.h"
#include "AppInstalled.h"  // Settings > Installed Apps; needs AppStore.h above it
#include "AlarmOverlay.h"
#include "NotifyOverlay.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"

SemaphoreHandle_t I2cBus::_mutex = nullptr;

Display    display;
Input      input;
Clock      wallClock;
Settings   settings;
Net        net;
Bt         bt;
Ams        ams;
Battery    battery;
Qmi8658    imu;
StepSampler stepSampler;
Ota        ota;
Catalog    catalog;
WebEdit    webEdit;
Buzzer     buzzer;
Alarms     alarms;
AlarmOverlay alarmOverlay;
Notifications notifications;
Ancs       ancs;
NotifyOverlay notifyOverlay;
AppManager apps;

// Core app instances. The optional ones live in GeneratedApps.h as gen_<id>.
WatchFaceApp watchFace;
MenuApp      menu;
SettingsApp  settingsApp;
UpdateApp    updateApp;
StoreApp     storeApp;
InstalledApp installedApp;

uint32_t lastFrameMs = 0;

// Prints every device that answers on the shared I2C bus. Cheap insurance:
// when the RTC "isn't there", this tells you in one line whether the chip is
// missing or just at a different address than RTC_I2C_ADDR expects.
void scanI2C() {
  Serial.print("I2C devices:");
  uint8_t found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf(" 0x%02X", addr);
      found++;
    }
  }
  if (!found) Serial.print(" none (bus wiring or pull-ups?)");
  Serial.println();
}

#define SYS_EN  41  // latches battery power on
#define SYS_OUT 40  // reflects PWR button state (LOW = pressed)

// LONG_PRESS_MS, DEBOUNCE_MS all live in Config.h's "Sleep / power
// management" section, alongside every other tunable timing constant in the
// project (FRAME_INTERVAL_MS, BATTERY_SAMPLE_MS, TOUCH_TAP_GUARD_MS, ...).
// INACTIVITY_SLEEP_MS and DEEP_SLEEP_AFTER_MS used to live there too, but
// are now user-adjustable — see settings.sleepTimeoutSec /
// settings.deepSleepTimeoutSec in Settings.h. The Config.h defines still
// exist as the factory defaults those load from on first boot.
unsigned long pressStart = 0;
bool pressing = false;

// Software sleep, not a hardware low-power mode. SYS_OUT is GPIO40, and the
// ESP32-S3's RTC IO domain — the only GPIOs deep/light sleep can wake on —
// stops at GPIO21, so the PWR button can't be used as a wake source for a
// real sleep mode without extra circuitry this board doesn't have. What we
// CAN do cheaply: stop rendering and blank the backlight, which is where
// most of the watch's active-state power actually goes (a continuously
// refreshed SPI panel + backlight, not the CPU). WiFi, BLE and the clock
// keep running underneath — the tradeoff for staying wake-instantly rather
// than reconnecting on every wake.
bool asleep = false;

// Second, deeper tier, only ever entered from inside light sleep (asleep ==
// true) after DEEP_SLEEP_AFTER_MS. Backlight/rendering are already off by
// then — deepAsleep additionally parks WiFi in modem sleep and pauses BLE
// advertising. Touch polling is deliberately NOT throttled here: it is the
// only wake source besides the PWR button (see loop() step 1), so slowing it
// down would trade battery for a laggy wake, which defeats the point of a
// watch. wakeUp() always reverses both tiers, regardless of which one the
// watch was actually in — see the comment there.
bool deepAsleep = false;

// millis() timestamp of the last input event (touch or PWR tap) OR the last
// wake. Drives the inactivity -> light sleep transition. Reset on every real
// event, not just taps, so a swipe through a menu counts as activity too.
unsigned long lastActivityMs = 0;

// millis() timestamp of the most recent enterSleep(). Drives the light ->
// deep sleep promotion. Only meaningful while asleep is true.
unsigned long sleepStartedMs = 0;

// ---- notification power modes ----------------------------------------------
// Deep sleep ends the BLE link, so nothing reaches the watch while it lasts.
// Settings > Notifications picks the trade-off (see NOTIFY_BATCH_CHOICES in
// Config.h and docs/notifications.md):
//
//   Instant  enterDeepSleep() refuses while a bonded phone is connected
//            (notifyHoldsLink), so the watch stays in light sleep — screen
//            off, radios on — and a banner wakes the screen at once.
//   Batched  enterDeepSleep() also arms the timer for the batch interval when
//            that comes before the next alarm, and records WHY in
//            rtcTimerWakeFor. setup() reads it back on a timer wake: a batch
//            wake boots dark with Wi-Fi held down (a "quiet wake"), lets the
//            phone reconnect and re-send its notifications, shows a banner and
//            buzzes only if something is new, and goes straight back to deep
//            sleep — see updateQuietWake().
//
// Instant arms the batch timer too: it only ever deep-sleeps when the phone
// is NOT connected, and the timer is how it finds the phone again once it is
// back in range. With notifications off, neither mode changes anything.

// Why the deep-sleep timer was armed. Written by enterDeepSleep() just before
// esp_deep_sleep_start(), read and reset once by setup(). RTC slow memory
// survives deep sleep but not a power cycle, and the value only means
// anything when esp_sleep_get_wakeup_cause() says the TIMER woke us — a tap
// wake (EXT0) and a cold boot both ignore it.
static const uint8_t WAKE_FOR_ALARM = 0;
static const uint8_t WAKE_FOR_BATCH = 1;
RTC_DATA_ATTR uint8_t rtcTimerWakeFor = WAKE_FOR_ALARM;

// quietBoot: booted by the batch timer and nobody has touched the watch since
// — settings cannot have changed, so enterDeepSleep() skips its save, and
// Wi-Fi may still be held down (quietWifiHeld). endQuietWake() clears both.
// quietWake: the delivery window is still open; updateQuietWake() closes it.
bool     quietBoot     = false;
bool     quietWake     = false;
bool     quietWifiHeld = false;
uint32_t quietLinkAt   = 0;   // millis() the bonded link came up; 0 = not yet
uint32_t quietGen      = 0;   // notifications.generation() last seen
uint32_t quietStillAt  = 0;   // millis() of the last store change once ANCS is up

// Instant mode's hold on deep sleep: a bonded phone that actually serves
// ANCS. Gating on the link alone would let an Android phone or a Mac, which
// never deliver a notification, keep the watch out of deep sleep for nothing.
bool notifyHoldsLink() {
  return settings.notifyEnabled && settings.notifyInstant &&
         bt.connected() && bt.paired() && ancs.available();
}

// Whether a deep sleep should also wake for the phone: notifications on,
// Bluetooth on, and a bonded phone that could reconnect.
bool notifyWantsTimerWake() {
  return settings.notifyEnabled && bt.wanted() && bt.bondCount() > 0;
}

void shutDown();
void reboot();
void enterSleep();
void enterDeepSleep();
void wakeUp();
void endQuietWake();
void updateQuietWake(uint32_t now);

// Dev server hooks, defined below setup() alongside the other free functions.
// Declared here for the same reason shutDown/reboot are: setup() passes them
// as function pointers, and Arduino's automatic prototype generation is not
// something to rely on when the fix is one line.
const char *webCreateApp(const char *id, const char *json, const char *lua);
uint8_t     webSlotsFree();
const char *webCheckLua(const char *path);
const char *webAdoptApp(const char *id);
const char *webReloadMeta(const char *id);
const char *webUninstallApp(const char *id);
const char *webRunApp(const char *id);
void        webApplySettings(uint32_t changed, int16_t tzBeforeEff);

void setup() {

  pinMode(SYS_EN, OUTPUT);
  digitalWrite(SYS_EN, HIGH);  // do this before anything else in setup()
  // enterDeepSleep() latches these pins so they survive deep sleep. A held
  // pin ignores digitalWrite(), so release them now that SYS_EN is driven
  // HIGH again — otherwise shutDown() could never drop the latch.
  gpio_hold_dis((gpio_num_t)SYS_EN);
  gpio_hold_dis((gpio_num_t)PIN_TP_RST);
  gpio_hold_dis((gpio_num_t)PIN_LCD_BL);
  gpio_deep_sleep_hold_dis();
  pinMode(SYS_OUT, INPUT);

  Serial.begin(115200);
  delay(200);
  Serial.println("\n Lunette " LUNETTE_VERSION " booting...");
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0)
    Serial.println("Woke from deep sleep (screen tap)");
  // Which core built this matters more than it looks: 3.3.0 switched the
  // default BLE stack from Bluedroid to NimBLE, and BLEHIDDevice's HOGP
  // enumeration fixes are Bluedroid-only. If BLE HID stops working after a
  // core update, this line is the first thing to check.
  Serial.printf("Arduino-ESP32 %d.%d.%d\n", ESP_ARDUINO_VERSION_MAJOR,
                ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  Serial.printf("PSRAM %u bytes, free heap %u bytes, framebuffer needs %u\n",
                (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreeHeap(),
                SCREEN_W * SCREEN_H * 2);

  // Stored preferences first — the backlight level is needed before the
  // first frame, so the watch doesn't flash at full brightness then dim.
  settings.begin();

  // Immediately after, and before anything else is brought up. If the last
  // update left a firmware that cannot boot, this is where that gets caught
  // and reverted — and every line of init that runs before the check is
  // another line that could panic first and prevent it from ever running.
  // On a normal boot this returns in microseconds.
  ota.begin(&settings, &net, &battery);

  // Filesystem before the display, so a mount that has to reformat does it
  // while the screen is still dark rather than mid-frame. Installed apps live
  // here; the demo seed is a stand-in until the store can write to it.
  Vfs::begin();
  Vfs::seedApps();

  if (!display.begin()) {
    Serial.println("FATAL: display/framebuffer init failed (out of RAM?)");
    while (true) delay(1000);
  }
  // Woken by the deep-sleep timer: stay dark. Ahead of an alarm, the alarm
  // lights the screen itself when it rings; for a notification check, a
  // banner does if anything is new. Until then setup() ends by going back to
  // (light) sleep. A splash here would light the watch for nothing.
  //
  // Which of the two it was is rtcTimerWakeFor, set by enterDeepSleep() —
  // the wake cause alone cannot tell them apart. Reset at once, so a later
  // timer wake armed for an alarm never inherits a stale "batch".
  const bool timerBoot = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
  const bool batchBoot = timerBoot && rtcTimerWakeFor == WAKE_FOR_BATCH;
  rtcTimerWakeFor = WAKE_FOR_ALARM;
  display.setBacklight(timerBoot ? 0 : settings.backlight);
  Serial.println("Display OK");
  if (batchBoot)      Serial.println("Woke from deep sleep (notification check)");
  else if (timerBoot) Serial.println("Woke from deep sleep (alarm timer)");

  // Boot splash. The rest of setup() (touch reset delay, sensors, WiFi, Lua,
  // catalog) takes a few seconds — most noticeably on every deep-sleep wake,
  // which is a full reboot — so show something instead of a black screen.
  // The first real frame in loop() replaces it; markDirty() guarantees that
  // frame happens even if no app asks for one.
  if (!timerBoot) {
    Arduino_GFX *g = display.gfx();
    g->fillScreen(Theme::BG);
    g->setTextSize(3);
    g->setTextColor(Theme::TEXT);
    g->setCursor((SCREEN_W - 7 * 18) / 2, SCREEN_H / 2 - 30);   // "Lunette"
    g->print("Lunette");
    g->setTextSize(1);
    g->setTextColor(Theme::TEXT_DIM);
    const bool fromTap = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
    const char *msg = fromTap ? "Waking up..." : "Booting...";
    g->setCursor((SCREEN_W - (int16_t)strlen(msg) * 6) / 2, SCREEN_H / 2 + 6);
    g->print(msg);
    g->setCursor((SCREEN_W - (int16_t)strlen("v" LUNETTE_VERSION) * 6) / 2, SCREEN_H / 2 + 22);
    g->print("v" LUNETTE_VERSION);
    display.flush();
    display.markDirty();
  }

  // No fuel-gauge IC on this board, just a divider into an ADC pin — see
  // Battery.h for why. begin() takes the first reading synchronously so the
  // watch face and the BLE battery service both start with a real number
  // instead of the 100% placeholder.
  buzzer.begin();
  buzzer.setVolume(settings.effectiveVolume());   // Settings > Sound
  buzzer.setMuted(Buzzer::Voice::Alarm, !settings.soundEnabled);
  buzzer.setMuted(Buzzer::Voice::App,   !settings.appSoundEnabled);
  battery.begin();
  Serial.printf("Battery %u%%  (%.2fV)\n", battery.percent(), battery.voltage());

  // Brings up Wire on PIN_TP_SDA / PIN_TP_SCL. Everything I2C below depends
  // on this having run.
  if (!input.begin()) {
    Serial.println("WARNING: touch init failed - running without input");
  } else {
    Serial.println("Touch OK");
  }

  scanI2C();

  if (wallClock.begin()) {
    WallTime t = wallClock.now();
    Serial.printf("RTC OK  %04u-%02u-%02u %02u:%02u:%02u  (%s)\n",
                  t.year, t.month, t.day, t.hour, t.minute, t.second,
                  wallClock.valid() ? "time valid" : "never set");
  } else {
    Serial.println("RTC not found - clock runs off millis() until set");
  }

  // After the clock, so stored alarms are scheduled against real time.
  alarms.begin(&wallClock, &buzzer);
  Serial.printf("Alarms: %u stored, next at %lu\n", alarms.count(),
                (unsigned long)alarms.nextFire());

  // The phone's notifications: a PSRAM table, plus the seen-key ring in RTC
  // memory that lets a batched wake tell new from already-alerted. Filled by
  // Ancs (begun next to Ams below); policy comes from Settings.
  notifications.begin();
  notifications.setPrefs(settings.notifyPrefs());

  // Same I2C bus as touch/RTC, so no Wire.begin() here either - see Imu.h.
  if (imu.begin()) {
    Serial.printf("IMU OK  QMI8658 @ 0x%02X\n", imu.address());
  } else {
    Serial.println("IMU not found");
  }

  // Step sampling gets its own task for the same reason touch did: loop()'s
  // period is set by display.flush(), and a sensor with a deadline cannot be
  // serviced on that schedule. Started unconditionally — with no IMU it simply
  // idles — so the Run app never has to care whether the task exists. See
  // StepSampler.h for the full account.
  stepSampler.begin(&imu);
  Serial.printf("Step sampler task started @ %dHz\n", STEP_SAMPLE_HZ);

  // Radio last. begin() auto-connects if a network was saved, and returns
  // immediately either way.
  //
  // Except on a notification check: the scan, the association and NTP would
  // cost more radio time than the whole BLE window, for nothing the check
  // needs. Net::begin() reads wifiEnabled once, so it is flipped in RAM for
  // that one call and put straight back — nothing in between saves settings.
  // endQuietWake() brings the radio up if the user picks the watch up.
  if (batchBoot && settings.wifiEnabled) {
    settings.wifiEnabled = false;
    net.begin(&settings, &wallClock);
    settings.wifiEnabled = true;
    quietWifiHeld = true;
    Serial.println("WiFi held off for the notification check");
  } else {
    net.begin(&settings, &wallClock);
    Serial.printf("WiFi %s\n", settings.hasWifi() ? settings.wifiSsid : "(no saved network)");
  }

  // BLE records intent only — the stack comes up on the first update() if the
  // user had it switched on. Deliberately after WiFi: both radios allocate
  // from the same heap, and WiFi failing to start is the worse outcome, so it
  // gets first claim.
  bt.begin(&settings);
  // Report what begin() actually decided, not what the saved setting says —
  // the crash guard can overrule it, and printing "enabled at boot" one line
  // after "not auto-starting" is how you waste an hour reading the wrong log.
  Serial.printf("BLE  %s\n", bt.wanted() ? "starting"
                           : settings.btEnabled ? "held off by crash guard"
                                                : "off");

  apps.begin(&display);

  // Every shared subsystem, handed over once. AppManager::add() passes this to
  // each app's attach(), which is what lets a generated registration line be
  // identical for an app nobody has seen before. Must precede the first add().
  SystemServices services;
  services.clock    = &wallClock;
  services.net      = &net;
  services.bt       = &bt;
  services.ams      = &ams;
  services.settings = &settings;
  services.battery  = &battery;
  services.imu      = &imu;
  services.steps    = &stepSampler;
  services.buzzer   = &buzzer;
  services.alarms   = &alarms;
  services.notifications = &notifications;
  services.ancs     = &ancs;
  apps.setServices(services);

  // Core apps first, so their indices are stable no matter what got bundled.
  int8_t iWatch    = apps.add(&watchFace);
  int8_t iMenu     = apps.add(&menu);
  int8_t iSettings = apps.add(&settingsApp);
  int8_t iUpdate   = apps.add(&updateApp);
  int8_t iStore    = apps.add(&storeApp);
  int8_t iInstalled = apps.add(&installedApp);
  (void)iStore;

  // Then whatever this build includes. One line, regardless of how many.
  registerGeneratedApps(apps, menu);

  // Then whatever is installed on the filesystem. These were never compiled
  // in — they are text files in /apps that arrived after this firmware was
  // built, which is the entire point of the exercise.
  {
    uint32_t heapBefore  = ESP.getFreeHeap();
    uint32_t psramBefore = ESP.getFreePsram();
    uint8_t  scripted    = ScriptApps::registerAll(apps);
    Serial.printf("[lua] %u script app(s); registry cost %dB heap, %dB PSRAM\n",
                  scripted,
                  (int)heapBefore  - (int)ESP.getFreeHeap(),
                  (int)psramBefore - (int)ESP.getFreePsram());
  }

  // Cross-app wiring, which stays here because it is the one thing a catalog
  // entry cannot describe: these are indices into a list whose contents depend
  // on what was bundled.
  watchFace.setMenuApp(iMenu);
  watchFace.setSettingsApp(iSettings);
  settingsApp.setUpdateApp(iUpdate);
  settingsApp.setInstalledApp(iInstalled);

  // Ota is not in SystemServices on purpose — see the note in App.h.
  settingsApp.setOta(&ota);
  updateApp.setOta(&ota);

  // Power off / restart, for Settings > Power. Handed over the same way and
  // for the same reason as Ota: these end the running firmware, so they go to
  // the one app the user drives directly, not into SystemServices where every
  // installed script could reach them.
  settingsApp.setPowerHandlers(shutDown, reboot);

  // The store needs the launcher so it can clear a hide entry when the slot
  // it belonged to is freed for reuse. See MenuApp::unhide().
  storeApp.attachMenu(&menu);
  installedApp.attachMenu(&menu);
  AppStore::alarmTable() = &alarms;
  // App sounds belong to the app on screen: leaving it silences them.
  apps.setOnSwitch([]() { buzzer.stop(Buzzer::Voice::App); });
  alarmOverlay.begin(&display, &wallClock, &alarms, &apps);
  notifyOverlay.begin(&display, &notifications, &alarms, &buzzer, &apps, &ancs);
  catalog.begin(&net);
  storeApp.attachCatalog(&catalog);

  // Off unless WEB_EDIT is built in, and off until started from Settings even
  // then — begin() only hands it the network, it does not open a socket.
  webEdit.begin(&net);
  webEdit.setAppHooks(webCreateApp, webSlotsFree, AppManager::MAX_APPS);
  webEdit.setLuaCheck(webCheckLua);
  webEdit.setAppAdopt(webAdoptApp);
  webEdit.setAppMeta(webReloadMeta);
  webEdit.setUninstall(webUninstallApp);
  webEdit.setRunHook(webRunApp);
  webEdit.setSettings(&settings, webApplySettings);
  settingsApp.attachWebEdit(&webEdit);

  watchFace.setBatteryPercent(battery.percent());
  ams.begin(&bt);
  ancs.begin(&bt, &notifications, &alarms);
  bt.setBatteryLevel(battery.percent());

  menu.hide(iWatch);
  menu.hide(iMenu);
  // Reached from Settings, not the launcher. A row for it between Music and
  // Snake would be the wrong place to look for it, and the wrong thing to tap
  // by accident.
  menu.hide(iUpdate);
  // Same for Installed Apps: it is Settings > Installed Apps, not a launcher row.
  menu.hide(iInstalled);

  Serial.printf("Apps: %u registered\n", apps.count());

  apps.switchTo(iWatch);

  // Starts the inactivity clock from boot, not from the first touch — a watch
  // left untouched after a firmware flash should still fall asleep on
  // schedule rather than staying lit until someone finally taps it.
  lastActivityMs = millis();

  // Alarm timer wake: wait for the alarm in light sleep, screen off. The
  // deep-sleep promotion will not fire again this close to the alarm (see
  // AlarmSchedule::deepSleepFor), and the ring wakes the screen.
  //
  // Notification check: the same dark light sleep, while BLE reconnects and
  // the phone re-sends; updateQuietWake() decides when it is over.
  if (timerBoot) enterSleep();
  if (batchBoot) {
    quietBoot = true;
    quietWake = true;
  }

  Serial.println("Ready");
}

// TEMPORARY: prints every gesture so we can see which physical swipe the
// chip reports as which direction. Remove once TOUCH_SWAP_XY / TOUCH_INVERT_*
// are confirmed and TOUCH_GESTURE_DEBUG goes back to 0.
void logEvent(const InputEvent &e) {
  Serial.printf("[input] %-11s at %3d,%3d\n", Input::nameOf(e.type), e.x, e.y);
}

// ---------------------------------------------------------------------------
// Dev server hooks.
//
// WebEdit.h deliberately includes neither AppScript.h nor AppStore.h:
// AppSettings.h includes WebEdit.h and sits ABOVE both in this file's include
// order, so pulling them in there would build a cycle. The two operations it
// needs are handed over from here instead — the same arrangement, and for the
// same reason, as settingsApp.setPowerHandlers(shutDown, reboot).
//
// AppStore::install is reused rather than reimplemented: it already validates
// the id, refuses a duplicate, takes a ScriptApps slot, writes both files,
// binds the app and unwinds cleanly on every failure path. A second copy of
// that sequence is a second chance to get it subtly wrong.
const char *webCreateApp(const char *id, const char *json,
                                const char *lua) {
  AppStore::Result r = AppStore::install(apps, id, json, lua);
  return (r == AppStore::Result::Ok) ? nullptr : AppStore::resultText(r);
}

// Register an app that is on the filesystem but not in AppManager.
//
// This is ScriptApps::registerAll's per-folder body, for one id, at runtime.
// registerAll only runs at boot, so without this an app created by UPLOADING
// into a new folder stays invisible until the next restart — the files are
// there, nothing ever calls apps.add(), and the launcher has no idea.
//
// Returns a short note for the HTTP response, or nullptr when there is nothing
// to say. Already-registered is the common case and says nothing: editing an
// existing app must not start announcing itself.
const char *webAdoptApp(const char *id) {
  if (!id || !id[0]) return nullptr;
  if (apps.indexOf(id) >= 0) return nullptr;      // already live

  // A folder without a main.lua is not an app yet — uploading app.json first
  // is a perfectly ordinary order to work in, and ScriptApp::begin would
  // refuse anyway. Say nothing and let the main.lua upload adopt it.
  char luaPath[48];
  snprintf(luaPath, sizeof(luaPath), "/apps/%s/main.lua", id);
  if (!LittleFS.exists(luaPath)) return nullptr;

  ScriptApp *slot = ScriptApps::acquire();
  if (!slot) return "no script slot";

  if (!slot->begin(id)) { slot->release(); return "no main.lua"; }

  // add() re-validates the id and rejects duplicates against every registered
  // app, compiled ones included — so a folder named after a native app is
  // refused here rather than shadowing it.
  if (apps.add(slot) < 0) { slot->release(); return "could not register"; }

  Serial.printf("[web] adopted \"%s\" into the launcher\n", id);
  return "added to launcher";
}

// Delete an app from the dev server. The store's uninstall is the ONLY correct
// way: it unregisters the app (closing its Lua state before the files go),
// clears its launcher entry, its NVS namespace and its alarms. A raw
// removeDir would leave all of that behind — see WebPaths::classifyDelete.
//
// One case uninstall cannot handle: a folder on disk that was never
// registered (an app.json with no main.lua yet, or a leftover). There is
// nothing to unregister, so remove the folder and clear the same per-app
// state uninstall would have, so a later app under this id starts clean.
const char *webUninstallApp(const char *id) {
  const AppStore::Result r = AppStore::uninstall(apps, menu, id);
  if (r == AppStore::Result::Ok) return nullptr;
  if (r != AppStore::Result::NotFound) return AppStore::resultText(r);

  char dir[32];
  snprintf(dir, sizeof(dir), "/apps/%s", id);
  if (!Vfs::removeDir(dir)) return "delete failed";
  AppStore::clearStorage(id);
  if (Alarms *al = AppStore::alarmTable()) al->removeAllFor(id);
  Serial.printf("[web] removed unregistered app folder %s\n", dir);
  return nullptr;
}

// The dev server's Run button: open the app, or restart it if it is already
// on screen (AppManager::relaunch). Counts as user activity and wakes the
// screen, because running an app nobody can see is not what anyone meant.
//
// Refused while an alarm rings. The overlay owns the screen and every gesture
// then, and switching the app underneath it would change what the user
// returns to without them seeing it happen.
const char *webRunApp(const char *id) {
  const int8_t idx = apps.indexOf(id);
  if (idx < 0) return "not in the launcher -- save its main.lua first";
  if (alarms.ringing()) return "an alarm is ringing -- dismiss it on the watch first";
  lastActivityMs = millis();
  if (asleep) wakeUp();
  apps.relaunch(idx);
  return nullptr;
}

// The side effects of a settings change from the dev server — the same calls
// the Settings screens make when you change these on the watch. Everything
// not handled here (the sleep timeouts, the stride, wifiAuto) is read live
// from `settings` wherever it is used, so storing it was enough.
void webApplySettings(uint32_t changed, int16_t tzBeforeEff) {
  // Asleep, the backlight is off on purpose; wakeUp() restores
  // settings.backlight, which already holds the new value.
  if ((changed & WebSettings::CH_BACKLIGHT) && !asleep) display.setBacklight(settings.backlight);

  if (changed & (WebSettings::CH_VOLUME | WebSettings::CH_SOUND | WebSettings::CH_APP_SOUND)) {
    buzzer.setVolume(settings.effectiveVolume());
    buzzer.setMuted(Buzzer::Voice::Alarm, !settings.soundEnabled);
    buzzer.setMuted(Buzzer::Voice::App,   !settings.appSoundEnabled);
  }

  // enable() only records intent; the stack comes up on bt.update(), behind
  // the same crash-guard breadcrumb as a boot with Bluetooth on.
  if (changed & WebSettings::CH_BT) { if (settings.btEnabled) bt.enable(); else bt.disable(); }

  // The store's policy is a copy; the power mode is read live, so it needs
  // nothing here.
  if (changed & WebSettings::CH_NTF_PREFS) notifications.setPrefs(settings.notifyPrefs());

  // The RTC holds LOCAL time, so a new offset has to move the clock by the
  // difference right now — exactly what SettingsApp::applyTzShift does —
  // or the new zone only shows up at the next NTP sync (and there is no NTP
  // while the hotspot is up).
  if (changed & (WebSettings::CH_TZ | WebSettings::CH_DST)) {
    const int16_t delta = (int16_t)(settings.effectiveTzMinutes() - tzBeforeEff);
    if (delta != 0 && wallClock.valid()) {
      wallClock.set(Clock::fromUnix(
          (uint32_t)((int32_t)wallClock.unixLocal() + (int32_t)delta * 60)));
    }
  }

  display.markDirty();
}

// An app.json was just saved from the dev server. Re-read it into the live
// ScriptApp so the new "needs" (and name) apply the next time the app is
// opened — without this, grants were fixed at registration and only a reboot
// picked up a change. removable() is how AppStore tells a ScriptApp from a
// compiled app too; native apps have no app.json to reload.
const char *webReloadMeta(const char *id) {
  const int8_t idx = apps.indexOf(id);
  if (idx < 0) return nullptr;                  // not registered (yet)
  App *a = apps.at(idx);
  if (!a || !a->removable()) return nullptr;
  ScriptApp *s = static_cast<ScriptApp *>(a);
  const uint16_t before = s->grants();
  s->reloadMeta();
  Serial.printf("[web] reloaded app.json for \"%s\" (grants 0x%03x -> 0x%03x)\n",
                id, (unsigned)before, (unsigned)s->grants());
  display.markDirty();   // a renamed app shows its new name in the launcher
  if (s->grants() == before) return nullptr;    // nothing the app would notice
  return apps.current() == a ? "permissions updated -- leave and re-open the app"
                             : "permissions updated";
}

// Parse a .lua file without running it, and report what the compiler says.
//
// lua_load COMPILES; lua_pcall is what would execute. LuaVm::open does both in
// that order (see luaL_loadbufferx then lua_pcall there) — this stops after the
// first, so nothing in the file can run. No libraries are opened either, so
// even a chunk that somehow executed would find an empty world.
//
// STREAMED through lua_load's reader callback rather than read into a buffer.
// The whole point of the window in AppFiles and of Vfs::bytesMatch is not
// materialising a file to answer a question about it, and a 64KB upload is
// 64KB on the heap WiFi is already using. This parses straight off flash
// through 512 bytes of stack.
struct LuaFileChunk {
  File f;
  char buf[512];
};

static const char *luaFileReader(lua_State *L, void *ud, size_t *size) {
  (void)L;
  LuaFileChunk *c = (LuaFileChunk *)ud;
  const int n = c->f.read((uint8_t *)c->buf, sizeof(c->buf));
  if (n <= 0) { *size = 0; return nullptr; }
  *size = (size_t)n;
  return c->buf;
}

const char *webCheckLua(const char *path) {
  static char err[180];

  LuaFileChunk c;
  c.f = LittleFS.open(path, "r");
  if (!c.f) return nullptr;          // nothing useful to say about an unreadable file

  // NOT luaL_newstate(). That uses Lua's default allocator, which is plain
  // realloc — the ~240KB INTERNAL heap that WiFi and BLE compete for, and this
  // runs while WiFi is mid-upload. Parsing a large file there is how you take
  // the radio down with you.
  //
  // LuaVmDetail::allocFn is the one LuaVm itself uses: PSRAM first (8MB of it),
  // internal only as a fallback, and a hard ceiling. Borrowing ScriptApp's
  // MEM_CAP rather than inventing a number means a file that parses here will
  // also fit when the app actually loads it — the check is answering the same
  // question under the same budget.
  LuaVmDetail::Alloc alloc;
  alloc.used = alloc.peak = 0;
  alloc.cap  = ScriptApp::MEM_CAP;

  lua_State *L = lua_newstate(LuaVmDetail::allocFn, &alloc);
  if (!L) { c.f.close(); return nullptr; }

  const int rc = lua_load(L, luaFileReader, &c, path, "t");
  const char *msg = nullptr;
  if (rc != LUA_OK) {
    const char *m = lua_tostring(L, -1);
    strlcpy(err, m ? m : "syntax error", sizeof(err));
    msg = err;
  }
  lua_close(L);
  c.f.close();
  return msg;
}

// The SMALLER of the two ceilings, because either one stops a create, and a
// count that only watched one of them would promise room that is not there.
// Both ceilings, smaller wins. Since ScriptApps::MAX is defined AS
// MAX_APPS, and every script app also holds an AppManager slot, `scr` can
// never be the smaller one — so this resolves to AppManager's count, which is
// the single number the dev server shows. The min() stays because it is what
// makes that true by construction rather than by assumption, and it is what
// would catch the two drifting apart again.
uint8_t webSlotsFree() {
  const uint8_t live = apps.liveCount();
  const uint8_t used = ScriptApps::inUse();
  const uint8_t mgr = (AppManager::MAX_APPS > live)
                        ? (uint8_t)(AppManager::MAX_APPS - live) : 0;
  const uint8_t scr = (ScriptApps::MAX > used)
                        ? (uint8_t)(ScriptApps::MAX - used) : 0;
  return mgr < scr ? mgr : scr;
}

void loop() {
  const uint32_t now = millis();

  // 0. PWR button — polled ahead of everything else so a shutdown request
  //    can't be starved by a busy app. SYS_OUT reads LOW while the button is
  //    physically held down. A tap toggles sleep; a hold past LONG_PRESS_MS
  //    shuts down outright, and that branch doesn't care whether the watch
  //    was asleep or awake when the hold started.
  bool buttonDown = (digitalRead(SYS_OUT) == LOW);
  if (buttonDown && !pressing) {
    pressing = true;
    pressStart = now;
  } else if (!buttonDown && pressing) {
    pressing = false;
    unsigned long heldMs = now - pressStart;
    // Ignored while an alarm rings: only the overlay's buttons act on it,
    // and sleeping mid-ring would hide them.
    if (heldMs >= DEBOUNCE_MS && heldMs < LONG_PRESS_MS && !alarms.ringing()) {
      lastActivityMs = now;
      // A tap that wakes the watch makes a notification check a real wake.
      // One that puts it to sleep (say, over a banner) leaves the check to
      // finish and deep-sleep on its own.
      if (asleep) { endQuietWake(); wakeUp(); } else enterSleep();
    }
  } else if (buttonDown && pressing && (now - pressStart) >= LONG_PRESS_MS) {
    shutDown();
  }

  // 1. Input — polled every loop so gestures stay responsive. While asleep
  //    the touch chip still gets polled (it's the only other wake source we
  //    have), but the event is consumed here rather than handed to
  //    apps.handle() — otherwise a wake-up tap could double as a tap on
  //    whatever button happened to be under your finger when the screen
  //    was still on. This holds at both sleep tiers: deep sleep never slows
  //    touch polling down (see the comment on deepAsleep above), so wake
  //    latency doesn't change when the deeper tier kicks in.
  InputEvent ev = input.poll(now);
  if (ev) {
    lastActivityMs = now;
    // Any touch during a notification check means someone is using the
    // watch: Wi-Fi comes back and it sleeps on the normal timers.
    endQuietWake();
    if (asleep) {
      wakeUp();
    } else {
      //logEvent(ev);          // TEMPORARY: remove once the mapping is confirmed
      // While ringing, every gesture belongs to the overlay — including
      // swipe-up, which must not become "back" in the app underneath. Then
      // the notification banner, if one is up and the gesture is its own.
      if (alarms.ringing()) alarmOverlay.handle(ev, now);
      else if (!notifyOverlay.handle(ev, now)) apps.handle(ev);
    }
  }

  // 1b. Sleep transitions driven by elapsed time rather than an event.
  //     - Awake + idle past settings.sleepTimeoutSec -> light sleep, same as
  //       a PWR tap. lastActivityMs was just updated above if this tick had
  //       input, so this only fires on a tick that truly had none.
  //     - Already light-asleep past settings.deepSleepTimeoutSec -> deep
  //       sleep.
  //     Both timeouts are user-adjustable (Settings > Display > Sleep) and
  //     each has its own on/off switch — settings.sleepEnabled /
  //     deepSleepEnabled — checked here rather than by feeding the stepper a
  //     sentinel timeout, so "off" can never be reached by accident by
  //     stepping a value to zero.
  //     Not during a notification check: that window has its own end, in
  //     updateQuietWake(), and the deep-sleep timeout (15 s at the least)
  //     could otherwise cut it off before the phone has even reconnected.
  if (settings.sleepEnabled && !asleep &&
      (now - lastActivityMs) >= (unsigned long)settings.sleepTimeoutSec * 1000UL) {
    enterSleep();
  } else if (settings.deepSleepEnabled && asleep && !deepAsleep && !quietWake &&
             (now - sleepStartedMs) >= (unsigned long)settings.deepSleepTimeoutSec * 1000UL) {
    enterDeepSleep();
  }

  // 2. Time. Cheap: re-reads the RTC once a second, interpolates from
  //    millis() in between.
  wallClock.tick(now);

  // 2b. Alarms. Outside every sleep guard: this is what wakes the watch.
  //     While ringing, the inactivity clock is held at zero so light sleep
  //     cannot hide the overlay, and deep sleep is refused in
  //     enterDeepSleep() as well.
  if (alarms.update(now)) {
    endQuietWake();   // an alarm is a real wake, whatever booted the watch
    if (asleep) wakeUp();
    alarmOverlay.opened(now);
  }
  if (alarms.ringing()) {
    lastActivityMs = now;
    if (!asleep) alarmOverlay.update(now);
  }

  // 2c. Notification banner. Outside every sleep guard for the same reason:
  //     a new banner lights the screen (Instant mode's light sleep, or a
  //     notification check that found something new). It never opens while
  //     an alarm rings — the store holds it until the alarm is done — and
  //     it holds off sleep while it is up, as the alarm overlay does.
  if (notifyOverlay.update(now) && asleep) wakeUp();
  if (notifyOverlay.active()) lastActivityMs = now;
  updateQuietWake(now);
  buzzer.update(now);

  // 3. Network state machine. Never blocks; returns quickly when idle. Run
  //    here as well as inside Settings so a connection can come up while the
  //    user is looking at the watch face.
  net.update(now);

  // 3b. Bluetooth. Same contract as Net: never blocks, returns immediately
  //     when idle. It has to be pumped from here rather than from Settings
  //     because advertising must keep running while you're on the watch face.
  bt.update(now);

  // 3c. AMS. Idles to nothing until the link is bonded, then does its GATT
  //     discovery ONCE — that one call blocks for a few hundred ms and is the
  //     only place in the loop that does. Everything after is notifications.
  ams.update(now);

  // 3c'. ANCS. Same pattern and same one-off blocking discovery as AMS, a
  //      little later so the two never land in one frame. Then it drains
  //      the phone's events into the store, a couple of fetches per tick.
  ancs.update(now);

  // 3d. Battery. Samples on its own timer (BATTERY_SAMPLE_MS) and only
  //     reports back when the displayed percentage actually moves, so this
  //     costs nothing on the frames in between.
  if (battery.update(now)) {
    watchFace.setBatteryPercent(battery.percent());
    bt.setBatteryLevel(battery.percent());
    display.markDirty();
  }

  // 4. Logic — frozen while asleep. Nothing here accumulates per-tick state
  //    that would need to "catch up": every App::update() just compares
  //    against the last known value (clock second, connection state, ...),
  //    so a gap while asleep is invisible the moment it resumes.
  if (!asleep) apps.update(now);

  // 5. Render + present, frame-rate limited, and only when something changed.
  //    A still watch face costs nothing: no drawing, no SPI traffic. Asleep
  //    skips this outright — wakeUp() already forced a markDirty(), so the
  //    first frame back is a real one, not a stale one re-sent.
  if (!asleep && display.isDirty() && (now - lastFrameMs) >= FRAME_INTERVAL_MS) {
    lastFrameMs = now;
    if (alarms.ringing()) {
      alarmOverlay.render(display.gfx());
    } else {
      apps.render();
      notifyOverlay.render(display.gfx());   // over the app; nothing when idle
    }
    display.flush();
  }

  // 6. OTA. Deliberately AFTER the render, and deliberately outside the
  //    !asleep guard.
  //
  //    After, because the two calls in here that block — the manifest GET and
  //    Update.end() — should happen with the frame that announced them already
  //    on the panel. Pumped before rendering, the screen would still show the
  //    previous frame throughout, and the watch would look like it ignored the
  //    tap.
  //
  //    Outside the sleep guard, because a download has to survive the screen
  //    going dark: a 2MB transfer takes long enough that a user who taps
  //    install and then puts their wrist down would otherwise come back to a
  //    stalled update. It also keeps the boot-confirmation timer running, so a
  //    watch that is asleep at the 20 second mark still marks its firmware
  //    good instead of rolling back the next time it reboots.
  //
  //    Costs nothing when idle: one enum comparison.
  ota.update(now);

  // 7. App store downloads. Same placement reasoning as OTA — the one blocking
  //    call in here is the catalog GET, and it should happen with the frame
  //    that announced it already on the panel. Outside the sleep guard so a
  //    download survives the screen going dark. One enum comparison when idle.
  catalog.update(now);

  // 8. Dev server, when built in AND started from Settings. Pumped here rather
  //    than on its own task so every LittleFS access stays on one thread — see
  //    the long note at the top of WebEdit.h. Compiles to nothing when the
  //    flag is off; one bool test when it is on and not running.
  webEdit.update(now);

  //delay(2);   // yields to WiFi/BLE housekeeping tasks
}

// Last chance to do anything before power drops. Persist settings, blank the
// screen so it doesn't hold a stale frame, then drop the SYS_EN latch —
// that's what actually cuts battery power. The while(true) below is a
// backstop in case power lingers for a few instructions after the latch
// drops.
void shutDown() {
  Serial.println("Powering off...");
  settings.save();
  display.setBacklight(0);
  digitalWrite(SYS_EN, LOW);
  while (true) delay(1000);
}

// Same contract as shutDown() — persist, go dark, don't come back — except the
// power stays on. Reachable from Settings > Power > Restart; there is no button
// gesture for it, because PWR already spends its tap on sleep and its hold on
// shutdown.
//
// The backlight goes off first so the panel doesn't sit on a stale frame for
// the second or so the boot takes before display.begin() clears it. esp_restart
// rather than ESP.restart for the same reason Ota.h uses it: it's the IDF call
// the Arduino wrapper forwards to, and Ota.h is already the precedent here.
//
// WHAT THIS DOES NOT DO is check whether restarting right now is safe — a
// restart inside Ota's post-update confirmation window rolls the update back
// (see Ota::begin). That check belongs with the UI that offers the button, not
// here: this is the mechanism, and AppSettings::powerBlocked() is the policy.
void reboot() {
  Serial.println("Restarting...");
  settings.save();
  display.setBacklight(0);
  delay(50);            // let the NVS write and the last UART line drain
  esp_restart();
}

// Backlight off, rendering paused. See the comment on `asleep` above for why
// this is a software state rather than esp_light_sleep_start(): the button
// this would need to wake on isn't wired to a pin the sleep peripherals can
// see. WiFi/BLE/RTC keep running at full power here — this tier is about
// instant re-wake, not maximum savings. That comes from enterDeepSleep(),
// promoted automatically after settings.deepSleepTimeoutSec of unbroken
// light sleep (skipped entirely if settings.deepSleepEnabled is off).
void enterSleep() {
  asleep = true;
  sleepStartedMs = millis();
  display.setBacklight(0);
  buzzer.stop(Buzzer::Voice::App);   // no app sound with the screen off; alarms unaffected
  // A banner is for a lit screen. PWR during a call means "quiet", as on a
  // phone: this also stops the call ring. The notification itself stays.
  notifyOverlay.dismiss();
  //esp_light_sleep_start() // untested; may cause wifi and ble to disconnect
  Serial.println("Sleeping (tap PWR or the screen to wake)");
}

// Only reached from inside light sleep, once it's run long enough that the
// user almost certainly isn't about to glance at the watch again in the next
// few seconds. This is the ESP32's real deep sleep: CPU, WiFi and BLE are
// powered down and only the RTC domain watches the touch INT pin. Waking is a
// full reboot through setup(), so the tap that wakes it is not delivered to
// any app, and WiFi/BLE reconnect from scratch.
void enterDeepSleep() {
  // Real deep sleep ends in a full reboot, so never enter it while an update
  // is downloading or waiting to be confirmed (a reboot there rolls it back).
  // Stay in light sleep and try again on a later tick.
  if (ota.busy() || ota.awaitingConfirm() || catalog.busy()) return;

  // Nor while the dev server is up, on the hotspot or a router: deep sleep
  // powers the radio down, so the network (or the lease) and the session
  // vanish mid-edit. Light sleep is fine — the screen goes dark and the
  // watch keeps serving. The idle timeout still ends the server on its own,
  // and the next tick after that is free to deep-sleep.
  if (webEdit.running()) return;

  // Instant notifications: not while the phone is connected — deep sleep
  // would drop the link, and the link is the point. Light sleep carries on
  // and this is asked again every tick, so the moment the phone goes away
  // the watch deep-sleeps as usual.
  if (notifyHoldsLink()) return;

  // Alarms: never while ringing, never when the next one is too close to
  // survive a reboot, and otherwise arm a timer that wakes us a little early
  // (the RTC slow clock drifts; the real PCF85063 time takes it from there).
  if (alarms.ringing()) return;
  const uint32_t alarmSec = wallClock.valid()
      ? AlarmSchedule::deepSleepFor(wallClock.unixLocal(), alarms.nextFire())
      : UINT32_MAX;
  if (alarmSec == 0) return;

  // Notifications: wake sooner than that for a batch, if one is due first.
  // Needs no valid clock — it is a plain interval.
  uint32_t sleepSec = alarmSec;
  bool forBatch = false;
  if (notifyWantsTimerWake()) {
    const uint32_t batchSec = (uint32_t)settings.notifyBatchMin * 60UL;
    if (batchSec < sleepSec) { sleepSec = batchSec; forBatch = true; }
  }

  deepAsleep = true;
  Serial.println("Deep sleep (tap the screen to wake)");
  if (sleepSec != UINT32_MAX)
    Serial.printf("%s wake armed in %lus\n", forBatch ? "Notification check" : "Alarm",
                  (unsigned long)sleepSec);
  // Nothing can have changed on a notification check nobody touched, and
  // save() rewrites every key — once per batch would be dozens of flash
  // writes a day for nothing.
  if (!quietBoot) settings.save();
  rtcTimerWakeFor = forBatch ? WAKE_FOR_BATCH : WAKE_FOR_ALARM;
  Serial.flush();

  display.setBacklight(0);
  display.sleepPanel();

  // Wake source: the CST816's INT line (GPIO14, active LOW). This is NOT
  // esp_sleep_enable_touchpad_wakeup() — that is for the S3's own capacitive
  // touch pins, and the screen's touch is an I2C chip that only signals
  // through this pin.
  rtc_gpio_pullup_en((gpio_num_t)PIN_TP_INT);
  rtc_gpio_pulldown_dis((gpio_num_t)PIN_TP_INT);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_TP_INT, 0);
  if (sleepSec != UINT32_MAX) {
    esp_sleep_enable_timer_wakeup((uint64_t)sleepSec * 1000000ULL);
  }

  // Buzzer pin LOW and held, so it neither sounds nor draws current.
  buzzer.holdForDeepSleep();

  // GPIOs float in deep sleep unless held. SYS_EN dropping would cut battery
  // power outright; TP_RST dropping would hold the touch chip in reset so it
  // could never raise INT; BL floating can leave the backlight glowing.
  // setup() releases all three.
  // BL is owned by LEDC, which Arduino's digitalWrite() refuses to touch;
  // take it back as a plain GPIO first.
  gpio_reset_pin((gpio_num_t)PIN_LCD_BL);
  gpio_set_direction((gpio_num_t)PIN_LCD_BL, GPIO_MODE_OUTPUT);
  gpio_set_level((gpio_num_t)PIN_LCD_BL, 0);
  gpio_hold_en((gpio_num_t)SYS_EN);
  gpio_hold_en((gpio_num_t)PIN_TP_RST);
  gpio_hold_en((gpio_num_t)PIN_LCD_BL);
  // SYS_EN is GPIO41, a digital pad. On the S3, gpio_hold_en() alone does not
  // keep a digital pad held through deep sleep — this global switch is also
  // required, or the latch drops and battery power is cut.
  gpio_deep_sleep_hold_en();

  esp_deep_sleep_start();   // does not return — waking runs setup() again
}

// Reverses BOTH tiers unconditionally, not just whichever one was active.
// Calling deepSleepResume() on a watch that never reached deep sleep is a
// harmless no-op inside Net/Bt (see those files), and doing it unconditionally
// here means wakeUp() never has to duplicate the light/deep distinction that
// enterSleep()/enterDeepSleep() already track.
void wakeUp() {
  bool wasDeep = deepAsleep;
  asleep = false;
  deepAsleep = false;

  if (wasDeep) {
    net.deepSleepResume();
    bt.deepSleepResume();
  }

  display.setBacklight(settings.backlight);
  // Nothing rendered while asleep, so the framebuffer is however it looked
  // right before the backlight went dark. Force a real frame rather than
  // relying on some App::update() noticing a change on its own.
  display.markDirty();
  Serial.println(wasDeep ? "Awake (resuming from deep sleep)" : "Awake");
}

// A notification check became a real wake: the user touched the watch, or
// an alarm went off. Wi-Fi comes back the way a tap wake would have brought
// it up (setEnabled(true) scans and joins the saved network), and from here
// on the watch sleeps on the normal timers. Harmless to call at any time.
void endQuietWake() {
  if (!quietBoot) return;
  quietBoot = false;
  if (quietWake) Serial.println("[notify] check interrupted - normal wake");
  quietWake = false;
  if (quietWifiHeld) {
    quietWifiHeld = false;
    net.setEnabled(true);
  }
}

// The end of a notification check nobody touched. Three ways out, all timed
// (see NOTIFY_QUIET_* in Config.h): the phone never came back, ANCS is up and
// the store has gone still, or the link has been up long enough regardless.
// Never while a banner is up or an alert is still settling — the banner's
// own timeout ends that. Then straight back to deep sleep; if that is refused
// (an alarm too close, Instant mode now holding a live link) the watch simply
// stays in light sleep under the normal timers.
void updateQuietWake(uint32_t now) {
  if (!quietWake) return;

  if (!quietLinkAt && bt.connected() && bt.paired()) {
    quietLinkAt = now ? now : 1;
    Serial.printf("[notify] phone back after %lums\n", (unsigned long)now);
  }
  // The still-clock only starts once ANCS is up: before that, a quiet store
  // means nothing has been asked for yet, not that nothing is coming.
  if (!ancs.available()) {
    quietStillAt = now;
  } else if (notifications.generation() != quietGen) {
    quietGen = notifications.generation();
    quietStillAt = now;
  }

  if (notifyOverlay.active() || notifications.alertPending() || alarms.ringing()) return;

  const char *why = nullptr;
  if (!quietLinkAt) {
    if (now >= NOTIFY_QUIET_NO_LINK_MS) why = "phone did not reconnect";
  } else if (ancs.available() && now - quietStillAt >= NOTIFY_QUIET_SETTLE_MS) {
    why = "delivered";
  } else if (now - quietLinkAt >= NOTIFY_QUIET_LINK_MAX_MS) {
    why = "window over";
  }
  if (!why) return;

  quietWake = false;
  Serial.printf("[notify] check done (%s, %u stored, %u unread)\n", why,
                (unsigned)notifications.count(), (unsigned)notifications.unread());
  if (!asleep) enterSleep();
  if (settings.deepSleepEnabled) enterDeepSleep();
  // Still here: deep sleep was refused (an alarm too close, or Instant mode
  // holding a live link) or is off. The watch stays up for a while, so it
  // needs Wi-Fi back; otherwise it could sit without NTP or OTA for as long
  // as the phone stays connected.
  endQuietWake();
}