# Checks and publishing

`tools/preflight.sh` runs every consistency check. Run it before publishing.

Its job is narrow: **catch the things that drift.** This project has six
generated artifacts and four hand-published files, and every one of them has
gone out of sync at least once — each time producing a symptom that pointed
somewhere other than the cause.

> **There is no CI.** `.github/workflows/ci.yml` was removed deliberately: for
> a single-developer project it was upkeep without a corresponding benefit,
> since nothing merges without going through this machine anyway. The checks
> themselves did not go away — `preflight.sh` runs the identical set locally,
> and it is the same command CI was invoking. What was lost is the automatic
> nag on push, and the compile job.
>
> **What that costs you:** nothing catches a stale generated file if you forget
> to run preflight. The habit has to replace the robot. If this ever becomes a
> project with contributors, restore the workflow first — the failure modes in
> the table below are exactly the ones a stranger's pull request will hit.

---

## Why each check exists

Every one of these is a failure that actually happened.

| Check | The failure it prevents |
|---|---|
| `src/lua/` present and patched | A fresh clone (it is gitignored), or a hand-copied Lua. The build dies on `src/lua/lua.h: No such file`, or on `Compiler does not support 'long long'` pointing at luaconf.h, and neither message names `vendor_lua.sh`. |
| `generate_apps.py --check` | Edited an app, forgot to regenerate. The app silently does not exist in the build. |
| `generate_seed.py --check` | Edited a `.lua`, forgot to regenerate. The watch runs the *previous* version of the script, and nothing says so. |
| `generate_editor.py --check` | Edited the editor (`tools/editor/`) or changed the Lua API (`LuaVm.h`, or a row in `writing-apps.md`) without running `tools/build_editor.sh`. The watch serves an old editor, or autocomplete offers functions that no longer exist and misses new ones. It cannot rebuild, which needs Node, but it names the script. |
| `generate_catalog.py --check` | Edited a published script without re-signing. The watch refuses the download with `Content does not match hash`. |
| `generate_manifest.py --validate` | Manifest advertises a version the firmware does not carry. It installs, then offers itself forever. |
| `signing.py pubkey --check` | `Signing.h` does not match the key you sign with. Everything you publish is refused by every watch. |
| `fetch_ca.py --check` | The pinned CA expired, or is an intermediate that will rotate. All TLS stops, and OTA with it. |
| `luac -p` | Syntax error in a published app. Every watch that installs it gets a script-error screen. |
| non-ASCII check | An em-dash in a Lua comment. Seeded scripts become C string literals, where the escaping is compiler-dependent. |
| id validity + uniqueness | An id over 11 characters, or one colliding with another app. The firmware rejects it at boot — to a serial log nobody is watching. |
| `check_page.py --check` | Edited `tools/WebEdit.html` and forgot to paste it into `WEBEDIT_PAGE` in `WebEdit.h`, or the reverse. The watch quietly serves whichever copy is in `WebEdit.h`. `check_page.py --write` does the paste. |
| `check_page.py --js` (with Node) | A syntax error in the page's script. It kills the entire dev server page (Connect, Files, Settings), yet the firmware still compiles, because to the compiler the page is just a string. `node --check` parses without running. The error names the line in `tools/WebEdit.html`. |
| `check_namespaces.py` | A call written as `WebPaths::childPath` when the function lives in `FilesFormat`. The host tests below compile each leaf module but never its callers, so nothing else sees it until the Arduino build does. |
| `test_list` (87 cases) | List geometry drifting — a row pitch that paints over the header, a page index left pointing past a list that shrank. Both shipped once. |
| `test_files` (70 cases) | Path joining, middle-ellipsis fitting, size formatting and text pagination in the Files app. |
| `test_webpaths` (81 cases) | The dev server's entire security boundary: the character whitelist, dot segments, the depth limit, the reserved `.tmp`/`.new` suffixes, `/` and `/apps` never being targets, and what a delete means (an app folder is an uninstall; `main.lua`/`app.json` are refused). A miss here is a remote delete of every app, not a cosmetic bug. |
| `test_websettings` (79 cases) | The dev server's Settings tab: every field's bounds, all-or-nothing (one bad field changes nothing), unknown keys refused, the Wi-Fi password never serialised, JSON escaping of SSIDs, and Wi-Fi credential checks against the watch's buffer sizes. |
| `test_devlog` (35 cases) | The dev server console's ring buffer: reads since a cursor, wraparound, a cursor that was overwritten or comes from before a reboot, paging a big backlog 1 KB at a time, and the 32-bit byte counter wrapping. It caught a real bug on the first run: indexing by `head % size` breaks at the wrap unless the size is a power of two. |
| `test_apcreds` (19 cases) | The hotspot's name and passphrase: SSID stable per watch and distinct between watches, passphrase in an alphabet with no look-alike characters, no modulo bias, no truncation. |

