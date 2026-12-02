# The web editor

The dev server's page is a small IDE: a CodeMirror editor with Lunette API
autocomplete, a **Run** button, and a console showing what your app prints and
where it crashed. The loop it is built for:

```
edit -> Run -> read the console in the browser -> click the error -> fix
```

How to use it is in [dev-server.md](dev-server.md#the-editor). This document
covers how it works and why it is built the way it is.

---

## Constraints

- **Single-threaded, pumped from `loop()`.** Every endpoint runs on the loop
  thread (see the note at the top of `WebEdit.h`). That is also what makes it
  safe for `/api/run` to switch apps synchronously.
- **`WebEdit.h` must not include `AppScript.h` or `AppStore.h`.** Anything that
  touches `AppManager` is a function pointer the sketch supplies (`setAppHooks`,
  `setUninstall`, and so on). Run follows the same pattern.
- **A synchronous `WebServer`, no WebSockets.** The console is polled. At these
  sizes that is fine, and an async server would undo the single-thread
  guarantee.
- **Polling must not hold the server open.** The ten-minute idle timeout is how a
  forgotten server (and a forgotten hotspot) expires. So read-only polling
  endpoints check the token but do **not** count as activity. A console tab left
  open cannot keep the server up.
- **The page source is `tools/WebEdit.html`.** `python3 tools/check_page.py
  --write` pastes it into `WEBEDIT_PAGE` in `WebEdit.h`, and preflight fails if
  the two differ.

---

## The console — `DevLog.h`

- **A 4 KB ring buffer in PSRAM**, allocated by `WebEdit::begin()`, so it only
  exists in a `WEB_EDIT 1` build. With no buffer, every write is a single null
  check, which is why `LuaVm.h` can call it without any `#if`. The core
  (`DevLog::Ring`) is Arduino-free and host-tested by `tools/test_devlog.cpp`.
- **What goes in:** `print()` from a script, prefixed with the app id
  (`[hello] taps 3`); every error that stops a script (compile, runtime, time
  budget, out of memory); load results (`[hello] loaded in 14ms, peak 9KB`); and
  a `--- run hello ---` marker from each Run. Serial output is unchanged: the
  ring is an extra copy, not a redirect.
- **Byte-cursor protocol.** The ring counts every byte ever written. The page
  asks `GET /api/log?since=N` and gets the bytes after `N`, plus the next cursor
  in `X-Log-Next`. If `N` was already overwritten, or is ahead of the ring (the
  watch rebooted under an open page), the read starts at the oldest byte held and
  sets `X-Log-Dropped`, so the page can say output was dropped. The watch keeps
  no per-client state.
- At most 1 KB per response; the page keeps asking while answers come back full.
  Output from before you connected is still there, so the error that made you
  open the page is the first thing you see.

## Run — `POST /api/run?id=<id>`

- The id is validated like `newapp`, then handed to the sketch's `webRunApp`
  hook.
- The hook refuses while an alarm is ringing (the alarm owns the screen), wakes
  the watch from light sleep, counts as user activity, and calls
  `AppManager::relaunch()`.
- `relaunch()` switches to a different app, or, for the app already on screen,
  runs `onExit()` then `onEnter()`. For a script app a fresh `onEnter()` re-reads
  `main.lua` into a new Lua state, which is exactly "run what I just saved".
- In the page, Run first saves every unsaved file of that app, so an edited
  `app.json` never runs with the old manifest.

---

## The editor is built into the firmware

The editor is a CodeMirror 6 bundle compiled into the firmware and served by
the watch itself. That means it works on the hotspot, where a CDN cannot be
reached.

### Why firmware and not the filesystem

An earlier design put the bundle on LittleFS to save firmware space. Measured
against the real numbers, that trade did not pay:

- **The space is affordable.** About 130 KB gzipped is a small share of the
  firmware slot's headroom.
- **Nothing to install.** On the filesystem, the file would need a way onto each
  watch (an upload button, a store entry, the USB uploader). In firmware, every
  `WEB_EDIT 1` watch simply has it.
- **Autocomplete cannot go stale.** The API list ships in the same binary as the
  bindings it describes. A file on disk could outlive the firmware update that
  changed the API.
- **One less path to secure and test.** No extra web root beside `WebPaths`, and
  no "editor missing" state.


### How the bundle is built

```
tools/editor/            main.js + package.json (exact versions pinned)
tools/build_editor.sh    npm ci, then esbuild -> tools/editor/dist/editor.js
tools/generate_editor.py dist/editor.js -> EditorBundle.h (gzipped PROGMEM array)
```

- **`EditorBundle.h` is committed**, like `SeededApps.h`, so the Arduino build
  needs no Node. Only rebuilding the editor does.
- **Hard budget: 256 KB gzipped.** The generator refuses anything larger rather
  than let the firmware creep towards the slot size.
- **Reproducible.** `npm ci` installs exactly what `package-lock.json` says, and
  the generator writes the gzip header itself (no name, mtime 0, fixed OS byte).
  Python writes a different OS byte in 3.10 than in 3.11+, and that alone once
  gave two machines two different headers from the same bundle.
- **Autocomplete comes from `LuaVm.h`.** The generator builds the API list from
  the binding tables and embeds it in the bundle.
- **Preflight runs `generate_editor.py --check`.** It fails if the API list no
  longer matches `LuaVm.h`, or if anything in `tools/editor/` changed without a
  rebuild.
- **Licences.** CodeMirror is MIT. `build.mjs` copies each bundled package's
  LICENSE into a banner at the top of the bundle, and
  `THIRD-PARTY-NOTICES.md` has the entry.

### How it is served

- `/api/status` reports the bundle's version (empty with `WEB_EDITOR 0`). The page
  then loads `/editor.js?v=<version>`, so the page in flash never changes and a
  build without the editor never asks for it.
- The response is sent straight from flash with `Content-Encoding: gzip` and a
  year-long, immutable `Cache-Control`. The version in the URL means a browser
  downloads it once per firmware version. It is public code, so it needs no
  token, like `GET /`.
- That one-time send blocks `loop()` for a moment, the same accepted cost as an
  upload.
- **The textarea is the fallback.** The page upgrades itself only once
  CodeMirror is ready, carrying over anything already typed. A bundle that fails
  to load or throws leaves a working editor, not a blank one.
- Everything that touches the editing surface goes through one interface in the
  page (`ED`). The textarea and CodeMirror both implement it, so the rest of the
  page does not care which one is running.

---

## Not planned

- **A screen mirror.** The watch is on your wrist next to the browser, and each
  frame would block `loop()` for a ~134 KB transfer.
- **A step-through debugger.** Possible with `lua_sethook`, but pausing the VM
  inside `loop()` fights the script time budget and freezes rendering. Console,
  clickable errors and Run cover most of what it would be used for.
- **A REPL into a running app.** That is remote code execution behind a six-digit
  code. If it ever happens, it goes behind its own `Config.h` flag, off by
  default.
- **An async server or WebSockets.** See the constraints above.
