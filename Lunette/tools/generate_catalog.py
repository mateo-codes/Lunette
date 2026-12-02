#!/usr/bin/env python3
"""
generate_catalog.py — build catalog.json from store-apps/

    python3 tools/generate_catalog.py
    python3 tools/generate_catalog.py --base https://example.com/apps
    python3 tools/generate_catalog.py --check

WHY THIS IS GENERATED
Because a hand-written catalog drifts, and we have already paid for that lesson
once: the OTA manifest carried a size and hash typed by hand, and the watch
correctly refused the download while the error pointed somewhere else entirely.
Sizes and URLs are facts about files on disk, so they are read from the files.

The catalog is the AUTHORITATIVE metadata: the device writes app.json from the
catalog entry rather than downloading a second file, so a version here is the
version the watch reports. Two sources would eventually disagree, and the
symptom would be a store that offers an update forever.

WHAT IT VALIDATES
ids against the same 1-11 char [a-z0-9_] rule the firmware enforces, folder
names matching ids, real JSON, declared "needs" against what the bindings
actually grant, scripts against STORE_MAX_SCRIPT, and the number of apps
against Catalog::MAX_ENTRIES — the watch keeps the first that many and drops
the rest without telling anyone, so a longer catalog is refused here instead.

SIGNING
Every entry carries a sha256 and an ECDSA signature over the script, checked
on the watch against the public key in its firmware (Verify.h). A script that
does not verify is refused before it ever reaches the Lua VM.

The sandbox already bounds what a script can DO. Signing answers a different
question — whether this script is one you approved at all — and that question
only gets sharper once the catalog accepts submissions from people who are not
you. It also closes the gap where the download had no integrity check of any
kind: a truncated script fails to parse, but a substituted one parses fine.

    python3 tools/generate_catalog.py --sign-key ~/.lunette/signing-key.pem

Same key as the firmware, so a watch trusts its apps and its OS for the same
reason. --unsigned writes a catalog every watch will refuse; it exists for
local testing and for seeing the diff before committing to a signature.
"""

import argparse
import json
import re
import sys
from pathlib import Path

import assets as assetlib
import signing

ID_RE = re.compile(r"^[a-z0-9_]{1,11}$")
REQUIRED = ("id", "name", "version", "author")

# Mirrors LuaVmDetail::Grant. A need the firmware cannot grant is a typo, and a
# typo here means a binding silently returns nil on the watch.
KNOWN_NEEDS = {"clock", "battery", "imu", "net", "alarm", "sound", "media", "notify",
               "steps"}

# Keep in step with STORE_MAX_SCRIPT in Config.h.
MAX_SCRIPT = 2 * 1024 * 1024

# Read from Catalog.h rather than copied here, so the two cannot drift.
MAX_ENTRIES_RE = re.compile(r"static\s+const\s+uint8_t\s+MAX_ENTRIES\s*=\s*(\d+)\s*;")

DEFAULT_BASE = "https://raw.githubusercontent.com/mateo-codes/Lunette/main/Lunette/store-apps"


class CatalogError(Exception):
    pass


