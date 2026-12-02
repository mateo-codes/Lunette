# The hotspot

With the hotspot, the watch raises its own Wi-Fi network. A phone or laptop
joins it and reaches the [dev server](dev-server.md) with no router anywhere.
It is started from Settings → Developer → **Hotspot**, and it is part of the
dev server.

How to use it (joining, the address, setting up Wi-Fi from a phone) is in
[dev-server.md](dev-server.md#turning-it-on). This document covers how it
works and why it is built the way it is.

---

## The decisions

| Question | Answer |
|---|---|
| Access point and router at the same time? | **No. AP-only while it is up.** Starting the hotspot drops the router connection; Stop brings it back. |
| How is the network protected? | **WPA2 with a random passphrase on every start**, shown only on the watch, **plus** the dev server's six-digit token. |
| Settings over the web? | **View and edit**, except the Wi-Fi password, which is **write-only**: it can be replaced, never read back. |
| Which files can the browser reach? | **All of LittleFS, with delete.** Deleting an app folder is an uninstall, never a raw remove. |
| Captive portal? | **Built, off by default** (`WEB_AP_CAPTIVE 0`). |

### Why AP-only

`Net.h` keeps scanning and connecting apart so they cannot step on each other,
and the ESP32 refuses to scan while the station side is still connecting.
Running an access point and a router connection together would force the
hotspot onto the router's channel, and a background reconnect or scan could
knock the phone off it. With AP-only, `Net` has exactly one job while the
hotspot is up and nothing else steers the radio.

The cost: while it is up, the store, OTA updates and time sync cannot reach the
internet. For a dev session that is the right trade, and Stop reconnects on its
own.

### Why two secrets

The WPA2 passphrase encrypts the traffic and keeps strangers off the network.
The six-digit token still gates every API call, because being **on the
network** and being **allowed to write Lua that the watch will run** should stay
two different things. Both are new on every start and shown only on the watch's
screen, which stays the trust anchor. See
[security.md](security.md#what-it-does-not-cover) for what that does and does
not protect.

---

## How it works

### Credentials — `ApCreds.h`

`ApCreds.h` is Arduino-free and host-tested by `tools/test_apcreds.cpp`, like
`WebPaths.h`.

- **The SSID is stable:** `Lunette-XXXX`, from the last two MAC bytes. A phone
  that joined once recognises it next time, and a room full of watches does not
  produce ten networks with the same name.
- **The passphrase is not:** 8 characters from `esp_random()`, regenerated on
  every start and cleared on stop. Nothing is stored, so there is nothing to
  steal and nothing to reset.
- **The alphabet leaves out look-alikes** (`0/O`, `1/l/I`, `5/S`) and uppercase,
  because it is typed off a 240px screen on a phone keyboard. 29 symbols × 8 is
  about 39 bits: weak against an offline WPA2 crack, fine for a network that
  lasts minutes and changes key every time. The token is still required on top.

### Starting and stopping — `Net.h`

- `_hosting` is a **separate flag, not a new `State`**. `State` describes the
  station connection, and sharing one enum between two concerns is how an
  earlier scan bug happened. `update()`, `connect()` and `requestScan()` all
  refuse while hosting.
- `startHotspot()` refuses below `WEB_AP_MIN_HEAP` of free internal heap rather
  than come up half-working (the AP competes with BLE for the same heap, like
  `BT_MIN_HEAP`). It then drops any pending scan or connect, disconnects, and
  raises the AP at `192.168.4.1` on `WEB_AP_CHANNEL` with at most
  `WEB_AP_MAX_CLIENTS` devices, at the same reduced transmit power the station
  side uses.
- `stopHotspot()` brings the radio back the way `setEnabled(true)` would, and
  reconnects if auto-connect is on. **If Wi-Fi was off in Settings before, it
  goes back to off**: the hotspot borrows the radio and returns it.
- `serveIp()` is the AP's address while hosting and the DHCP lease otherwise,
  so the dev server never needs to know which network it is on.

### Tied to the dev server — `WebEdit.h`

- **One call starts both.** `WebEdit::startHotspot()` raises the AP, then the
  server. If the server fails, the AP comes straight back down, so the watch can
  never be left with a hotspot and no server, or the reverse.
- **Stopping the server stops the hotspot**, whether from the Stop button or the
  ten-minute idle timeout. A forgotten hotspot expires exactly like a forgotten
  server.
- **The watch refuses deep sleep while the dev server runs.** Deep sleep would
  kill the AP (or a router lease). Screen-off light sleep is still allowed.
- **The watch face's Wi-Fi icon turns accent** while the hotspot is on the air.

### Captive portal and `lunette.local`

With `WEB_AP_CAPTIVE 1`, a `DNSServer` answers every name with the watch, so
the phone's connectivity check lands on the page and the OS pops it up on
join. It only ever runs on the hotspot.

It is **off by default** because the pop-up kept reopening and got in the way
of using a real browser. The pop-up is also a restricted sheet that suppresses
`confirm()`, which is why deleting in the page is two taps rather than a
dialog. With it off, the phone just reports "no internet" and you open
`http://192.168.4.1` yourself.

mDNS (`http://lunette.local`, `WEB_MDNS_NAME`) runs on either network while the
server is up. It is best effort: the IP on the watch's screen always works.

### Setting up Wi-Fi from a phone

AP-only mode cannot scan, so `Net` keeps whatever the last scan found from
before the hotspot came up. `GET /api/wifi/scan` returns that list for the page
to offer, alongside free text for hidden networks.

`POST /api/wifi` **stores** the network and never connects, because the radio
is busy being an access point. Press Stop and the watch joins it. The password
travels in the request body, never the URL, so it stays out of logs.

### Settings over the web — `WebSettings.h`

- Arduino-free and host-tested (`tools/test_websettings.cpp`). Each editable
  field is described once, with its type and bounds.
- **The bounds are the same constants the watch's own steppers use** (in
  `Config.h`), and they are sent to the page too. The browser can never store a
  value the watch would refuse.
- **All or nothing.** A bad value is a 400 naming the field, and nothing is
  written. A good request is one `settings.save()`, not one per field, to spare
  NVS wear.
- **The Wi-Fi password is never serialised.** It can be replaced, not read
  back.
- **Side effects go through a sketch hook**, `webApplySettings()`, which calls
  what the Settings screens already call (backlight, buzzer, Bluetooth, the
  clock's time zone). `WebEdit.h` never reaches into Display, Buzzer or Bt
  itself, for the same include-order reason as `setAppHooks`.

### Files and delete — `WebPaths.h`

`WebPaths.h` is the whole security boundary for file access, and it is
host-tested with mutation tests.

- Anything under `/` can be read, with the same character whitelist and
  dot-segment rules as before, up to 6 levels deep.
- Writes are refused for the reserved `.tmp` (atomic-write scratch) and `.new`
  (`Catalog.h`'s download scratch) suffixes, and for `/apps` itself.
- Delete never touches `/` or `/apps`. **Deleting `/apps/<id>` is an
  uninstall** (`webUninstallApp` → `AppStore::uninstall`), which also clears the
  app's NVS entry, seed state, launcher entry and alarms. Deleting just
  `main.lua` or `app.json` is refused, because it would leave a registered app
  that cannot load. Anything else is a plain remove.

---

## Limits and risks

- **Internal heap.** AP, web server, DNS, BLE and a Lua app all share it.
  `WEB_AP_MIN_HEAP` is a first guess; the start log prints heap before and
  after, so tune it from a real session with BLE on.
- **Loop latency.** Serving and DNS run in `loop()`. If touch lags during
  uploads, that is the signal to move serving to its own task, the way touch
  handling moved.
- **Distribution.** Everything here compiles out with `WEB_EDIT 0`, so the
  guidance on that flag in `Config.h` covers the hotspot too.

## Not supported

- Access point and router connection at the same time.
- Firmware upload through the page.
- Backup and restore of `/apps`.
- Rename or move.
- A QR code for joining. It would need a small QR encoder, whose licence has to
  go into `THIRD-PARTY-NOTICES.md` first.
