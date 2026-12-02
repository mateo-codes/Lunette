# Lunette

A smartwatch OS for the Waveshare ESP32-S3-Touch-LCD-1.69, with over-the-air
firmware updates and an app store.

## ESP32 Board
Waveshare ESP32-S3 Touch LCD 1.69: https://www.waveshare.com/ESP32-S3-Touch-LCD-1.69.htm

## Battery Options
DigiKey 3.7v 500mAh: https://www.digikey.com/en/products/detail/adafruit-industries-llc/1578/5054539?gclsrc=aw.ds&gad_source=1&gad_campaignid=20243136172&gbraid=0AAAAADrbLli4Ie1j_-mDLkI9sKadEN_ZJ&gclid=Cj0KCQjw5vLVBhCiARIsAD56SFLwqBTuW3hofX9SQRyAc8x4OmifYynsDzpT6MuOGqLrSjMZd36K-IwaAho2EALw_wcB

YDL 3.7v 500mAh: https://ydlbattery.com/products/ydl-3-7v-500mah-602530-rechargeable-lipo-battery-with-jst-connector?currency=USD&country=US&variant=42093629636761&utm_source=google&utm_medium=cpc&utm_campaign=Google%20Shopping&stkn=a5847882d354&gad_source=1&gad_campaignid=17496818825&gbraid=0AAAAABXU5XF6XrKoCAsDcubIFlox2gsfE&gclid=Cj0KCQjw5vLVBhCiARIsAD56SFLXoCROG9qXXKhavrfTOnd46r1WhW1Ju3Zo6J8zv0e6ltBZPzZjoOQaAl2vEALw_wcB


**[Writing apps →](Lunette/docs/writing-apps.md)**

---

## Table of contents

