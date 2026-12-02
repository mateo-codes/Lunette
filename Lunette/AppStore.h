#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Vfs.h"
#include "AppMenu.h"     // uninstall() clears the launcher's hide entry
#include "AppScript.h"
#include "Catalog.h"
#include "Alarms.h"      // uninstall() purges the app's alarms

// ---------------------------------------------------------------------------
// AppStore — installing and removing apps at runtime.
//
// This is the part the compile-per-user approach could never do. Installing is
// writing two files and registering an object; removing is deleting a folder
// and freeing a slot. No rebuild, no reflash, no reboot, no server needed once
// the bytes are on the device.
//
// The network half — a catalog, downloads, versions — sits on top of exactly
// these two functions later. install() deliberately takes the file contents
// rather than a URL so the transport can change without any of this moving.
//
// ORDER MATTERS IN BOTH DIRECTIONS
//   install: files first, then register. A registered app whose files failed
//            to write is a launcher row that opens an error screen.
//   remove:  unregister first, then delete. Deleting underneath a running VM
//            leaves it reading a file that is no longer there.
//
// Both roll back on failure rather than leaving half an app behind.
// ---------------------------------------------------------------------------
namespace AppStore {

  // The system alarm table, handed over by setup(). A pointer rather than a
  // parameter to uninstall() so its three callers do not all change. Null is
  // fine: uninstall just has no alarms to purge.
  inline Alarms *&alarmTable() { static Alarms *a = nullptr; return a; }

  enum class Result : uint8_t {
    Ok, BadId, Exists, NoSlot, WriteFailed, RegisterFailed, NotFound, NotRemovable
  };

  inline const char *resultText(Result r) {
    switch (r) {
      case Result::Ok:             return "ok";
      case Result::BadId:          return "bad id";
      case Result::Exists:         return "already installed";
      case Result::NoSlot:         return "no free slots";
      case Result::WriteFailed:    return "write failed";
      case Result::RegisterFailed: return "register failed";
      case Result::NotFound:       return "not installed";
      case Result::NotRemovable:   return "built in, cannot remove";
    }
    return "?";
  }

  // Same rule as App::id() and both generators. Checked here too because an
  // installed app never passes through either of them.
  inline bool validId(const char *id) {
    if (!id || !id[0]) return false;
    size_t n = strlen(id);
    if (n > 11) return false;
    for (size_t i = 0; i < n; i++) {
      char c = id[i];
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
  }

  // Wipes the app's NVS namespace. Uninstalling should not leave saved data
  // behind: it would be invisible, unreclaimable through any UI, and would be
  // silently inherited by anything later installed under the same id.
  inline void clearStorage(const char *id) {
    char ns[16];
    snprintf(ns, sizeof(ns), "app_%s", id);
    Preferences p;
    if (p.begin(ns, false)) {
      p.clear();
      p.end();
    }
  }

  // ---- sidecar assets ------------------------------------------------------
  //
  // Assets arrive as "<name>.new" (see Catalog::beginAsset) and are renamed
  // into place only after every one of them has verified. The suffix is what
  // makes an UPGRADE survivable: writing straight into a live app's assets/
  // would leave it holding half of two versions if the transfer died, and the
  // app would fail inside sprite.load with nothing pointing at the cause.

  // Delete leftover .new files. Runs before a download starts, so a previous
  // failed attempt cannot have one of its files adopted by this one.
  inline void sweepStaged(const char *dirPath) {
    for (uint8_t pass = 0; pass < STORE_MAX_ASSETS + 1; pass++) {
      File dir = LittleFS.open(dirPath);
      if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return; }

      char stale[64] = {0};
      File entry;
      while ((entry = dir.openNextFile())) {
        String nm(entry.name());
        entry.close();
        if (nm.endsWith(".new")) { strlcpy(stale, nm.c_str(), sizeof(stale)); break; }
      }
      dir.close();
      if (!stale[0]) return;

      char path[112];
      snprintf(path, sizeof(path), "%s/%s", dirPath, stale);
      LittleFS.remove(path);
    }
  }

