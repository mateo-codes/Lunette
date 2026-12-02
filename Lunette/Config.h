#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// Hardware configuration — Waveshare ESP32-S3-Touch-LCD-1.69
// ---------------------------------------------------------------------------

// Display (ST7789, SPI)
#define PIN_LCD_DC    4
#define PIN_LCD_CS    5
#define PIN_LCD_SCK   6
#define PIN_LCD_MOSI  7
#define PIN_LCD_RST   8
#define PIN_LCD_BL    15

// Touch (CST816, I2C)
#define PIN_TP_SCL    10
#define PIN_TP_SDA    11
#define PIN_TP_RST    13
#define PIN_TP_INT    14

// Real-time clock (PCF85063A) — shares the I2C bus with the touch panel, so
// it uses PIN_TP_SDA / PIN_TP_SCL and no pins of its own. If Clock reports
// "not found", run the I2C scan that Lunette.ino prints at boot and check
// what address actually answers; some board revisions differ.
#define RTC_I2C_ADDR  0x51

// Battery voltage sense. GPIO1 sits on a 200k/100k divider (R3/R7) between
// B+ and GND per Waveshare's schematic for this board, so the pin sees 1/3 of
// pack voltage — that factor is undone in Battery.h, not here, since it's a
// property of the reading, not the pin. There is no fuel-gauge IC on this
// board (the charge chip is an ETA6098, charger only), so ADC sensing is the
// only way to know the level.
#define PIN_BAT_ADC   1

// Buzzer — PASSIVE, so it needs a PWM tone rather than a level (Buzzer.h).
//
// GPIO42, NOT 33. Waveshare made two revisions of this board (their FAQ has
// the table): the old one had the buzzer on 33, SYS_EN on 35 and SYS_OUT on
// 36; the new one moved them to 42, 41 and 40. This firmware drives SYS_EN=41
// and SYS_OUT=40, so the board is the new revision. On top of that, 33-37 are
// the octal PSRAM lines on an ESP32-S3R8 — PWM on 33 with PSRAM enabled would
// corrupt the framebuffer rather than beep. Confirm with the Buzzer test app.
//
// LOW is silent. Waveshare warns a pin left high keeps the buzzer drawing
// current and heats the LDO, which is why Buzzer::begin() drives it LOW at
// boot and holdForDeepSleep() holds it LOW through deep sleep.
#define PIN_BUZZER    42

// Alarms (Alarms.h / AlarmOverlay.h)
#define ALARM_MAX              16        // total, every owner combined
#define ALARM_MAX_PER_APP      4         // per Lua app; the Alarm app is unlimited
#define ALARM_RING_MAX_MS      (5UL * 60UL * 1000UL)  // then auto-dismiss
#define ALARM_SNOOZE_DEFAULT   9         // minutes
#define ALARM_SNOOZE_MAX       60        // minutes
#define ALARM_LUA_MIN_AFTER    60        // sys.alarm.after() floor, seconds
#define BUZZER_TONE_HZ         2700      // retune from the Buzzer app's sweep
#define BUZZER_VOLUME_DEFAULT  8         // 0..10, Settings > Sound
#define BUZZER_VOLUME_MIN      1         // the stepper floor; "off" is the separate switch
#define BUZZER_VOLUME_MAX      10
#define SOUND_LOOP_MAX_MS      (60UL * 1000UL)  // an app's looping sound stops after this

// Panel geometry
#define SCREEN_W      240
#define SCREEN_H      280

// Rotation decides which physical edge is the top of the watch face - i.e.
// which side the USB-C port ends up on when worn.
//
// IMPORTANT: this rotates the FRAMEBUFFER ONLY. The CST816 reports touches
// and gestures in the touch panel's own fixed physical frame and knows
// nothing about this value. Every time you change LCD_ROTATION you must
// re-derive the TOUCH_* flags below, or taps land in the wrong place and
// swipes point the wrong way.
#define LCD_ROTATION  0 // 0 0r 2 currently set up for left hand placement. 2 would be for right hand placement. (usb-c port always points away from wrist.)

// The ST7789 has 240x320 of memory driving a 240x280 panel, so the visible
// area is offset. Rotation 0/1 uses the first pair, rotation 2/3 the second.
#define PANEL_COL_OFF   0
#define PANEL_ROW_OFF   20
#define PANEL_COL_OFF2  0
#define PANEL_ROW_OFF2  20

// SPI clock for pushing frames. 40 MHz is safe everywhere; try 80000000 once
// everything works — it roughly halves flush time.
#define SPI_SPEED     80000000
                    //80000000

// ---------------------------------------------------------------------------
// System timing
// ---------------------------------------------------------------------------

// Was 60. A full-frame flush (240*280*2 bytes over SPI at SPI_SPEED, see
// above) costs ~13ms in wall-clock time -- measured, not estimated, via the
// isoanim/isonoflush isolation test below. At 60fps, FRAME_INTERVAL_MS is
// ~16ms, which left only ~3ms of idle time per frame for anything else to
// run, including servicing the touch controller's interrupt. An app that
// calls dirty() every tick (any continuous animation) drove flush() at
// nearly that same ~16ms cadence, and CST816Touch::hadPhysicalEvent() gates
// on a single interrupt-flag bool with no queue depth (see Input.h) — a
// second real tap's IRQ landing inside that ~3ms of headroom, or worse,
// during the flush itself, had nowhere to be recorded and was silently
// lost before it ever became a Lua or C++ event. Confirmed on-device: an
// app with update()+dirty() every tick (lua/isoanim) dropped roughly half
// of a slow, deliberate 2-taps/sec test; an identical app whose update()
// did the same per-tick math but only called dirty() once a second
// (lua/isonoflush) dropped none. 30fps roughly doubles the idle headroom
// per frame (~33ms budget vs ~13ms flush cost) without being noticeably
// less smooth for a watch UI. If you still see dropped taps during fast
// continuous animation, that headroom is the first thing to widen further
// — either lower this more, or look at whether flush() can become
// non-blocking (bigger change, not attempted here).
#define TARGET_FPS        30
#define FRAME_INTERVAL_MS (1000 / TARGET_FPS)

