// ---------------------------------------------------------------------------
// test_apcreds.cpp — host test for ApCreds.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_apcreds tools/test_apcreds.cpp && /tmp/test_apcreds
//
// Run by tools/preflight.sh.
// ---------------------------------------------------------------------------
#include "../ApCreds.h"
#include <cstdio>
#include <cstring>

static int failures = 0;
static int cases    = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    cases++;                                                                   \
    if (!(cond)) {                                                             \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, (msg));            \
      failures++;                                                              \
    }                                                                          \
  } while (0)

static uint32_t seq = 0;
static uint32_t counter() { return seq++; }
static uint32_t zero()    { return 0; }
// Returns values in the rejected tail first, then 1 — proves rejection
// sampling loops rather than taking the biased value.
static int tailCalls = 0;
static uint32_t tailThenOne() { return tailCalls++ < 3 ? 0xFFFFFFFFu : 1u; }

static uint32_t lcgState = 12345;
static uint32_t lcg() { lcgState = lcgState * 1664525u + 1013904223u; return lcgState; }

int main() {
  // ---- ssid --------------------------------------------------------------
  const uint8_t mac[6] = { 0x10, 0x20, 0x30, 0x40, 0x3f, 0x2a };
  char s[33];
  CHECK(ApCreds::ssidFor(mac, nullptr, s, sizeof(s)), "ssid fits");
  CHECK(std::strcmp(s, "Lunette-3F2A") == 0, "ssid is prefix + last two MAC bytes, uppercase");

  char s2[33];
  ApCreds::ssidFor(mac, nullptr, s2, sizeof(s2));
  CHECK(std::strcmp(s, s2) == 0, "ssid is stable for the same MAC");

  const uint8_t mac2[6] = { 0x10, 0x20, 0x30, 0x40, 0x3f, 0x2b };
  ApCreds::ssidFor(mac2, nullptr, s2, sizeof(s2));
  CHECK(std::strcmp(s, s2) != 0, "different watches get different ssids");

  CHECK(ApCreds::ssidFor(mac, "Lab-", s, sizeof(s)) && std::strcmp(s, "Lab-3F2A") == 0,
        "custom prefix");

  char tiny[8];
  CHECK(!ApCreds::ssidFor(mac, nullptr, tiny, sizeof(tiny)), "refuses to truncate");
  CHECK(!ApCreds::ssidFor(mac, "a-prefix-that-is-way-too-long-for-802.11", s, sizeof(s)),
        "refuses an ssid over 32 bytes");
  CHECK(!ApCreds::ssidFor(nullptr, nullptr, s, sizeof(s)), "null mac");

  // ---- passphrase --------------------------------------------------------
  char p[ApCreds::PASS_LEN + 1];
  CHECK(ApCreds::makePass(zero, p, sizeof(p)), "makePass ok");
  CHECK(std::strlen(p) == ApCreds::PASS_LEN, "length is PASS_LEN");
  CHECK(std::strcmp(p, "aaaaaaaa") == 0, "pinned rng gives known string");

  seq = 0;
  ApCreds::makePass(counter, p, sizeof(p));
  CHECK(std::strcmp(p, "abcdefgh") == 0, "counter rng walks the alphabet");

  tailCalls = 0;
  ApCreds::makePass(tailThenOne, p, sizeof(p));
  CHECK(p[0] == 'b', "values in the biased tail are rejected, not wrapped");

  CHECK(!ApCreds::makePass(zero, p, ApCreds::PASS_LEN), "refuses a buffer with no room for NUL");
  CHECK(!ApCreds::makePass(nullptr, p, sizeof(p)), "null rng");

  CHECK(ApCreds::ALPHABET_LEN == 29, "alphabet is 29 symbols");
  const char *confusable = "0O1lI5S";
  bool clean = true;
  for (const char *c = confusable; *c; c++) if (ApCreds::inAlphabet(*c)) clean = false;
  CHECK(clean, "no confusable characters");

  // 2000 passphrases from an LCG: every character is in the alphabet, and
  // every symbol shows up (catches an off-by-one that drops the last letter).
  bool seen[128] = {};
  bool allIn = true;
  for (int i = 0; i < 2000; i++) {
    ApCreds::makePass(lcg, p, sizeof(p));
    for (int k = 0; k < ApCreds::PASS_LEN; k++) {
      if (!ApCreds::inAlphabet(p[k])) allIn = false;
      seen[(unsigned char)p[k] & 127] = true;
    }
  }
  CHECK(allIn, "every generated character is in the alphabet");
  bool every = true;
  for (int i = 0; i < ApCreds::ALPHABET_LEN; i++)
    if (!seen[(unsigned char)ApCreds::ALPHABET[i]]) every = false;
  CHECK(every, "every alphabet symbol is reachable");

  if (failures) {
    std::printf("%d of %d apcreds cases failed\n", failures, cases);
    return 1;
  }
  std::printf("%d apcreds cases passed\n", cases);
  return 0;
}
