// ---------------------------------------------------------------------------
// test_files.cpp — host test for apps/files/FilesFormat.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_files tools/test_files.cpp && /tmp/test_files
//
// Run by tools/preflight.sh alongside test_list.cpp. The function that earns
// this most is layoutText: it returns how many bytes a page consumed, and the
// viewer advances by exactly that. Off by one there does not draw wrong — it
// silently skips or repeats part of the file, which you cannot see unless you
// already know what the file says.
// ---------------------------------------------------------------------------
#include "../apps/files/FilesFormat.h"
#include <cstdio>
#include <cstring>

using namespace FilesFormat;

static int failures = 0;
static int cases    = 0;

#define CHECK(expr, expected)                                                  \
  do {                                                                         \
    cases++;                                                                    \
    long long got_ = (long long)(expr);                                         \
    long long want_ = (long long)(expected);                                    \
    if (got_ != want_) {                                                        \
      std::printf("  FAIL %s:%d  %s == %lld, expected %lld\n",                  \
                  __FILE__, __LINE__, #expr, got_, want_);                      \
      failures++;                                                               \
    }                                                                           \
  } while (0)

#define CHECK_STR(got, want)                                                   \
  do {                                                                         \
    cases++;                                                                    \
    if (std::strcmp((got), (want)) != 0) {                                      \
      std::printf("  FAIL %s:%d  \"%s\", expected \"%s\"\n",                    \
                  __FILE__, __LINE__, (got), (want));                           \
      failures++;                                                               \
    }                                                                           \
  } while (0)

int main() {
  char buf[64];

  // ---- fmtSize -----------------------------------------------------------
  fmtSize(buf, sizeof(buf), 0);        CHECK_STR(buf, "0 B");
  fmtSize(buf, sizeof(buf), 512);      CHECK_STR(buf, "512 B");
  fmtSize(buf, sizeof(buf), 1023);     CHECK_STR(buf, "1023 B");
  fmtSize(buf, sizeof(buf), 1024);     CHECK_STR(buf, "1.0K");
  fmtSize(buf, sizeof(buf), 1536);     CHECK_STR(buf, "1.5K");
  fmtSize(buf, sizeof(buf), 188584);   CHECK_STR(buf, "184.1K");   // spritetest
  fmtSize(buf, sizeof(buf), 1048576);  CHECK_STR(buf, "1.0M");
  fmtSize(buf, sizeof(buf), 4063232);  CHECK_STR(buf, "3.8M");     // the partition

  // ---- baseName ----------------------------------------------------------
  CHECK_STR(baseName("/apps/hello/main.lua"), "main.lua");
  CHECK_STR(baseName("/apps"), "apps");
  CHECK_STR(baseName("bare"), "bare");
  CHECK_STR(baseName("/"), "");

  // ---- childPath ---------------------------------------------------------
  CHECK(childPath(buf, sizeof(buf), "/", "apps"), 1);
  CHECK_STR(buf, "/apps");
  CHECK(childPath(buf, sizeof(buf), "/apps/hello", "main.lua"), 1);
  CHECK_STR(buf, "/apps/hello/main.lua");

  // A path that does not fit is REFUSED, not truncated. Truncation is the
  // dangerous answer: the short version can name a real directory, and the
  // app would open something other than what was tapped.
  {
    char small[10];
    CHECK(childPath(small, sizeof(small), "/apps/hello", "main.lua"), 0);
    CHECK_STR(small, "");
  }

  // ---- parentPath --------------------------------------------------------
  CHECK(parentPath(buf, sizeof(buf), "/"), 0);        // root: swipe-up leaves
  CHECK(parentPath(buf, sizeof(buf), "/apps"), 1);
  CHECK_STR(buf, "/");
  CHECK(parentPath(buf, sizeof(buf), "/apps/hello"), 1);
  CHECK_STR(buf, "/apps");
  CHECK(parentPath(buf, sizeof(buf), "/apps/hello/assets"), 1);
  CHECK_STR(buf, "/apps/hello");
  {
    char small[4];
    CHECK(parentPath(small, sizeof(small), "/apps/hello"), 0);
  }

  // ---- fitMiddle ---------------------------------------------------------
  // 192px at size 1 is 32 characters.
  fitMiddle(buf, sizeof(buf), "main.lua", 192, 1);
  CHECK_STR(buf, "main.lua");                          // fits, untouched

  fitMiddle(buf, sizeof(buf), "0123456789", 60, 1);    // exactly 10
  CHECK_STR(buf, "0123456789");

  fitMiddle(buf, sizeof(buf), "0123456789A", 60, 1);   // 11 into 10
  CHECK(std::strlen(buf), 10);
  CHECK_STR(buf, "01234~789A");

  // The reason it cuts the middle: tail truncation makes these identical, and
  // the frame number and extension are exactly what tells them apart.
  {
    char a[32], b[32];
    fitMiddle(a, sizeof(a), "sprite_frame_01.spr", 90, 1);   // 15 chars
    fitMiddle(b, sizeof(b), "sprite_frame_02.spr", 90, 1);
    CHECK(std::strcmp(a, b) != 0, 1);
    CHECK(std::strlen(a), 15);
  }

  fitMiddle(buf, sizeof(buf), "averylongfilename.txt", 192, 2);  // 16 at size 2
  CHECK(std::strlen(buf), 16);

  fitMiddle(buf, sizeof(buf), "anything", 5, 1);       // under one character
  CHECK_STR(buf, "");
  fitMiddle(buf, sizeof(buf), "anything", 12, 1);      // room for two
  CHECK_STR(buf, "~");

  // Bounded by the DESTINATION as well as the pixels.
  {
    char tiny[6];
    fitMiddle(tiny, sizeof(tiny), "0123456789", 192, 1);
    CHECK(std::strlen(tiny), 5);
    char one[1];
    one[0] = 'X';
    fitMiddle(one, sizeof(one), "0123456789", 192, 1);
    CHECK(one[0], 0);                                   // no overflow
  }

  // ---- sanitize ----------------------------------------------------------
  {
    const uint8_t raw[] = {'o', 'k', 0x00, 0x1B, 't', 0xFF};
    sanitize(buf, sizeof(buf), raw, sizeof(raw));
    CHECK_STR(buf, "ok..t.");

    char six[4];
    sanitize(six, sizeof(six), raw, sizeof(raw));       // clipped to fit
    CHECK(std::strlen(six), 3);
  }

  // ---- hexLine -----------------------------------------------------------
  {
    const uint8_t row[] = {0x41, 0x42, 0x00, 0xFF};
    hexLine(buf, sizeof(buf), 0x120, row, 4);
    CHECK_STR(buf, "00120  41 42 00 FF");

    hexLine(buf, sizeof(buf), 0, row, 0);               // short final row
    CHECK_STR(buf, "00000 ");

    char small[12];
    hexLine(small, sizeof(small), 0x10, row, 4);        // must not overflow
    CHECK(std::strlen(small) < sizeof(small), 1);
  }

  // ---- layoutText --------------------------------------------------------
  {
    size_t starts[4]; uint8_t lens[4]; uint8_t n = 0;

    // Everything fits: consumed is the whole buffer.
    const char *one = "hello";
    CHECK(layoutText((const uint8_t *)one, 5, 4, 32, starts, lens, &n), 5);
    CHECK(n, 1);
    CHECK(lens[0], 5);

    // A newline breaks the line, is consumed, and belongs to NO line — if it
    // counted toward a length, sanitize() would draw a stray '.' at the end
    // of every row.
    const char *two = "ab\ncd";
    CHECK(layoutText((const uint8_t *)two, 5, 4, 32, starts, lens, &n), 5);
    CHECK(n, 2);
    CHECK(lens[0], 2);
    CHECK(lens[1], 2);
    CHECK(starts[1], 3);

    // Wraps at cols with no newline in sight.
    const char *wrap = "aaaaabbbbbccccc";
    CHECK(layoutText((const uint8_t *)wrap, 15, 4, 5, starts, lens, &n), 15);
    CHECK(n, 3);
    CHECK(lens[2], 5);

    // Rows run out before the buffer does: consumed is LESS than len, and
    // that is what the next page's offset is built from.
    CHECK(layoutText((const uint8_t *)wrap, 15, 2, 5, starts, lens, &n), 10);
    CHECK(n, 2);

    // Empty, and newlines only.
    CHECK(layoutText((const uint8_t *)"", 0, 4, 32, starts, lens, &n), 0);
    CHECK(n, 0);
    CHECK(layoutText((const uint8_t *)"\n\n\n", 3, 4, 32, starts, lens, &n), 3);
    CHECK(n, 3);
    CHECK(lens[0], 0);

    // A line of exactly `cols` followed by a newline consumes both.
    CHECK(layoutText((const uint8_t *)"abcde\nx", 7, 4, 5, starts, lens, &n), 7);
    CHECK(n, 2);
    CHECK(lens[0], 5);
    CHECK(lens[1], 1);
  }

  // ---- layoutText: every byte accounted for, exactly once ----------------
  // The property the viewer depends on. Page through a document the way the
  // app does — advance by whatever the last page consumed — and confirm the
  // walk lands exactly on the end, having emitted every non-newline byte.
  {
    const char *doc =
        "first line\n"
        "a second line that is comfortably longer than thirty-two characters\n"
        "\n"
        "tail without a trailing newline";
    const size_t total = std::strlen(doc);
    size_t newlines = 0;
    for (size_t i = 0; i < total; i++) if (doc[i] == '\n') newlines++;

    size_t off = 0, emitted = 0;
    int pages = 0;
    while (off < total && pages < 100) {
      size_t starts[3]; uint8_t lens[3]; uint8_t n = 0;
      size_t used = layoutText((const uint8_t *)doc + off, total - off,
                               3, 20, starts, lens, &n);
      CHECK(used > 0, 1);              // must always advance, or the app hangs
      for (uint8_t i = 0; i < n; i++) emitted += lens[i];
      off += used;
      pages++;
    }
    CHECK(off, total);                 // landed exactly on the end
    CHECK(emitted, total - newlines);  // every byte drawn once, breaks aside
    CHECK(pages > 1, 1);               // the walk really did span pages
  }

  if (failures) {
    std::printf("%d of %d cases FAILED\n", failures, cases);
    return 1;
  }
  std::printf("%d cases, all pass\n", cases);
  return 0;
}