// Backlight
#define BACKLIGHT_DEFAULT 200   // 0-255
// The Display stepper's range. 10 is the floor on purpose: 0 is a black
// screen with no way to tap your way back out of it. Shared with the dev
// server's Settings tab (WebSettings.h) so the two can never disagree.
#define BACKLIGHT_MIN     10
#define BACKLIGHT_MAX     255

// Timezone offset range and step, minutes of STANDARD time. The full
// -12:00..+14:00 the IANA database uses, in quarter hours because real
// offsets are not all whole hours (Nepal +5:45, Chatham +12:45). Shared with
// WebSettings.h for the same reason as the backlight range.
#define TZ_MIN_MINUTES    (-720)
#define TZ_MAX_MINUTES    840
#define TZ_STEP_MINUTES   15

// How often Battery.h takes a fresh ADC reading. Pack voltage moves on the
// order of minutes, not frames, so there is nothing to gain from sampling
// every loop — this just burns a few ADC cycles and adds noise to average out.
#define BATTERY_SAMPLE_MS  4000

// ---------------------------------------------------------------------------
// Sleep / power management — see the `asleep` / `deepAsleep` comments in
// Lunette.ino for the two-tier design these drive.
// ---------------------------------------------------------------------------

// Hold the PWR button this long to power off. A press shorter than this is
// a tap, and toggles sleep instead — see loop().
#define LONG_PRESS_MS  1500

// Below this, a release is contact bounce, not an intentional tap. Real
// finger presses are never this short; a noisy button edge can be.
#define DEBOUNCE_MS    30

// No touch, tap, or swipe for this long -> enterSleep() fires on its own,
// same as a PWR tap. 15s matches a typical watch's screen timeout: long
// enough that reading the face doesn't get cut off mid-glance, short enough
// that a wrist left down doesn't burn backlight for no one.
#define INACTIVITY_SLEEP_MS  60000

// Time spent continuously in light sleep before deep sleep kicks in. Not
// tied to inactivity directly — it starts counting from enterSleep(), so a
// wake-then-immediately-sleep (e.g. checking the time) resets it, same as
// the light-sleep timer above.
#define DEEP_SLEEP_AFTER_MS  (1UL * 60UL * 1000UL)  // 1 minute — tune once battery numbers are in

// Both timeouts above are now user-adjustable from Settings > Display >
// Sleep (see Settings.h's sleepTimeoutSec/deepSleepTimeoutSec) — the defines
// above only supply the factory default and the units light/deep sleep are
// still expressed in internally (ms). These bound the on-screen steppers.
// Floors are what keeps a stepper from producing a value the watch can't
// live with: a sleep timeout of 0 would blank the screen the instant it
// draws, and a deep-sleep timeout of 0 would drop WiFi/BLE before the light-
// sleep tier is even visible as its own state.
#define SLEEP_TIMEOUT_MIN_SEC       5
#define SLEEP_TIMEOUT_MAX_SEC       300    // 5 minutes
#define SLEEP_TIMEOUT_STEP_SEC      5
#define DEEP_SLEEP_TIMEOUT_MIN_SEC  15
#define DEEP_SLEEP_TIMEOUT_MAX_SEC  1800   // 30 minutes
#define DEEP_SLEEP_TIMEOUT_STEP_SEC 15

// Notifications power modes (Settings > Notifications; see
// docs/notifications.md, "Batched or Instant"). Deep sleep ends the BLE
// link, so nothing reaches the watch while it lasts:
//   Batched  deep sleep as usual, plus a timer wake every N minutes that
//            reconnects quietly, shows anything new, and goes back down.
//   Instant  no deep sleep while a bonded phone is connected.
// The batch interval is one of NOTIFY_BATCH_CHOICES, in minutes. Settings.h
// refuses anything else from NVS, and the web settings page offers the same
// list, so a value the watch's own picker cannot produce never gets stored.
#define NOTIFY_BATCH_CHOICES       {5, 15, 30, 60}
#define NOTIFY_BATCH_DEFAULT_MIN   15

// A quiet batched wake (screen dark, no Wi-Fi) goes back to deep sleep once:
//   - the phone never reconnected within NOTIFY_QUIET_NO_LINK_MS of boot, or
//   - ANCS is up and the store has been still for NOTIFY_QUIET_SETTLE_MS with
//     no alert waiting or showing, or
//   - NOTIFY_QUIET_LINK_MAX_MS have passed since the link came up, whatever
//     ANCS is doing (not an iPhone, notifications not shared, a slow burst).
// SETTLE is longer than Notifications::BURST_SETTLE_MS, so a burst that is
// still arriving is not cut short between two fetches.
#define NOTIFY_QUIET_NO_LINK_MS    40000
#define NOTIFY_QUIET_SETTLE_MS     4000
#define NOTIFY_QUIET_LINK_MAX_MS   30000

// ---------------------------------------------------------------------------
// Identity and network
// ---------------------------------------------------------------------------

#define LUNETTE_VERSION "1.0.0"

// Two servers so a single dead pool entry doesn't leave the clock unset.
// The SDK's SNTP client falls through to the second on its own.
#define NTP_SERVER_1  "pool.ntp.org"
#define NTP_SERVER_2  "time.nist.gov"

// Transmit power. Leave commented and Net.h ladders down across its four
// retries (19.5 -> 15 -> 11 -> 8.5 dBm), logging each one. Once you see which
// level associates, pin it here so every attempt starts there.
//
// Why this exists: full output on a board with a small PCB antenna can sag
// the supply enough to distort the outgoing auth frame. Receive still works
// perfectly, which is why the symptom looks like a credentials problem.
//#define WIFI_TX_POWER  WIFI_POWER_8_5dBm

