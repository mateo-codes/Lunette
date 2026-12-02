#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include "Config.h"
#include "SeededApps.h"   // GENERATED — tools/generate_seed.py

// ---------------------------------------------------------------------------
// Vfs — the watch's writable filesystem, and where installed apps live.
//
// Backed by the `spiffs` partition declared in partitions.csv: 0x610000 for
// 0x9E0000, which is 9.875MB. It was 3.875MB until 2026-09-16, when app0/app1
// were cut from 6MB to 3MB — the binary was using 28% of a slot, and the
// difference is worth more here.
// LittleFS (not SPIFFS, despite the partition subtype being named that — the
// Arduino core looks up the partition by that label regardless) because it has
// real directories and proper wear levelling, and app installs are directories.
//
// LAYOUT
//   /apps/<id>/app.json         catalog metadata, same as a source submission
//   /apps/<id>/main.lua         the app itself
//   /apps/<id>/assets/<name>    optional binary sidecars, read by sprite.load
//
// assets/ is FLAT — no subdirectories. sprite.load rejects any name containing
// '/', which is what makes path escape structurally impossible rather than a
// filter that has to keep being right, so a nested folder could never be read
// anyway. Both generators enforce the same rule at build time.
//
// The folder name IS the app id. That is not a convention we have to enforce:
// the filesystem already guarantees names are unique within a directory, which
// is exactly the property the NVS namespace needs.
//
// FORMAT-ON-FAIL IS ON. A watch that boots to a corrupt filesystem and cannot
// mount would otherwise have no path back except USB. Losing installed apps is
// recoverable — the store can reinstall them — so an automatic reformat is the
// better failure. Everything that must survive lives in NVS, not here.
// ---------------------------------------------------------------------------
namespace Vfs {

  inline bool begin() {
    if (!LittleFS.begin(true)) {          // true = format if the mount fails
      Serial.println("[fs] mount FAILED even after format");
      return false;
    }
    Serial.printf("[fs] mounted, %u KB used of %u KB\n",
                  (unsigned)(LittleFS.usedBytes() / 1024),
                  (unsigned)(LittleFS.totalBytes() / 1024));
    return true;
  }

  inline String readAll(const char *path) {
    File f = LittleFS.open(path, "r");
    if (!f) return String();
    String s = f.readString();
    f.close();
    return s;
  }

  inline bool writeAll(const char *path, const char *data) {
    File f = LittleFS.open(path, "w");
    if (!f) return false;
    size_t n = f.print(data);
    f.close();
    return n == strlen(data);
  }

  // ---- binary files -------------------------------------------------------
  // Assets are not text. Everything above this point treats a file as a C
  // string, which is exactly wrong for a .spr: it is full of NUL bytes, so
  // strlen would report a length somewhere in the first row of pixels and
  // readAll's String would truncate there. These carry the length explicitly.

  inline bool writeAllBytes(const char *path, const uint8_t *data, size_t len) {
    File f = LittleFS.open(path, "w");
    if (!f) return false;
    size_t n = f.write(data, len);
    f.close();
    return n == len;
  }

  // Content comparison without reading the file into memory. A 134KB asset
  // through String (readAll) would be a 134KB allocation on the INTERNAL heap
  // — the ~240KB WiFi and BLE share — to answer a yes/no question. This walks
  // it through a small stack buffer instead, and bails on the first difference.
  inline bool bytesMatch(const char *path, const uint8_t *data, size_t len) {
    File f = LittleFS.open(path, "r");
    if (!f) return false;
    if (f.isDirectory() || (size_t)f.size() != len) { f.close(); return false; }

    uint8_t chunk[128];
    size_t off = 0;
    while (off < len) {
      size_t want = len - off;
      if (want > sizeof(chunk)) want = sizeof(chunk);
      int got = f.read(chunk, want);
      if (got <= 0 || memcmp(chunk, data + off, (size_t)got) != 0) {
        f.close();
        return false;
      }
      off += (size_t)got;
    }
    f.close();
    return true;
  }

  inline bool writeIfChangedBytes(const char *path, const uint8_t *data, size_t len) {
    if (bytesMatch(path, data, len)) return true;
    return writeAllBytes(path, data, len);
  }

