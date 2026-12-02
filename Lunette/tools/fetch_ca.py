#!/usr/bin/env python3
"""
fetch_ca.py — capture the root CA for the OTA/store host into Certs.h

    python3 tools/fetch_ca.py
    python3 tools/fetch_ca.py --host raw.githubusercontent.com
    python3 tools/fetch_ca.py --check          # CI: is Certs.h still valid?

WHY THIS IS A TOOL AND NOT A PASTED CONSTANT
The watch verifies the server's certificate chain against a CA compiled into
the firmware. Get that constant wrong by one character and every OTA check and
every store download fails — including the update that would fix it. Recovery
is USB. So the certificate is READ FROM THE LIVE HOST rather than typed, the
same reason generate_manifest.py reads the binary rather than trusting a size
you remembered.

IT PINS THE ROOT, NOT THE LEAF, AND THAT IS THE WHOLE DESIGN
  leaf          the cert for raw.githubusercontent.com itself. Rotates every
                few months. Pinning it means OTA breaks a few months from now,
                on a schedule nobody is watching.
  intermediate  rotates every few years, and CAs swap them without notice.
  root          self-signed, 10-20 year lifetimes, changed rarely and loudly.

Only the root is stable enough to compile into firmware that has to keep
working unattended. The cost is that pinning a root trusts every certificate
that root issues — a weaker guarantee than leaf pinning, and the right trade
here, because the alternative failure is a bricked update path rather than a
compromised one. Signing (Verify.h) is what defends against a bad certificate
under the same root, and it does so far more strongly than pinning ever could.

WHY openssl AND NOT PYTHON'S ssl MODULE
A server sends its leaf and intermediates but NOT its root — the root is
supposed to be in your trust store already. Python only exposes the full chain
via SSLSocket.get_unverified_chain(), which is 3.13+. `openssl s_client` is on
every macOS install and every CI image, and behaves the same everywhere.

The root itself then comes from certifi (the Mozilla bundle), matched by the
issuer of the topmost certificate the server actually sent.
"""

import argparse
import re
import subprocess
import sys
import warnings
from pathlib import Path

# certifi carries a few historical certificates with non-positive serial
# numbers, which newer `cryptography` releases warn about on every parse. It is
# noise from third-party data we only read, and it buries the chain output this
# tool exists to make you look at.
warnings.filterwarnings("ignore", message=".*serial number.*")

try:
    from cryptography import x509
    from cryptography.hazmat.primitives import serialization
except ImportError:
    sys.exit("error: cryptography is required — pip install cryptography")

try:
    import certifi
except ImportError:
    sys.exit("error: certifi is required — pip install certifi")

# Must match the host in OTA_MANIFEST_URL and STORE_CATALOG_URL (Config.h).
# One host serves both, which is why one pinned root covers OTA and the store.
DEFAULT_HOST = "raw.githubusercontent.com"

PEM_RE = re.compile(
    rb"-----BEGIN CERTIFICATE-----.+?-----END CERTIFICATE-----", re.S)

# Shout if the pinned root expires sooner than this. Not fatal — a root inside
# this window still works today — but it is the point at which you want the
# replacement planned rather than discovered.
WARN_DAYS = 730


def fetch_chain(host: str, port: int, timeout: int) -> list:
    """The certificates the server actually sends: leaf first, root usually absent."""
    cmd = ["openssl", "s_client", "-connect", f"{host}:{port}",
           "-servername", host, "-showcerts"]
    try:
        proc = subprocess.run(cmd, input=b"", capture_output=True, timeout=timeout)
    except FileNotFoundError:
        raise SystemExit("error: openssl not found — install it, or run this on a Mac")
    except subprocess.TimeoutExpired:
        raise SystemExit(f"error: timed out connecting to {host}:{port}")

    blocks = PEM_RE.findall(proc.stdout)
    if not blocks:
        err = proc.stderr.decode(errors="replace").strip().splitlines()
        raise SystemExit(f"error: no certificates returned by {host}:{port}\n"
                         + "\n".join("       " + l for l in err[-5:]))
    return [x509.load_pem_x509_certificate(b) for b in blocks]


def load_roots() -> list:
    return [x509.load_pem_x509_certificate(b)
            for b in PEM_RE.findall(Path(certifi.where()).read_bytes())]


def is_self_signed(cert) -> bool:
    return cert.issuer == cert.subject