// Bench-test override. Uncomment these two and every connect() ignores the
// saved network and uses these instead — the same thing as hardcoding
// credentials in the reference sketch, without editing Net.h to do it.
// Leave them commented for normal use.
//#define WIFI_FORCE_SSID  "ssid"
//#define WIFI_FORCE_PASS  "password"

// ---------------------------------------------------------------------------
// Bluetooth (BLE)
// ---------------------------------------------------------------------------

// The advertised name gets "-XXXX" appended from the efuse MAC, so two watches
// on the same bench don't both show up as "Lunette".
#define BT_NAME_PREFIX  "Lunette"

// The watch pairs as a HID media remote.
//
// HID_KEYBOARD is what every working ESP32 media remote ships with, so it's the
// safe default while we're establishing that anything works at all.
//
// GENERIC_HID (0x03C0) is the more honest value — the report map holds only a
// Consumer Control collection, no keyboard — and it is worth re-trying now.
// The earlier failure with it was almost certainly the core library's missing
// CCCD setup under NimBLE rather than the appearance itself, and that whole
// problem went away with the move to NimBLE-Arduino. Change one thing at a
// time: get keys landing on HID_KEYBOARD first, then try flipping this back.
//
// The reason to have preferred generic: a device iOS believes is a keyboard can
// make the iPhone hide its own on-screen keyboard. That behaviour keys off a
// keyboard collection in the REPORT MAP, which this device does not have, so
// the risk is small — but if your on-screen keyboard starts disappearing while
// the watch is connected, this line is why.
#define BT_HID_APPEARANCE  HID_KEYBOARD

// Report ID in the HID descriptor. One report, so any non-zero value works;
// it just has to match between the descriptor and inputReport().
#define BT_HID_REPORT_ID   1

// How long a media key stays "held" before the release report is sent. HID
// keys need both edges or the host thinks the button is stuck. 20 ms is well
// above the connection interval and imperceptible.
#define BT_HID_HOLD_MS     15

// PnP identifiers reported in the Device Information service. sig=0x02 (USB-IF
// vendor namespace) with these values is what the common ESP32 HID libraries
// use and is known to be accepted by iOS.
#define BT_HID_VID         0xE502
#define BT_HID_PID         0xA111
#define BT_HID_VERSION     0x0210

// Bluedroid needs roughly this much heap free to bring the controller and host
// up alongside WiFi and the framebuffer. Below it, initialisation half-succeeds
// and fails later in a much harder place to debug, so Bt.h refuses up front.
// Raise it if you see BLE start and then take the watch down.
#define BT_MIN_HEAP     45000

// Delay before re-arming advertising after a central disconnects. Restarting
// inside the disconnect callback is what the reference sketches do and what
// wedges the host; this waits for the link teardown to finish first.
#define BT_RESUME_MS    300

// ---------------------------------------------------------------------------
// App store
// ---------------------------------------------------------------------------

// Where the watch looks for the list of installable apps. Same hosting story
// as OTA_MANIFEST_URL: a static JSON file, raw not blob.
//
//   { "apps": [
//       { "id": "...", "name": "...", "version": "1.0.0", "author": "...",
//         "description": "...", "needs": ["clock"],
//         "url": "https://.../main.lua", "size": 1234,
//         "sha256": "...", "sig": "..." }
//   ] }
//
// sha256/sig are checked in Catalog.h before the script reaches the VM, using
// the same key that signs firmware. An unsigned entry is refused.
//
// See store-catalog.example.json in the sketch folder.
#define STORE_CATALOG_URL "https://raw.githubusercontent.com/mateo-codes/Lunette/main/Lunette/catalog.json"

// Hard ceiling on a downloaded script. Apps are source text, but that text can
// now carry base64-encoded sprite sheets (see png_to_sprite.py). A full-screen
// sprite — 240x280 RGB565, ~134KB raw, ~179KB base64'd — fits comfortably, and
// at ~1.33x base64 expansion 2MB of source affords ~1.5MB of raw pixel data
// alongside actual game logic.
//
// DELIBERATELY HALF OF ScriptApp::MEM_CAP, not equal to it. Until 2026-09-16
// both were 2MB, which made this cap unreachable: a script has to COMPILE AND
// RUN inside that heap, so an app at the ceiling would download, install, and
// then fail to load. MEM_CAP is 4MB now. If you raise this, raise that first —
// a script cap at or above the heap is a number that cannot be spent.
//
// A cap also means a hostile or broken URL cannot stream until the filesystem
// fills, and it bounds the buffer so the download lives in one allocation —
// PSRAM only (see Catalog.h::beginDownload), so this does not touch the
// internal heap WiFi/BLE depend on.
#define STORE_MAX_SCRIPT   (2 * 1024 * 1024)

// Most asset FILES one store app may ship. Since APP_ASSETS_MAX_BYTES went to
// 4MB the two bind at roughly the same point: 32 frames at 96x96 is ~590KB and
// nowhere near the byte budget, while full-screen frames cost 134KB each, so
// 32 of those is ~4.2MB — the file count and the byte budget run out together.
//
// It exists because Catalog::Entry holds the asset list as a FIXED inline
// array rather than a pointer. That trades a hard cap for having no allocation
// to leak, no null checks, and no lifecycle to get wrong when the catalog
// refreshes — the same trade ScriptApps and UI::HitRegistry already make. The
// array lives in PSRAM (see Catalog::reserveEntries), where 32 costs about
// 2.8KB per catalog entry.
//
// generate_catalog.py refuses an app with more than this, rather than letting
// the device silently truncate the list and load a partial app.
#define STORE_MAX_ASSETS   32

