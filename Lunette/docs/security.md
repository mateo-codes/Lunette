# Security

How the watch decides that code is safe to run, and what that does and does not
cover.

Three mechanisms, each answering a different question:

|           | Question                                                 | Where                    |
|-----------|----------------------------------------------------------|--------------------------|
| Pinned CA | Am I talking to the real host?                           | `Certs.h`, `setCACert()` |
| Signature | Did the person with one of our keys produce these bytes? | `Verify.h`, `Signing.h`  |
| Sandbox   | What can this code do once it runs?                      | `LuaVm.h`                |

The first two are this document. The third is [writing-apps.md](writing-apps.md).

---

## First-time setup

Two files are generated and are not in the repo, because only you can make
them. Nothing compiles until they exist, and `tools/preflight.sh` tells you so.

```
python3 tools/signing.py keygen     # once, ever
python3 tools/signing.py pubkey     # writes Signing.h
python3 tools/fetch_ca.py           # writes Certs.h
```

**Back the private key up before you sign anything.** It defaults to
`~/.lunette/signing-key.pem`. Once a watch runs firmware built with the
matching public key, it refuses every update not signed by that private key —
including the update that would teach it a new one. Losing the key means USB
recovery on every watch, permanently. `.gitignore` keeps `*.pem` out of the
repo; that is a safety net, not a plan.

---

## What signing actually buys

The manifest has always carried an MD5, and `Update` checks it. That catches a
truncated download — a transport failure. It never caught a hostile one: the
MD5 travels in the same manifest over the same connection, so anything able to
serve a different image serves a matching MD5 alongside it.

A signature is different in kind. The watch carries a public key compiled into
its firmware, and installs an image only if it carries a signature that key
verifies. An attacker can serve any bytes they like and cannot sign them.

```
you                          the network                     the watch
────────────────────────────────────────────────────────────────────────
build image                                                  
sha256(image) ──► sign with private key ──► manifest.sig
upload image + manifest ────────────────►  (anyone may tamper here)
                                           ──► download, sha256 as it streams
                                           ──► compare to manifest.sha256
                                           ──► verify sig against Signing.h
                                           ──► only now flip the boot partition
```

The signature covers the **image digest**, not the manifest. Signing the
manifest would prove nothing — whoever can replace the manifest can replace a
signature over it just as easily.

**Store scripts get the same treatment.** `catalog.json` carries a `sha256` and
`sig` per app, verified in `Catalog.h` before the script reaches the Lua VM.
The sandbox already bounds what a script can *do*; signing answers whether it
is a script you approved at all. That question gets sharper the moment the
catalog accepts submissions from anyone but you.

**An unsigned artifact is refused, never waved through.** If a missing
signature meant "skip the check," stripping it would be all an attacker needed.

### Assets are checksummed, not signed

Sidecar `.spr` files carry a SHA-256 in the catalog and no signature. That is a
deliberate line, not an omission:

- **A hostile asset cannot become code.** `sprite.load` validates the `SPR1`
  magic and checks the declared width and height against the payload length;
  `gfx.sprite` bounds-checks the blit. The worst a substituted file achieves is
  wrong pixels.
- **The network path is already covered** by the pinned CA. Signing assets
  would only defend against the host itself being compromised, and only to
  prevent someone showing you a wrong *image*.
- **The checksum earns its place** against the failure that does happen: a file
  on the host drifting out of step with the catalog at a size that still looks
  correct. `size` alone misses that; the digest does not.

If that trade ever stops holding — an asset format that the firmware *parses*
rather than blits, say — the cheap fix is to extend what the existing script
signature covers to include the asset digests. One signature, no new files.

---

## What it does not cover

**Downgrade.** Nothing refuses an older correctly-signed image. That is
deliberate: `Ota.h` compares versions with inequality rather than ordering,
specifically so the fleet can be moved back to a known-good build. Anti-rollback
would break a property that file went out of its way to provide. So someone on
the network path can pin a watch to an older release you signed — they still
cannot install anything you did not sign.

**A compromised build machine.** The active key lives on your laptop. Anything
that can read it can sign firmware every watch will install — until you notice
and rotate to the offline anchor, which is what
[two-key-signing.md](two-key-signing.md) exists for. It makes the compromise
survivable, not detectable. This is why the key
does not go in CI: a repo secret means "anyone with repo access can sign," a
weaker property than the one signing is for. CI builds; you sign and publish.

**The first signed build.** Firmware that verifies signatures cannot verify its
own arrival — the code doing the checking is the code being installed. Flash it
over USB, or accept that one OTA is taken on trust. Doing this while you are
the only user is the cheapest it will ever be.

**Everything after the sandbox.** A signed script is still only as safe as
`LuaVm.h` makes it. Signing says who wrote it, not that it is good.