def san_names(cert) -> list:
    try:
        ext = cert.extensions.get_extension_for_class(x509.SubjectAlternativeName)
        return ext.value.get_values_for_type(x509.DNSName)
    except x509.ExtensionNotFound:
        return []


def host_matches(host: str, names: list) -> bool:
    """RFC 6125 name matching, wildcards covering exactly one label."""
    host = host.lower().rstrip(".")
    for n in names:
        n = n.lower().rstrip(".")
        if n.startswith("*."):
            if host.count(".") == n.count(".") and host.split(".", 1)[-1] == n[2:]:
                return True
        elif n == host:
            return True
    return False


def find_roots(chain: list) -> list:
    """Every certificate worth pinning for this chain — usually one, sometimes two.

    The simple case: the topmost certificate the server sent is self-signed, or
    its issuer is a root in the trust store. Pin that.

    The case that bites: a CROSS-SIGNED chain. A newer root is presented signed
    by an older, more widely trusted one, so that clients which have not yet
    learned the new root can still build a path. That cross-signature is a
    TRANSITION ARTIFACT — once the new root is trusted broadly enough, servers
    stop sending it and the chain gets one link shorter.

    A watch that pinned only the old anchor would then fail to build a path at
    all: OTA and the store stop working, on a date nobody chose, and the expiry
    printed in Certs.h gives no warning because the certificate it names has
    not expired.

    So when the topmost sent certificate is ALSO a self-signed root in its own
    right, both are pinned. mbedtls_x509_crt_parse (which is what setCACert
    feeds) accepts concatenated PEM certificates, so this costs a couple of KB
    of flash and removes a scheduled outage.
    """
    top = chain[-1]
    roots = load_roots()

    if is_self_signed(top):
        return [top]

    anchor = next((r for r in roots
                   if r.subject == top.issuer and is_self_signed(r)), None)
    if anchor is None:
        raise SystemExit(
            f"error: the issuer of the topmost certificate is not in certifi's bundle\n"
            f"       issuer: {top.issuer.rfc4514_string()}\n"
            f"       Either certifi is out of date (pip install -U certifi), or this\n"
            f"       host chains to a CA you would not want to pin. Do not guess."
        )

    out = [anchor]

    # Is the cross-signed certificate itself a trusted root? If so, the server
    # will eventually stop sending the cross-signature.
    future = next((r for r in roots
                   if r.subject == top.subject and is_self_signed(r)), None)
    if future is not None:
        out.append(future)

    return out


def describe(cert) -> str:
    try:
        cn = cert.subject.get_attributes_for_oid(x509.NameOID.COMMON_NAME)[0].value
    except IndexError:
        cn = cert.subject.rfc4514_string()
    return cn


def not_after(cert):
    # not_valid_after_utc is 42+; the plain attribute is deprecated but works
    # on older cryptography releases, and this has to run on whatever is
    # installed rather than the newest thing.
    return getattr(cert, "not_valid_after_utc", None) or cert.not_valid_after


HEADER = '''// ---------------------------------------------------------------------------
// Certs.h — GENERATED FILE, DO NOT EDIT
//
// Produced by tools/fetch_ca.py from the live TLS chain of {host}.
// Re-run that tool to refresh; anything typed here is lost.
//
// This is the root CA the watch checks the OTA and store hosts against. With
// it, WiFiClientSecure::setCACert() rejects any server that cannot present a
// chain back to this certificate. Without it (setInsecure, which is what the
// firmware used before), the connection is encrypted to WHOEVER ANSWERS —
// which on a hostile network is whoever got there first.
//
// PINNED: {subject}
// EXPIRES: {expiry}
//{crossnote}
// WHEN THIS EXPIRES, OR THE HOST MOVES TO A DIFFERENT CA, EVERY UPDATE STOPS.
// That includes the update that would ship a new certificate, so the recovery
// is USB and nothing else. Re-run tools/fetch_ca.py well before the date
// above, and note that a host can change CA at any time without warning — the
// expiry is the deadline you know about, not the only one that exists.
//
// A failure caused by this looks like "Manifest HTTP -1" or a TLS handshake
// error, NOT like something certificate-shaped. If OTA breaks for no visible
// reason, check here first.
// ---------------------------------------------------------------------------
#pragma once

namespace Certs {{

  // Human-readable, for the log line at boot and for telling two builds apart.
  static const char OTA_ROOT_NAME[] = "{subject}";
  static const char OTA_ROOT_EXPIRY[] = "{expiry}";

  // One or more concatenated PEM certificates. mbedtls_x509_crt_parse — which
  // is what WiFiClientSecure::setCACert ends up calling — parses every
  // certificate in the buffer, so a bundle needs no special handling here or
  // at the call site.
  static const char OTA_ROOT_CA[] PROGMEM = R"CERT(
{pem})CERT";

}} // namespace Certs
'''