// Bytes moved per update() while downloading — same reasoning as
// OTA_CHUNK_BYTES: spread across frames so the watch stays responsive.
#define STORE_CHUNK_BYTES  2048

// Refuse an install that would leave the filesystem this close to full.
// LittleFS needs room to write metadata and wear-level; filling it completely
// is how you get a watch that cannot install anything AND cannot cleanly
// uninstall to recover.
//
// 64KB until 2026-09-16, which was a sensible margin when an app could not
// exceed 1MB of assets. With APP_ASSETS_MAX_BYTES at 4MB a single app can now
// take nearly half the partition, so the margin scales with it — the point is
// to leave room to recover, and recovery now involves bigger files.
#define STORE_FREE_MARGIN  (512 * 1024)

// Give up on a stalled transfer.
#define STORE_STALL_MS     10000

// ---------------------------------------------------------------------------
// Lua apps
// ---------------------------------------------------------------------------

// Seeds two deliberately broken apps — "Spin" (infinite loop) and "Hog"
// (memory bomb) — alongside the demo, so the sandbox can be attacked on
// purpose. Both should fail visibly while the watch keeps running; if either
// one takes the watch down, the VM is not containing what it claims to.
//
// Set to 0 once you have watched them fail. They stay installed on the
// filesystem after that, so delete /apps/spin and /apps/hog to be rid of them
// (or erase flash) — turning this off only stops them being re-seeded.
#define SEED_TEST_APPS 1

// ---------------------------------------------------------------------------
// WEB_EDIT — the on-device development server. OFF, and it stays off.
//
// When enabled and started from Settings, the watch serves a page — on the
// local network or its own hotspot — for listing, reading, uploading and
// deleting files, and for viewing and changing settings. It turns
// iterating on a Lua app from "reflash, or publish to the store" into "save,
// refresh, re-open the app" — ScriptApp::onEnter already re-reads main.lua
// every time, so nothing else is needed to make an edit take effect.
//
// WHY IT DEFAULTS ON, AND WHAT THAT DOES AND DOES NOT MEAN.
//
// "On" here means COMPILED IN, not running. A watch flashed from this repo
// carries the server and starts nothing: it does absolutely nothing until
// someone taps Start in Settings -> Developer, and then it wants a six-digit
// token that only appears on the watch's own screen. The default being 1
// decides whether the tool EXISTS on a watch, not whether it is listening.
//
// It defaults to 1 because this is a development watch. The whole premise of
// the Lua layer is that you can write an app without a toolchain; requiring a
// reflash to get the thing that removes the reflash is a circle, and it puts
// the most useful part of the platform behind the one step most likely to stop
// someone learning on it. A tool nobody can reach is not a safe tool, it is an
// absent one.
//
// WHAT THAT COSTS, STATED PLAINLY. Everything under /apps is EXECUTED, as Lua.
// A write endpoint on the network is therefore a way to run code on the watch.
// LuaVm.h's sandbox bounds what that code can do — no io, no os, no require, a
// memory cap and a time budget — but someone who can also rewrite app.json can
// grant themselves `net` and `imu`, which is enough to ship your motion data
// somewhere. They cannot reach native code, replace firmware (still
// signature-gated in Ota.h), or read WiFi credentials, which live in NVS and
// not on this partition. So: bounded, not harmless.
//
// WHAT CARRIES THE WEIGHT INSTEAD, now that the build flag is not the gate:
// off until started from Settings; a six-digit token regenerated on every
// start and shown on the watch's own screen (the trust anchor a headless board
// does not have); every path checked by WebPaths.h, which is host-tested
// against real traversal payloads, and every setting bounded by WebSettings.h;
// and an idle timeout that stops the server
// on its own. docs/security.md carries the long version under "What it does
// not cover".
//
// WHEN TO FLIP THIS BACK TO 0. If watches ever go to people who are not
// developing on them — a kit sold assembled, a gift, anything where the owner
// will never open Settings -> Developer on purpose — then the server is a
// capability they did not ask for and cannot audit, and it should not be in
// their build. That is a distribution decision, not a code one.
#define WEB_EDIT             1
#define WEB_EDIT_PORT        80

// Stops itself after this long without a request, so a server left running is
// a mistake that expires rather than one that persists until the next reboot.
#define WEB_EDIT_IDLE_MS     (10UL * 60UL * 1000UL)

// The "[web] alive ..." line every 5s while the server runs. Off: it floods
// the Serial Monitor. Turn it on when you need the free-heap readings it
// carries (tuning WEB_AP_MIN_HEAP, the hotspot + BLE heap checks).
#define WEB_EDIT_HEARTBEAT   0

// Biggest single upload body, refused as it STREAMS rather than after it
// lands: handleUploadChunk accumulates the running total per chunk and aborts
// the moment it crosses this, deleting the temp file. Checking the size after
// the write would put the whole body on flash before rejecting it, which is
// wear for nothing and a limit that only applies once the damage is done.
//
// WHAT IT IS ACTUALLY FOR. Not stopping the partition filling — nothing stops
// you uploading a hundred times, so a per-request cap was never that. It
// bounds ONE request, so a stuck or hostile client cannot stream unbounded
// data into flash and the temp file cannot grow without end.
//
// 512KB because it has to cover the files that really exist:
// lua/spritetest/main.lua is 188KB, and a cap that cannot round-trip an app
// already in the tree is the wrong cap. Only 5% of the 9.875MB spiffs
// partition, and the upload never buffers — it streams to flash in chunks,
// so the size does not cost RAM.
//
// webCheckLua parses what lands under ScriptApp::MEM_CAP from PSRAM, so a
// file this size is a parse the watch can afford.
#define WEB_EDIT_MAX_BYTES   (4UL * 1024UL * 1024UL)