**The dev server, which ships enabled.** `WEB_EDIT` in `Config.h` compiles in
a web server that lists, reads, uploads and deletes files and changes settings
([dev-server.md](dev-server.md) covers using it), and it defaults to `1`. That
is a deliberate choice for a development watch, and it is the single largest
piece of attack surface this project adds on purpose, so it is worth being
exact about what it does and does not mean.

It means the server EXISTS on a watch flashed from this repo. It does not mean
anything is listening: nothing starts until someone taps On Wi-Fi or Hotspot in
Settings → Developer, and then only with a six-digit token shown on the watch's
own screen. The build flag used to be the gate; it is not any more, so the runtime
protections below are now carrying the weight alone. Read them as load-bearing
rather than as defence in depth.

The exposure, stated precisely: everything under `/apps` is executed as Lua, so
a write endpoint on the network is a way to run code on the watch. Since the Settings tab, it is also a way to change the watch's settings —
including which Wi-Fi network it joins, which is enough to move it onto a
network someone else controls.

What that buys an attacker is bounded, and worth stating precisely rather than
vaguely. The code they land runs inside `LuaVm.h`'s sandbox: no `io`, no `os`,
no `require`, a memory cap and a time budget. But they can also rewrite
`app.json`, and `needs` is what grants `net` and `imu` — which is enough to
ship your motion data somewhere. What they cannot reach is native execution, a
firmware replacement (still signature-gated in `Ota.h`), or your Wi-Fi
credentials, which live in NVS and not on this partition.

The runtime protections:

- Off until started from Settings — either on the router the watch is
  already connected to, or on the watch's own **hotspot**. The hotspot is
  WPA2 with a random passphrase generated on every start and shown only on
  the watch; it keeps strangers off the network and encrypts the traffic, but
  it is not what authorises a write. The token below still is, so being on the
  network and being allowed to run code stay two separate things. The captive
  DNS that makes phones pop the page up runs only on the hotspot, never on
  someone else's network.
- A six-digit token, regenerated on every start and shown **on the watch's own
  screen**. That is the trust anchor a headless board lacks: physical
  possession is the credential, there is nothing stored to steal, and nothing
  to rotate if someone reads it over your shoulder. Compared in constant time.
- Paths checked by `WebPaths.h`, which is a character whitelist rather than a
  blacklist and is host-tested by `tools/test_webpaths.cpp` against real
  traversal payloads. That file is the entire security boundary. Since
  2026-09-25 it allows the whole LittleFS partition rather than only `/apps`:
  only `/apps/<id>/main.lua` is executed, so a write elsewhere cannot run code,
  and NVS (credentials, settings, app storage) is a different partition. `/`
  and `/apps` are never targets, and deleting an app folder is an uninstall.
- Settings writable over the web are bounded by the same `Config.h` limits as
  the on-watch steppers (`WebSettings.h`). The Wi-Fi password can be replaced
  but is never sent to the browser.
- Uploads streamed and size-capped as they arrive, written to a temp file and
  renamed over the target, so a dropped connection cannot leave a `main.lua`
  that will not compile.
- An idle timeout that stops the server on its own, so one left running is a
  mistake that expires rather than one that persists to the next reboot. The
  console's once-a-second polling (`/api/log`) is authenticated but does not
  count as activity, so a browser tab left open cannot hold the server, or
  the hotspot, up forever.

Three routes came with the web IDE
([web-editor.md](web-editor.md)), and none of them adds a capability the
token did not already grant:

- `POST /api/run` opens or restarts an installed app. That is less than an
  upload already allowed, since uploaded code runs on the next open anyway.
  It is refused while an alarm is ringing.
- `GET /api/log` returns what scripts printed and the errors that stopped
  them: the last 4 KB, from a ring in PSRAM that fills whether or not the
  server is running. If an app prints something private, anyone holding the
  token can read it. That adds nothing: the token already lets them upload
  code that reads the app's storage and prints it.
- `GET /editor.js` is **unauthenticated**, like `GET /`. It serves one fixed,
  gzipped bundle from flash (`EditorBundle.h`) and takes no input beyond an
  ignored cache-busting query, so there is nothing to probe. The code is
  CodeMirror, pinned to exact versions in `tools/editor/package-lock.json`,
  and runs in your browser, not on the watch.

**What it still does not have:** a watch-face indicator for a server running
over a router. The hotspot shows on the face (the Wi-Fi icon turns accent), but
a server on your home network is visible only on the Settings row and the
serial log. It times out on its own either way.

---

## The clock

Certificate validation checks that a certificate is valid *now*, so it needs a
real clock. The ESP32 boots at 1970, which is before every certificate ever
issued, and the chain fails with a generic handshake error that says nothing
about time.

