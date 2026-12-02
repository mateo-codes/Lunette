#!/usr/bin/env python3
"""
signing.py — the signing key, and everything that uses it

    python3 tools/signing.py keygen  --out ~/.lunette/signing-key.pem
    python3 tools/signing.py pubkey  --key ~/.lunette/signing-key.pem \\
                                     --recovery ~/.lunette/recovery-key.pub
    python3 tools/signing.py sign    --key ~/.lunette/signing-key.pem build/Lunette.ino.bin
    python3 tools/signing.py verify  --file build/Lunette.ino.bin --sig <hex>

    python3 tools/signing.py export-pub     --key <private.pem> --out <public.pub>
    python3 tools/signing.py vector         --key <private.pem> --label recovery
    python3 tools/signing.py verify-vectors

Also imported by generate_manifest.py and generate_catalog.py, so the signing
rules live in exactly one place.

WHY THIS EXISTS
The MD5 in the OTA manifest proves the bytes arrived intact. It does not prove
who sent them: it travels in the same manifest, over the same connection, so
anything able to serve you a different image serves a matching MD5 with it.
Integrity, not authenticity. A signature closes that — only the holder of the
private key can produce one the watch will accept, no matter who serves the
bytes or how they were intercepted.

ECDSA P-256 OVER SHA-256, AND WHY NOT THE ALTERNATIVES
  - Ed25519 would be the modern default, and is NOT available: mbedTLS has
    never implemented it, and the ESP32 build does not add it. Choosing it
    would mean vendoring a crypto implementation, which is a far worse idea
    than using the one already audited and shipping in the firmware.
  - RSA-2048 works but signatures are 256 bytes against P-256's ~72, verifies
    slower, and buys nothing here.
  - ESP32 Secure Boot V2 verifies in the BOOTLOADER, which is genuinely
    stronger — and burns eFuses irreversibly, needs a custom bootloader build,
    and cannot be undone on a watch that is the only one you have. App-level
    verification is recoverable over USB. Secure Boot mistakes are not.

  MBEDTLS_ECDSA_C and SECP256R1 are enabled by default in the ESP32 core
  because TLS's ECDHE-ECDSA suites need them, so verification on the device
  costs no new dependency and no config change.

WIRE FORMAT
  sha256   64 lowercase hex chars — SHA-256 over the exact bytes served
  sig      hex of the ASN.1 DER ECDSA signature (~140-144 chars)

  Hex rather than base64 for both, to match the md5 field the manifest already
  carries, and because the device then needs one four-line hex parser instead
  of a base64 decoder in two more files.

THE SIGNATURE COVERS THE ARTIFACT, NOT THE MANIFEST
Signing the manifest would prove nothing: an attacker who can replace the
manifest can replace a signature over it just as easily. What binds is a
signature over the DIGEST OF THE BYTES, checked against a public key that
arrived inside the firmware rather than over the network.

WHERE THE PRIVATE KEY LIVES
On your machine, outside the repo, backed up somewhere you would still have
after losing the laptop. NOT in CI. A key in a repo secret means "anyone with
repo access can sign firmware for every watch," which is a different security
property than the one this is for. CI can build; you sign and publish.

TWO KEYS, AND WHY
A watch can only be taught a new key by firmware signed with a key it ALREADY
trusts. So with a single key, losing or leaking it ends the fleet: the update
that would teach the replacement is itself refused, and recovery is USB on every
watch, permanently. The way out has to exist BEFORE it is needed.

  KEYS[0]  active    signs every release. Private half on this machine.
  KEYS[1]  recovery  signs nothing, ever, until the active key is gone.
                     Private half OFFLINE — not in ~/.lunette/, not on this
                     disk. Only its public half is needed here, which is what
                     export-pub produces and what --recovery consumes.

Both halves of one key in one place is not two keys: every event that takes out
the active key takes out a recovery anchor stored beside it. `pubkey --check`
refuses a header whose slots hold the same key for that reason.

ADDING a key is safe and reversible — the new firmware is signed with the key
watches already trust, so it ships over ordinary OTA. REMOVING one is the
one-way door. Back up the active key anyway: a backup covers losing it, a
recovery anchor covers leaking it, and neither substitutes for the other.

See docs/two-key-signing.md.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

# Imported lazily rather than at module scope, because generate_manifest.py and
# generate_catalog.py import this module unconditionally and their --check /
# --validate paths need no crypto at all. Keeping it optional means those run
# on a fresh clone, or anywhere automated, without a hard dependency failing a
# check that never uses it. Only the functions that genuinely need a key demand
# the library.
try:
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    from cryptography.exceptions import InvalidSignature
    HAVE_CRYPTO = True
except ImportError:
    HAVE_CRYPTO = False


def require_crypto() -> None:
    if not HAVE_CRYPTO:
        raise SystemExit("error: cryptography is required for this — "
                         "pip install cryptography")


# Read in chunks rather than slurping: the firmware image is ~1.5MB today and
# the OTA slot allows 3MB. Also mirrors what the watch does, which streams the
# image into flash and hashes it as it goes — same bytes, same order.
CHUNK = 64 * 1024


def sha256_file(path: Path) -> bytes:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            block = f.read(CHUNK)
            if not block:
                break
            h.update(block)
    return h.digest()


def sha256_bytes(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def load_private(path: Path, password: bytes | None = None):
    require_crypto()
    if not path.is_file():
        raise SystemExit(
            f"error: no signing key at {path}\n"
            f"       create one with: python3 tools/signing.py keygen --out {path}"
        )
    key = serialization.load_pem_private_key(path.read_bytes(), password=password)
    if not isinstance(key, ec.EllipticCurvePrivateKey):
        raise SystemExit(f"error: {path} is not an EC private key")
    if key.curve.name != "secp256r1":
        raise SystemExit(f"error: {path} uses {key.curve.name}, expected secp256r1")
    return key


def sign_digest(key, digest: bytes) -> bytes:
    """DER signature over an ALREADY-COMPUTED SHA-256 digest.

    Prehashed rather than handing over the file: the device never has the whole
    image in memory either, so signing what was streamed keeps both sides
    computing over identical bytes in identical order.
    """
    require_crypto()
    return key.sign(digest, ec.ECDSA(utils.Prehashed(hashes.SHA256())))


def verify_digest(public_key, digest: bytes, sig: bytes) -> bool:
    require_crypto()
    try:
        public_key.verify(sig, digest, ec.ECDSA(utils.Prehashed(hashes.SHA256())))
        return True
    except InvalidSignature:
        return False


def public_der(key) -> bytes:
    """SubjectPublicKeyInfo DER — 91 bytes for P-256.

    This exact encoding is what mbedtls_pk_parse_public_key expects on the
    device, so the header below can be handed straight to it with no unwrapping
    of curve parameters by hand.
    """
    require_crypto()
    return key.public_key().public_bytes(
        serialization.Encoding.DER,
        serialization.PublicFormat.SubjectPublicKeyInfo,
    )


KEY_BLOCK_RE = re.compile(r"KEY_([A-Z0-9_]+)_DER\[\]\s*=\s*\{([^}]*)\}")


def _der_bytes(body: str) -> bytes:
    return bytes(int(t, 16) for t in body.replace(",", " ").split() if t.startswith("0x"))


def public_ders_from_header(header: Path) -> list[tuple[str, bytes]]:
    """Every trusted key in the generated Signing.h, ACTIVE FIRST.

    Reading the HEADER rather than the key files is the point: it answers "would
    a watch built from this tree accept this?", which is the question that
    matters after publishing, and it needs no private key — so preflight can run
    it, and so could CI.

    Also accepts the SINGLE-KEY layout this file used to emit (one PUBKEY_DER),
    so a tree that has not been regenerated yet reads correctly rather than
    looking like a corrupted header. `pubkey --from-header` migrates it.
    """
    if not header.is_file():
        raise SystemExit(f"error: no {header} — run: python3 tools/signing.py pubkey")
    text = header.read_text()

    keys = [(label.lower(), _der_bytes(body))
            for label, body in KEY_BLOCK_RE.findall(text)]
    if keys:
        empty = [label for label, der in keys if not der]
        if empty:
            raise SystemExit(f"error: {header} has an empty key block for "
                             f"{', '.join(empty)}")
        return keys

    # Legacy single-key layout.
    start = text.find("PUBKEY_DER[] = {")
    if start < 0:
        raise SystemExit(f"error: {header} holds no keys — run: "
                         f"python3 tools/signing.py pubkey")
    der = _der_bytes(text[text.index("{", start) + 1:text.index("}", start)])
    if not der:
        raise SystemExit(f"error: {header} has an empty PUBKEY_DER")
    return [("active", der)]


def public_der_from_header(header: Path) -> bytes:
    """The ACTIVE key only — for callers that need the one releases are signed
    with, rather than the whole trusted set."""
    return public_ders_from_header(header)[0][1]


def load_publics_from_header(header: Path) -> list[tuple[str, object]]:
    require_crypto()
    return [(label, serialization.load_der_public_key(der))
            for label, der in public_ders_from_header(header)]


def load_public_from_header(header: Path):
    require_crypto()
    return serialization.load_der_public_key(public_der_from_header(header))


def verify_any(header: Path, digest: bytes, sig: bytes) -> str | None:
    """Label of the first trusted key that verifies, or None.

    This is the host-side twin of Verify::check on the device, and exists so
    that a check here and a watch there cannot disagree about whether an
    artifact is acceptable.
    """
    for label, pub in load_publics_from_header(header):
        if verify_digest(pub, digest, sig):
            return label
    return None


def fingerprint(pub_der: bytes) -> str:
    """Short, stable name for a key.

    Printed when signing and compiled into the firmware, so "signature invalid"
    can be diagnosed as "signed with the wrong key" by comparing two strings
    instead of guessing.
    """
    return hashlib.sha256(pub_der).hexdigest()[:16]


# ---------------------------------------------------------------------------
# Signing.h
# ---------------------------------------------------------------------------

HEADER = """// ---------------------------------------------------------------------------
// Signing.h — GENERATED FILE, DO NOT EDIT
//
// Produced by tools/signing.py pubkey. Holds the PUBLIC halves of the release
// signing keys; no private half ever appears in this repo.
//
// These are the trust anchors for firmware and store scripts. An artifact is
// installed if ANY key here verifies its signature, which is what makes a
// hostile mirror or an on-path attacker unable to push code to a watch — they
// can serve any bytes they like, and cannot sign them.
//
// Trusted keys:
{summary}
//
// WHY MORE THAN ONE. A watch can only ever be taught a new key by firmware
// signed with a key it ALREADY trusts. With a single key, losing or leaking it
// ends the fleet: the update that would teach the replacement is itself
// refused, and recovery is USB on every watch, permanently. A second key that
// has never been online is the way out — see docs/two-key-signing.md.
//
// KEYS[0] is the ACTIVE key: the one releases are signed with today. Any other
// entry is a recovery anchor whose private half lives offline and is used only
// to sign the build that retires a compromised key.
//
// ADDING a key is safe and reversible — the new firmware is signed with the
// key watches already trust, so it ships over ordinary OTA. REMOVING one is the
// one-way door: a watch that has dropped a key cannot be told to trust it
// again over the air.
// ---------------------------------------------------------------------------
#pragma once

