// ---------------------------------------------------------------------------
// test_webpaths.cpp — host test for WebPaths.h.
//
//   c++ -std=c++17 -Wall -Wextra -o /tmp/test_webpaths tools/test_webpaths.cpp && /tmp/test_webpaths
//
// Run by tools/preflight.sh. This is the security boundary of the dev server:
// every request path goes through check() before anything opens a file, so a
// hole here is the difference between "replace a sandboxed Lua app" and "write
// anywhere on the partition".
//
// The traversal block below is the point of the file. Each of those inputs is
// a real attack that has worked on real path validators.
// ---------------------------------------------------------------------------
#include "../WebPaths.h"
#include <cstdio>
#include <cstring>

using namespace WebPaths;

static int failures = 0;
static int cases    = 0;

#define OK(path)                                                               \
  do {                                                                         \
    cases++;                                                                    \
    Result r_ = check(path);                                                    \
    if (r_ != Result::Ok) {                                                     \
      std::printf("  FAIL %s:%d  \"%s\" rejected: %s\n",                        \
                  __FILE__, __LINE__, (path), resultText(r_));                  \
      failures++;                                                               \
    }                                                                           \
  } while (0)

#define NO(path, want)                                                         \
  do {                                                                         \
    cases++;                                                                    \
    Result r_ = check(path);                                                    \
    if (r_ != (want)) {                                                         \
      std::printf("  FAIL %s:%d  \"%s\" gave %s, expected %s\n",                \
                  __FILE__, __LINE__, (path), resultText(r_),                   \
                  resultText(want));                                            \
      failures++;                                                               \
    }                                                                           \
  } while (0)

