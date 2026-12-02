#!/usr/bin/env python3
"""
generate_manifest.py — build manifest.json from the compiled binary

    python3 tools/generate_manifest.py --notes "The great lua vm change"
    python3 tools/generate_manifest.py --check

SIGNING
The manifest carries a sha256 and an ECDSA signature over it, and the watch
refuses an image that does not verify against the public key compiled into its
firmware (Signing.h / Verify.h). That is what makes a hostile mirror, a
compromised host, or an on-path attacker unable to push code to a watch: they
can serve whatever bytes they like and cannot sign them.

The signature covers the IMAGE DIGEST, not the manifest. Signing the manifest
would prove nothing — anything able to replace the manifest can replace a
signature over it just as easily.

Signing needs the private key, so it is opt-in:

    python3 tools/generate_manifest.py --notes "..." --sign-key ~/.lunette/signing-key.pem

Without --sign-key the manifest is written unsigned, which is fine for local
experiments and REFUSED BY EVERY WATCH. That is deliberate: an unsigned
manifest is a publishing mistake, and if the firmware accepted one, stripping
the signature would be all an attacker needed to disable the check.

WHY THIS EXISTS
The OTA manifest has four fields that must agree with each other and with a
file on disk: version, url, size, md5. Edited by hand, they drift — and every
way they drift produces a confusing failure rather than a clear one:

  size wrong     "Size mismatch: A vs B", pointing at neither cause
  md5 wrong      downloads the whole image, then "Verify failed" at the end
  version wrong  installs, then offers the same update forever
  url wrong      HTTP 404, which reads like a hosting problem

Worse, they drift INDEPENDENTLY. Bumping the version in one commit and the size
in the next leaves a window where the manifest is internally inconsistent, and
a CDN can cache exactly that window and serve it for minutes after the repo
looks correct.

So: version comes from Config.h, size and md5 come from the binary, and the url
is built from the version. Nothing is typed twice.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

import signing

DEFAULT_BASE = "https://raw.githubusercontent.com/mateo-codes/Lunette/main/releases"


def find_binary(root: Path) -> Path:
    build = root / "build"
    if not build.is_dir():
        raise SystemExit("error: no build/ directory — run Sketch > Export Compiled Binary first")

    # Deliberately NOT merged.bin: that is the full flash image with the
    # bootloader prepended. It starts with the same 0xE9 magic, writes cleanly,
    # matches its own MD5, and then does not boot.
    hits = [p for p in build.rglob("Lunette.ino.bin")]
    if not hits:
        raise SystemExit("error: no Lunette.ino.bin under build/ — export the binary first")
    return max(hits, key=lambda p: p.stat().st_mtime)


def read_version(root: Path) -> str:
    text = (root / "Config.h").read_text()
    m = re.search(r'#define\s+LUNETTE_VERSION\s+"([^"]+)"', text)
    if not m:
        raise SystemExit("error: could not find LUNETTE_VERSION in Config.h")
    return m.group(1)


def validate(root: Path) -> int:
    target = root / "manifest.json"
    if not target.is_file():
        print("error: manifest.json is missing", file=sys.stderr)
        return 1
    try:
        m = json.loads(target.read_text())
    except json.JSONDecodeError as e:
        print(f"error: manifest.json is not valid JSON — {e}", file=sys.stderr)
        return 1

    problems = []
    for field in ("version", "url", "size", "md5", "sha256", "sig"):
        if field not in m:
            problems.append(f"missing field '{field}'")

    version = read_version(root)
    if m.get("version") != version:
        problems.append(f"version {m.get('version')!r} does not match Config.h ({version!r})")
    if isinstance(m.get("url"), str) and f"v{version}" not in m["url"]:
        problems.append(f"url does not contain v{version}: {m['url']}")
    if not isinstance(m.get("size"), int) or m.get("size", 0) <= 0:
        problems.append(f"size is not a positive integer: {m.get('size')!r}")
    if not re.fullmatch(r"[0-9a-f]{32}", str(m.get("md5", ""))):
        problems.append(f"md5 is not 32 hex characters: {m.get('md5')!r}")
    if not re.fullmatch(r"[0-9a-f]{64}", str(m.get("sha256", ""))):
        problems.append(f"sha256 is not 64 hex characters: {m.get('sha256')!r}")

    # Shape only — proving the signature is right needs the binary, which CI
    # does not have (see the --validate note below). An empty sig is still worth
    # catching here, because it is what an unsigned publish looks like and every
    # watch would refuse it.
    sig = str(m.get("sig", ""))
    if not sig:
        problems.append("sig is empty — this manifest would be refused by every "
                        "watch; re-run with --sign-key")
    elif not re.fullmatch(r"[0-9a-f]{2,160}", sig) or len(sig) % 2:
        problems.append(f"sig is not an even-length hex string: {sig[:32]!r}...")

    if problems:
        for p in problems:
            print(f"error: manifest.json: {p}", file=sys.stderr)
        return 1

    print(f"ok: manifest.json is consistent (v{version}, {m['size']} bytes, signed)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    ap.add_argument("--base", default=DEFAULT_BASE, help="base URL the binary is served from")
    ap.add_argument("--notes", default="", help="one line shown on the watch")
    ap.add_argument("--check", action="store_true", help="validate only; write nothing")
    ap.add_argument("--validate", action="store_true",
                    help="check manifest.json for internal consistency; no binary needed")
    ap.add_argument("--sign-key", type=Path, default=None,
                    help="private key to sign the image with (default: "
                         f"{signing.DEFAULT_KEY}); pass --unsigned to skip")
    ap.add_argument("--passphrase", help="if the signing key is encrypted")
    ap.add_argument("--unsigned", action="store_true",
                    help="write a manifest with no signature — LOCAL TESTING ONLY, "
                         "every watch will refuse it")
    args = ap.parse_args()

    # --validate exists because --check cannot run anywhere but the machine that
    # built the binary, which makes it useless to anything automated. It compares against a
    # locally built binary, and an Arduino build is not byte-reproducible —
    # paths and timestamps land in the image, so a CI rebuild has a different
    # md5 than the one you published and the check would fail every time for
    # the wrong reason.
    #
    # What CAN be checked anywhere: that the manifest is valid JSON, has every
    # field, and agrees with Config.h about the version. That last one is the
    # failure worth catching — a manifest advertising a version the firmware
    # does not carry installs fine and then offers itself forever.
    if args.validate:
        return validate(args.root)

    version = read_version(args.root)
    binary  = find_binary(args.root)
    data    = binary.read_bytes()

    # The version compiled INTO the image has to match the one the manifest
    # advertises, or the watch installs the update and then keeps offering it,
    # because the comparison it makes afterwards is against the running build.
    # \d+ on every component, NOT \d{3}. The original pattern assumed a
    # three-digit patch number because every version so far happened to have one
    # (0.3.501, 0.3.900, 0.3.992) — and then rejected 0.4.0 as a stale binary
    # while pointing at the export step, which is the one place the problem was
    # not. A check that misreports its own failure is worse than no check.
    compiled = set(re.findall(rb"\d+\.\d+\.\d+", data))
    if version.encode() not in compiled:
        print(f"error: Config.h says {version} but that string is not in {binary.name}", file=sys.stderr)
        if compiled:
            found = ", ".join(sorted(v.decode() for v in compiled))
            print(f"       the binary carries: {found}", file=sys.stderr)
        print("       the binary is stale — re-export after changing the version", file=sys.stderr)
        return 1

    # SHA-256 is what the signature covers and what the watch recomputes as it
    # streams the image into flash. MD5 stays alongside it because Update
    # checks it natively and fails EARLY and distinctly — "corrupt download"
    # and "signed by nobody we trust" want different messages on a wrist.
    digest = hashlib.sha256(data).digest()

    sig_hex = ""
    if not args.unsigned:
        key_path = (args.sign_key or signing.DEFAULT_KEY).expanduser()
        key = signing.load_private(
            key_path, args.passphrase.encode() if args.passphrase else None)
        sig_hex = signing.sign_digest(key, digest).hex()
        fp = signing.fingerprint(signing.public_der(key))

    manifest = {
        "version": version,
        "url": f"{args.base.rstrip('/')}/v{version}/Lunette.ino.bin",
        "size": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": digest.hex(),
        "sig": sig_hex,
        "notes": args.notes,
    }
    text = json.dumps(manifest, indent=2) + "\n"
    target = args.root / "manifest.json"

    if args.check:
        current = target.read_text() if target.is_file() else None
        if current != text:
            print("error: manifest.json is stale — re-run tools/generate_manifest.py", file=sys.stderr)
            return 1
        print(f"ok: manifest.json matches {binary.name}")
        return 0

    target.write_text(text)
    print(f"wrote manifest.json from {binary.relative_to(args.root)}")
    print(f"  version {manifest['version']}")
    print(f"  size    {manifest['size']} bytes")
    print(f"  md5     {manifest['md5']}")
    print(f"  sha256  {manifest['sha256']}")
    print(f"  url     {manifest['url']}")
    if args.unsigned:
        print("  sig     (NONE — every watch will refuse this image)")
    else:
        print(f"  sig     {manifest['sig'][:32]}... (key {fp})")
        print(f"\n  The watch must be running firmware built with key {fp},")
        print("  or it will refuse this image. Check Signing.h's fingerprint.")
    print("\nCommit manifest.json AFTER uploading the binary, never before:")
    print("  a manifest advertising a build that is not yet downloadable is a 404")
    print("  the watch cannot distinguish from a broken link.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