  // Rename the staged files in, then delete anything the new version no longer
  // ships. Without the prune, shrinking an app strands orphans that occupy the
  // partition forever and are invisible from every UI — the same problem
  // Vfs::pruneAssets solves for seeded apps.
  inline void commitAssets(const char *id,
                           const char names[][16], uint8_t count) {
    char dirPath[40];
    snprintf(dirPath, sizeof(dirPath), "/apps/%s/assets", id);

    for (uint8_t i = 0; i < count; i++) {
      char from[112], to[64];
      snprintf(from, sizeof(from), "%s/%s.new", dirPath, names[i]);
      snprintf(to,   sizeof(to),   "%s/%s",     dirPath, names[i]);
      LittleFS.remove(to);                 // rename() will not overwrite
      if (!LittleFS.rename(from, to)) {
        Serial.printf("[store] could not commit asset %s\n", names[i]);
      }
    }

    // Prune, one per pass — deleting during an openNextFile() walk is not
    // something LittleFS's iterator promises to survive.
    for (uint8_t pass = 0; pass < 255; pass++) {
      File dir = LittleFS.open(dirPath);
      if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return; }

      char orphan[64] = {0};
      File entry;
      while ((entry = dir.openNextFile())) {
        String nm(entry.name());
        entry.close();
        bool keep = false;
        for (uint8_t i = 0; i < count && !keep; i++) {
          if (nm == names[i]) keep = true;
        }
        if (!keep) { strlcpy(orphan, nm.c_str(), sizeof(orphan)); break; }
      }
      dir.close();
      if (!orphan[0]) return;

      char path[112];
      snprintf(path, sizeof(path), "%s/%s", dirPath, orphan);
      LittleFS.remove(path);
      Serial.printf("[store] pruned stale asset %s\n", orphan);
    }
  }

  inline Result install(AppManager &apps, const char *id,
                        const char *json, const char *lua) {
    if (!validId(id))            return Result::BadId;
    if (!lua || !lua[0])         return Result::WriteFailed;
    if (apps.indexOf(id) >= 0)   return Result::Exists;

    ScriptApp *slot = ScriptApps::acquire();
    if (!slot) return Result::NoSlot;

    char dir[32], luaPath[48], jsonPath[48];
    snprintf(dir,      sizeof(dir),      "/apps/%s", id);
    snprintf(luaPath,  sizeof(luaPath),  "/apps/%s/main.lua", id);
    snprintf(jsonPath, sizeof(jsonPath), "/apps/%s/app.json", id);

    LittleFS.mkdir("/apps");
    LittleFS.mkdir(dir);

    if (!Vfs::writeAll(luaPath, lua) ||
        !Vfs::writeAll(jsonPath, json ? json : "{}")) {
      Vfs::removeDir(dir);
      slot->release();
      return Result::WriteFailed;
    }

    if (!slot->begin(id)) {
      Vfs::removeDir(dir);
      slot->release();
      return Result::WriteFailed;
    }

    if (apps.add(slot) < 0) {
      Vfs::removeDir(dir);
      slot->release();
      return Result::RegisterFailed;
    }

    Serial.printf("[store] installed \"%s\"\n", id);
    return Result::Ok;
  }

  inline Result uninstall(AppManager &apps, MenuApp &menu, const char *id) {
    int8_t idx = apps.indexOf(id);
    if (idx < 0) return Result::NotFound;

    App *app = apps.at(idx);
    if (!app || !app->removable()) return Result::NotRemovable;

    // Copy the id before anything frees it — `id` may well be pointing at the
    // very ScriptApp about to be released, in which case the string it refers
    // to is gone by the time the filesystem work starts. This bit us in
    // testing and costs nothing to avoid.
    char safeId[12];
    strlcpy(safeId, id, sizeof(safeId));

    // Unregister first: this calls onExit(), which closes the Lua state, so
    // nothing is reading the files by the time they are deleted.
    if (!apps.remove(idx)) return Result::NotRemovable;

    // The freed slot will be handed out again by add(); a stale hide entry
    // would silently apply to whatever lands there next.
    menu.unhide(idx);

    static_cast<ScriptApp *>(app)->release();

    char dir[32];
    snprintf(dir, sizeof(dir), "/apps/%s", safeId);
    Vfs::removeDir(dir);
    clearStorage(safeId);
    // Its alarms go too: an alarm that rings "from" an app that no longer
    // exists is one nobody can explain, and its events would be inherited by
    // anything later installed under the same id.
    if (Alarms *al = alarmTable()) al->removeAllFor(safeId);

    Serial.printf("[store] uninstalled \"%s\"\n", safeId);
    return Result::Ok;
  }

  // Version currently on the filesystem, "" if not installed. Read from disk
  // rather than kept in memory so it stays true across reboots without any
  // extra bookkeeping.
  inline String installedVersion(const char *id) {
    char path[48];
    snprintf(path, sizeof(path), "/apps/%s/app.json", id);
    String meta = Vfs::readAll(path);
    char v[16] = {0};
    if (meta.length()) Json::str(meta, "version", v, sizeof(v));
    return String(v);
  }

  // Everything the detail screen needs about an app already on the watch.
  // Mirrors Catalog::Entry's fields so both sides of the store can feed the
  // same render code. Same disk-read tradeoff as installedVersion() above:
  // called once when the detail screen opens, not per frame.
  struct InstalledInfo {
    char     version[16] = {0};
    char     author[16]  = {0};
    char     desc[40]    = {0};
    uint32_t size        = 0;   // main.lua alone
    uint32_t assetBytes  = 0;   // everything under assets/

    // What the app costs on the filesystem, which is what a size on screen
    // should mean.
    uint32_t total() const { return size + assetBytes; }
  };

  inline InstalledInfo installedInfo(const char *id) {
    InstalledInfo info;
    char jsonPath[48], luaPath[48];
    snprintf(jsonPath, sizeof(jsonPath), "/apps/%s/app.json", id);
    snprintf(luaPath,  sizeof(luaPath),  "/apps/%s/main.lua", id);

    String meta = Vfs::readAll(jsonPath);
    if (meta.length()) {
      Json::str(meta, "version",     info.version, sizeof(info.version));
      Json::str(meta, "author",      info.author,  sizeof(info.author));
      Json::str(meta, "description", info.desc,    sizeof(info.desc));
    }

    File f = LittleFS.open(luaPath, "r");
    if (f) { info.size = (uint32_t)f.size(); f.close(); }

    // Assets count toward what the app OCCUPIES. Reporting main.lua alone was
    // right when that was the whole app; with sidecar files it understates by
    // an order of magnitude — spriteload's script is 4KB against 55KB of
    // frames. The number on the detail screen is the one someone reads before
    // deciding whether to uninstall something to make room, so it has to mean
    // "space this app is using", not "size of one of its files".
    char assetsDir[40];
    snprintf(assetsDir, sizeof(assetsDir), "/apps/%s/assets", id);
    info.assetBytes = Vfs::dirBytes(assetsDir);
    return info;
  }

  // Replace an installed app in place.
  //
  // NOT uninstall-then-install: that would call clearStorage() and throw away
  // the user's saved data — high scores, settings, whatever the app kept. An
  // upgrade has to preserve it, which is the entire reason this exists as its
  // own path rather than a convenience wrapper.
  //
  // The new script is written to a temp name FIRST. If the download were
  // written straight over main.lua and the write failed halfway, the app would
  // be unrecoverable from the watch: half a script, and the store offering an
  // upgrade it had already applied. Writing then renaming means the old app
  // survives every failure up to the last instant.
  inline Result upgrade(AppManager &apps, MenuApp &menu, const char *id,
                        const char *json, const char *lua) {
    int8_t idx = apps.indexOf(id);
    if (idx < 0) return install(apps, id, json, lua);   // not installed yet

    App *app = apps.at(idx);
    if (!app || !app->removable()) return Result::NotRemovable;
    if (!lua || !lua[0]) return Result::WriteFailed;

    char safeId[12];
    strlcpy(safeId, id, sizeof(safeId));

    char tmpPath[52], luaPath[48], jsonPath[48];
    snprintf(tmpPath,  sizeof(tmpPath),  "/apps/%s/main.new",  safeId);
    snprintf(luaPath,  sizeof(luaPath),  "/apps/%s/main.lua",  safeId);
    snprintf(jsonPath, sizeof(jsonPath), "/apps/%s/app.json",  safeId);

    if (!Vfs::writeAll(tmpPath, lua)) {
      LittleFS.remove(tmpPath);
      return Result::WriteFailed;
    }

    // Unregister before swapping the file: remove() runs onExit(), which closes
    // the Lua state, so nothing is mid-execution against the old script.
    if (!apps.remove(idx)) { LittleFS.remove(tmpPath); return Result::NotRemovable; }
    menu.unhide(idx);
    static_cast<ScriptApp *>(app)->release();

    LittleFS.remove(luaPath);
    LittleFS.rename(tmpPath, luaPath);
    Vfs::writeAll(jsonPath, json ? json : "{}");

    ScriptApp *slot = ScriptApps::acquire();
    if (!slot) return Result::NoSlot;
    if (!slot->begin(safeId)) { slot->release(); return Result::WriteFailed; }
    if (apps.add(slot) < 0)   { slot->release(); return Result::RegisterFailed; }

    Serial.printf("[store] upgraded \"%s\"\n", safeId);
    return Result::Ok;
  }

  // ---- shared text helpers -------------------------------------------------
  //
  // Used by both halves of app management: StoreApp (what the catalog offers)
  // and InstalledApp (what is on the watch). They lived inside StoreApp while
  // it drew both lists; now that the installed side is its own screen, they
  // live here so the two cannot drift into saying the same size two ways.

  // One number, in whichever unit reads cleanly. Kept short because two of
  // these have to share a line with a version and an author on a 240px screen.
  //
  // KB above 10,000 bytes: five- and six-digit byte counts are hard to compare
  // at a glance on a 240px screen, and the extra precision buys nothing.
  inline void oneSize(char *out, size_t cap, uint32_t n) {
    if (n < 10000) {
      snprintf(out, cap, "%u bytes", (unsigned)n);
    } else if (n < 1024u * 1024u) {
      snprintf(out, cap, "%u.%u KB", (unsigned)(n / 1024),
               (unsigned)((n % 1024) * 10 / 1024));
    } else {
      // An app can reach 2MB of script plus 1MB of assets, and "3072.0 KB" is
      // both wider than the line and harder to read than "3.0 MB".
      snprintf(out, cap, "%u.%u MB", (unsigned)(n / (1024u * 1024u)),
               (unsigned)((n % (1024u * 1024u)) * 10 / (1024u * 1024u)));
    }
  }

  // "4440 bytes" or, when the app ships sidecar files, "59.7 KB (+55 KB art)".
  //
  // Both numbers, because they answer different questions. The total is what
  // the app costs on the filesystem — the one that matters when deciding what
  // to remove to make room. The breakdown says WHY it is large, which for a
  // sprite app is almost always the art rather than the code, and without it
  // "59.7 KB" for a 4KB script looks like a bug.
  inline void sizeText(char *out, size_t cap, uint32_t script, uint32_t assets) {
    if (!script && !assets) { snprintf(out, cap, "size unknown"); return; }

    char totalStr[16];
    oneSize(totalStr, sizeof(totalStr), script + assets);
    if (!assets) { snprintf(out, cap, "%s", totalStr); return; }

    char artStr[16];
    oneSize(artStr, sizeof(artStr), assets);
    snprintf(out, cap, "%s (+%s art)", totalStr, artStr);
  }

  // Splits `text` onto up to `maxLines` centered lines, breaking on spaces so
  // words never split mid-word. Good enough for the ~40-char descriptions
  // app.json and the catalog both cap themselves at — this is not a general
  // text layout engine, just enough wrapping for one field on one screen.
  inline void wrappedText(Arduino_GFX *g, const char *text, int16_t y, int16_t lineH,
                          uint8_t maxLines, int16_t maxWidth) {
    if (!text || !text[0]) return;
    String remaining(text);
    for (uint8_t line = 0; line < maxLines && remaining.length(); line++) {
      int16_t fit = 0;
      for (int16_t n = 1; n <= (int16_t)remaining.length(); n++) {
        if (UI::textWidth(remaining.substring(0, n).c_str()) > maxWidth) break;
        fit = n;
      }
      // Back off to the last space so a long word doesn't get sliced, unless
      // the whole remainder already fits or is a single unbroken word.
      if (fit < (int16_t)remaining.length()) {
        int16_t sp = remaining.substring(0, fit).lastIndexOf(' ');
        if (sp > 0) fit = sp;
      }
      String chunk = remaining.substring(0, fit);
      chunk.trim();
      UI::centerText(g, chunk.c_str(), y + line * lineH, 1);
      remaining = remaining.substring(fit);
      remaining.trim();
    }
  }

} // namespace AppStore