// The dev server console (DevLog.h, GET /api/log): what scripts print and the
// errors that stop them, kept for the browser. In PSRAM, allocated only when
// WEB_EDIT is 1. 4KB is a few dozen lines — enough to hold the run you are
// looking at plus whatever went wrong before you opened the page. The page
// polls about once a second, so a script printing faster than 4KB/s will
// show "older output dropped"; raising this is free (PSRAM is 8MB).
#define WEB_LOG_BYTES        4096

// The dev server's code editor (CodeMirror, EditorBundle.h): ~130KB of flash,
// only when WEB_EDIT is also 1. 0 drops just the editor and gives the space
// back; the page then keeps its plain textarea, which does everything except
// highlight, complete and search. Rebuilt by tools/build_editor.sh, never by
// hand. See docs/web-editor.md.
#define WEB_EDITOR           1

// ---- hotspot (Settings -> Developer -> Hotspot) ------------------------------
// The watch raising its own access point so the dev server works with no
// router at all. AP-only while it is up — see Net::startHotspot() and
// docs/hotspot.md. It is part of the dev server: with WEB_EDIT 0 nothing
// can start it, so these only matter when WEB_EDIT is 1.
//
// The SSID is this prefix plus the last two MAC bytes ("Lunette-3F2A"); the
// WPA2 passphrase is random per start and shown only on the watch. See
// ApCreds.h for why.
#define WEB_AP_SSID_PREFIX   "Lunette-"
// 1, 6 and 11 are the non-overlapping 2.4GHz channels; 6 is the usual default.
#define WEB_AP_CHANNEL       6
// ESP32 softAP tops out around 10; 4 is plenty for a laptop and a phone and
// keeps per-client buffers off the internal heap.
#define WEB_AP_MAX_CLIENTS   4
// Refuse to start below this much free INTERNAL heap rather than come up
// half-working. Same idea as BT_MIN_HEAP. A first guess — the start log prints
// heap before and after, so tune it from a real session with BLE on.
#define WEB_AP_MIN_HEAP      40000
// Matches the level the STA side settled on (see Net::txForAttempt).
#define WEB_AP_TX_POWER      WIFI_POWER_11dBm
// Captive portal on the hotspot: answer every DNS name with the watch, so a
// joining phone pops the page up by itself. Off: the pop-up kept reopening and
// got in the way of using a real browser. With it off, a phone just reports the
// network as having no internet, and you open http://192.168.4.1 yourself.
#define WEB_AP_CAPTIVE       0
// mDNS name while the dev server runs, on either network: http://lunette.local
#define WEB_MDNS_NAME        "lunette"

// ---- sidecar sprite assets -------------------------------------------------
// An app may ship binary assets in /apps/<id>/assets/, read by sprite.load()
// (LuaVm.h). These exist because sprite data and STORE_MAX_SCRIPT otherwise
// compete: a full-screen frame costs ~179KB of base64 SOURCE TEXT inline, so a
// few frames of animation can exhaust the script cap long before the app comes
// near its runtime memory cap. A sidecar file is raw RGB565 — no base64 tax,
// and it does not count against main.lua at all.
//
// TWO ceilings, because they fail differently:
//
// ASSET_MAX_BYTES bounds ONE file, and is the largest single allocation
// sprite.load will attempt inside the app's Lua heap. 1MB is about seven
// full-screen 240x280 frames (134,400 bytes each) in a single file, against a
// 4MB heap — so one asset can be a quarter of everything the app gets, which
// is the right shape of limit for a sprite sheet. Per-file rather than
// per-load because the check has to be answerable from the file's size alone,
// before any of it is read.
//
// APP_ASSETS_MAX_BYTES bounds the FOLDER. Without it an app could ship fifty
// legal-sized files and quietly claim the whole LittleFS partition (0x9E0000 =
// 9.875MB, shared by every installed app — see partitions.csv). 4MB is around
// thirty full-screen frames, and deliberately lets ONE app take about 40% of
// the filesystem: this is a watch for building things on, and an app that
// large is a thing someone meant to make. Two of them plus the seeded set is
// where you start seeing "disk full", which is a visible, recoverable edge
// rather than a silent one.
//
// Both were 192KB / 1MB until 2026-09-16, sized for a 3.875MB partition.
//
// Both are enforced in THREE places on purpose, and the numbers must agree:
// tools/png_to_sprite.py (at art-export time, on your machine),
// tools/generate_seed.py (at build time, for seeded apps), and sprite.load
// itself (at run time, since an installed app never passed through either
// generator). Same layered story as validId() in AppStore.h.
#define ASSET_MAX_BYTES       (1024 * 1024)
#define APP_ASSETS_MAX_BYTES  (4 * 1024 * 1024)

// Filename rules for a sidecar asset. Deliberately flat and short: assets/ has
// NO subdirectories, so a name containing '/' is rejected outright rather than
// filtered for ".." — path escape is made structurally impossible instead of
// something a check has to keep catching. 15 chars keeps the assembled path
// ("/apps/" + 11 + "/assets/" + 15 + NUL) inside a 48-byte stack buffer, the
// same size the rest of the codebase uses for app paths.
#define ASSET_NAME_MAX        15

// ---------------------------------------------------------------------------
// OTA — over-the-air firmware updates
// ---------------------------------------------------------------------------