- [What it does](#what-it-does)
- [Hardware](#hardware)
- [Layout](#layout)
- [The loop](#the-loop)
- [Two kinds of app](#two-kinds-of-app)
- [Building](#building)
  - [1. Install the ESP32 board core](#1-install-the-esp32-board-core)
  - [2. Install two libraries via Library Manager](#2-install-two-libraries-via-library-manager)
  - [3. Partition scheme](#3-partition-scheme)
  - [4. Clone and generate](#4-clone-and-generate)
  - [What you get](#what-you-get)
- [Running your own fleet](#running-your-own-fleet)
- [Publishing](#publishing)
- [Known gaps](#known-gaps)
- [License](#license)

## What it does

- **240×280 flicker-free UI** — apps draw into a PSRAM framebuffer; the panel
  only ever sees complete frames, and nothing is drawn unless something changed
- **Over-the-air updates** with a boot breadcrumb that reverts a firmware that
  cannot boot
- **An app store** — catalog over HTTPS, install, update in place, uninstall
- **Signed firmware and signed apps**, verified against keys compiled into the
  watch, over TLS with a pinned CA — nothing installs that you did not sign. A
  second, offline key means a lost or leaked signing key is recoverable rather
  than terminal ([two-key-signing.md](Lunette/docs/two-key-signing.md))
- **A Lua sandbox** where a hostile app produces a dead screen, not a dead watch
- **A dev server on the watch itself** — start it from Settings, browse to the
  watch from a phone or laptop, and write an app in the browser. It has a real
  code editor with autocomplete for the watch's Lua API, a **Run** button, and
  a console showing what the app printed and where it crashed. No toolchain,
  no reflash, no store. It can serve over your Wi-Fi or raise a **hotspot of
  its own** when there is no router, and the same page manages files anywhere
  on the watch, uninstalls apps, changes settings and sets up Wi-Fi from a
  phone. Built in by default, listening only once you start it
  ([dev-server.md](Lunette/docs/dev-server.md))
- WiFi + NTP, BLE HID media remote with now-playing over AMS, RTC, IMU with step
  counting (readable from Lua as `sys.steps()` while the app is open — there is
  no all-day count), battery monitoring — all non-blocking


## Hardware

|         |                                                                              |
|---------|------------------------------------------------------------------------------|
| MCU     | ESP32-S3, 8 MB PSRAM, 16 MB flash (3 MB × 2 OTA slots + 9.875 MB filesystem) |
| Display | ST7789 240×280 SPI                                                           |
| Touch   | CST816                                                                       |
| RTC     | PCF85063A (no backup cell — a full power-off loses the time until NTP)       |
| IMU     | QMI8658                                                                      |

## Layout

```
Lunette/
  Lunette.ino          boot + the tick loop
  Config.h             pins, geometry, timing, URLs
  Theme.h  UI.h        colours and shared widgets
  Display.h Input.h    framebuffer; touch -> gestures
  I2cBus.h             one lock for the shared I2C bus (touch, RTC, IMU)
  Keyboard.h           on-screen text entry
  Buzzer.h SoundPattern.h   non-blocking tones; notes, tunes and the built-in cues
  Clock.h Rtc.h Net.h Bt.h Ams.h Imu.h Battery.h Settings.h
  StepCounter.h StepSampler.h   step detection, and the sampling service
  App.h                App base class, SystemServices, AppManager
  AppMenu.h            the launcher
  AppWatchFace.h       the watch face
  AppSettings.h AppInstalled.h   Settings, and Settings > Installed Apps
  Alarms.h AlarmSchedule.h AlarmOverlay.h   the alarm table, its arithmetic, the ring screen
  Ancs.h AncsParse.h   the iPhone notification client (ANCS), and its byte-level parser
  Notifications.h NotifyOverlay.h   the notification store and alert policy, and the banner
  Ota.h AppUpdate.h    firmware updates
  Verify.h             SHA-256 + signature checks for firmware and apps
  Signing.h Certs.h    GENERATED — your public key, and the pinned CA
  Vfs.h                LittleFS + first-boot seeding
  Json.h               minimal extractors for flat JSON objects
  GeneratedApps.h      GENERATED — the native app table (tools/generate_apps.py)
  SeededApps.h         GENERATED — the Lua apps built into the firmware (tools/generate_seed.py)
  build_opt.h          extra compiler flags for the Arduino build
  UiGeom.h             list geometry and paging, free of Arduino so it can be tested
  WebEdit.h WebPaths.h dev server, and the paths it will accept
  DevLog.h             the dev server's console: what scripts print, and their errors
  EditorBundle.h       GENERATED — the dev server's code editor (tools/build_editor.sh)
  WebSettings.h        which settings the dev server may change, and their bounds
  ApCreds.h            the hotspot's name and per-start passphrase
  LuaVm.h              the sandbox
  AppScript.h          a Lua app wearing the App interface
  Catalog.h AppStore.h the store
  apps/<id>/           native apps, compiled in
  lua/<id>/            Lua apps shipped inside the firmware
  store-apps/<id>/     Lua apps published to the catalog
  apps-test/<id>/      native test and reference apps, not built
  lua-test-apps/<id>/  Lua demo and stress apps, not built or shipped
  releases/download/   signed firmware binaries the OTA manifest points at
  src/lua/             vendored Lua 5.4
  src/CST816_TouchLib/ the touch controller driver
  tools/               the generators, signing, the CA fetcher, the host tests
  tools/editor/        the editor bundle's source (CodeMirror + the Lua API list)
  docs/writing-apps.md the app author guide
  docs/security.md     signing, TLS, key custody
  docs/two-key-signing.md  the key set, offline custody, rotation runbook
  docs/ci.md           the consistency checks, and publishing
  docs/step-detection.md  how steps are counted, and how to check it
  docs/dev-server.md   the on-device web server for writing and editing apps
  docs/hotspot.md      the watch as its own access point, and why it is AP-only
  docs/web-editor.md   the console, Run and the built-in editor, and why
  docs/notifications.md  iPhone notifications: setup, settings, troubleshooting, internals
```

## Building

### 1. Install the ESP32 board core

Arduino IDE → Preferences → **Additional Boards Manager URLs**, add:

```
https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

Then Tools → Board → Boards Manager, search **esp32**, and install
**"esp32 by Espressif Systems"**, version **3.3.2** — pinned, not "latest."
3.3.0 switched the default BLE stack to NimBLE and this firmware is built
against that; an unpinned core can silently change underneath you.

### 2. Install two libraries via Library Manager

Sketch → Include Library → Manage Libraries, install:

- **NimBLE-Arduino**
- **GFX Library for Arduino** (this is the `Arduino_GFX` package — search
  "GFX Library for Arduino" by moononournation)

Both are required — the sketch will not compile without them, and neither
ships with the ESP32 core or this repo. (Lua and CST816_TouchLib do **not**
need manual installs: Lua is fetched automatically by `vendor_lua.sh` below,
and CST816_TouchLib is already vendored in `src/`.)
See [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) for exactly what each
component is and its license.

### 3. Partition scheme

**Tools → Partition Scheme → Custom** so `partitions.csv` is used: two 3 MB
OTA slots plus a 9.875 MB filesystem.

### 4. Clone and generate

```bash
git clone https://github.com/mateo-codes/Lunette.git
cd Lunette/Lunette
pip install cryptography certifi

./tools/vendor_lua.sh              # only need to cal once: fetch Lua 5.4 into src/lua/
python3 tools/generate_apps.py     # native apps -> GeneratedApps.h
python3 tools/generate_seed.py     # lua/*       -> SeededApps.h
```

Then build, and flash **over USB** — there is nothing on a blank device for an
update to arrive at. `./tools/preflight.sh` will tell you if anything is missing
before the compiler does.

**Do not generate a signing key.** `Signing.h` and `Certs.h` are committed,
because both hold public material — the public halves of the release signing
keys, and a public root certificate. They are what lets a watch you built
yourself verify updates published here. Running `signing.py keygen` would replace
them with a key only you hold, and your watch would then refuse every firmware
and every store app signed by this project. If you want that, it is a deliberate
choice and there is a section for it below.

The first flash after a partition change wipes saved settings **and `/apps`**
— seeded apps come back on their own, but store installs and anything written
through the dev server do not. Back those up first. A partition change also
cannot be delivered by OTA: the table lives at 0x8000 and an update never
touches it, so a watch that updates over the air keeps the layout it was
flashed with. `partitions.csv` explains both at length.

### What you get

A watch you flashed yourself, that takes updates and installs apps from this
project's app store — because the keys it trusts are the ones these releases are
signed with. Nothing is phoned home and nothing is checked in the background:
`Ota::checkNow()` runs only when you open Settings → Update and ask, so the
watch talks to the network when you tell it to.

One consequence worth knowing: **if you modify the firmware and later tap Check
for Updates, you will get this project's build, and your changes will be gone.**
That is what a fleet is. It cannot happen behind your back — but it can happen
because you forgot.

## Running your own fleet

If you want a watch that trusts *your* signatures and updates from *your* host —
a fork, or hardware you are handing to other people — three things change
together:

|                         | Where                                                  |
|-------------------------|--------------------------------------------------------|
| The signing key         | `tools/signing.py keygen`, then `pubkey` → `Signing.h` |
| The firmware update URL | `OTA_MANIFEST_URL` in `Config.h`                       |
| The app store URL       | `STORE_CATALOG_URL` in `Config.h`                      |

They are one decision, not three, and either half alone is broken in a way that
is tedious to diagnose:

- **New key, old URLs** — your watch downloads this project's artifacts and
  refuses all of them, reporting `SIGNATURE INVALID`, which reads exactly like an
  attack rather than a configuration mistake.
- **New URLs, old key** — your watch trusts this project to sign whatever your
  host serves, which is not a thing you want to be true.

Before you publish anything to a watch that is not on your desk, read
[security.md](Lunette/docs/security.md) for key custody and
[two-key-signing.md](Lunette/docs/two-key-signing.md) for why a single key is a
dead end. The short version: a watch can only be taught a new key by firmware
signed with a key it **already** trusts, so if your only key is lost or leaked,
the update that would replace it is itself refused and every watch needs a cable.
A second key, generated now and kept offline, is the way out — and it has to
exist before it is needed.

Back the active key up as well. A backup covers losing it; a recovery key covers
leaking it. Neither substitutes for the other.

## Two kinds of app

|              | Native                  | Lua                                           |
|--------------|-------------------------|-----------------------------------------------|
| Language     | C++                     | Lua 5.4                                       |
| Lives in     | `apps/<id>/`            | `lua/` or the store                           |
| Installed by | reflashing the firmware | thru the dev web server or from the App Store |
| Removable    | only by reflashing      | yes                                           |
| Sandboxed    | no                      | yes                                           |

Anything a Lua app can express should be one. Native is for drivers, background
work, and per-frame work too heavy for the VM.

The sandbox rests on three mechanisms: an instruction-count hook that kills a
script overrunning its millisecond budget, a per-app allocator ceiling backed by
PSRAM, and a standard library with no `io`, `os`, `package`, `debug` or
`coroutine`. `lua-test-apps/spin/` and `lua-test-apps/hog/` exist to attack it — install them and
watch the watch survive.

## Publishing

This section is for whoever owns a fleet — publishing is not part of building a
watch for yourself.

Every published artifact is generated, never hand-written, and signed with the
active key. Run `./tools/preflight.sh` first — it checks every
generated file, the key, and the pinned certificate in one pass, and exits
non-zero if anything drifted. See
[Checks and publishing](Lunette/docs/ci.md).

```bash
./tools/preflight.sh
python3 tools/generate_manifest.py --notes "what changed"   # firmware -> manifest.json
python3 tools/generate_catalog.py                           # store apps -> catalog.json
```

Both sign by default using `~/.lunette/signing-key.pem`. An unsigned artifact
is refused by every watch — that is deliberate, since treating a missing
signature as permission would let anyone strip it.

Upload the binary **before** committing the manifest: a manifest advertising a
build that is not yet downloadable is a 404 the watch cannot distinguish from a
broken link.

The manifest's MD5 and signature must describe the exact bytes you upload, and
an Arduino build is not reproducible — rebuilding from identical source gives a
different binary. Publish the one you signed, never a rebuild. Under signing a
mismatch now fails loudly on the watch (`Content does not match hash`) rather
than silently. See
[Where the compiled binary goes](Lunette/docs/ci.md#where-the-compiled-binary-goes).

## Known gaps

- **Step counts while running rest on a model nobody has run.** Step
  detection stage one — counting cycles — is confirmed on hardware. Stage two,
  deciding whether a cycle is one step or a stride (two), is validated only
  against a synthetic gait model, so `sys.steps()` during a run is unproven.
  One logged real run would settle it; see
  [docs/step-detection.md](Lunette/docs/step-detection.md).
- **The RTC loses time on a full power-off.** It re-syncs over NTP within
  seconds of connecting, so a watch powered off away from a known network boots
  with no time — **and cannot update or browse the store until it does**, since
  verifying a certificate requires a plausible clock.
- **App slots are shared and finite.** `AppManager::MAX_APPS` is 127, and the
  budget is not native-only: every seeded and every installed Lua app takes a
  slot too. A default build spends 11 of them (6 core, 2 native, and the 3
  seeded Lua apps, `imu`, `music` and `notify`), leaving 116. It is the only ceiling —
  `ScriptApps::MAX` is defined as `MAX_APPS`, and its pool lives in PSRAM
  rather than the internal RAM WiFi and BLE compete for. 127 is also as high as
  it goes without widening the `int8_t` app index; in practice flash space runs
  out first.
- **Store apps are integrity- and authenticity-checked, not reviewed, and there
  is no way to un-publish one.** A signature proves you approved it, not that it
  is good — and nothing revokes an app already installed on a watch. Both are
  open questions for the community catalog rather than oversights.
- **No CI, on purpose.** `tools/preflight.sh` runs every check the CI workflow
  ran; it just has to be run rather than firing on push. That trade was made
  for a single-developer project and is worth revisiting the moment there are
  contributors, or the first time publishing by hand goes wrong —
  [docs/ci.md](Lunette/docs/ci.md) has the conditions.

## License

Apache License 2.0 — see [LICENSE](LICENSE). Copyright 2026 Matthew Valdivia.

You can use, modify, and redistribute this, including commercially and including
in closed-source products. What Apache 2.0 asks in return: keep the license and
copyright notices, state what you changed, and don't use the project's name to
endorse what you build. It also grants you a patent license from every
contributor, which is the main thing it adds over MIT.

Bundled and linked third-party components keep their own terms — Lua is MIT, the
vendored touch library is public domain, and the ESP32 core and Arduino libraries
carry theirs. See [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md); it applies to
compiled firmware too, since those components end up inside the `.bin`.