This never came up while the firmware used `setInsecure()`. It appeared the
moment the CA was pinned, and it looks exactly like a broken pin.

**Which clock matters:** `Net::ntpSynced()`, not `Clock::valid()`. `Clock` is
the hardware RTC behind the watch face. The *system* clock that mbedTLS reads
is set only by SNTP in `Net::pumpNtp`, and nothing calls `settimeofday()` from
the RTC. A watch can have a perfectly good `Clock::valid()` and still be at
epoch zero as far as TLS is concerned. Gating on `Clock::valid()` would compile,
read more naturally, and be wrong.

So `Ota::checkNow`, `Ota::install`, `Catalog::refresh` and `Catalog::download`
all refuse with `Clock not set - wait for sync` rather than letting the user
watch a TLS error they cannot act on.

**Consequence:** with no RTC backup cell, a cold boot cannot update until it
has been on WiFi long enough for SNTP to answer. That is a real constraint, and
it links the RTC decision in Phase 1 of the roadmap to this one.

---

## Certificate rotation

`Certs.h` pins a **root** CA, not the server's own certificate.

- leaf certificates rotate every few months — pinning one schedules an outage
- intermediates rotate every few years, without announcement
- roots last 10–20 years and change loudly

The trade: pinning a root trusts every certificate that root issues. That is a
weaker guarantee than leaf pinning, and the right one here, because the failure
it avoids is a bricked update path. Signing is what defends against a bad
certificate under the same root, and does so far more strongly than pinning
could.

`tools/preflight.sh` runs `fetch_ca.py --check`, which is **offline** — it
confirms `Certs.h` parses, is self-signed, and has not expired. Use
`--check --live` before a release to confirm the host still chains to it; no
local check can see the host moving to a different CA.

### The current chain, and why it needs watching

As of 2026-08, `raw.githubusercontent.com` presents:

```
*.github.io  →  YR1  →  Root YR  →  ISRG Root X1   (pinned)
```

`Root YR` is a newer root being **cross-signed** by ISRG Root X1 — vouched for
by an older, universally trusted root so that clients which have not yet
learned it can still validate. `Certs.h` pins ISRG Root X1, which is both
correct and currently the only option: `Root YR` is not yet in the Mozilla
bundle, so there is no trusted self-signed copy to pin.

**That is also what makes it safe for now.** The server cannot drop the
cross-signature until `Root YR` is widely trusted, which takes years — the
cross-signature exists precisely because it is not.

The day it *does* change, a watch pinning only ISRG Root X1 stops being able to
build a path, and OTA dies with nothing expired to explain it. Two things
prevent that:

- `fetch_ca.py` pins **both** roots automatically once `Root YR` appears in
  certifi as a self-signed root, which will happen well before the
  cross-signature is dropped.
- `fetch_ca.py --check --live` fails the moment the live chain stops matching
  what is pinned — the early warning. **Run it before every release**, and
  keep `certifi` current (`pip install -U certifi`), since a stale bundle is
  what would hide the transition.

**If the pin goes stale, OTA stops, and OTA is how you would ship the fix.**
Recovery is USB. Re-run `fetch_ca.py` well before the expiry printed in
`Certs.h`.

---

## Failure messages

What appears on the watch, and what it means:

| Message | Cause |
|---|---|
| `Clock not set - wait for sync` | SNTP has not answered yet |
| `Unsigned - refused` | The manifest or catalog entry has no signature — a publishing mistake |
| `Malformed signature` | The `sig` or `sha256` field is not valid hex |
| `Content does not match hash` | Bytes changed in transit, or the manifest is stale |
| `SIGNATURE INVALID` | Internally consistent, but signed by nobody the watch trusts |
| `Bad signing key in firmware` | NO key in `Signing.h` parsed — a build problem, not an attack. A single malformed key is skipped and logged instead; see [two-key-signing.md](two-key-signing.md) |

`Content does not match hash` is far more often a stale manifest than an
attack; it is the same drift `generate_manifest.py` exists to prevent.

---

## Rotating the signing key

**Supported, and set up in advance.** `Signing.h` carries a SET of keys and
`Verify.h` accepts an artifact that any of them verifies, so the transition this
section used to describe as impossible is now a procedure:

1. Ship a build that trusts **both** keys — signed with the key watches already
   trust, so it goes over ordinary OTA.
2. Let it reach every watch.
3. Only then drop the old key.

Step 1 has already happened: the fielded firmware carries an **active** key and
an offline **recovery** anchor whose private half is not on the build machine.
That anchor is what makes step 3 reachable, and it had to exist before it was
needed — a watch that already refuses your new signatures cannot be reached over
the air to be taught anything.

Full model, custody rules, setup, and the rotation runbook:
**[two-key-signing.md](two-key-signing.md)**.