// There is deliberately no slot-size constant here any more. OTA_SLOT_BYTES
// used to live at this spot and had to be kept in step with partitions.csv by
// hand — a duplicate of a number that only ever reaches a watch over USB, so
// it was wrong for any watch updated over OTA. Both readers now ask the
// bootloader instead: Ota.h through Update.begin(), which sizes against
// esp_ota_get_next_update_partition(), and the About screen through
// esp_ota_get_running_partition()->size.
//
// Where the watch looks for a manifest. For now this is a static JSON file you
// host yourself (a GitHub Release asset, an S3 object, anything that answers a
// plain GET). A per-device endpoint from a build service — /device/<id>/manifest
// — would drop in without the client code changing, if that ever exists.
//
// Shape:
//   {
//     "version": "0.3.501+b7f3a1",
//     "url":     "https://example.com/lunette-0.3.501.bin",
//     "size":    2097152,
//     "md5":     "9e107d9d372bb6826bd81d3542a419d6",
//     "sha256":  "55ae2e36...",   64 hex — what the signature covers
//     "sig":     "30450221...",   DER ECDSA-P256 as hex, see Verify.h
//     "notes":   "Adds Timer and Weather"
//   }
//
// md5 AND sha256 both, on purpose: Update checks the MD5 natively and fails
// early with "corrupt download", while the signature covers the SHA-256 and
// fails with "signed by nobody we trust". Two different problems, two
// different messages. An entry with no "sig" is REFUSED — see Verify.h for
// why an absent signature must not read as permission.
//
// See ota-manifest.example.json in the sketch folder for a filled-in copy.
// Raw, not the blob page — github.com/<user>/<repo>/blob/... serves HTML and
// parses as a malformed manifest. This has to be a STABLE url that never
// changes: the firmware currently on the watch is what reads it, so anything
// carrying a version or tag would require the old build to already know the
// new one. Hence a fixed path on main, with the manifest's contents pointing
// at whatever the current release happens to be.
#define OTA_MANIFEST_URL  "https://raw.githubusercontent.com/mateo-codes/Lunette/main/Lunette/manifest.json"

// Bytes pulled from the socket per Ota::update() call. This is the number that
// keeps the watch responsive while flashing: the download is spread across
// frames instead of holding the loop for the whole transfer, so touch still
// works and the progress bar actually animates. 4KB is about 2ms of work at
// the flash write speed — comfortably inside the 16ms frame budget. Raising it
// finishes sooner and drops frames; lowering it is smoother and slower.
#define OTA_CHUNK_BYTES   4096

// Refuse to start writing below this. A brownout partway through an erase is
// the one failure the boot breadcrumb below cannot recover from, because both
// slots end up invalid. 30% is conservative on purpose — the write itself
// costs very little charge, but the reboot and re-init afterwards are not
// where you want to discover the pack was nearly flat.
#define OTA_MIN_BATTERY_PCT  30

// How long the new firmware must run before it is considered good. Reaching
// the end of setup() is not enough — an app that faults on its third loop
// would still be "confirmed". Waiting through this many ms of live loop
// catches early crashes; anything later is beyond what a boot guard can see.
#define OTA_CONFIRM_MS    20000

// Give up on a stalled transfer. The socket can go quiet without closing if
// the AP drops out mid-download, and without this the app would sit on a
// frozen progress bar indefinitely.
#define OTA_STALL_MS      15000

// Free heap required before starting a TLS download. The handshake allocates
// record buffers well past what it looks like it should need, and it draws
// from the same heap Bluedroid is already holding — the same contention
// BT_MIN_HEAP exists for, seen from the other side. Below this the connection
// fails partway through the handshake, which reads as a network error rather
// than the memory problem it is, so Ota refuses up front and says so.
#define OTA_MIN_HEAP      60000

// ---------------------------------------------------------------------------
// AMS — Apple Media Service
// ---------------------------------------------------------------------------

// Published BY THE IPHONE, not by us. Once bonded, the watch flips GATT roles
// and reads these from the phone. UUIDs are Apple's and fixed.
//
// Note what is NOT here: artwork. AMS exposes Artist, Album, Title, Duration,
// playback state, elapsed time and volume — that is the complete list. There is
// no image attribute and no way to ask for one.
#define AMS_SERVICE_UUID       "89D3502B-0F36-433A-8EF4-C502AD55F8DC"
#define AMS_REMOTE_CMD_UUID    "9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2"
#define AMS_ENTITY_UPDATE_UUID "2F7CABCE-808D-411F-9A0C-BB92BA96C102"
#define AMS_ENTITY_ATTR_UUID   "C6B2F38C-23AB-46D8-A6AB-A3A870BBD5D7"

// iOS does not publish AMS the instant the link encrypts. Give it a moment
// before going looking, or the first discovery finds nothing and we burn a
// retry on it.
#define AMS_SETTLE_MS    1500

// Discovery is one blocking call, so retries are not free. A non-Apple host
// simply has no AMS and will never have one; stop asking.
#define AMS_RETRY_MS     4000
#define AMS_MAX_ATTEMPTS 4

// ---------------------------------------------------------------------------
// Touch correction — panel frame -> screen frame
// ---------------------------------------------------------------------------

// Wait after Wire.begin() before talking to the CST816. 2000ms matches the
// sketch that was known to work; reduce once everything is stable.
#define TOUCH_BOOT_DELAY_MS       500

// These three flags define ONE transform, applied in this order:
//
//   1. TOUCH_SWAP_XY   swap the two axes      (this is the 90-degree part)
//   2. TOUCH_INVERT_X  mirror horizontally
//   3. TOUCH_INVERT_Y  mirror vertically
//
// Input.h applies the same transform to touch coordinates AND to gesture
// directions, so a tap and a swipe can never disagree about which way is up.
//
// The old version had no swap, which is why a quarter-turn mismatch was
// impossible to correct: two 180-degree flips can only ever produce 0 or 180.
//
// To re-derive after any rotation change, set TOUCH_GESTURE_DEBUG to 1, swipe
// each of the four directions, and read the RAW label off the serial monitor.
// Then pick the row where f(raw) == the direction you actually swiped.
//
//   raw for an UP swipe   SWAP  INV_X  INV_Y
//   -------------------   ----  -----  -----
//   up                     0      0      0     (no correction)
//   down                   0      1      1     (180)
//   left                   1      0      1     (90 CCW)
//   right                  1      1      0     (90 CW)
//
// If up/down land correctly but left/right come out reversed, flip the other
// invert flag as well — that is a mirrored panel, not a rotated one.
#define TOUCH_SWAP_XY   0
#define TOUCH_INVERT_X  0
#define TOUCH_INVERT_Y  0