// ---------------------------------------------------------------------------
// StoreApp — the UI.
//
// One list: everything the catalog offers, each row badged get / installed /
// update. Apps with an update waiting come first, then everything else in
// catalog order — the row you most want should not be on page three.
//
// THE STORE ONLY ADDS. Seeing what is on the watch and removing it lives in
// Settings > Installed Apps (AppInstalled.h). The split follows the network:
// everything here needs Wi-Fi and the catalog, everything there works
// offline. It also leaves exactly one place that can delete an app, and it is
// not a screen you land on while browsing.
//
// The catalog is fetched when the store opens. It used to wait for the first
// swipe to the AVAILABLE tab, which made sense when an offline INSTALLED tab
// was the landing screen; now the catalog IS the store.
// ---------------------------------------------------------------------------
class StoreApp : public App {
public:
  const char *id()   const override { return "store"; }
  const char *name() const override { return "App Store"; }

  // Still needed without an uninstall path: AppStore::upgrade() frees and
  // re-takes the app's slot, and clears the launcher's hide entry on the way.
  void attachMenu(MenuApp *m)      { _menu = m; }
  void attachCatalog(Catalog *c)   { _catalog = c; }

  void onEnter() override {
    _screen    = Screen::List;
    _rows      = UI::list(LIST_TOP, ROW_H, ROW_GAP, LIST_BOTTOM);
    _selected  = -1;
    _toast[0]  = 0;
    _lastRev   = 0xFFFFFFFF;
    _lastState = _catalog ? _catalog->state() : Catalog::State::Idle;
    ensureCatalog();
    buildList();
    display->markDirty();
  }