def emit(host: str, roots) -> str:
    if not isinstance(roots, list):
        roots = [roots]

    pem = "".join(r.public_bytes(serialization.Encoding.PEM).decode() for r in roots)
    subject = " + ".join(describe(r).replace('"', "'") for r in roots)
    # The EARLIEST expiry is the one that matters — it is the first date on
    # which the bundle starts losing coverage.
    expiry = min(not_after(r) for r in roots).strftime("%Y-%m-%d")

    crossnote = ""
    if len(roots) > 1:
        crossnote = (
            "\n// TWO ROOTS ARE PINNED, on purpose. The host currently presents a\n"
            "// CROSS-SIGNED chain: a newer root vouched for by an older one, so that\n"
            "// clients which have not learned the new root can still validate. That\n"
            "// cross-signature goes away once the new root is widely trusted, and a\n"
            "// watch pinning only the old anchor would stop being able to build a\n"
            "// path on that day — silently, with nothing here expired. Pinning both\n"
            "// covers the chain as it is today and as it will be after the change.\n//"
        )

    return HEADER.format(
        host=host,
        subject=subject,
        expiry=expiry,
        crossnote=crossnote,
        pem=pem,
    )


def days_left(cert) -> int:
    from datetime import datetime, timezone
    exp = not_after(cert)
    now = datetime.now(timezone.utc) if exp.tzinfo else datetime.utcnow()
    return (exp - now).days