// How long after a gesture a release still counts as part of that gesture
// rather than a new tap. Lifting your finger at the end of a swipe fires a
// release event that is indistinguishable from a tap, so Input.h swallows
// exactly one.
//
// Tune only if it misbehaves: too low and swipes leave a stray tap where your
// finger lifted; too high and a deliberate tap right after a swipe gets eaten.
// 600ms is comfortably longer than a lift takes and shorter than the pause
// before an intentional second action.
#define TOUCH_TAP_GUARD_MS  600

// Set to 1 to print the raw chip gesture alongside the corrected one.
#define TOUCH_GESTURE_DEBUG 0

// Swipe thresholds live in the touch chip itself, so there is nothing to
// tune here. If gestures feel too sensitive, that is a chip register.

// ---------------------------------------------------------------------------
// Step detection — StepSampler.h (sampling) + StepCounter.h (detection)
// ---------------------------------------------------------------------------

// FIELD RESULT THAT DROVE THE CURRENT NUMBERS (2026-08-10)
// A 2.30 mile test run logged 1414 steps and 0.81 mi. 3701m / 1414 steps is
// 2.62m per step, which is not a stride, it is a long jump — so the error was
// never the stride constant below, it was the counter missing roughly two
// thirds of the footfalls. Two causes, both addressed here:
//
//   1. Sampling was loop-rate bound. AppRun::update() pulled exactly ONE IMU
//      sample per main-loop pass, so the effective rate was whatever was left
//      over after display.flush()'s blocking SPI transfer, the AMS GATT
//      discovery, and the catalog GET — jittery, and far below what peak
//      detection on a ~50-80ms footfall spike needs. Fixed by moving sampling
//      to its own fixed-rate FreeRTOS task (StepSampler.h), exactly the way
//      touch servicing was moved off loop() for the same class of reason.
//
//   2. The detector could latch. Re-arming required the signal to fall below
//      a fixed low threshold (0.05g), which a wrist mid-run rarely reaches
//      between footfalls — and undersampling meant it was often not observed
//      even when it happened. Once unarmed, the counter silently stopped
//      counting. Fixed with a low-pass filter (so the signal genuinely
//      oscillates about the baseline), a wider re-arm band, and a hard
//      re-arm timeout as a structural backstop.

// THE ONE QUESTION THE FIX ABOVE DOES NOT ANSWER — READ BEFORE TUNING FURTHER
// Simulation of this detector across a sweep of arm-swing amplitudes gives a
// bimodal result with nothing in between: when arm swing is small next to the
// footfall impulse it counts 100% of footfalls, and as soon as arm swing
// dominates it counts exactly 50% — one per STRIDE, because arm swing cycles
// once per stride while feet land twice. No threshold, filter corner, or
// timeout moves that cliff; it is a question of which oscillation is larger,
// not of where the threshold sits.
//
// THE FIELD RUN LANDS ON THE 50% BRANCH, TO THREE SIGNIFICANT FIGURES. With
// the elapsed time known (16:59 = 1019s for 2.30 mi, a 7:23/mi pace):
//
//   counted cadence   1414 / 1019s  = 83.3 steps/min
//   step length that implies        = 2.62 m   (a bounding leap)
//   doubled           2828 steps    = 166.5 steps/min, 1.31 m stride
//
// 83.3/min is not a running cadence at any pace, let alone 7:23/mi — it is a
// STRIDE rate. Double it and both derived numbers land exactly where a
// recreational runner at that pace should be: 166.5 spm and a 1.31m stride.
// Counted / true = 50.0%, matching the simulated stride-locked branch.
//
// The physics agrees: a hand travelling ~0.5m at 1.4Hz sees roughly 2g, while
// footfall impact reaching the wrist is a few tenths of a g. Arm swing wins.
//
// SO THE DETECTOR IS NOW TWO STAGES: count cycles of the dominant rhythm, then
// decide whether a cycle is a stride (two steps) or a footfall (one). The
// decision uses secondary-peak evidence plus a cadence sanity gate, because
// arms don't always swing — hands in pockets, carrying something, pushing a
// stroller — and an unconditional x2 would then over-count by exactly 2x.
// See the long comment at the top of StepCounter.h for the full design.
//
// STILL WORTH CONFIRMING ON HARDWARE. Everything above is simulation against a
// synthetic gait model whose arm-swing-to-footfall ratio was estimated, not
// measured. Turn on LOG in the Run app, run normally, then feed STEP_RAW_PATH
// through tools/analyze_run.py — it reports the dominant frequency, states
// which branch the signal is on, and cross-checks the resulting stride length
// against a distance you know.

// Rate for the dedicated sampler task. 50Hz gives ~4-6 samples across a
// footfall spike, which is enough to catch the peak without spending the
// power (or the I2C airtime, shared with the 2ms touch task) that the QMI8658's
// full 250Hz ODR would cost. Must stay comfortably above twice the footfall
// rate: a fast cadence of 200spm is 3.3Hz, so 50Hz is ~15x oversampled.
#define STEP_SAMPLE_HZ        50
#define STEP_SAMPLE_PERIOD_MS (1000 / STEP_SAMPLE_HZ)

// Single-pole low-pass on |accel| before peak detection, as a per-sample
// blend factor. 0.40 at 50Hz puts the corner near 5Hz.
//
// THE CORNER FREQUENCY HAS A FLOOR AND IT MATTERS. Footfalls arrive at
// 1.5-3.3Hz; arm swing arrives at HALF that, one cycle per stride. Filter too
// aggressively and the footfall content disappears, leaving the detector
// locked to arm swing and counting one step per stride — a clean, plausible
// looking, exactly-2x-low step count. Keep this corner well above 3.3Hz.
#define STEP_LP_ALPHA         0.40f

