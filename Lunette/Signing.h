// ---------------------------------------------------------------------------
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
//   active     4354d8dd5a4bfc5b
//   recovery   54e8967af35146a4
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

namespace Signing {

  // active — fingerprint 4354d8dd5a4bfc5b
  static const unsigned char KEY_ACTIVE_DER[] = {
    0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02,
    0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03,
    0x42, 0x00, 0x04, 0xa2, 0xcf, 0x68, 0xa5, 0x4e, 0x95, 0x05, 0x63, 0x13,
    0x2d, 0xdc, 0x5d, 0x1a, 0x69, 0xc4, 0xad, 0x3b, 0x09, 0x79, 0x99, 0xdc,
    0x1f, 0x84, 0xeb, 0xe9, 0xc6, 0x5d, 0x61, 0x52, 0xa4, 0xdf, 0x61, 0x7a,
    0xcb, 0xd8, 0x7b, 0xd8, 0xbd, 0x2a, 0x04, 0xaf, 0xf1, 0x54, 0x60, 0x99,
    0xb5, 0x49, 0x43, 0x9d, 0x74, 0xd7, 0x32, 0x69, 0x80, 0x1b, 0x70, 0x1b,
    0x37, 0x6e, 0xf0, 0x38, 0x27, 0xdc, 0x69,
  };

  // recovery — fingerprint 54e8967af35146a4
  static const unsigned char KEY_RECOVERY_DER[] = {
    0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02,
    0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03,
    0x42, 0x00, 0x04, 0xe8, 0x06, 0x4d, 0xb0, 0x48, 0xa7, 0xd3, 0x67, 0x61,
    0xa3, 0x60, 0xe3, 0x6c, 0x9d, 0x0c, 0x03, 0x9b, 0x01, 0x4b, 0xc6, 0x56,
    0x48, 0xa4, 0xfe, 0x0a, 0xe5, 0xee, 0x46, 0xe7, 0xa5, 0x5e, 0x6e, 0xa8,
    0xa7, 0x07, 0x1c, 0xb3, 0x76, 0x69, 0xaf, 0xa2, 0xac, 0xca, 0x60, 0x70,
    0x52, 0x4e, 0x60, 0xc9, 0x1e, 0x7d, 0x8a, 0x6d, 0x97, 0x87, 0x81, 0x56,
    0x71, 0xa9, 0xf8, 0xab, 0xd4, 0x28, 0x35,
  };

  // Every key the firmware will accept a signature from. Verify.h tries them
  // in order and stops at the first that verifies, so KEYS[0] is both the
  // active key and the fast path.
  struct Key {
    const char          *label;
    const char          *fingerprint;
    const unsigned char *der;
    unsigned             derLen;
  };

  static const Key KEYS[] = {
    { "active", "4354d8dd5a4bfc5b", KEY_ACTIVE_DER, sizeof(KEY_ACTIVE_DER) },
    { "recovery", "54e8967af35146a4", KEY_RECOVERY_DER, sizeof(KEY_RECOVERY_DER) },
  };

  static const unsigned KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);

  static_assert(KEY_COUNT >= 1, "Signing.h carries no keys — re-run tools/signing.py pubkey");

  // The key releases are signed with. Reported alongside a refusal, so
  // "SIGNATURE INVALID" can be told apart from "signed with the wrong key" by
  // comparing two strings rather than guessing.
  static const char ACTIVE_FINGERPRINT[] = "4354d8dd5a4bfc5b";

} // namespace Signing