  void update(uint32_t now) override {
    (void)now;

    // A finished download is picked up here rather than inside Catalog: the
    // catalog knows how to fetch bytes and nothing about registering apps.
    if (_catalog && _catalog->state() == Catalog::State::Downloaded) {
      applyDownload();
    }

    // A fetch that finishes while the store is open has to reach the list.
    // Rebuilt on the state CHANGE rather than on every revision: revisions
    // tick all the way through a download, and buildList() reads a file per
    // catalog entry.
    if (_catalog && _catalog->state() != _lastState) {
      _lastState = _catalog->state();
      if (_lastState == Catalog::State::Ready) buildList();
    }

    // Catalog bumps a revision whenever anything user-visible moves, which is
    // what drives repaints during a fetch or download without Catalog needing
    // to know a Display exists.
    if (_catalog && _catalog->revision() != _lastRev) {
      _lastRev = _catalog->revision();
      display->markDirty();
    }

    if (_toast[0] && (millis() - _toastMs) > 2400) {
      _toast[0] = 0;
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);

    if (_screen == Screen::Detail) { renderDetail(g); return; }

    renderList(g);

    if (_toast[0]) {
      UI::Rect box = UI::card(g, UI::content(SCREEN_H - 44, 22), Theme::SURFACE);
      g->setTextColor(Theme::TEXT);
      UI::textIn(g, box, _toast, 1);
    }
  }