// ---- stage 1: adaptive cycle detection ------------------------------------
//
// THERE ARE NO ABSOLUTE THRESHOLDS HERE ANY MORE, AND THAT IS THE POINT. The
// threshold is the midpoint of a decaying max/min envelope and the hysteresis
// band is a fraction of that envelope's height, so the detector rescales
// itself between a stroll (~0.3g of signal) and a sprint (~3g). The previous
// fixed-threshold version read anywhere from 77% to 248% of true across a
// simulated cadence x arm-swing grid; this one reads 96-100%.

// How fast the envelope max/min relax back toward the signal, per sample. At
// STEP_SAMPLE_HZ this is a ~2s time constant: quick enough to follow a change
// of pace, far too slow to be moved by any single stride.
#define STEP_ENV_DECAY        0.010f

// Hysteresis band, as a fraction of envelope height on each side of the
// midpoint. Fractional rather than absolute so it scales with the signal too.
#define STEP_HYST_FRAC        0.10f

// Envelope height below which we declare the wrist not to be walking at all.
// This is the ONLY defence against counting vigorous non-gait arm movement,
// and 0.30g is the knee of the tradeoff, measured: at 0.30 simulated gait
// still reads 98-99% while gesturing false-positives drop from 200/min to
// 9/min. At 0.40 the false positives reach zero but genuine slow walking
// starts being dropped (71% at 80spm), which is the worse failure.
#define STEP_MIN_AMPLITUDE_G  0.30f

// Debounce floor between CYCLES (not steps — a cycle may count as two). 180ms
// allows a cycle rate up to 333/min, well above any footfall rate a human
// produces, so it only ever blocks noise.
#define STEP_CYCLE_MIN_MS     180

// ---- stage 2: is a cycle a stride or a footfall? --------------------------
//
// Between consecutive cycles, count local maxima this prominent (as a fraction
// of envelope height) and subtract the one that is the cycle itself. What's
// left is ~1 if a second footfall is hiding inside the cycle (so the cycle is
// a stride) and ~0 if not. Simulated separation is 0.00-0.28 for still arms
// against 0.79-2.40 for swinging arms — wide, so the exact value is not
// delicate.
#define STEP_SEC_PROM_FRAC    0.12f
#define STEP_SEC_EMA_ALPHA    0.25f

// Asymmetric so the decision cannot flap between modes mid-run, which would
// make the displayed distance visibly stutter.
#define STEP_DOUBLE_ON        0.55f
#define STEP_DOUBLE_OFF       0.30f

// Cadence sanity gate on the doubling. No human strides faster than about
// twice a second, so a cycle rate above this cannot be a stride however the
// peaks look. This is what stops a brisk footfall-locked walk (arms still,
// hands in pockets) from being doubled.
#define STEP_STRIDE_MIN_CPM   25.0f
#define STEP_STRIDE_MAX_CPM   120.0f

// ---------------------------------------------------------------------------
// Run logging — StepSampler.h / AppRun.h
// ---------------------------------------------------------------------------

// Opt-in diagnostic logging, toggled from the Run app's idle screen and
// persisted in that app's own NVS namespace. Two files, written from the main
// loop (never from the sampler task — LittleFS writes block for tens of ms
// and would wreck the sampling cadence they exist to measure):
//
//   STEP_LOG_PATH  one row per second: achieved sample rate, dyn envelope,
//                  baseline, steps, forced re-arms. This is what tells you
//                  whether the sampler is really hitting STEP_SAMPLE_HZ.
//   STEP_RAW_PATH  the last STEP_RAW_CAPTURE_SEC of raw + filtered magnitude,
//                  dumped when the run ends, for offline replay.
//
// The raw capture is a RAM ring holding the TAIL of the run rather than the
// head, because the head is you fumbling with the watch and the tail is you
// actually running at a steady pace.
#define STEP_LOG_PATH         "/runlog.csv"
#define STEP_RAW_PATH         "/runraw.csv"
#define STEP_RAW_CAPTURE_SEC  20
#define STEP_RAW_CAPTURE_N    (STEP_RAW_CAPTURE_SEC * STEP_SAMPLE_HZ)

// ---------------------------------------------------------------------------
// Run distance — AppRun.h
// ---------------------------------------------------------------------------

// Distance per counted step (one footfall, not one full gait cycle), in
// meters. AppRun.h computes distance as steps x this value, so getting it
// wrong is a flat scaling error on every distance and pace number the app
// shows — there is no GPS on this watch to cross-check or auto-correct it.
//
// 0.90m is a generic jogging-pace placeholder, not a measurement. You should
// not have to edit it by hand any more: the Run app's CALIBRATE screen takes
// the true distance you covered, back-solves this from the step count, and
// saves it. Editing here only sets the value for a watch that has never
// calibrated.
//
// EDITING THIS ALONE DOES NOT REACH AN ALREADY-PROVISIONED WATCH. Settings
// persists "stepm" in NVS and load() prefers the saved copy, exactly the trap
// the timezone default hit — bump RUN_SETTINGS_VERSION in Settings.h whenever
// you change the number below, or the saved value silently wins and the edit
// appears to do nothing.
//
// SANITY BOUNDS. A human footfall is somewhere between a shuffle and a sprint
// stride; anything outside these is arithmetic, not anatomy, and almost always
// means the step COUNT is wrong rather than the stride. The calibration screen
// refuses to save outside this range and says so — which is precisely the
// check that would have caught the 2.62m/step result from the 2026-08-10 test
// run immediately instead of it looking like a plausible mis-tune.
#define RUN_STEP_METERS_DEFAULT  0.90f
#define RUN_STEP_METERS_MIN      0.30f
#define RUN_STEP_METERS_MAX      1.60f
