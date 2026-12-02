#pragma once
#include <Arduino.h>
#include <string.h>
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "Signing.h"     // GENERATED — tools/signing.py pubkey

// ---------------------------------------------------------------------------
// Verify — is this artifact one we published?
//
// Used by Ota.h for firmware images and Catalog.h for store scripts. Both ask
// the same question about different bytes, so the answer lives here once.
//
// INTEGRITY IS NOT AUTHENTICITY, and the difference is the whole point.
// The OTA manifest has always carried an MD5, and Update checks it. That
// catches a truncated or corrupted download — a transport failure. It cannot
// catch a HOSTILE one: the MD5 travels in the same manifest over the same
// connection, so anything able to serve a different image serves a matching
// MD5 alongside it, and every check passes.
//
// A signature closes that, because producing one requires a private key that
// never leaves the machine that publishes releases. An attacker can serve any
// bytes they like and cannot make them verify.
//
// TLS AND SIGNING SOLVE DIFFERENT HALVES, which is why the firmware does both:
//   - Pinning a CA (see Config.h's OTA_ROOT_CA) answers "am I talking to the
//     real host" — it stops an on-path attacker substituting the download.
//   - Signing answers "did the person with the key produce these bytes" — it
//     survives the host itself being compromised, or the account, or the CDN.
// Either alone leaves a real gap. TLS alone trusts GitHub completely; signing
// alone lets someone on the path see and block updates, or feed you an older
// release you really did sign.
//
// MORE THAN ONE TRUSTED KEY, AND WHY.
// Signing.h carries a SET of public keys and an artifact is accepted if any of
// them verifies it. Not defence in depth — a single mechanism that has to be in
// place before it is needed. A watch can only be taught a new key by firmware
// signed with a key it ALREADY trusts, so with one key, losing or leaking it
// ends the fleet: the update carrying the replacement is itself refused and
// recovery is USB on every watch. The second key signs nothing for years; its
// whole job is to be the key a rotation can be signed with. Adding one ships
// over ordinary OTA (signed by the key watches already trust); dropping one is
// the irreversible direction. See docs/two-key-signing.md.
//
// WHAT THIS DELIBERATELY DOES NOT DO: anti-rollback.
// Nothing here refuses an OLDER correctly-signed image. That is not an
// oversight — Ota.h compares versions with INEQUALITY rather than ordering,
// specifically so the fleet can be moved back to a known-good build. Refusing
// older versions would break a property that file went out of its way to
// provide. The accepted consequence: someone on the network path can pin a
// watch to an older release you signed. They still cannot install anything you
// did not sign.
//
// ALGORITHM: ECDSA P-256 over SHA-256. Not a preference so much as the
// intersection of what is available and what is sane — see the long note in
// tools/signing.py for why not Ed25519 (mbedTLS has never had it), RSA
// (bigger, slower, no benefit), or ESP32 Secure Boot V2 (stronger, and burns
// eFuses irreversibly on the only watch you own).
//
// The generic mbedtls_md_* interface is used rather than mbedtls_sha256_*
// because the latter renamed its functions between mbedTLS 2.x and 3.x
// (_ret suffixes appeared and then were removed again), and the ESP32 core
// carries different versions depending on its own version. mbedtls_md_* has
// been stable across both.
// ---------------------------------------------------------------------------
namespace Verify {

  static const size_t SHA256_BYTES = 32;
  static const size_t SHA256_HEX   = 64;

  // ASN.1 DER ECDSA-P256 signatures are 70-72 bytes depending on whether r and
  // s need a leading zero byte to stay positive — so this is variable-length by
  // nature, not a fixed 64. 80 is comfortable headroom over the observed
  // maximum; the hex form is capped separately where it is parsed.
  static const size_t SIG_MAX_BYTES = 80;
  static const size_t SIG_MAX_HEX   = SIG_MAX_BYTES * 2;

  enum class Result : uint8_t {
    Ok,
    NoSignature,      // the manifest/catalog carried none — refuse, do not skip
    BadHex,           // sig or digest field is not hex, or is too long
    DigestMismatch,   // the bytes are not the ones the publisher measured
    BadKey,           // NO key in Signing.h parsed — a build problem, not an attack
    BadSignature,     // parsed fine, verified false: wrong key, or tampering
  };