  // Recursive delete. This is what "remove app" is, once the store exists.
  //
  // ONE ENTRY PER PASS, REOPENING THE DIRECTORY EACH TIME — the same shape
  // pruneAssets uses below, and for the same reason. The previous version
  // deleted from inside a `while ((entry = dir.openNextFile()))` walk, which
  // is exactly what that function's comment says LittleFS's iterator does not
  // promise to survive.
  //
  // The failure is quiet and nasty: the walk can stop early, leaving files
  // behind, so rmdir() fails on a non-empty directory and a half-deleted
  // folder stays on the filesystem. For AppStore::install's cleanup path that
  // means a failed install leaves the app's files in place — files on disk
  // with nothing registered, which then look like a working app on the next
  // boot when registerAll scans /apps.
  //
  // Cost is a directory reopen per entry: O(n^2) metadata reads for an app
  // folder holding a handful of files, against flash that is already being
  // erased. Correctness is worth more than the walk.
  inline bool removeDir(const char *path) {
    // Bounded so a directory that will not empty cannot spin forever. Well
    // past anything an app folder holds; STORE_MAX_ASSETS is 32.
    static const uint16_t MAX_PASSES = 512;

    {
      File probe = LittleFS.open(path);
      const bool ok = probe && probe.isDirectory();
      if (probe) probe.close();
      if (!ok) return false;
    }

    for (uint16_t pass = 0; pass < MAX_PASSES; pass++) {
      // Sized for an ARBITRARY name, not just a legal one — same reasoning as
      // pruneAssets: this walks whatever is actually on the filesystem.
      char child[160] = {0};
      bool isDir = false;

      File dir = LittleFS.open(path);
      if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return false; }
      File entry = dir.openNextFile();
      if (entry) {
        snprintf(child, sizeof(child), "%s/%s", path, entry.name());
        isDir = entry.isDirectory();
        entry.close();
      }
      dir.close();

      if (!child[0]) return LittleFS.rmdir(path);   // empty at last

      const bool gone = isDir ? removeDir(child) : LittleFS.remove(child);
      if (!gone) {
        // Bail rather than spin: the same entry would come back first on the
        // next pass, and a delete that fails once is structural, not transient.
        Serial.printf("[fs] removeDir stuck on %s\n", child);
        return false;
      }
    }