The pattern: **anything that must agree with something else is checked
mechanically**, because on this project the human-sync failure rate is 100%.

---

## Running the checks

```
./tools/preflight.sh
```

Generators, signing key, pinned certificate, Lua syntax, metadata consistency,
a namespace cross-check, the editor bundle's freshness, and the host-compiled
test binaries in `tools/`: `test_list`, `test_files`, `test_webpaths`,
`test_alarms`, `test_sound`, `test_apcreds`, `test_websettings`,
`test_devlog`, `test_ancs` and `test_notifications`. Each is built with whatever `c++` resolves to, at `-std=c++17`.

Those exist because the headers they test (`UiGeom.h`, `FilesFormat.h`,
`WebPaths.h`, `DevLog.h` and the rest) are deliberately Arduino-free — C standard headers only — so the logic most worth
testing can be compiled and run on a laptop in under a second instead of being
reasoned about on a watch. Keeping them that way is a constraint worth
defending: the moment one includes `Arduino.h`, its tests stop being runnable
here.

Needs Python; a C++ compiler and `lua5.4` are both optional, and each gates
only its own checks — they are skipped with a note rather than failing when
absent. Node is optional in the same way: with it, preflight also parses the
dev server page's script; without it, that one check is skipped. Preflight
checks that `EditorBundle.h` is current but never rebuilds it. Only `tools/build_editor.sh` needs Node (18+),
and only when the editor or the Lua API changes.

It does **not** compile. That was the one thing CI did which nothing local
replaces — the build happens in the IDE, and the size-against-slot warning
below is worth reading each time.

### What the build needs pinned

These were enforced by the workflow and are now on you to keep right:

- **ESP32 core 3.3.2.** 3.3.0 switched the default BLE stack to NimBLE and this
  firmware is built against it. An unpinned core would change that silently.
- **`partitions.csv` and `upload.maximum_size=3145728`.** The stock partition
  schemes have no second OTA slot. Without the explicit maximum, the build
  reports the whole 16 MB chip as its ceiling and would not warn about a binary
  that overflows the 3 MB slot. **That number was `6291456` here until
  2026-09-16 and was wrong from the moment the app partitions went 6 MB -> 3 MB
  to buy filesystem space** — a stale ceiling does not fail loudly, it just
  stops warning, and the first symptom is a watch that will not boot after an
  OTA.

The build also prints size against that slot, and fails if it doesn't fit —
which the IDE will not tell you.

---

## Where the compiled binary goes

An Arduino build is **not reproducible.** Absolute paths and timestamps end up
inside the image, so rebuilding from byte-identical source gives a different
binary with a different MD5 and a different SHA-256.

That single fact drives the whole publishing rule:

> **Publish the exact binary you measured. Never a rebuild.**

```
Export Compiled Binary
python3 tools/generate_manifest.py --notes "..."     # reads THAT file
upload build/…/Lunette.ino.bin
commit manifest.json                                  # after the upload
```

`generate_manifest.py` reads whatever `build/` currently holds, so a rebuild
between generating the manifest and uploading breaks the match. If you rebuild
for any reason, regenerate the manifest too.

### Version numbers are plain semver

`generate_manifest.py` confirms the version in `Config.h` actually appears inside
the compiled binary — the check that stops a manifest advertising a build the
firmware does not carry. It looks for `\d+\.\d+\.\d+`.