  inline const char *resultText(Result r) {
    switch (r) {
      case Result::Ok:             return "ok";
      case Result::NoSignature:    return "Unsigned - refused";
      case Result::BadHex:         return "Malformed signature";
      case Result::DigestMismatch: return "Content does not match hash";
      case Result::BadKey:         return "Bad signing key in firmware";
      case Result::BadSignature:   return "SIGNATURE INVALID";
    }
    return "?";
  }

  // ---- hex ----------------------------------------------------------------

  inline int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  // Strict: an odd length, a stray character, or anything past `cap` fails
  // rather than decoding what it can. A partially-parsed signature is not a
  // shorter signature, it is a different one, and "decode as much as possible"
  // is how a malformed field turns into a confusing verification failure
  // instead of a clear parse error.
  inline bool hexToBytes(const char *hex, uint8_t *out, size_t cap, size_t &outLen) {
    if (!hex) return false;
    size_t n = strlen(hex);
    if (n == 0 || (n & 1) || n / 2 > cap) return false;
    for (size_t i = 0; i < n; i += 2) {
      int hi = hexVal(hex[i]), lo = hexVal(hex[i + 1]);
      if (hi < 0 || lo < 0) return false;
      out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    outLen = n / 2;
    return true;
  }

  // ---- streaming digest ---------------------------------------------------
  //
  // Streaming because neither caller ever holds the whole artifact: Ota writes
  // the image to flash 4KB at a time and never buffers it, and doing a second
  // pass would mean reading 1.5MB back out of the partition it was just
  // written to. Hash what goes past, once.
  class Sha256 {
  public:
    // Returns false only if mbedTLS is unavailable or out of memory, which on
    // this build means something is very wrong; callers treat it as a failure
    // rather than continuing unhashed.
    bool begin() {
      end();
      const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
      if (!info) return false;
      mbedtls_md_init(&_ctx);
      _init = true;
      if (mbedtls_md_setup(&_ctx, info, 0) != 0) { end(); return false; }  // 0 = not HMAC
      if (mbedtls_md_starts(&_ctx) != 0)         { end(); return false; }
      _live = true;
      return true;
    }

    void update(const uint8_t *data, size_t len) {
      if (_live && len) mbedtls_md_update(&_ctx, data, len);
    }

    bool finish(uint8_t out[SHA256_BYTES]) {
      if (!_live) return false;
      bool ok = mbedtls_md_finish(&_ctx, out) == 0;
      end();
      return ok;
    }

    // Safe to call twice, and called from the destructor, because the abort
    // paths in Ota and Catalog unwind from several places and none of them
    // should have to remember whether a digest was in flight.
    void end() {
      if (_init) { mbedtls_md_free(&_ctx); _init = false; }
      _live = false;
    }

    ~Sha256() { end(); }

  private:
    mbedtls_md_context_t _ctx;
    bool _init = false;
    bool _live = false;
  };

  // ---- the check ----------------------------------------------------------

  // `digest` is what we computed over the bytes we actually received.
  // `expectHex` is what the manifest/catalog claimed it would be.
  // `sigHex` is the publisher's signature over that digest.
  //
  // Both are checked, in that order, because they fail for different reasons
  // and the difference is worth telling the user: a digest mismatch means the
  // bytes changed in transit (or the manifest is stale — the far more likely
  // cause in practice), while a signature failure means the bytes are
  // internally consistent but nobody with the key vouched for them.
  //
  // No constant-time comparison anywhere here, deliberately. Everything being
  // compared is public: the digest of a published artifact and a signature
  // over it. There is no secret whose bits a timing difference could leak.
  // Digest only — "are these the bytes the publisher measured?" without asking
  // who the publisher was.
  //
  // This is the whole check for sidecar ASSETS. They are checksummed and not
  // signed, because a substituted .spr can only produce wrong pixels:
  // sprite.load validates the SPR1 header and the width/height against the
  // payload length, and gfx.sprite bounds-checks the blit, so there is no path
  // from a hostile asset to running code. The pinned CA already stops anyone
  // on the network path. What this DOES catch is the thing that actually
  // happens — a file on the host drifting out of step with the catalog that
  // describes it, at a size that looks correct.
  inline Result checkDigest(const uint8_t digest[SHA256_BYTES], const char *expectHex) {
    if (!expectHex || !expectHex[0]) return Result::NoSignature;

    uint8_t want[SHA256_BYTES];
    size_t  wantLen = 0;
    if (!hexToBytes(expectHex, want, sizeof(want), wantLen) || wantLen != SHA256_BYTES) {
      return Result::BadHex;
    }
    return memcmp(digest, want, SHA256_BYTES) == 0 ? Result::Ok
                                                   : Result::DigestMismatch;
  }

  // `usedKey`, when given, is set to the key that verified — not decoration.
  // With one key "signature ok" said everything; with two it hides the event
  // most worth seeing in a log, which is the fleet accepting something signed
  // by the RECOVERY anchor. That is either a rotation in progress or somebody
  // else holding the offline key, and both deserve to be legible.
  inline Result check(const uint8_t digest[SHA256_BYTES],
                      const char *expectHex, const char *sigHex,
                      const Signing::Key **usedKey = nullptr) {
    if (!sigHex || !sigHex[0] || !expectHex || !expectHex[0]) return Result::NoSignature;

    Result dr = checkDigest(digest, expectHex);
    if (dr != Result::Ok) return dr;

    uint8_t sig[SIG_MAX_BYTES];
    size_t  sigLen = 0;
    if (!hexToBytes(sigHex, sig, sizeof(sig), sigLen)) return Result::BadHex;

    // Try every trusted key, stopping at the first that verifies. Signing.h
    // puts the active key first, so the routine case matches on attempt one; a
    // recovery anchor costs one extra verify, once, at the end of a download
    // that already took tens of seconds.
    bool anyParsed = false;

    for (unsigned i = 0; i < Signing::KEY_COUNT; i++) {
      const Signing::Key &k = Signing::KEYS[i];

      mbedtls_pk_context pk;
      mbedtls_pk_init(&pk);

      // mbedtls_pk_parse_public_key wants the SubjectPublicKeyInfo DER, which is
      // exactly what tools/signing.py emits — so the curve parameters come along
      // with the point and nothing here has to know it is P-256.
      if (mbedtls_pk_parse_public_key(&pk, k.der, k.derLen) != 0) {
        // SKIPPED, not fatal — a deliberate departure from the fail-closed rule
        // everywhere else in this file. Refusing every artifact because a spare
        // anchor is malformed would take OTA down across the whole fleet to
        // punish a key nobody was using, and OTA is how that fix would ship.
        // The failure is caught at BUILD time instead, where it is cheap:
        // Signing.h is generated, and tools/preflight.sh parses every key in it
        // before anything can be published.
        Serial.printf("[verify] key %s (%s) did not parse - skipped\n",
                      k.label, k.fingerprint);
        mbedtls_pk_free(&pk);
        continue;
      }
      anyParsed = true;

      int rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, SHA256_BYTES,
                                 sig, sigLen);
      mbedtls_pk_free(&pk);

      if (rc == 0) {
        if (usedKey) *usedKey = &k;
        return Result::Ok;
      }
    }

    // No key parsed at all is a BUILD problem and keeps Result::BadKey. It is a
    // different thing from every key parsing and none of them having signed
    // this, which is BadSignature — and the two want different responses, so
    // they stay different results.
    return anyParsed ? Result::BadSignature : Result::BadKey;
  }

  // Convenience for callers that DO have the whole artifact in one buffer —
  // Catalog downloads a script into a single PSRAM allocation, so it has no
  // reason to drive the streaming interface.
  inline Result checkBuffer(const uint8_t *data, size_t len,
                            const char *expectHex, const char *sigHex,
                            const Signing::Key **usedKey = nullptr) {
    Sha256 h;
    if (!h.begin()) return Result::BadKey;
    h.update(data, len);
    uint8_t digest[SHA256_BYTES];
    if (!h.finish(digest)) return Result::BadKey;
    return check(digest, expectHex, sigHex, usedKey);
  }

} // namespace Verify