  bool onEvent(const InputEvent &e) override {
    if (_screen == Screen::Detail) {
      // A download in flight still swallows input, same as the list.
      if (_catalog && _catalog->busy()) return e.type != EventType::SwipeUp;

      if (e.type == EventType::SwipeUp) { _screen = Screen::List; display->markDirty(); return true; }
      if (e.type != EventType::Tap) return true;

      // Width-guarded: the rect is zeroed when the app is already current and
      // no button is drawn, and hit()'s slop would still match near the origin.
      if (_installBtn.w > 0 && UI::hit(e.x, e.y, _installBtn, 6)) doDownload((uint8_t)_selected);
      return true;
    }

    // Busy states swallow everything except the way out, so a tap during a
    // download cannot queue a second one.
    if (_catalog && _catalog->busy()) {
      return e.type != EventType::SwipeUp;
    }

    // Sideways pages, same as the launcher and Settings. This used to switch
    // tabs; with one list there is nothing else for it to mean. Consumed even
    // at either end so it never falls through to a system action.
    if (e.type == EventType::SwipeLeft || e.type == EventType::SwipeRight) {
      pageBy(e.type == EventType::SwipeRight ? 1 : -1);
      return true;
    }

    // Hold to re-fetch. A refresh button would cost a row on a screen that
    // needs them for apps.
    if (e.type == EventType::LongPress) {
      if (_catalog) { _catalog->refresh(); toast("refreshing..."); }
      return true;
    }

    if (e.type != EventType::Tap) return false;   // swipe-up leaves

    // Guarded on the page count, not just on the rects: listPager zeroes them
    // at one page, and UI::hit's slop would still match a tap in the top-left
    // corner against a zeroed rect.
    if (_rows.pages() > 1) {
      if (UI::hit(e.x, e.y, _pager.prev, 6)) { pageBy(-1); return true; }
      if (UI::hit(e.x, e.y, _pager.next, 6)) { pageBy(1);  return true; }
    }

    int32_t row = _rows.indexAt(e.y);
    if (row < 0) return true;

    _selected = _list[row];
    _screen = Screen::Detail;
    display->markDirty();
    return true;
  }

private:
  enum class Screen : uint8_t { List, Detail };

  static const uint8_t BADGE_GET = 0, BADGE_HAVE = 1, BADGE_UPDATE = 2;