It used to look for `\d+\.\d+\.\d{3}`, which worked only because every version
so far happened to have a three-digit patch number (`0.3.501`, `0.3.900`,
`0.3.992`). `0.4.0` was then rejected as a stale binary, pointing at the export
step — the one place the problem was not. **Use plain semver**: `0.4.0`, `0.4.1`,
`0.5.0`.

Do NOT zero-pad to keep a fixed width. `Ota.h` compares with `strcmp(...) == 0`,
equality only, so padding buys nothing today; and it cannot buy ordering
tomorrow either, because the same problem lives one component up —
`strcmp("0.10.0", "0.9.0")` reads `0.10.0` as older. If an ordered comparison is
ever needed (a downgrade floor, say), the answer is to split on `.` and compare
the components as integers, which is correct for every width.

### Signing turned this from silent to loud

This used to be the most expensive mistake available: a mismatched binary
downloaded fully, failed its MD5 at the very end, and reported `Verify failed`
— naming neither the manifest nor the binary. The watch was fine; the hour
spent finding it was not.

Now the manifest carries a SHA-256 and a signature over it, and a mismatch
fails as `Content does not match hash`, which says what is actually wrong.
`./tools/preflight.sh` catches it before you publish at all.

**`merged.bin` is not the file.** It is the full flash image with the
bootloader prepended. It starts with the same `0xE9` magic, writes cleanly,
matches its own MD5 — and then does not boot. `generate_manifest.py` looks for
`Lunette.ino.bin` specifically, and refuses anything else.

## The individual checks

`preflight.sh` is a wrapper; each of these can be run on its own when you want
to know which one is unhappy:

```bash
cd Lunette
python3 tools/signing.py pubkey    --check
python3 tools/fetch_ca.py          --check     # offline
python3 tools/fetch_ca.py --check  --live      # before a release; hits the host
python3 tools/generate_apps.py     --check
python3 tools/generate_seed.py     --check
python3 tools/generate_catalog.py  --check
python3 tools/generate_manifest.py --validate
```

Each one prints what it validated.

---

## `--check` vs `--validate`

`generate_manifest.py` has both, and the distinction is not arbitrary.

**`--check`** compares `manifest.json` against a locally built binary — real
size, real MD5. It requires `build/Lunette.ino.bin`, so it only works after an
export.

**`--validate`** checks internal consistency: valid JSON, all fields present,
version agreeing with `Config.h`, url containing that version, plausible size
and MD5. No binary needed.

`preflight.sh` uses `--validate` because **an Arduino build is not
byte-reproducible.** Paths and timestamps end up in the image, so any rebuild
has a different MD5 than the one you published, and `--check` would fail
whenever `build/` held anything other than the exact binary you shipped —
for a reason that has nothing to do with the code.

---

## Which repo this belongs to

There are two, and they do different jobs.

| | `Lunette` | `esp-32-ota` |
|---|---|---|
| Holds | firmware source, tools, docs | files the watch downloads |
| Contains | `.ino`, `.h`, `lua/`, `store-apps/`, `tools/` | `manifest.json`, `catalog.json`, the `.bin`, published `.lua` |
| Anything compiled? | yes | no |
| **Checks** | **here** | none needed |
| Signing key | never committed; used here | never touches it |

**The checks belong to the source repo.** The hosting repo is a web server that
happens to be version-controlled — nothing in it is built, checked, or signed.
What it serves was signed here first.

They connect at one point: `manifest.json` and `catalog.json` are *generated*
in the source repo and *copied* to the hosting repo. That copy is the moment
worth being careful about, because a bad manifest there is discovered by a
watch failing to update, not by anything on your machine. Run
`tools/preflight.sh` before copying and that class of failure is gone.

### Why the binaries are committed rather than attached to a GitHub Release

Deliberate, and worth writing down because the conventional advice points the
other way.

Committed files are served from `raw.githubusercontent.com`. Release assets are
served from `github.com/.../releases/download/...`, which answers **302** and
redirects to `objects.githubusercontent.com`. Two consequences on a device:

- **An extra TLS handshake per download**, on a part where heap is the scarce
  resource and BLE is competing for it.