    Serial.printf("[fs] removeDir gave up on %s after %u passes\n",
                  path, (unsigned)MAX_PASSES);
    return false;
  }

  // Recursive size, in bytes, of everything under `path`. Used for the About
  // screen's "Apps" line — LittleFS.usedBytes() covers the whole spiffs
  // partition, which conflates app storage with anything else that ever lands
  // there, so this walks /apps directly instead of assuming that's the only
  // thing on the filesystem.
  inline uint32_t dirBytes(const char *path) {
    File dir = LittleFS.open(path);
    if (!dir || !dir.isDirectory()) return 0;
    uint32_t total = 0;
    File entry;
    while ((entry = dir.openNextFile())) {
      String child = String(path) + "/" + entry.name();
      bool isDir = entry.isDirectory();
      if (isDir) {
        entry.close();
        total += dirBytes(child.c_str());
      } else {
        total += entry.size();
        entry.close();
      }
    }
    dir.close();
    return total;
  }

  inline uint32_t appsBytes() { return dirBytes("/apps"); }

  // ---- first-boot seed ----------------------------------------------------
  // Apps carried inside the firmware and written to the filesystem at boot, so
  // the watch has something to run before a store exists.
  //
  // The scripts themselves are real .lua files in lua/<id>/ — SeededApps.h is
  // generated from them by tools/generate_seed.py. Nobody writes Lua inside C
  // string literals.
  //
  // Note what a seeded app does NOT have to say: no registration, no includes,
  // no build step. A text file appearing in /apps/<id>/ is the entire install,
  // which is exactly what the compile-per-user approach could never do — and
  // exactly the path the store will use, minus the firmware.

  // Rewrites only when the content differs. Without this the first-boot guard
  // means every edit to a seeded script needs a flash erase to take effect;
  // with it, editing the .lua and reflashing is enough.
  inline bool writeIfChanged(const char *path, const char *data) {
    if (readAll(path) == data) return true;
    return writeAll(path, data);
  }

  // Delete anything in assets/ the firmware no longer carries.
  //
  // Without this, shrinking an app leaves orphans: version 2 with three frames
  // where version 1 had five means two files nobody references, occupying the
  // partition, invisible from any UI, and surviving every future reseed. The
  // same problem the store's upgrade path will have to solve for downloaded
  // assets — solved here for the seeded ones.
  //
  // One orphan per pass, reopening the directory each time, because deleting
  // during an openNextFile() walk is not something LittleFS's iterator
  // promises to survive. The list is a handful of files; correctness is worth
  // more than the walk.
  inline void pruneAssets(const char *dirPath, const SeededApps::Entry &e) {
    for (uint8_t pass = 0; pass < 255; pass++) {
      File dir = LittleFS.open(dirPath);
      if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return; }

      // Sized for an ARBITRARY name, not just a legal one. Everything the
      // generators write is <= ASSET_NAME_MAX, but this walks whatever is
      // actually on the filesystem — including a file some earlier firmware
      // wrote under different rules. Truncating a name here would build a
      // path that removes nothing, leaving an orphan that can never be
      // collected: silent, permanent, and exactly what this function is for.
      char orphan[64] = {0};
      File entry;
      while ((entry = dir.openNextFile())) {
        const char *nm = entry.name();
        bool keep = false;
        for (uint8_t i = 0; i < e.assetCount && !keep; i++) {
          if (strcmp(nm, e.assets[i].name) == 0) keep = true;
        }
        if (!keep) strlcpy(orphan, nm, sizeof(orphan));
        entry.close();
        if (!keep) break;
      }
      dir.close();

      if (!orphan[0]) return;      // nothing left to prune

      char path[96];               // dirPath (<=25) + '/' + orphan (<=63)
      snprintf(path, sizeof(path), "%s/%s", dirPath, orphan);
      LittleFS.remove(path);
      Serial.printf("[fs] pruned stale asset %s\n", path);
    }
  }

  inline bool seedApp(const SeededApps::Entry &e) {
    char dir[32], luaPath[48], jsonPath[48];
    snprintf(dir,      sizeof(dir),      "/apps/%s", e.id);
    snprintf(luaPath,  sizeof(luaPath),  "/apps/%s/main.lua", e.id);
    snprintf(jsonPath, sizeof(jsonPath), "/apps/%s/app.json", e.id);
    LittleFS.mkdir(dir);
    if (!writeIfChanged(luaPath, e.lua) || !writeIfChanged(jsonPath, e.json)) {
      return false;
    }

    if (!e.assetCount) return true;

    char assetsDir[32];
    snprintf(assetsDir, sizeof(assetsDir), "/apps/%s/assets", e.id);
    LittleFS.mkdir(assetsDir);
    pruneAssets(assetsDir, e);

    for (uint8_t i = 0; i < e.assetCount; i++) {
      const SeededApps::Asset &a = e.assets[i];
      char path[48];
      snprintf(path, sizeof(path), "%s/%s", assetsDir, a.name);
      if (!writeIfChangedBytes(path, a.data, a.len)) {
        Serial.printf("[fs] seeding asset %s FAILED\n", path);
        return false;
      }
    }
    return true;
  }

  // FNV-1a. Identifies the CONTENT of a seeded script, so the difference
  // between "the firmware ships a new version of this" and "the user deleted
  // it" is decidable — length alone would miss an edit that happens to keep
  // the same size.
  inline uint32_t hash32Bytes(const uint8_t *p, size_t n, uint32_t h) {
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
  }

  inline uint32_t hash32(const char *s) {
    return hash32Bytes((const uint8_t *)s, strlen(s), 2166136261u);
  }

  // The whole app's content, not just its script. An edit that only touches a
  // sprite would otherwise leave the recorded hash matching, and the new art
  // would never reach the watch — the same "reflash does nothing" trap the
  // per-script hash was added to close, one level down.
  //
  // Names are folded in as well as bytes, so renaming a file counts as a
  // change even when the pixels are identical.
  //
  // This runs over every seeded byte on every boot. FNV-1a is a few
  // milliseconds even over a few hundred KB, against flash that is already
  // being read — cheap next to the write it avoids.
  inline uint32_t entryHash(const SeededApps::Entry &e) {
    uint32_t h = hash32(e.lua);
    for (uint8_t i = 0; i < e.assetCount; i++) {
      const SeededApps::Asset &a = e.assets[i];
      h = hash32Bytes((const uint8_t *)a.name, strlen(a.name), h);
      h = hash32Bytes(a.data, a.len, h);
    }
    return h;
  }

  inline bool anyAppInstalled() {
    File dir = LittleFS.open("/apps");
    if (!dir || !dir.isDirectory()) return false;
    File e;
    while ((e = dir.openNextFile())) {
      bool isDir = e.isDirectory();
      e.close();
      if (isDir) { dir.close(); return true; }
    }
    dir.close();
    return false;
  }

  inline void seedApps() {
    LittleFS.mkdir("/apps");

    // WHY THIS REMEMBERS WHAT IT HAS SEEDED
    //
    // Seeding used to rewrite anything missing on every boot, which meant an
    // app the user uninstalled came back on the next power cycle. Uninstall
    // has to stick.
    //
    // So the content hash of each seeded script is recorded once written. A
    // hash that still matches means this exact script has already been
    // delivered: if the folder is gone, the user removed it deliberately and
    // it stays gone. A hash that differs means the firmware carries a NEW
    // version, which is delivered - so editing a .lua and reflashing still
    // works without erasing anything.
    Preferences seed;
    const bool haveState = seed.begin("seedstate", false);

    // A reformatted filesystem loses every app while NVS keeps its record,
    // which would leave the watch permanently empty. If nothing at all is
    // installed, treat it as a fresh device and re-seed from scratch.
    const bool fresh = !anyAppInstalled();
    if (fresh && haveState) seed.clear();

    uint8_t written = 0, kept = 0, skipped = 0;
    for (unsigned i = 0; i < SeededApps::COUNT; i++) {
      const SeededApps::Entry &e = SeededApps::ENTRIES[i];
#if !SEED_TEST_APPS
      // Already-installed test apps stay on the filesystem; this only stops
      // them being seeded again.
      if (e.test) { skipped++; continue; }
#endif
      uint32_t h = entryHash(e);
      if (haveState && seed.getUInt(e.id, 0) == h) { kept++; continue; }

      if (seedApp(e)) {
        written++;
        if (haveState) seed.putUInt(e.id, h);
      } else {
        Serial.printf("[fs] seeding \"%s\" FAILED\n", e.id);
      }
    }
    if (haveState) seed.end();

    Serial.printf("[fs] seeded %u app(s), %u already current%s%s\n",
                  written, kept,
                  skipped ? ", test apps off" : "",
                  fresh ? " (fresh filesystem)" : "");
  }

} // namespace Vfs