  // Rows run from under the header down to LIST_BOTTOM, which is where the
  // pager strip begins — five of them fit at ROW_H. The pager sits in a tight
  // strip above the hint line; when a toast shows instead it uses that same
  // strip (see renderPager), so nothing overlaps.
  //
  // LIST_TOP stays at 50 although the tab row that used to sit at 32..44 is
  // gone: the "n updates" note shares the header line, and moving the list up
  // would not buy a sixth row at this pitch anyway.
  //
  // The rows-per-page count is UI::List's to derive: a ROW_H that stopped
  // dividing evenly used to mean silently painting a sixth row over the pager.
  static const int16_t LIST_TOP    = 50;
  static const int16_t ROW_H       = 34;
  static const int16_t ROW_GAP     = 6;
  static const int16_t LIST_BOTTOM = 220;
  static const int16_t PAGER_Y     = LIST_BOTTOM + 4;
  static const int16_t ARROW_H     = 20;

  static const int16_t BTN_TOP     = 158;

  // ---- list --------------------------------------------------------------

  // Updates first, then everything else, each group in catalog order. Two
  // passes rather than a sort: a stable sort on one boolean is exactly this,
  // and it cannot reorder the catalog's own ordering within a group.
  void buildList() {
    _listCount = 0;
    _updates   = 0;
    if (_catalog) {
      const uint8_t n = _catalog->count();

      // Resolved HERE, not in render(). installedVersion() opens and reads a
      // file; doing it per row per frame would mean flash reads at frame rate
      // for a list that only changes when something is installed.
      uint8_t badge[Catalog::MAX_ENTRIES];
      for (uint8_t i = 0; i < n && i < Catalog::MAX_ENTRIES; i++) {
        const Catalog::Entry &e = _catalog->at(i);
        String have = AppStore::installedVersion(e.id);
        badge[i] = !have.length()      ? BADGE_GET
                 : (have == e.version) ? BADGE_HAVE
                                       : BADGE_UPDATE;
        if (badge[i] == BADGE_UPDATE) _updates++;
      }

      for (uint8_t pass = 0; pass < 2; pass++) {
        const bool wantUpdates = (pass == 0);
        for (uint8_t i = 0; i < n && i < Catalog::MAX_ENTRIES; i++) {
          if ((badge[i] == BADGE_UPDATE) != wantUpdates) continue;
          if (_listCount >= AppManager::MAX_APPS) break;
          _badge[_listCount] = badge[i];
          _list[_listCount++] = (int8_t)i;
        }
      }
    }
    // Also clamps the page, so a list that shrank on refresh cannot leave the
    // view on an empty page past the end.
    _rows.setCount(_listCount);
  }

  // Clamped page step, shared by both arrow buttons and the sideways swipe.
  void pageBy(int16_t delta) {
    if (_rows.pageBy(delta)) display->markDirty();
  }

  void ensureCatalog() {
    if (!_catalog) return;
    if (_catalog->count() == 0 && !_catalog->busy()) _catalog->refresh();
  }

  // ---- actions -----------------------------------------------------------

  void doDownload(uint8_t catalogIndex) {
    if (!_catalog) return;

    // The assets folder has to exist before the first byte arrives, because
    // Catalog writes each file as it streams rather than buffering the set.
    // Created here, not in Catalog, because where an app lives on the
    // filesystem is this file's business.
    const Catalog::Entry &e = _catalog->at(catalogIndex);
    char assetsDir[40] = {0};
    if (e.assetCount) {
      snprintf(assetsDir, sizeof(assetsDir), "/apps/%s/assets", e.id);
      char appDir[32];
      snprintf(appDir, sizeof(appDir), "/apps/%s", e.id);
      LittleFS.mkdir("/apps");
      LittleFS.mkdir(appDir);
      LittleFS.mkdir(assetsDir);
      // Any .new left by an earlier failed attempt would otherwise be adopted
      // by AppStore::commitAssets and installed as if it were current.
      AppStore::sweepStaged(assetsDir);
    }

    _catalog->download(catalogIndex, e.assetCount ? assetsDir : nullptr);
    // Back to the list: that's the screen with the download progress UI.
    _screen = Screen::List;
    display->markDirty();
  }