def check_offline(args) -> int:
    """Validate Certs.h without touching the network."""
    target = args.out or (args.root / "Certs.h")
    if not target.is_file():
        print(f"error: no {target} — run: python3 tools/fetch_ca.py", file=sys.stderr)
        return 1

    text = target.read_text()
    if "#error" in text:
        print("error: Certs.h is still the placeholder — run: python3 tools/fetch_ca.py",
              file=sys.stderr)
        return 1

    m = re.search(r'R"CERT\((.*?)\)CERT"', text, re.S)
    if not m:
        print("error: Certs.h has no certificate — re-run tools/fetch_ca.py",
              file=sys.stderr)
        return 1

    blocks = PEM_RE.findall(m.group(1).encode())
    if not blocks:
        print("error: Certs.h has no PEM certificate — re-run tools/fetch_ca.py",
              file=sys.stderr)
        return 1

    certs = []
    for b in blocks:
        try:
            certs.append(x509.load_pem_x509_certificate(b))
        except Exception as e:
            print(f"error: Certs.h holds an unparseable certificate — {e}",
                  file=sys.stderr)
            return 1

    for c in certs:
        if not is_self_signed(c):
            print(f"error: Certs.h pins {describe(c)}, which is NOT self-signed — "
                  f"that is an intermediate, and it will rotate out from under you",
                  file=sys.stderr)
            return 1

    # Report on the one that lapses first: that is when the bundle starts
    # losing coverage, regardless of how long the others have left.
    soonest = min(certs, key=not_after)
    left = days_left(soonest)
    if left < 0:
        print(f"error: pinned root {describe(soonest)} EXPIRED {-left} days ago. "
              f"Every watch built against it has already stopped updating.",
              file=sys.stderr)
        return 1

    names = ", ".join(describe(c) for c in certs)
    print(f"ok: Certs.h pins {names} — {left} days until the first expires")
    if left < WARN_DAYS:
        print(f"warning: under {WARN_DAYS} days left — plan the replacement now, "
              f"while OTA still works", file=sys.stderr)
    print("     (this check is offline; use --check --live to confirm the host "
          "still chains to it)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=DEFAULT_HOST)
    ap.add_argument("--port", type=int, default=443)
    ap.add_argument("--timeout", type=int, default=20)
    ap.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--check", action="store_true",
                    help="validate the committed Certs.h — offline, no network")
    ap.add_argument("--live", action="store_true",
                    help="with --check, also confirm the host still chains to it")
    args = ap.parse_args()

    # --check is OFFLINE by default, deliberately. It runs from preflight.sh on
    # every publish, and a check that opens a socket would be slow, would fail
    # on a plane, and would turn "is my repo consistent" into "is GitHub up".
    # What can be answered locally is the failure that actually creeps up on
    # you: the pinned certificate quietly aging out.
    #
    # --live is the other half — the host moving to a different CA, which no
    # local check can see. Worth running before a release, not on every save.
    if args.check and not args.live:
        return check_offline(args)

    chain = fetch_chain(args.host, args.port, args.timeout)

    print(f"chain from {args.host}:{args.port} — {len(chain)} certificate(s) sent")
    for i, c in enumerate(chain):
        print(f"  [{i}] {describe(c)}")
        print(f"      issued by {describe_issuer(c)}, expires {not_after(c):%Y-%m-%d}")

    # The leaf's COMMON NAME is routinely unrelated to the host — one
    # certificate covers many names via SubjectAltName, so a CN of "*.github.io"
    # on a raw.githubusercontent.com connection is normal. What is NOT normal is
    # the host missing from the SAN list entirely: that means something else
    # answered, which is exactly what a MITM proxy or captive portal looks like,
    # and pinning ITS root would be pinning the interceptor.
    names = san_names(chain[0])
    if not host_matches(args.host, names):
        print(f"\nerror: the certificate for {args.host} does not cover that name.",
              file=sys.stderr)
        print(f"       names present: {', '.join(names[:8]) or '(none)'}"
              + (" ..." if len(names) > 8 else ""), file=sys.stderr)
        print("       Something other than the real host answered — a proxy, a\n"
              "       captive portal, or an interceptor. Do not pin this.",
              file=sys.stderr)
        return 1
    shown = [n for n in names if host_matches(args.host, [n])]
    print(f"      covers {args.host} via SAN {shown[0]}"
          f" ({len(names)} name(s) on the certificate)")

    roots = find_roots(chain)

    print()
    for r in roots:
        sent = any(c.subject == r.subject and is_self_signed(c) for c in chain)
        print(f"root: {describe(r)}")
        print(f"      {'sent by the server' if sent else 'resolved from certifi'}, "
              f"expires {not_after(r):%Y-%m-%d}")

    if len(roots) > 1:
        print("\nThis is a CROSS-SIGNED chain, so both roots are pinned:")
        print(f"  {describe(roots[0])} anchors the chain as sent today.")
        print(f"  {describe(roots[1])} is what remains once the cross-signature")
        print("  is dropped — which happens without notice and would otherwise")
        print("  break OTA on a day nothing appears to have expired.")

    soonest = min(roots, key=not_after)
    days = days_left(soonest)
    if days < WARN_DAYS:
        print(f"\nWARNING: {describe(soonest)} expires in {days} days. Every watch "
              f"built against it stops updating that day, including via OTA.",
              file=sys.stderr)

    text = emit(args.host, roots)
    target = args.out or (args.root / "Certs.h")

    if args.check:
        current = target.read_text() if target.is_file() else None
        if current != text:
            print("\nerror: Certs.h no longer matches what the host presents.",
                  file=sys.stderr)
            print("       The chain moved. This is the failure no offline check "
                  "can see, and", file=sys.stderr)
            print("       the reason to run --check --live before a release: on the "
                  "day the", file=sys.stderr)
            print("       host stops chaining to what you pinned, OTA stops with it.",
                  file=sys.stderr)
            print("       Re-run: python3 tools/fetch_ca.py", file=sys.stderr)
            return 1
        if days < 0:
            print("\nerror: the pinned root has EXPIRED", file=sys.stderr)
            return 1
        pinned = " + ".join(describe(r) for r in roots)
        print(f"\nok: Certs.h pins {pinned}, still matches the live chain, "
              f"{days} days until the first expires")
        return 0

    target.write_text(text)
    print(f"\nwrote {target}")
    print("Rebuild and reflash for this to take effect — a watch running the old")
    print("firmware keeps using the old certificate.")
    return 0


def describe_issuer(cert) -> str:
    try:
        return cert.issuer.get_attributes_for_oid(x509.NameOID.COMMON_NAME)[0].value
    except IndexError:
        return cert.issuer.rfc4514_string()


if __name__ == "__main__":
    sys.exit(main())
