# The dev server

A web server on the watch. Start it and a browser can list, read, upload and
delete files anywhere on its filesystem, create apps, and view or change its
settings. The page has three tabs: **Files**, **Settings** and **Device**. 
The Files tab holds a code editor (CodeMirror, with Lua autocomplete for the Lunette API) 
and a console that shows what your app prints and where it crashed.

---

## Turning it on

Settings → **Developer** offers two ways in:

- **On Wi-Fi** serves over the Wifi the watch is already connected to
  (Settings → Wi-Fi first). Greyed out without a connection.
- **Hotspot** makes the watch start its own Wi-Fi network and serve on that.
  No router needed. While it is up the watch is *only* an access point — the
  router connection drops, and the store, updates and time sync are
  unavailable until you press Stop, which reconnects on its own. See
  [hotspot.md](hotspot.md).

(If **Developer** is not in Settings, you are on a build with `WEB_EDIT` set to
`0`. Set it to `1` in `Config.h` and reflash — the row is compiled out
entirely, not hidden.)

On Wi-Fi, the screen then shows the two things you need:

```
        browse to
    http://192.168.4.49
           code
         325772
        [  Stop  ]
   ip 192.168.4.49  sta 3
   reqs 0   idle 12s
```

On the hotspot it shows three — the network, the address, the code — in the
order you use them:

```
        join Wi-Fi
       Lunette-3F2A
         k7mqx2ta
 then open http://192.168.4.1
           code
          325772
        [  Stop  ]
 clients 1   reqs 4   idle 3s
```

The network name is fixed per watch (the last two bytes of its MAC); the
password is new every time you press Hotspot. After joining, open
`http://192.168.4.1` or `http://lunette.local` in your browser. The phone will say the network has no
internet, which is true; some phones offer to leave such a network, so tell
yours to stay. (Setting `WEB_AP_CAPTIVE 1` in `Config.h` brings back the
captive portal, where the watch answers every DNS name with its own address
and the phone pops the page up by itself in a small sheet. It is off because
that sheet kept reopening and got in the way of a real browser.)

Type that URL into a browser, enter the six-digit code, and you are in.

**The code is regenerated every time the server starts**, and it is shown only
on the watch. That is the whole authentication story: physical possession of the
watch is the credential, there is nothing stored to steal, and nothing to reset
if somebody reads it over your shoulder.

The server stops itself after ten minutes without a request
(`WEB_EDIT_IDLE_MS`), so one you forget about expires rather than persisting
until the next reboot. Stopping the server also takes the hotspot down, and
the watch will not enter deep sleep while either is running (the screen can
still go dark; the watch keeps serving). The Wi-Fi icon on the watch face turns
accent-coloured while the hotspot is on the air.

---

## The page

**Files** starts at the root of the filesystem, which today holds just `apps/`.
Tap a folder to walk into it, `..` to walk out, a file to open it in the editor
as a tab. The **Console** sits under the editor. Results and errors appear just
under the folder path, not at the bottom of the page, so they are on screen
where you tapped.