  void applyDownload() {
    // Copy everything needed before release() invalidates the buffer.
    const Catalog::Entry &e = _catalog->downloaded();
    char id[12];
    strlcpy(id, e.id, sizeof(id));
    int8_t ci = _catalog->indexOf(id);
    String json = _catalog->appJsonFor(ci >= 0 ? (uint8_t)ci : 0);

    // Snapshot the asset names before release(): commitAssets needs to know
    // which files belong to this version so it can prune the ones the previous
    // version shipped and this one dropped.
    char assetNames[STORE_MAX_ASSETS][16];
    uint8_t assetCount = e.assetCount;
    for (uint8_t i = 0; i < assetCount; i++) {
      strlcpy(assetNames[i], e.assets[i].name, sizeof(assetNames[i]));
    }

    bool isUpgrade = (manager->indexOf(id) >= 0);
    AppStore::Result r = isUpgrade
      ? AppStore::upgrade(*manager, *_menu, id, json.c_str(), _catalog->script())
      : AppStore::install(*manager, id, json.c_str(), _catalog->script());

    // Only once the app itself is in place. The staged .new files have all
    // verified by now — Catalog refuses to reach Downloaded otherwise — so
    // this is a rename, not a decision.
    if (r == AppStore::Result::Ok && assetCount) {
      AppStore::commitAssets(id, assetNames, assetCount);
    }

    _catalog->release();

    if (r == AppStore::Result::Ok) toast(String(isUpgrade ? "updated " : "installed ") + id);
    else                           toast(AppStore::resultText(r));

    // Back to the list rather than staying on Detail: the toast that reports
    // the result only renders on the list screen, and the app the user was
    // looking at may have just changed state (installed, upgraded, or — on
    // a WriteFailed/NoSlot failure — still exactly as it was).
    _screen = Screen::List;
    _selected = -1;
    buildList();
    display->markDirty();
  }

  // ---- drawing -----------------------------------------------------------

  void renderList(Arduino_GFX *g) {
    UI::header(g, "APP STORE");

    // Answers "is anything waiting?" before the list has even been read.
    // The rows say which; this says how many, including ones on later pages.
    if (_updates) {
      char n[16];
      snprintf(n, sizeof(n), "%u update%s", (unsigned)_updates, _updates == 1 ? "" : "s");
      g->setTextColor(Theme::GOOD);
      UI::rightText(g, SCREEN_W - Theme::PAD, Theme::PAD, n, 1);
    }

    if (!_catalog) {
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "no catalog", LIST_TOP + 26, 1);
      return;
    }

    switch (_catalog->state()) {
      case Catalog::State::Fetching:
        g->setTextColor(Theme::ACCENT);
        UI::centerText(g, "loading catalog...", LIST_TOP + 40, 1);
        return;

      case Catalog::State::Downloading: {
        g->setTextColor(Theme::TEXT);
        UI::centerText(g, "downloading", LIST_TOP + 30, 2);
        UI::progressBar(g, UI::content(LIST_TOP + 60, 14),
                        _catalog->percent() / 100.0f, Theme::ACCENT, Theme::SURFACE, true);
        char pct[8];
        snprintf(pct, sizeof(pct), "%u%%", (unsigned)_catalog->percent());
        g->setTextColor(Theme::ACCENT);
        UI::centerText(g, pct, LIST_TOP + 84, 1);
        return;
      }

      case Catalog::State::Failed:
        g->setTextColor(Theme::WARN);
        UI::centerText(g, "catalog error", LIST_TOP + 24, 1);
        g->setTextColor(Theme::TEXT);
        UI::centerText(g, _catalog->error(), LIST_TOP + 44, 1);
        g->setTextColor(Theme::TEXT_DIM);
        UI::centerText(g, "hold to retry", LIST_TOP + 66, 1);
        UI::hint(g, "swipe up to go back");
        return;

      default: break;
    }