def load(folder: Path, base: str, key=None) -> dict:
    manifest, script = folder / "app.json", folder / "main.lua"
    if not manifest.is_file():
        raise CatalogError(f"{folder}: no app.json")
    if not script.is_file():
        raise CatalogError(f"{folder}: no main.lua")

    try:
        meta = json.loads(manifest.read_text())
    except json.JSONDecodeError as e:
        raise CatalogError(f"{manifest}: invalid JSON — {e}")

    for field in REQUIRED:
        if field not in meta or not str(meta[field]).strip():
            raise CatalogError(f"{manifest}: missing required field '{field}'")

    app_id = meta["id"]
    if not ID_RE.match(app_id):
        raise CatalogError(f"{manifest}: id '{app_id}' must be 1-11 chars of [a-z0-9_]")
    if folder.name != app_id:
        raise CatalogError(f"{manifest}: id '{app_id}' does not match folder '{folder.name}'")

    needs = meta.get("needs", [])
    unknown = set(needs) - KNOWN_NEEDS
    if unknown:
        raise CatalogError(f"{manifest}: unknown needs {sorted(unknown)}; "
                           f"valid: {sorted(KNOWN_NEEDS)}")
    # Catalog::Entry::needs is 40 bytes, and the watch DROPS an array that does
    # not fit rather than truncating it — the installed app would get no grants
    # at all, and the store would not show the "notify" privacy warning.
    if len(json.dumps(needs)) > 39:
        raise CatalogError(f"{manifest}: needs {json.dumps(needs)} is over 39 chars "
                           f"as JSON; the watch would drop it (Catalog::Entry::needs)")

    size = script.stat().st_size
    if size > MAX_SCRIPT:
        raise CatalogError(f"{script}: {size} bytes exceeds STORE_MAX_SCRIPT ({MAX_SCRIPT})")

    # The device caps its name/description buffers; anything longer is silently
    # truncated on screen, so say so here instead.
    if len(meta["name"]) > 19:
        raise CatalogError(f"{manifest}: name '{meta['name']}' exceeds 19 chars")
    if len(meta.get("description", "")) > 39:
        raise CatalogError(f"{manifest}: description exceeds 39 chars")

    # Hashed from the file's BYTES, not from text read and re-encoded — the
    # watch hashes exactly what came off the wire, and a stray newline
    # translation on the way through would be invisible here and fatal there.
    digest = signing.sha256_bytes(script.read_bytes())

    try:
        found = assetlib.scan(folder)
    except assetlib.AssetError as e:
        raise CatalogError(str(e))

    entry = {
        "id": app_id,
        "name": meta["name"],
        "version": meta["version"],
        "author": meta["author"],
        "description": meta.get("description", ""),
        "needs": needs,
        "url": f"{base.rstrip('/')}/{app_id}/main.lua",
        "size": size,
        "sha256": digest.hex(),
        "sig": signing.sign_digest(key, digest).hex() if key else "",
    }

    # ASSETS GO LAST, and only when there are any.
    #
    # The device removes this array before doing its flat key lookups
    # (Catalog::withoutAssets), so ordering is not load-bearing for
    # correctness — but an asset object carries its own "name", "size" and
    # "sha256", and putting them ahead of the app's own would make every
    # hand-inspection of this file misleading. Keep them last.
    #
    # Assets are checksummed, not signed: see the note in Verify.h.
    if found:
        entry["assets"] = assetlib.manifest(found)

    return entry


def max_entries(root: Path):
    """(Catalog::MAX_ENTRIES, None) or (None, error)."""
    catalog_h = root / "Catalog.h"
    m = MAX_ENTRIES_RE.search(catalog_h.read_text()) if catalog_h.is_file() else None
    if not m:
        return None, f"cannot find Catalog::MAX_ENTRIES in {catalog_h}"
    return int(m.group(1)), None


def check(args, apps: list, target: Path) -> int:
    """Is the committed catalog current, and are its signatures still good?

    Signatures are VERIFIED here, not re-derived — this needs only the public
    key the firmware carries, so it runs on any machine, with or without the
    signing key. That is also the stronger check: it catches a script edited and
    the catalog regenerated WITHOUT re-signing, which re-deriving would happily
    paper over.

    This is exactly the drift that has bitten this repo before, one field over:
    store-apps/snake/main.lua was edited and catalog.json kept the old size, so
    the watch refused a download that looked correct in the repo.
    """
    if not target.is_file():
        print(f"error: no catalog.json at {target}", file=sys.stderr)
        return 1

    try:
        committed = json.loads(target.read_text())
    except json.JSONDecodeError as e:
        print(f"error: catalog.json is not valid JSON — {e}", file=sys.stderr)
        return 1

    sigs = {a.get("id"): a.get("sig", "") for a in committed.get("apps", [])}

    # Reuse the committed signatures when rebuilding the text to compare, so a
    # missing private key shows up as "unsigned" rather than as "stale".
    for a in apps:
        a["sig"] = sigs.get(a["id"], "")

    if render(apps) != target.read_text():
        print("error: catalog.json is stale — re-run tools/generate_catalog.py",
              file=sys.stderr)
        return 1

    unsigned = [a["id"] for a in apps if not a["sig"]]
    if unsigned:
        print(f"error: no signature for {', '.join(unsigned)} — every watch will "
              f"refuse these. Re-run with --sign-key.", file=sys.stderr)
        return 1

    # Checked against EVERY trusted key, not just the active one. After a key
    # rotation the catalog still holds apps signed with the retired key, and
    # those watches accept — so failing them here would report a problem the
    # device does not have, and push you into re-signing the whole store to
    # silence a check rather than because anything was wrong.
    header = args.root / "Signing.h"
    keys = signing.public_ders_from_header(header)
    active = keys[0][0]
    fps = ", ".join(f"{label} {signing.fingerprint(der)}" for label, der in keys)

    bad, by_key = [], {}
    for a in apps:
        try:
            sig = bytes.fromhex(a["sig"])
        except ValueError:
            bad.append(f"{a['id']} (signature is not hex)")
            continue
        label = signing.verify_any(header, bytes.fromhex(a["sha256"]), sig)
        if label is None:
            bad.append(a["id"])
        else:
            by_key.setdefault(label, []).append(a["id"])

    if bad:
        print(f"error: signature does not verify for {', '.join(bad)}", file=sys.stderr)
        print(f"       The script changed without being re-signed, or it was signed",
              file=sys.stderr)
        print(f"       with a key the firmware does not trust. Trusted: {fps}.",
              file=sys.stderr)
        print(f"       Re-run with --sign-key.", file=sys.stderr)
        return 1

    stale = {k: v for k, v in by_key.items() if k != active}
    if stale:
        # Not an error. Worth saying out loud because it is invisible otherwise,
        # and it is the list of apps that stop installing the day that key is
        # dropped from Signing.h.
        for label, ids in sorted(stale.items()):
            print(f"note: {len(ids)} app(s) still signed with the '{label}' key — "
                  f"{', '.join(ids)}")
            print(f"      They verify today and stop the moment '{label}' leaves "
                  f"Signing.h. Re-run without --check to re-sign with '{active}'.")

    print(f"ok: {len(apps)} app(s) valid, catalog.json current, "
          f"all signatures verify ({len(keys)} trusted key(s): {fps})")
    return 0