#define CHECK(expr, expected)                                                  \
  do {                                                                         \
    cases++;                                                                    \
    long long g_ = (long long)(expr), w_ = (long long)(expected);               \
    if (g_ != w_) {                                                             \
      std::printf("  FAIL %s:%d  %s == %lld, expected %lld\n",                  \
                  __FILE__, __LINE__, #expr, g_, w_);                           \
      failures++;                                                               \
    }                                                                           \
  } while (0)

int main() {
  // ---- what the server is for --------------------------------------------
  OK("/apps/hello/main.lua");
  OK("/apps/hello/app.json");
  OK("/apps/listtest/main.lua");
  OK("/apps/spritedemo/assets/frame_01.spr");
  OK("/apps/a/b");                       // minimal legal target
  OK("/apps/UPPER_case-9.x");

  // ---- traversal, in the shapes that actually get tried -------------------
  NO("/apps/../nvs",            Result::DotSegment);
  NO("/apps/hello/../../secret", Result::DotSegment);
  NO("/apps/./hello/main.lua",  Result::DotSegment);
  NO("/apps/hello/..",          Result::DotSegment);
  NO("/apps/..",                Result::DotSegment);
  NO("/apps/hello/./main.lua",  Result::DotSegment);

  // A leading "..": relative, or a dot segment at the root.
  NO("../apps/hello/main.lua",  Result::NotAbsolute);
  NO("/../apps/hello/main.lua", Result::DotSegment);
  NO("/..",                     Result::DotSegment);
  NO("/data/../../x",           Result::DotSegment);

  // Percent-encoding is NOT decoded here, and must not be: '%' is simply not a
  // legal character, so an encoded traversal is refused as a bad character
  // rather than being decoded into one that then has to be re-checked. If the
  // server ever starts decoding, it must decode BEFORE calling this.
  NO("/apps/%2e%2e/nvs",        Result::BadChar);
  NO("/apps/hello/%2f%2e%2e",   Result::BadChar);

  // Backslashes are not separators here and are not legal characters either.
  NO("/apps/hello\\..\\x",      Result::BadChar);

  // ---- the whole filesystem (widened 2026-09-25) ---------------------------
  OK("/notes.md");                                       // depth 1 is fine
  OK("/data/log.txt");
  OK("/nvs/key");            // just a folder name — NVS is not on this partition
  OK("/appsx/hello");        // a prefix of "apps", not the apps tree

  // ---- targets that would take everything with them -----------------------
  NO("/",                       Result::ReservedPath);
  NO("/apps",                   Result::ReservedPath);
  NO("/apps/",                  Result::EmptySegment);   // trailing slash
  NO("apps/hello/main.lua",     Result::NotAbsolute);    // relative
  NO("hello",                   Result::NotAbsolute);
  NO("",                        Result::Empty);
  // nullptr goes through CHECK rather than NO: the NO macro prints the path,
  // and passing a null pointer to printf's %s is undefined behaviour.
  CHECK(check(nullptr) == Result::Empty, 1);

  // ---- malformed ----------------------------------------------------------
  NO("/apps//hello",            Result::EmptySegment);
  NO("/apps/hello//main.lua",   Result::EmptySegment);
  NO("/apps/hello/",            Result::EmptySegment);   // trailing slash
  NO("/apps/hel lo/main.lua",   Result::BadChar);        // space
  NO("/apps/hello/main;lua",    Result::BadChar);
  NO("/apps/hello/main\tlua",   Result::BadChar);        // control character
  NO("/apps/hello/ma\x01n",     Result::BadChar);

  // ---- depth --------------------------------------------------------------
  OK("/apps/id/assets/name.spr");                         // the deepest real app path
  OK("/apps/id/assets/sub/name.spr");                     // depth 5
  OK("/a/b/c/d/e/f");                                     // MAX_DEPTH exactly
  NO("/a/b/c/d/e/f/g",          Result::TooDeep);

  // ---- length -------------------------------------------------------------
  {
    char longPath[MAX_LEN + 40];
    int at = snprintf(longPath, sizeof(longPath), "/apps/x/");
    while ((size_t)at < MAX_LEN + 10) longPath[at++] = 'a';
    longPath[at] = 0;
    NO(longPath, Result::TooLong);
  }

  // ---- the temp namespace is reserved -------------------------------------
  // An upload naming a .tmp file directly could land on a save in progress.
  NO("/apps/hello/main.lua.tmp", Result::ReservedSuffix);
  OK("/apps/hello/tmp.lua");                  // only the SUFFIX is reserved
  OK("/apps/hello/main.tmpx");
  // Catalog.h's asset download scratch. An upload landing on one mid-download
  // would be renamed into place as the asset.
  NO("/apps/hello/assets/frame.spr.new", Result::ReservedSuffix);
  NO("/data/x.new",             Result::ReservedSuffix);
  OK("/data/new.txt");
  OK("/data/x.newer");

  // ---- tempPath -----------------------------------------------------------
  {
    char tmp[MAX_LEN + 8];
    CHECK(tempPath(tmp, sizeof(tmp), "/apps/hello/main.lua"), 1);
    cases++;
    if (std::strcmp(tmp, "/apps/hello/main.lua.tmp") != 0) {
      std::printf("  FAIL tempPath gave \"%s\"\n", tmp);
      failures++;
    }
    // The temp name it builds is itself refused as an upload target, which is
    // what makes the reservation above coherent.
    NO(tmp, Result::ReservedSuffix);

    char tiny[8];
    CHECK(tempPath(tiny, sizeof(tiny), "/apps/hello/main.lua"), 0);
    CHECK(tiny[0], 0);
    CHECK(tempPath(nullptr, 10, "/apps/x/y"), 0);
  }

  // ---- listable is looser than a target ----------------------------------
  CHECK(listable("/apps"), 1);                 // a directory worth listing
  CHECK(ok("/apps"), 0);                       // ...but never a target
  CHECK(listable("/"), 1);
  CHECK(ok("/"), 0);
  CHECK(listable("/apps/hello"), 1);
  CHECK(listable("/apps/../nvs"), 0);
  CHECK(listable("/apps/%2e%2e"), 0);
  CHECK(listable("apps"), 0);
  CHECK(listable(""), 0);
  CHECK(listable(nullptr), 0);

  // ---- what a delete means ------------------------------------------------
  {
    char id[12];
    CHECK((int)classifyDelete("/apps/hello", id, sizeof(id)), (int)DeleteKind::AppFolder);
    cases++;
    if (std::strcmp(id, "hello") != 0) { std::printf("  FAIL id \"%s\"\n", id); failures++; }
    CHECK((int)classifyDelete("/apps/hello/main.lua", id, sizeof(id)), (int)DeleteKind::AppCore);
    CHECK((int)classifyDelete("/apps/hello/app.json", id, sizeof(id)), (int)DeleteKind::AppCore);
    CHECK((int)classifyDelete("/apps/hello/assets", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/apps/hello/assets/main.lua", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/apps/hello/notes.txt", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/apps/hello/main.lua.bak", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/appsx/hello", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/data/main.lua", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK((int)classifyDelete("/data", id, sizeof(id)), (int)DeleteKind::Plain);
    // "/apps/" matched as a substring rather than a prefix would make this an
    // app folder and route a plain delete through uninstall.
    CHECK((int)classifyDelete("/x/apps/hello", id, sizeof(id)), (int)DeleteKind::Plain);
    CHECK(id[0], 0);                             // Plain outside /apps leaves no id
    // An id too long for the buffer is refused, never truncated into some
    // other app's name ("verylongname" must not become "verylongnam").
    CHECK((int)classifyDelete("/apps/verylongname", id, sizeof(id)), (int)DeleteKind::AppCore);
    CHECK((int)classifyDelete("/apps/hello", nullptr, 0), (int)DeleteKind::AppFolder);
    CHECK((int)classifyDelete(nullptr, id, sizeof(id)), (int)DeleteKind::Plain);
  }

  if (failures) {
    std::printf("%d of %d cases FAILED\n", failures, cases);
    return 1;
  }
  std::printf("%d cases, all pass\n", cases);
  return 0;
}