    if (_listCount == 0) {
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "hold to load the catalog", LIST_TOP + 30, 1);
      UI::hint(g, "swipe up to go back");
      return;
    }

    for (uint16_t i = _rows.first(); i < _rows.end(); i++) {
      const Catalog::Entry &e = _catalog->at((uint8_t)_list[i]);

      // Two lines in one row, so these keep their explicit offsets rather than
      // centering: UI::textIn centers a SINGLE line, and stacking two inside a
      // 28px card is intra-row layout, which UI::List deliberately does not
      // own — it hands out the row and stops there. The offsets are relative
      // to the row now, so they no longer restate where the row itself is.
      UI::Rect row = UI::card(g, _rows.rectFor(i));
      g->setTextSize(1);
      g->setTextColor(Theme::TEXT);
      g->setCursor(row.x + 10, row.y + 6);
      g->print(e.name);

      g->setTextColor(Theme::TEXT_DIM);
      g->setCursor(row.x + 10, row.y + 17);
      g->print(e.version);

      // The badge is the whole point of this list: it answers "do I already
      // have this, and is mine current" without opening anything. Computed in
      // buildList(), because resolving it needs a file read.
      const char *badge; uint16_t colour;
      switch (_badge[i]) {
        case BADGE_HAVE:   badge = "installed"; colour = Theme::TEXT_DIM; break;
        case BADGE_UPDATE: badge = "update";    colour = Theme::GOOD;     break;
        default:           badge = "get";       colour = Theme::ACCENT;   break;
      }
      g->setTextColor(colour);
      UI::rightText(g, SCREEN_W - Theme::PAD - 10, row.y + 12, badge, 1);
    }

    renderPager(g);
    UI::hint(g, "hold to refresh");
  }

  // UI::listPager draws nothing at one page. The extra condition here is the
  // toast: its card sits in this same strip at the bottom of the screen, and
  // the two are never needed at once — so while one is showing the pager is
  // not drawn AND its arrows are not tappable, which is why the rects are
  // cleared rather than left from the last frame.
  void renderPager(Arduino_GFX *g) {
    _pager = _toast[0] ? UI::Pager{}
                       : UI::listPager(g, _rows, PAGER_Y, ARROW_H);
  }

  void renderDetail(Arduino_GFX *g) {
    _installBtn = UI::Rect{0, 0, 0, 0};

    UI::header(g, "APP STORE");

    if (!_catalog || _selected < 0) { UI::centerText(g, "?", SCREEN_H / 2, 1); return; }
    const Catalog::Entry &e = _catalog->at((uint8_t)_selected);

    const int16_t maxTextW = (int16_t)(UI::contentW() - 10);

    g->setTextColor(Theme::TEXT);
    UI::centerText(g, e.name, 62, 2);

    g->setTextColor(Theme::TEXT_DIM);
    AppStore::wrappedText(g, e.desc, 90, 14, 2, maxTextW);

    char sizeLabel[32];
    AppStore::sizeText(sizeLabel, sizeof(sizeLabel), e.size, e.assetBytes());
    char meta[56];
    snprintf(meta, sizeof(meta), "v%s  %s  by %s",
             e.version[0] ? e.version : "?", sizeLabel, e.author[0] ? e.author : "?");
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, meta, 122, 1);

    // "notify" is the one grant said out loud before install: it hands the
    // app every notification the phone shows, message text included. The
    // others read the watch; this one reads the user's private messages.
    if (strstr(e.needs, "\"notify\"")) {
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "Reads ALL your phone's", 134, 1);
      UI::centerText(g, "notifications & messages", 145, 1);
    }

    String have = AppStore::installedVersion(e.id);
    bool isUpdate = have.length() && have != String(e.version);
    bool isHave   = have.length() && !isUpdate;

    if (isHave) {
      // No Uninstall here, by design — see the note at the top of the class.
      // Saying where it went is cheaper than someone hunting for it.
      g->setTextColor(Theme::TEXT_DIM);
      UI::centerText(g, "installed", 164, 1);
      UI::centerText(g, "manage in Settings", 180, 1);
    } else {
      _installBtn = UI::button(g, UI::content(BTN_TOP, 40),
                               isUpdate ? "Update" : "Install", true);
    }

    UI::hint(g, "swipe up to go back");
  }

  void toast(const String &s) {
    strlcpy(_toast, s.c_str(), sizeof(_toast));
    _toastMs = millis();
  }

  MenuApp *_menu    = nullptr;
  Catalog *_catalog = nullptr;

  Screen   _screen = Screen::List;
  // Rows are CATALOG entries but the arrays are sized by the app-slot ceiling.
  // Harmless while the two ceilings are equal; if the catalog's ever passes
  // this one, buildList() would drop rows without a word.
  static_assert(Catalog::MAX_ENTRIES <= AppManager::MAX_APPS,
                "store list arrays are sized by MAX_APPS");
  int8_t   _list[AppManager::MAX_APPS];
  uint8_t  _badge[AppManager::MAX_APPS] = {0};
  uint8_t  _listCount = 0;
  uint8_t  _updates = 0;
  int8_t   _selected = -1;
  uint32_t _lastRev = 0xFFFFFFFF;
  Catalog::State _lastState = Catalog::State::Idle;

  // Row geometry and the page index. Assigned in onEnter() rather than
  // initialised here because UI::list() reads Theme::PAD and contentW().
  UI::List  _rows;
  UI::Pager _pager;

  UI::Rect _installBtn{0, 0, 0, 0};

  char     _toast[32] = {0};
  uint32_t _toastMs = 0;
};