def render(apps: list) -> str:
    text = json.dumps({"apps": apps}, indent=2) + "\n"

    # Collapse "needs" onto one line. The device copies this array as RAW TEXT
    # straight into the app.json it writes, so json.dumps's pretty-printed form
    # would spend most of a 40-byte buffer on newlines and indentation.
    return re.sub(r'"needs": \[(.*?)\]',
                  lambda m: '"needs": [' + " ".join(m.group(1).split()) + "]",
                  text, flags=re.S)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    ap.add_argument("--base", default=DEFAULT_BASE, help="base URL the apps are served from")
    ap.add_argument("--check", action="store_true", help="validate only; write nothing")
    ap.add_argument("--sign-key", type=Path, default=None,
                    help=f"private key to sign scripts with (default: {signing.DEFAULT_KEY})")
    ap.add_argument("--passphrase", help="if the signing key is encrypted")
    ap.add_argument("--unsigned", action="store_true",
                    help="write an unsigned catalog — every watch will refuse it")
    args = ap.parse_args()

    src = args.root / "store-apps"
    if not src.is_dir():
        print(f"error: no store-apps/ directory at {src}", file=sys.stderr)
        return 1

    # --check must not need the private key — it has to be runnable anywhere,
    # including places the key deliberately is not. It compares against the
    # committed catalog, which already carries the signatures, so nothing needs
    # re-signing to verify that the file is current.
    key = None
    if not args.unsigned and not args.check:
        key = signing.load_private(
            (args.sign_key or signing.DEFAULT_KEY).expanduser(),
            args.passphrase.encode() if args.passphrase else None)

    apps, errors = [], []
    for folder in sorted(p for p in src.iterdir() if p.is_dir()):
        try:
            apps.append(load(folder, args.base, key))
        except CatalogError as e:
            errors.append(str(e))

    if errors:
        for e in errors:
            print(f"error: {e}", file=sys.stderr)
        return 1

    limit, why = max_entries(args.root)
    if limit is None:
        print(f"error: {why}", file=sys.stderr)
        return 1
    if len(apps) > limit:
        print(f"error: {len(apps)} apps in store-apps/, but the watch keeps only the "
              f"first {limit} (Catalog::MAX_ENTRIES) and drops the rest silently",
              file=sys.stderr)
        return 1

    text = render(apps)

    target = args.root / "catalog.json"

    if args.check:
        return check(args, apps, target)

    target.write_text(text)
    signed = "unsigned" if not key else \
        f"signed with {signing.fingerprint(signing.public_der(key))}"
    print(f"wrote catalog.json with {len(apps)} app(s), {signed}:")
    for a in apps:
        print(f"  {a['id']:<10} v{a['version']:<7} {a['size']:>6} B  needs={a['needs']}")
    if not key:
        print("\nWARNING: no signatures — every watch will refuse these downloads.")
    print(f"\nCommit catalog.json to the repo root, and the apps to {args.base}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