namespace Signing {{

{blocks}
  // Every key the firmware will accept a signature from. Verify.h tries them
  // in order and stops at the first that verifies, so KEYS[0] is both the
  // active key and the fast path.
  struct Key {{
    const char          *label;
    const char          *fingerprint;
    const unsigned char *der;
    unsigned             derLen;
  }};

  static const Key KEYS[] = {{
{table}
  }};

  static const unsigned KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);

  static_assert(KEY_COUNT >= 1, "Signing.h carries no keys — re-run tools/signing.py pubkey");

  // The key releases are signed with. Reported alongside a refusal, so
  // "SIGNATURE INVALID" can be told apart from "signed with the wrong key" by
  // comparing two strings rather than guessing.
  static const char ACTIVE_FINGERPRINT[] = "{active_fp}";

}} // namespace Signing
"""


def der_ident(label: str) -> str:
    """C identifier for a label. Labels come from our own flags, not user data,
    but this is the one place a stray character would produce a header that
    fails to compile for a reason pointing at the wrong file."""
    safe = "".join(c if c.isalnum() else "_" for c in label).strip("_").upper()
    if not safe:
        raise SystemExit(f"error: unusable key label {label!r}")
    return f"KEY_{safe}_DER"


def emit_header(keys: list[tuple[str, bytes]]) -> str:
    """keys is [(label, SubjectPublicKeyInfo DER)], ACTIVE FIRST."""
    if not keys:
        raise SystemExit("error: refusing to write a Signing.h with no keys")

    blocks, table, summary = [], [], []
    for label, der in keys:
        ident = der_ident(label)
        rows = []
        for i in range(0, len(der), 12):
            chunk = der[i:i + 12]
            rows.append("    " + "".join(f"0x{b:02x}, " for b in chunk).rstrip())
        blocks.append(
            f"  // {label} — fingerprint {fingerprint(der)}\n"
            f"  static const unsigned char {ident}[] = {{\n"
            + "\n".join(rows)
            + "\n  };\n"
        )
        table.append(f'    {{ "{label}", "{fingerprint(der)}", {ident}, sizeof({ident}) }},')
        summary.append(f"//   {label:<10} {fingerprint(der)}")

    return HEADER.format(
        summary="\n".join(summary),
        blocks="\n".join(blocks),
        table="\n".join(table),
        active_fp=fingerprint(keys[0][1]),
    )


# ---------------------------------------------------------------------------
# commands
# ---------------------------------------------------------------------------

def cmd_keygen(args) -> int:
    require_crypto()
    out = args.out.expanduser()
    if out.exists() and not args.force:
        print(f"error: {out} already exists — refusing to overwrite a signing key.",
              file=sys.stderr)
        print("       If you really mean to replace it, read the rotation note in",
              file=sys.stderr)
        print("       Signing.h first, then pass --force.", file=sys.stderr)
        return 1

    key = ec.generate_private_key(ec.SECP256R1())

    if args.passphrase:
        enc = serialization.BestAvailableEncryption(args.passphrase.encode())
    else:
        enc = serialization.NoEncryption()

    pem = key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        enc,
    )
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(pem)
    out.chmod(0o600)

    pub = public_der(key)
    print(f"wrote {out} (mode 600)")
    print(f"  fingerprint {fingerprint(pub)}")
    if not args.passphrase:
        print("  NOT passphrase-protected — anyone who reads this file can sign firmware")
    print()
    print("BACK THIS UP NOW, somewhere you would still have after losing this machine.")
    print("Losing it means no watch running the matching public key can ever be")
    print("updated again, over the air or otherwise.")
    print()
    print("Next: python3 tools/signing.py pubkey --key", out)
    return 0


def load_public_file(path: Path) -> bytes:
    """SubjectPublicKeyInfo DER from a PUBLIC key file (PEM or DER).

    Exists because a recovery anchor's private half is deliberately NOT on this
    machine — so the only thing available to build a header from is its public
    half. cmd_pubkey's other input path derives the public key from a private
    one, which for a recovery key would mean defeating the custody rule it is
    there to enforce.
    """
    require_crypto()
    if not path.is_file():
        raise SystemExit(
            f"error: no public key at {path}\n"
            f"       export one from its private half on the machine that holds it:\n"
            f"       python3 tools/signing.py export-pub --key <private.pem> --out {path}"
        )
    raw = path.read_bytes()
    try:
        pub = (serialization.load_pem_public_key(raw) if b"-----BEGIN" in raw
               else serialization.load_der_public_key(raw))
    except Exception as e:
        raise SystemExit(f"error: {path} is not a public key — {e}")
    if not isinstance(pub, ec.EllipticCurvePublicKey) or pub.curve.name != "secp256r1":
        raise SystemExit(f"error: {path} is not a P-256 public key — the device "
                         f"verifies with ECDSA P-256 and would reject everything")
    return pub.public_bytes(serialization.Encoding.DER,
                           serialization.PublicFormat.SubjectPublicKeyInfo)


def cmd_pubkey(args) -> int:
    target = args.out or (Path(__file__).resolve().parent.parent / "Signing.h")

    if args.check:
        return check_header(target, args)

    if args.from_header:
        # Re-emit the keys already in the header, in the current format. No
        # private key required, which is the point: this is the migration path
        # off the single-key layout, and it must work on a tree whose signing
        # key is not on this machine.
        keys = public_ders_from_header(target)
        target.write_text(emit_header(keys))
        print(f"wrote {target} — re-emitted {len(keys)} key(s) from the existing header")
        for label, der in keys:
            print(f"  {label:<10} {fingerprint(der)}")
        return 0

    key = load_private(args.key.expanduser(),
                       args.passphrase.encode() if args.passphrase else None)
    keys = [("active", public_der(key))]

    if args.recovery:
        rec = load_public_file(args.recovery.expanduser())
        if rec == keys[0][1]:
            print("error: --recovery is the same key as the active one. A recovery "
                  "anchor that shares\n       the active key's private half protects "
                  "against nothing — every event that\n       takes out one takes out "
                  "the other.", file=sys.stderr)
            return 1
        keys.append(("recovery", rec))

    target.write_text(emit_header(keys))
    print(f"wrote {target} — {len(keys)} trusted key(s)")
    for label, der in keys:
        print(f"  {label:<10} {fingerprint(der)}  ({len(der)} byte public key)")

    if len(keys) == 1:
        print()
        print("  ONLY ONE KEY. Losing or leaking it ends the fleet: the update that")
        print("  would teach a replacement is itself refused. See")
        print("  docs/two-key-signing.md, then re-run with --recovery.")
    return 0


def check_header(target: Path, args) -> int:
    """Validate Signing.h as strictly as the available material allows.

    No private key is required. preflight.sh runs this, and so could CI, and
    neither should need — or want — a key present. What can always be checked is
    that every key in the header is a real P-256 public key, that they are
    distinct, and which ones they are. That catches the placeholder, a corrupted
    header, and a recovery slot accidentally filled with a copy of the active
    key.

    When the active private key IS to hand, the stronger check runs too: that
    KEYS[0] was generated from it. Skipping that silently when the key is absent
    would be worse than not offering it, so it says which one it did.
    """
    if not target.is_file():
        print(f"error: no {target} — run: python3 tools/signing.py keygen && "
              f"python3 tools/signing.py pubkey", file=sys.stderr)
        return 1
    if "#error" in target.read_text():
        print(f"error: {target} is still the placeholder — run: "
              f"python3 tools/signing.py keygen && python3 tools/signing.py pubkey",
              file=sys.stderr)
        return 1

    keys = public_ders_from_header(target)
    require_crypto()

    for label, der in keys:
        try:
            loaded = serialization.load_der_public_key(der)
        except Exception as e:
            print(f"error: {target} key '{label}' does not parse — {e}", file=sys.stderr)
            return 1
        if not isinstance(loaded, ec.EllipticCurvePublicKey) or loaded.curve.name != "secp256r1":
            print(f"error: {target} key '{label}' is not a P-256 key — the device "
                  f"verifies with ECDSA P-256 and would reject everything",
                  file=sys.stderr)
            return 1

    # Two slots holding one key is the failure that looks like success: the
    # header says two anchors, the fleet has one, and nobody finds out until a
    # rotation that cannot happen.
    seen = {}
    for label, der in keys:
        fp = fingerprint(der)
        if fp in seen:
            print(f"error: {target} lists key {fp} twice, as '{seen[fp]}' and "
                  f"'{label}' — a recovery anchor that is a copy of the active key "
                  f"protects against nothing", file=sys.stderr)
            return 1
        seen[fp] = label

    summary = ", ".join(f"{label} {fingerprint(der)}" for label, der in keys)
    key_path = args.key.expanduser()
    if not key_path.is_file():
        print(f"ok: {len(keys)} trusted key(s) — {summary} "
              f"(active private key not present, so no match check)")
        return 0

    key = load_private(key_path, args.passphrase.encode() if args.passphrase else None)
    mine = public_der(key)
    if mine != keys[0][1]:
        where = next((label for label, der in keys if der == mine), None)
        print(f"error: you sign with {fingerprint(mine)}, but Signing.h's ACTIVE key "
              f"(KEYS[0]) is {fingerprint(keys[0][1])}", file=sys.stderr)
        if where:
            print(f"       Your key is present as '{where}', so watches would accept "
                  f"what you publish — but the\n       active slot is wrong, and every "
                  f"log line would name the wrong key. Re-run pubkey.",
                  file=sys.stderr)
        else:
            print(f"       Your key is NOT in the trusted set at all. Publishing now "
                  f"would produce artifacts\n       every watch refuses. Re-run "
                  f"tools/signing.py pubkey.", file=sys.stderr)
        return 1

    print(f"ok: {len(keys)} trusted key(s) — {summary}; active matches {key_path.name}")
    return 0


def cmd_sign(args) -> int:
    key = load_private(args.key.expanduser(),
                       args.passphrase.encode() if args.passphrase else None)
    path = args.file
    if not path.is_file():
        print(f"error: no such file: {path}", file=sys.stderr)
        return 1

    digest = sha256_file(path)
    sig = sign_digest(key, digest)
    print(f"file        {path}")
    print(f"fingerprint {fingerprint(public_der(key))}")
    print(f"sha256      {digest.hex()}")
    print(f"sig         {sig.hex()}")
    return 0


def cmd_verify(args) -> int:
    """Check a signature the way the watch will, using only public material.

    Deliberately does not take a private key: this is the check you run on a
    PUBLISHED artifact to answer "would a watch accept this?", which is a
    different question from "did I sign it?" and the one that matters after
    something has been uploaded.

    Tries every trusted key, exactly as Verify::check does on the device, and
    names the one that matched — so an artifact signed with the recovery anchor
    reads as valid here and is visibly not the routine case.
    """
    root = Path(__file__).resolve().parent.parent
    header = (args.header or (root / "Signing.h"))

    keys = public_ders_from_header(header)
    digest = sha256_file(args.file)

    try:
        sig = bytes.fromhex(args.sig)
    except ValueError:
        print("error: --sig is not valid hex", file=sys.stderr)
        return 1

    label = verify_any(header, digest, sig)
    if label:
        fp = next(fingerprint(d) for l, d in keys if l == label)
        print(f"ok: signature valid against '{label}' key {fp}")
        print(f"    sha256 {digest.hex()}")
        if label != keys[0][0]:
            print(f"    NOTE: this is not the active key. A watch accepts it, but "
                  f"routine releases should be signed with '{keys[0][0]}'.")
        return 0

    print("error: SIGNATURE INVALID — a watch would refuse this artifact", file=sys.stderr)
    print(f"       tried  {', '.join(f'{l} {fingerprint(d)}' for l, d in keys)}",
          file=sys.stderr)
    print(f"       sha256 {digest.hex()}", file=sys.stderr)
    return 1


def cmd_export_pub(args) -> int:
    """Write the PUBLIC half of a private key to a file.

    The step that makes offline custody practical: run this once on the machine
    where a recovery key is generated, keep the output, and take the private half
    away. Everything afterwards — building the header, checking it, verifying
    published artifacts — needs only this file.
    """
    key = load_private(args.key.expanduser(),
                       args.passphrase.encode() if args.passphrase else None)
    pub = key.public_key().public_bytes(
        serialization.Encoding.PEM,
        serialization.PublicFormat.SubjectPublicKeyInfo,
    )
    out = args.out.expanduser()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(pub)
    print(f"wrote {out}")
    print(f"  fingerprint {fingerprint(public_der(key))}")
    print()
    print("This file is PUBLIC — it ends up in Signing.h and in the repo.")
    print("The private half it came from should now leave this machine.")
    return 0


# ---------------------------------------------------------------------------
# key test vectors
#
# A recovery anchor has a problem no other key has: it is never exercised. It
# sits on a USB stick for years, and the first time anyone finds out whether it
# still works is the emergency it exists for — by which point the active key is
# already gone.
#
# A vector closes that without bringing the private half back online. At
# creation time, while the key is briefly in hand, it signs one fixed message.
# Afterwards `verify-vectors` checks that signature against the public key
# compiled into the firmware, using no private material at all. That proves
# three things that otherwise go unverified: the public half in Signing.h is
# genuinely the partner of a private half that existed, the pair round-trips
# under the same algorithm the device uses, and neither has been corrupted since.
#
# What it CANNOT prove is that the USB stick in the drawer is still readable.
# Nothing on this machine can. Check that by reading it occasionally.
# ---------------------------------------------------------------------------

VECTOR_MESSAGE = b"lunette signing key test vector v1"
VECTOR_DIR = Path(__file__).resolve().parent / "testdata" / "keys"


def cmd_vector(args) -> int:
    key = load_private(args.key.expanduser(),
                       args.passphrase.encode() if args.passphrase else None)
    pub = public_der(key)
    fp = fingerprint(pub)
    digest = sha256_bytes(VECTOR_MESSAGE)
    sig = sign_digest(key, digest)

    out = args.out or (VECTOR_DIR / f"{args.label}-{fp}.json")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps({
        "label": args.label,
        "fingerprint": fp,
        "message": VECTOR_MESSAGE.decode(),
        "digest": digest.hex(),
        "sig": sig.hex(),
    }, indent=2) + "\n")
    print(f"wrote {out} — key {fp}")
    print("  Commit this. It needs no private key to check, and it is how a")
    print("  corrupted offline key is discovered years before it is needed.")
    return 0


def cmd_verify_vectors(args) -> int:
    root = Path(__file__).resolve().parent.parent
    header = args.header or (root / "Signing.h")
    vdir = args.dir or VECTOR_DIR

    files = sorted(vdir.glob("*.json")) if vdir.is_dir() else []
    if not files:
        print(f"ok: no key vectors in {vdir} (nothing to check)")
        return 0

    keys = {fingerprint(der): (label, der) for label, der in public_ders_from_header(header)}
    require_crypto()

    checked, skipped, bad = [], [], []
    for f in files:
        try:
            v = json.loads(f.read_text())
            fp, digest, sig = v["fingerprint"], bytes.fromhex(v["digest"]), bytes.fromhex(v["sig"])
        except Exception as e:
            bad.append(f"{f.name} (unreadable: {e})")
            continue

        if digest != sha256_bytes(v.get("message", "").encode()):
            bad.append(f"{f.name} (digest does not match its own message)")
            continue

        if fp not in keys:
            # Expected after a key is retired — the vector outlives the trust.
            skipped.append(f"{f.name} (key {fp} is no longer trusted)")
            continue

        pub = serialization.load_der_public_key(keys[fp][1])
        if verify_digest(pub, digest, sig):
            checked.append(f"{keys[fp][0]} {fp}")
        else:
            bad.append(f"{f.name} (signature does not verify against key {fp})")

    for s in skipped:
        print(f"  - {s}")
    if bad:
        for b in bad:
            print(f"error: {b}", file=sys.stderr)
        print("       A vector that stops verifying means the public key in "
              "Signing.h and the private\n       half that signed it are no longer a "
              "pair — the header was edited, or the vector was.",
              file=sys.stderr)
        return 1

    if not checked:
        print(f"ok: no vectors for any currently trusted key "
              f"({len(skipped)} for retired key(s))")
        return 0

    print(f"ok: {len(checked)} key vector(s) verify — {', '.join(checked)}")
    return 0


DEFAULT_KEY = Path("~/.lunette/signing-key.pem")

# The recovery anchor's PUBLIC half. Only the public half belongs on this
# machine; see docs/two-key-signing.md for where the private half goes and why
# it is not here.
DEFAULT_RECOVERY_PUB = Path("~/.lunette/recovery-key.pub")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    g = sub.add_parser("keygen", help="create a new signing key")
    g.add_argument("--out", type=Path, default=DEFAULT_KEY)
    g.add_argument("--passphrase", help="encrypt the key file (asked for on every sign)")
    g.add_argument("--force", action="store_true", help="overwrite an existing key")
    g.set_defaults(func=cmd_keygen)

    p = sub.add_parser("pubkey", help="write Signing.h from the trusted keys")
    p.add_argument("--key", type=Path, default=DEFAULT_KEY,
                   help="the ACTIVE signing key, private half (becomes KEYS[0])")
    p.add_argument("--recovery", type=Path,
                   help=f"recovery anchor, PUBLIC half only (e.g. {DEFAULT_RECOVERY_PUB}). "
                        f"Its private half is meant to live offline, so this never takes one")
    p.add_argument("--passphrase")
    p.add_argument("--out", type=Path)
    p.add_argument("--from-header", action="store_true",
                   help="re-emit the keys already in Signing.h in the current format; "
                        "needs no key. This is the migration off the single-key layout")
    p.add_argument("--check", action="store_true", help="validate only; write nothing")
    p.set_defaults(func=cmd_pubkey)

    s = sub.add_parser("sign", help="print sha256 + signature for a file")
    s.add_argument("file", type=Path)
    s.add_argument("--key", type=Path, default=DEFAULT_KEY)
    s.add_argument("--passphrase")
    s.set_defaults(func=cmd_sign)

    v = sub.add_parser("verify", help="check a signature against every trusted key")
    v.add_argument("--file", type=Path, required=True)
    v.add_argument("--sig", required=True, help="hex signature")
    v.add_argument("--header", type=Path, help="default: Signing.h at the repo root")
    v.set_defaults(func=cmd_verify)

    e = sub.add_parser("export-pub", help="write the PUBLIC half of a private key")
    e.add_argument("--key", type=Path, required=True, help="private key to export from")
    e.add_argument("--out", type=Path, required=True, help="where to write the public half")
    e.add_argument("--passphrase")
    e.set_defaults(func=cmd_export_pub)

    kv = sub.add_parser("vector", help="sign a fixed test message, so an offline key "
                                       "can be checked later without being brought online")
    kv.add_argument("--key", type=Path, required=True)
    kv.add_argument("--label", default="recovery", help="which slot this key is for")
    kv.add_argument("--out", type=Path, help=f"default: {VECTOR_DIR}/<label>-<fp>.json")
    kv.add_argument("--passphrase")
    kv.set_defaults(func=cmd_vector)

    vv = sub.add_parser("verify-vectors",
                        help="check stored key vectors against Signing.h (no private key)")
    vv.add_argument("--header", type=Path)
    vv.add_argument("--dir", type=Path)
    vv.set_defaults(func=cmd_verify_vectors)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