- **An app's folder is an uninstall**, not a file delete — its saved data,
  launcher entry and alarms go with it, exactly as from Settings → Installed
  Apps. An app's `main.lua` and `app.json` cannot be deleted on their own. See
  [What it will refuse](#what-it-will-refuse).
- **Upload** puts a file into the folder you are looking at; **Create** makes a
  new app or a new folder. Both are below the list.

**Settings** shows the watch's own settings — time zone, daylight saving,
brightness, both sleep timers, volume and the sound switches, stride length,
Bluetooth, and whether it joins saved Wi-Fi at boot — with the same limits the
watch's own screens enforce. Change what you like and press **Save settings**:
only the fields you changed are sent, and they all land or none do. They take
effect at once — the watch face's clock moves with the time zone. The Wi-Fi card
underneath shows the saved network (never its password) and saves a new one.

**Device** is a read-only summary: firmware version, network and client count,
address, storage used, free heap (and the lowest it has been), free PSRAM, app
slots and uptime. Useful for checking the watch has headroom before a big
upload.

---

## The loop it gives you

Tap a `.lua`, `.json`, `.txt` or `.md` file and it opens in an editor right
there. Change it and press **Run**. The page saves the file, then opens the app
on the watch. If the app is already open, the page restarts it. What it prints,
and any error that stops it, shows up in the **Console** under the editor:

```
tap a file -> edit it -> Run -> read the console
```

**Run** only appears for files inside an app folder (`/apps/<id>/…`). With
unsaved changes it saves first, and only runs if the save went through. A save
that compiles with a warning still runs, because the console is where you'll
see the error. Run wakes the watch if its screen is asleep. It is refused while
an alarm is ringing: the alarm screen owns the display until you dismiss it on
the watch.

**The console** shows the last 4 KB of:

- `print()` from any script, prefixed with its app id: `[hello] taps 3`
- every error that stops a script, whether a compile error, a runtime error,
  the time budget or out of memory: `[hello] error: [string "hello"]:12: …`
- load results: `[hello] loaded in 14ms, peak 9KB`
- a `--- run hello ---` line at each Run

It keeps output from before you connected. If an app crashed and that's why you
opened the page, the crash is already there. The page asks for new output about
once a second while the Files tab is showing. Asking does **not** count as
activity, so a page left open still lets the server stop itself after ten idle
minutes. The console then says *not connected*, and the next Save or Run tries
again. If a script prints faster than the page reads, the console says
`... older output dropped` rather than showing a half line. Everything also
still goes to Serial as before.

You can still save and then swipe out of the app on the watch and back in; Run
just saves the walk.

Or you can always edit on your laptop in an IDE and push the result:

```
edit main.lua -> upload it in the browser -> re-open the app
```

Anything that is not one of those four extensions opens read-only. A `.spr`
would survive neither the browser's line-ending normalisation nor being
round-tripped as text, so the editor does not offer to try.

**Saving tells you whether it compiles.** The watch parses what just landed —
`lua_load` without `lua_pcall`, so nothing in the file runs and no libraries
are even opened — and answers either `saved` or `saved, but <the compiler's
message and line>`. It never refuses the save: putting down a half-finished
edit and coming back to it is the normal way to work, and the file is on disk
either way. The check just saves you the walk to the watch to discover a typo.

### The editor

The editor is **CodeMirror**, built into the firmware (about 130 KB, see
`WEB_EDITOR` in `Config.h`). It gives you:

- syntax highlighting for Lua and JSON
- line numbers
- bracket matching and auto-closing
- search with **Ctrl/Cmd+F**
- autocomplete for the Lunette API. Type `gfx.`, `ui.`, `sys.`, `sys.alarm.`,
  `sound.` and so on to see what exists, with each function's arguments. When a
  function only works if the app declares it in `needs`, the hint says so.
  `function on_` suggests the lifecycle callbacks. The list is generated from
  the bindings in `LuaVm.h`, so it matches the firmware it ships with.

**Open files are tabs.** Tapping another file opens it beside the first rather
than replacing it, and browsing folders leaves open files alone. A dot on a tab
(and in the browser tab's title) means unsaved changes. Each tab keeps its own
undo history. Up to eight files stay open; opening a ninth closes the oldest one
with nothing unsaved.

**Errors link to their line.** A save that doesn't compile underlines the
message. So does every error in the console. Click one to open that file with
the line selected. The line is also marked in red until the next clean save.

**Keys:** **Ctrl/Cmd+S** saves, **Ctrl/Cmd+Enter** runs, **Tab** and
**Shift+Tab** indent and unindent (the whole selection if several lines are
selected), and Enter keeps the indent, adding a level after `then`, `do`,
`function(...)` and the like.

**Run saves every unsaved file of that app**, not just the one showing. An
edited but unsaved `app.json` would otherwise run with the old permissions.

Two more things that are easy to miss until they bite:

- **Autocorrect, autocapitalise and spellcheck are off.** A phone keyboard
  would otherwise capitalise `function` and mangle `end`, and you would not
  find out until the app refused to load.
- **A failed save never costs you the text.** It stays in the editor with the
  error next to it, so you can start the server again and press Save. The page
  also keeps the session alive while you have unsaved changes, so a long edit
  does not run into the ten-minute idle timeout. That's bounded, so a forgotten
  tab still lets the server expire.

It asks before discarding unsaved changes: when you close a tab or revert, and
so does closing the browser tab. Revert can itself be undone.

If the file changed on the watch since you opened it — another tab, an upload —
Save says so and asks before overwriting.

Those two warnings still use the browser's own dialogs, so inside a phone's
captive-portal pop-up (which suppresses them) they behave as *Cancel*. Edit in a
real browser tab — the default with `WEB_AP_CAPTIVE 0`, which never opens one.

No reflash, no store round-trip, no reboot.

**Why re-opening the app is enough:** `ScriptApp::onEnter` reads `main.lua` off
LittleFS *every single time* you enter the app and hands it straight to a fresh
Lua state. Nothing is cached, and nothing is verified at run time — signature
checking lives in `Catalog.h` (at download) and `Ota.h` (firmware), not here.
So the next entry runs whatever is on disk.

**Your edits survive a reboot**, including to apps that shipped inside the
firmware. `Vfs::seedApps` decides whether to re-seed by comparing a stored hash
against `entryHash(e)` — and *both sides are hashes of what the firmware
carries*, not of what is on disk. Editing the file on the watch changes
neither, so the app counts as already current and is left alone. The only thing
that overwrites your edit is a firmware that ships a **new version** of that
script, or a filesystem reformat.

---

## Making a new app

Type a name and press **New app**. The watch creates `/apps/<name>/`, writes a
valid `app.json` and a `main.lua` that already renders and responds to taps,
and registers it **live** — it is in the launcher before the response comes
back, no reboot. Then you iterate on it with the upload flow above.

Uploading into a folder that does not exist makes an app too — the folder is
created on the way, and the watch registers it as soon as a `main.lua` lands
there. The response says `ok (added to launcher)` the first time. Either route
gets you a live app without a reboot.

**A new app is appended to the END of the launcher**, so with a default build
it lands on the last page. Swipe sideways if it is not on the first screen.

**Changing `needs` takes effect without a reboot.** The scaffold starts with
`"needs":[]`, so an app that wants `sound`, `alarm`, `imu` and so on has to add
it — Saving `app.json` from the page now re-reads it into the live app; 
the response says `(permissions updated)`. It applies the next time the app is 
**opened** — an app already on screen keeps the permissions its Lua state started with, 
so leave it and come back.

Writing the `app.json` for you is the point rather than a convenience. Its `id`
has to match the folder name and fit an 11-character cap (the NVS namespace is
`app_<id>` and those stop at 15), and a mismatch produces an app that is on the
filesystem and silently missing from the launcher.

**New folder** is the raw version: it creates a directory inside whatever
folder you are looking at, for `assets/` and anything else. You rarely need it
for an app — uploading to `/apps/thing/main.lua` creates `/apps/thing/` on the
way, because LittleFS will not create intermediate directories and a failed
`open()` looks like a broken server rather than a missing folder.

### App slots are finite, and the page says so

The header shows both numbers — `117 of 127 app slots free (10 in use)` — because
a free count on its own reads as the ceiling and looks like a bug every time.

`AppManager::MAX_APPS` is 127, and the budget is **not native-only**: every
seeded and every installed Lua app takes one too. A default build spends 10 —
6 core, 2 native and 2 seeded Lua apps.

A create with no slots left is refused with a message rather than failing
somewhere further down. To free one, uninstall from Settings → Installed
Apps, or delete the app's folder from the Files tab.

---

## The HTTP API

Every endpoint except `GET /` and `GET /editor.js` requires the
`X-Lunette-Token` header. Useful from a script when the browser is more
ceremony than the job needs:

```bash
IP=192.168.4.49
TOK=325772

# list a directory
curl -H "X-Lunette-Token: $TOK" "http://$IP/api/ls?path=/apps/hello"

# read a file
curl -H "X-Lunette-Token: $TOK" "http://$IP/api/file?path=/apps/hello/main.lua"

# upload one (multipart; the target is the query arg, not the filename)
curl -H "X-Lunette-Token: $TOK" -F "f=@main.lua" \
     "http://$IP/api/upload?path=/apps/hello/main.lua"

# scaffold a new app and register it live
curl -X POST -H "X-Lunette-Token: $TOK" "http://$IP/api/newapp?id=scratch"

# make a directory
curl -X POST -H "X-Lunette-Token: $TOK" \
     "http://$IP/api/mkdir?path=/apps/scratch/assets"

# app slots, storage, heap, uptime, network (the Device tab)
curl -H "X-Lunette-Token: $TOK" "http://$IP/api/status"

# delete a file or folder (an app folder is an uninstall; see below)
curl -X POST -H "X-Lunette-Token: $TOK" "http://$IP/api/rm?path=/data/old.txt"

# read settings (never includes the Wi-Fi password)
curl -H "X-Lunette-Token: $TOK" "http://$IP/api/settings"

# change some — all of them land, or none do
curl -X POST -H "X-Lunette-Token: $TOK" -d "volume=5&tz=-420" "http://$IP/api/settings"

# save a Wi-Fi network (body, not URL, so the password stays out of logs)
curl -X POST -H "X-Lunette-Token: $TOK" --data-urlencode "ssid=Home" \
     --data-urlencode "pass=correcthorse" "http://$IP/api/wifi"

# the networks the watch last saw (on the hotspot: from before it came up)
curl -H "X-Lunette-Token: $TOK" "http://$IP/api/wifi/scan"

# open an app on the watch, or restart it if it is already open
curl -X POST -H "X-Lunette-Token: $TOK" "http://$IP/api/run?id=hello"

# the console: everything since byte cursor N (start at 0)
curl -i -H "X-Lunette-Token: $TOK" "http://$IP/api/log?since=0"
```

**Settings** are checked in `WebSettings.h` against the same `Config.h` bounds
the on-watch steppers use, so the browser cannot store a value the watch would
refuse. A request is all-or-nothing: one bad field and nothing changes, and the
error names the field. Unknown keys are refused rather than ignored, so a typo
does not look like a successful save. Keys: `tz` (standard-time minutes, a
multiple of 15), `dst`, `backlight`, `sleep`, `sleepSec`, `deepSleep`,
`deepSleepSec`, `volume`, `sound`, `appSound`, `stride`, `bt`, `wifiAuto`.
Changes apply immediately — the clock shifts with the time zone, the buzzer
and backlight change, Bluetooth comes up or goes down.

**Wi-Fi** is stored, never connected from the request: on the hotspot the radio
is busy, and on a router it would cut the session making the request. On the
hotspot that makes this phone-based Wi-Fi setup — save the network, press Stop,
the watch joins it (if "Join saved Wi-Fi at boot" is on). The watch stores at
most 32 password characters (the `wifiPass` buffer in `Settings.h`), and a
longer one is refused rather than truncated.

`GET /` serves the browser page and needs no token: you have to be able to
load it before you can type the code into it. `GET /editor.js` (the code
editor, gzipped, cached for a year under a versioned URL) is the only other
route without one. Both serve fixed code from flash and touch nothing.

**Uploads are atomic.** The body streams to `<path>.tmp` and is renamed over
the target only once it has arrived whole. `Vfs::writeAll` truncates before it
writes, so without this a dropped connection would leave a `main.lua` that does
not compile, in an app you then could not open to fix.

---

## What it will refuse

| | |
|---|---|
| `/` or `/apps` as a target | deleting either would take every app with it |
| `..` or `.` in any segment | including percent-encoded |
| Characters outside `A-Za-z0-9._-` and `/` | a whitelist, not a blacklist |
| Paths deeper than six segments | `apps/<id>/assets/<name>` is four |
| A `.tmp` or `.new` suffix | scratch for the atomic write above and for the store's asset downloads |
| Deleting `/apps/<id>/main.lua` or `app.json` | it would leave a registered app that cannot load — delete the app folder instead |
| Bodies over 4 MB | `WEB_EDIT_MAX_BYTES`, counted as they stream and aborted mid-transfer |

All of that is `WebPaths.h`, which is the entire security boundary and is
deliberately free of Arduino so `tools/test_webpaths.cpp` can throw real
traversal payloads at it on a host. If you touch that file, re-run the
mutations: legal `%`, no `..` check, depth off by one, `.new` not reserved,
`/apps` not reserved, the `/apps/` prefix matched with `strstr` (which would
turn `/x/apps/hello` into an uninstall), an over-long app id truncated instead
of refused, and `main.lua` deletable. All eight are caught today.

**Deleting an app folder is an uninstall.** `/apps/<id>` goes through
`AppStore::uninstall` — the same path as Settings → Installed Apps — which also
clears its NVS namespace, launcher entry and alarms. A raw delete would leave
all of that behind (see [the Files app note](../apps/files/AppFiles.h)). A
folder that was never registered (say, an `app.json` with no `main.lua` yet) is
removed along with the same per-app state, so a later app under that id starts
clean.

---

## When something is wrong

**If it's your app that's wrong**, look at the console first. It shows every
error that stopped a script, with the line, and clicking the error opens the
file there. It also keeps output from before you connected, so a crash from
before the page was open is still there.

**If the editor stays a plain text box**, either the firmware was built with
`WEB_EDITOR 0`, or `/editor.js` didn't load. A build without the editor reports
an empty `editor` in `/api/status`. Otherwise the serial log shows
`[web] req GET editor` when the browser asks for it. The plain text box works
either way.

**If nothing works at all**, the Developer screen carries its own diagnostics,
refreshed four times a second, because serial is not always working when you
need it:

| Reading   | Means                                                                 |
|-----------|-----------------------------------------------------------------------|
| `reqs`    | requests that have reached the watch since the server started         |
| `ip`      | read **live** from the radio, not the copy cached at start (On Wi-Fi) |
| `sta`     | `WiFi.status()`; `3` is `WL_CONNECTED` (On Wi-Fi)                     |
| `clients` | devices joined to the hotspot (Hotspot)                               |
| `idle`    | seconds since the last request                                        |

**`reqs` is the one that matters.** Load the page and watch it:

- **It stays at `0`** — nothing is reaching the watch, and nothing in the
  firmware is at fault. Check that your phone is on the same network rather
  than cellular, and that the router is not doing client isolation (common on
  guest networks and some mesh setups). A router that isolates clients is
  exactly the case Hotspot is for.
- **On the hotspot, `clients` drops back to `0`** — the phone joined and then
  left, usually because it decided a network with no internet was not worth
  keeping. Tell it to stay connected.
- **It climbs but the page fails** — packets are arriving and a handler is
  unhappy. The serial log prints `[web] req …` per request and the response
  body carries the reason.

**If `ip` disagrees with the URL printed above it**, your DHCP lease moved
after the server started and the address you typed is stale. Stop and start it
again.

The serial log carries the same information: `[web] up …` and `[web] sta …` at
start, `[web] alive …` every five seconds while running, and `[web] req …` per
request.

---

## Limits worth knowing

- **The hotspot is AP-only.** While it is up the watch is not on your router,
  so the store, updates and time sync wait until you press Stop. Running both
  at once would pin the hotspot to the router's channel and let a background
  reconnect knock the phone off it — [hotspot.md](hotspot.md) has the
  reasoning.
- **At most 4 devices on the hotspot** (`WEB_AP_MAX_CLIENTS`), and it refuses to
  start below `WEB_AP_MIN_HEAP` of free internal heap rather than come up
  half-working. The serial log prints the heap before and after starting.
- **The frame rate dips while a client is uploading.** The server is pumped
  from `loop()` rather than its own task, on purpose: it writes to LittleFS,
  which the render loop reads constantly, and Arduino's FS layer makes no
  thread-safety promise. Keeping it on one thread is worth a stutter in a tool
  you use deliberately. `WebEdit.h`'s header comment has the long version and
  the escalation path if it ever stops being worth it.
- **The first visit downloads the editor (~130 KB)**, and the frame rate dips
  while it goes out, for the same reason as an upload. After that the browser
  keeps it until the firmware changes, so it's once per firmware version, not
  once per visit.
- **The console holds 4 KB** (`WEB_LOG_BYTES`), a few dozen lines. A script
  printing faster than the page reads it shows `... older output dropped`;
  raising the number costs PSRAM, which has 8 MB to spare.
- **Up to 8 open files.** Opening a ninth closes the oldest tab with nothing
  unsaved, and it is refused if every other tab has unsaved changes.
- **Only the hotspot shows on the watch face** (the Wi-Fi icon turns accent). A
  server running over your router shows only on the Settings row and the
  serial log; it still times out on its own.
- **The Wi-Fi password is capped at 32 characters**, not WPA2's 63, by the
  `wifiPass` buffer in `Settings.h`. The page refuses a longer one rather than
  saving a truncated password that would never work.