- **A second certificate chain.** The manifest comes from
  `raw.githubusercontent.com`. TLS verification is now on (see
  [security.md](security.md)), and the pinned root covers the manifest and the
  firmware together only because they share a host. Release assets do not, so
  moving to them would mean pinning a second CA — a second thing that can
  expire and take OTA down with it. This is now a concrete argument for the
  committed-binary approach, not just a hypothetical one.

The cost of committing them is that git keeps every version forever, and
binaries barely delta-compress — each release is roughly its full size in
history. At ~1.5 MB per build that is 30 MB after twenty releases, in a repo
nobody clones, that the watch never reads as history. Not a problem at this
scale; worth revisiting if releases ever reach the hundreds.

### Could the two repos be one?

**Yes, and that is the plan:** the hosting repo will be folded into this one.
Everything in this section describes the arrangement as it stands today, which
stays accurate until that happens.

Yes. If the source repo is public, the raw URLs could point straight at it and
the copy step would disappear — one less place for drift. The separation buys
you a source history uncluttered by build artifacts, which is a matter of taste
rather than a technical constraint.

## Repo layout

`.gitignore` sits beside `Lunette/`, at the repo root. It covers `build/`
(40 MB of `.elf` and `.map`), `src/lua/` (vendored third-party source that
`tools/vendor_lua.sh` reproduces), and — importantly — `*.pem` and `*.key` at
any depth, so a signing key cannot be committed by accident. See
[security.md](security.md).

---

## Signing, and checking without the key

Every check here runs on **public material only** — none of them needs the
private signing key. `generate_catalog.py --check` verifies signatures against
the public key in `Signing.h` rather than re-deriving them, and
`signing.py pubkey --check` degrades to "is this a valid P-256 key" when the
key file is absent, doing the match check only on a machine that has it.

That is not an accident of implementation; it is the property that would let
this run somewhere untrusted. **If CI is ever restored, it must stay that
way:** a signing key in a repository secret means "anyone with repo access can
sign firmware that every watch installs," which is a materially weaker
guarantee than the one signing exists to provide. The split to keep is *builds
and checks are automatable; signing and publishing are not*. See
[security.md](security.md).

The useful consequence today: `--check` catches a script edited without being
re-signed, which is the failure that actually happens.

Python dependencies for the signing tools: `cryptography` and `certifi`. Both
are imported lazily, so `--check` and `--validate` still run without them.

---

## Dependencies

Two libraries are installed from the Arduino index:

```
GFX Library for Arduino
NimBLE-Arduino
```

`CST816_TouchLib` is **vendored** into `Lunette/src/CST816_TouchLib/` and
compiles with the sketch — it is not installed at all. It is not in the index,
so CI would otherwise depend on a git URL that could move; and pinning it
matters more than the others, because `Input.h`'s gesture constants were tuned
against that specific version. See
[`src/CST816_TouchLib/VENDORED.md`](../src/CST816_TouchLib/VENDORED.md).

Lua is vendored too, but re-fetched by `tools/vendor_lua.sh` rather than
committed — it is upstream source with a fixed version number, and the script
reproduces it exactly.

Once the compile is green, consider pinning `arduino-cli` to a specific version
in the install step. It currently takes latest, which is one more thing that
can change underneath a passing build.

---

## What these checks do not cover

Worth being explicit, so "all clear" is not read as more than it is:

- **Nothing compiles.** That was CI's other job and nothing local replaces it —
  a green preflight says the metadata agrees with itself, not that the firmware
  builds. It does now confirm the *sources* needed to compile are present and
  correctly patched (`src/lua/`), because that check is a file test rather than a
  build, and it is the first thing a fresh clone gets wrong.
- **Nothing runs on hardware.** A compile proves it builds, not that it works.
  Every behavioural finding this project has made — the `_failed` flag never
  clearing, seeded apps resurrecting after uninstall, `%u` in `luaL_error` —
  came from running it on the watch and reading the serial log.
- **No Lua semantics.** `luac -p` parses; it does not know whether
  `sys.imu()` was declared in `needs`.
- **No download verification.** The catalog's sizes are checked against the
  files in the repo, not against what a CDN actually serves.
