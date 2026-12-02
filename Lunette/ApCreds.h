#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

// ---------------------------------------------------------------------------
// ApCreds — the name and passphrase of the watch's own hotspot.
//
// ARDUINO-FREE, like WebPaths.h and UiGeom.h: tools/test_apcreds.cpp compiles
// it on the host. Net.h supplies the MAC and the random source.
//
// THE SSID IS STABLE, THE PASSPHRASE IS NOT. "Lunette-XXXX" comes from the last
// two bytes of the MAC, so a phone that joined once recognises the network next
// time, and a room full of watches (a workshop) does not produce ten networks
// with the same name. The passphrase is regenerated on every start and only
// ever shown on the watch's own screen — the same trust anchor as the dev
// server's six-digit token. Nothing is stored, so there is nothing to steal
// and nothing to reset.
//
// WHY THIS ALPHABET. It is typed off a 240px screen in a 6x8-ish font, often
// by someone squinting at a wrist. 0/O, 1/l/I and 5/S are the pairs people get
// wrong; they are left out entirely. Lowercase-only plus digits also means no
// shift key on a phone keyboard. 29 symbols x 8 characters is ~39 bits — weak
// against an offline WPA2 handshake crack, strong enough for a network that
// exists for ten minutes and changes its key every time it comes up. The
// six-digit page token is still required on top of it for anything that writes.
// ---------------------------------------------------------------------------
namespace ApCreds {
  static const char    SSID_PREFIX_DEFAULT[] = "Lunette-";
  static const uint8_t PASS_LEN = 8;               // WPA2 minimum is 8
  static const char    ALPHABET[] = "abcdefghjkmnpqrtuvwxyz2346789";
  static const uint8_t ALPHABET_LEN = sizeof(ALPHABET) - 1;   // 29

  // "<prefix>XXXX" from the last two MAC bytes, uppercase hex. Returns false
  // (and writes nothing useful) if it would not fit — the caller refuses to
  // start rather than raising a network with a truncated name.
  inline bool ssidFor(const uint8_t mac[6], const char *prefix,
                      char *dst, size_t dstSize) {
    if (!mac || !dst || dstSize == 0) return false;
    if (!prefix) prefix = SSID_PREFIX_DEFAULT;
    const int n = snprintf(dst, dstSize, "%s%02X%02X", prefix, mac[4], mac[5]);
    // 32 bytes is the 802.11 SSID ceiling.
    return n > 0 && (size_t)n < dstSize && n <= 32;
  }

  // Random source is injected so the host test can pin it. On the watch it
  // is esp_random(), which is a true RNG while the radio is on.
  using RandFn = uint32_t (*)();

  // Fills dst with PASS_LEN characters and a terminator. Rejection sampling
  // rather than a plain `r % 29`: 2^32 is not a multiple of 29, so a modulo
  // would make the first few letters slightly more likely. Cheap to avoid.
  inline bool makePass(RandFn rnd, char *dst, size_t dstSize) {
    if (!rnd || !dst || dstSize < (size_t)PASS_LEN + 1) return false;
    const uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % ALPHABET_LEN);
    for (uint8_t i = 0; i < PASS_LEN; i++) {
      uint32_t r;
      do { r = rnd(); } while (r >= limit);
      dst[i] = ALPHABET[r % ALPHABET_LEN];
    }
    dst[PASS_LEN] = 0;
    return true;
  }

  inline bool inAlphabet(char c) {
    for (uint8_t i = 0; i < ALPHABET_LEN; i++) if (ALPHABET[i] == c) return true;
    return false;
  }
}
