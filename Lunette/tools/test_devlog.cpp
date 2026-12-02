// ---------------------------------------------------------------------------
// test_devlog.cpp — host test for DevLog.h's ring (the dev server console).
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_devlog tools/test_devlog.cpp && /tmp/test_devlog
//
// Run by tools/preflight.sh. The cursor protocol is the part worth pinning:
// a page that polls with a stale cursor (overwritten, or from before a reboot)
// must get the oldest held bytes and be told it skipped, never garbage and
// never an endless empty answer.
// ---------------------------------------------------------------------------
#include "../DevLog.h"
#include <cstdio>
#include <cstring>
#include <string>

static int failures = 0;
static int cases    = 0;

#define CHECK(expr, expected)                                                  \
  do {                                                                         \
    cases++;                                                                   \
    long long g_ = (long long)(expr), w_ = (long long)(expected);              \
    if (g_ != w_) {                                                            \
      std::printf("  FAIL %s:%d  %s == %lld, expected %lld\n",                 \
                  __FILE__, __LINE__, #expr, g_, w_);                          \
      failures++;                                                              \
    }                                                                          \
  } while (0)

#define CHECKS(got, want)                                                      \
  do {                                                                         \
    cases++;                                                                   \
    if ((got) != std::string(want)) {                                          \
      std::printf("  FAIL %s:%d  got \"%s\", expected \"%s\"\n",               \
                  __FILE__, __LINE__, (got).c_str(), (want));                  \
      failures++;                                                              \
    }                                                                          \
  } while (0)

// Read everything from `since` in one go (cap well above the ring).
static std::string readAll(const DevLog::Ring &r, uint32_t since, uint32_t &from) {
  char out[256];
  size_t n = r.read(since, out, sizeof(out), from);
  return std::string(out, n);
}

int main() {
  // ---- no buffer: every call is a harmless no-op -------------------------
  {
    DevLog::Ring r;
    r.write("ignored\n");
    CHECK(r.head, 0);
    char out[8];
    uint32_t from = 99;
    CHECK(r.read(0, out, sizeof(out), from), 0);
    CHECK(from, 0);
    r.write(nullptr);
    r.write(nullptr, 3);
    CHECK(r.head, 0);
  }

  // ---- plain append and incremental reads --------------------------------
  {
    static char mem[16];
    DevLog::Ring r;
    r.attach(mem, sizeof(mem));
    uint32_t from = 0;
    CHECKS(readAll(r, 0, from), "");
    CHECK(from, 0);

    r.write("abc\n");
    CHECKS(readAll(r, 0, from), "abc\n");
    CHECK(from, 0);

    r.write("de\n");
    CHECKS(readAll(r, 4, from), "de\n");       // only what is new since cursor 4
    CHECK(from, 4);
    CHECKS(readAll(r, 7, from), "");           // caught up
    CHECK(from, 7);
  }

  // ---- wraparound: the oldest bytes go, the cursor says so ----------------
  {
    static char mem[8];
    DevLog::Ring r;
    r.attach(mem, sizeof(mem));
    r.write("0123456789");                     // 10 bytes into 8
    CHECK(r.head, 10);
    CHECK(r.oldest(), 2);

    uint32_t from = 0;
    CHECKS(readAll(r, 0, from), "23456789");   // 0 and 1 were overwritten
    CHECK(from, 2);                            // != since: dropped

    CHECKS(readAll(r, 5, from), "56789");      // still held: exact
    CHECK(from, 5);

    CHECKS(readAll(r, 2, from), "23456789");   // boundary: oldest is held
    CHECK(from, 2);

    r.write("AB");
    CHECKS(readAll(r, 10, from), "AB");        // across the physical wrap
    CHECK(from, 10);
  }

  // ---- a cursor from the future (watch rebooted under an open page) -------
  {
    static char mem[8];
    DevLog::Ring r;
    r.attach(mem, sizeof(mem));
    r.write("hi\n");
    uint32_t from = 0;
    CHECKS(readAll(r, 5000, from), "hi\n");
    CHECK(from, 0);                            // restarted, and flagged
  }

  // ---- cap: a small reader pages through a big backlog --------------------
  {
    static char mem[32];
    DevLog::Ring r;
    r.attach(mem, sizeof(mem));
    r.write("aaaa" "bbbb" "cccc");
    char out[4];
    uint32_t from = 0, cur = 0;
    std::string got;
    for (int i = 0; i < 10; i++) {
      size_t n = r.read(cur, out, sizeof(out), from);
      if (n == 0) break;
      got.append(out, n);
      cur = from + (uint32_t)n;
    }
    CHECKS(got, "aaaabbbbcccc");
    CHECK(cur, 12);
  }

  // ---- head wraps past 2^32: signed differences keep the window right -----
  {
    static char mem[8];
    DevLog::Ring r;
    r.attach(mem, sizeof(mem));
    r.head = 0xFFFFFFFCu;                      // 4 bytes before the wrap
    r.pos  = 5;                                // arbitrary physical slot
    r.write("wxyz1234");                       // head wraps to 4
    CHECK(r.head, 4);
    CHECK(r.oldest(), 0xFFFFFFFCu);
    uint32_t from = 0;
    CHECKS(readAll(r, 0xFFFFFFFEu, from), "yz1234");
    CHECK(from, 0xFFFFFFFEu);
    CHECKS(readAll(r, 2, from), "34");
    CHECK(from, 2);
    CHECKS(readAll(r, 100, from), "wxyz1234"); // stale/future -> oldest
    CHECK(from, 0xFFFFFFFCu);
  }

  // ---- the shared instance is one instance --------------------------------
  {
    static char mem[16];
    DevLog::ring().attach(mem, sizeof(mem));
    DevLog::write("x");
    DevLog::write("yz", 2);
    CHECK(DevLog::ring().head, 3);
  }

  if (failures) {
    std::printf("%d of %d FAILED\n", failures, cases);
    return 1;
  }
  std::printf("%d cases passed\n", cases);
  return 0;
}
