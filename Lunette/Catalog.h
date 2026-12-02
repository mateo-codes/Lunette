#pragma once
#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>
#include <LittleFS.h>
#include <new>            // placement new, for constructing entries in PSRAM
#include "Config.h"
#include "Json.h"
#include "Net.h"
#include "Certs.h"
#include "Verify.h"

// ---------------------------------------------------------------------------
// Catalog — the list of installable apps, and downloading one.
//
// Same contract as Ota.h and Net.h: begin() records intent, update() is pumped
// from the main loop and never holds it. The catalog fetch is one small
// blocking GET (a few KB, user-initiated, the trade Ams.h makes for discovery);
// the script download is sliced across frames so the UI keeps drawing.
//
// WHY THIS IS A SEPARATE FILE FROM Ota.h
// They look alike and do different jobs. Ota replaces the FIRMWARE — one
// image, verified by MD5, requiring a reboot and protected by a rollback
// breadcrumb because getting it wrong bricks the watch. This replaces an APP —
// a text file, installed instantly, and the worst case is a script that fails
// inside its sandbox. Merging them would drag the firmware's ceremony onto
// something that does not need it, and imply a safety story for apps that the
// VM already provides more cheaply.
//
// SCRIPTS ARE VERIFIED, same as firmware.
// This file used to carry no integrity check at all, on the reasoning that a
// truncated Lua file fails to parse and shows a contained, reversible error —
// unlike a truncated firmware image. True, and it missed the point: the risk
// was never corruption, it was a script nobody vouched for. A malicious script
// parses perfectly.
//
// So every download is now checked against a SHA-256 and an ECDSA signature
// carried in the catalog, against the same key that signs firmware (Verify.h).
// The sandbox still bounds what a script can do — but "contained" is a much
// better story when combined with "and only code we signed runs at all",
// especially once the catalog accepts submissions from strangers.
//
// An unsigned entry is REFUSED, not waved through. A catalog that has simply
// not been re-signed is a publishing mistake, and treating it as permission
// would mean an attacker could strip the signature to disable the check.
// ---------------------------------------------------------------------------
class Catalog {
public:
  enum class State : uint8_t {
    Idle, Fetching, Ready, Downloading, Downloaded, Failed
  };

  // A CEILING, not a storage size. The entry array is allocated in parse() at
  // the length of the catalog that was actually fetched (see reserveEntries),
  // so a three-app catalog costs three entries rather than this many.
  //
  // 127 because a catalog index is cached as int8_t — indexOf() here, _list
  // and _selected in AppStore.h — which is the same wall AppManager::MAX_APPS
  // sits at. Entries past it are dropped when the catalog is parsed, not
  // paged, and tools/generate_catalog.py refuses to publish a catalog that
  // long so that the drop can never be the first anyone hears of it.
  static const uint8_t MAX_ENTRIES = 127;
  static_assert(MAX_ENTRIES <= 127, "catalog indices are cached as int8_t");

  // One sidecar file an app ships alongside its script, read on the watch by
  // sprite.load(). CHECKSUMMED BUT NOT SIGNED, deliberately — see the note at
  // the top of this file.
  struct AssetMeta {
    char     name[16]   = {0};   // flat filename, ASSET_NAME_MAX + NUL
    uint32_t size       = 0;
    char     sha256[65] = {0};
  };

  struct Entry {
    char     id[12]      = {0};
    char     name[20]    = {0};
    char     version[12] = {0};
    char     author[16]  = {0};
    char     desc[40]    = {0};
    char     needs[40]   = {0};   // raw JSON array text, copied through verbatim
    char     url[160]    = {0};
    uint32_t size        = 0;
    char     sha256[65]  = {0};   // 64 hex + NUL
    char     sig[161]    = {0};   // DER ECDSA-P256 as hex, 144 max

    AssetMeta assets[STORE_MAX_ASSETS];
    uint8_t   assetCount = 0;

    uint32_t assetBytes() const {
      uint32_t t = 0;
      for (uint8_t i = 0; i < assetCount; i++) t += assets[i].size;
      return t;
    }
  };

  // WHY THE ENTRY ARRAY IS ALLOCATED RATHER THAN DECLARED
  //
  // `Catalog catalog;` is a global in Lunette.ino, and a global lands in .bss —
  // which on this part is INTERNAL SRAM, the ~240KB WiFi and BLE compete for.
  // Nobody chose that; it is just what a plain array member does.
  //
  // The entry array is the single largest thing in the class, and the inline
  // asset list is most of each entry. PSRAM (8MB, where the framebuffer and
  // the whole Lua heap already live) keeps it out of the scarce pool and makes
  // the asset list's size stop mattering.
  //
  // Reads are cached and this is a few hundred bytes per repaint against a
  // 134KB framebuffer flush, so the speed difference is not measurable here.
  //
  // SIZED TO THE CATALOG, in parse() — see reserveEntries(). It used to be a
  // fixed 16-entry block taken here in begin() and held for good, which made
  // the block's length the limit on how many apps the store could list, and
  // spent the full block on a catalog of three.
  //
  // Nothing PSRAM-backed is taken in the constructor: a global's constructor
  // runs before setup(), and therefore before PSRAM is up.
  bool begin(Net *net) {
    _net = net;

    // The asset transfer buffer, allocated once rather than declared on the
    // stack in stepAsset(). That function runs from loop(), underneath
    // mbedTLS's record processing, on the 8KB loopTask stack — putting
    // STORE_CHUNK_BYTES there is exactly the kind of quiet overflow that
    // presents as an unrelated crash. Not a member either, since Catalog
    // itself is still a .bss global and 2KB there is 2KB off the radios.
    if (!_chunk) {
      _chunk = (uint8_t *)heap_caps_malloc(STORE_CHUNK_BYTES, MALLOC_CAP_SPIRAM);
      if (!_chunk) {
        Serial.println("[store] FATAL: no PSRAM for the transfer buffer");
        return false;
      }
    }
    return true;
  }

  void update(uint32_t now) {
    switch (_state) {
      case State::Fetching:
        // Deferred a beat so the "Loading..." frame reaches the panel before
        // the blocking GET starts, same as Ota's check.
        if (_pending && now - _stateSince >= 40) { _pending = false; fetchNow(); }
        break;

      case State::Downloading:
        if (_pending && now - _stateSince >= 40) {
          _pending = false;
          _inAssets ? beginAsset(now) : beginDownload(now);
        } else if (!_pending) {
          _inAssets ? stepAsset(now) : stepDownload(now);
        }
        break;

      default: break;
    }
  }

  // ---- browsing ----------------------------------------------------------

  void refresh() {
    if (busy()) return;
    if (!_net || !_net->connected()) { fail("No WiFi connection"); return; }
    // Certificate validation needs a real clock, and the system clock is set
    // only by SNTP — see the long note in Ota.h::clockReady().
    if (!_net->ntpSynced()) { fail("Clock not set - wait for sync"); return; }
    _error[0] = 0;
    _count = 0;
    setState(State::Fetching);
    _pending = true;
  }

  uint8_t count() const { return _entries ? _count : 0; }

  // Returns a static empty entry when PSRAM was unavailable, so a failed
  // allocation degrades to "the store is empty" rather than dereferencing null
  // somewhere deep in a render pass.
  const Entry &at(uint8_t i) const {
    static const Entry none;
    if (!_entries || !_count) return none;
    return _entries[i < _count ? i : 0];
  }

  int8_t indexOf(const char *id) const {
    if (!_entries) return -1;
    for (uint8_t i = 0; i < _count; i++) {
      if (strcmp(_entries[i].id, id) == 0) return (int8_t)i;
    }
    return -1;
  }

  // ---- downloading -------------------------------------------------------

  // `assetsDir` is where sidecar files are written, or nullptr for an app with
  // none. Passed in rather than derived here: this class knows about sockets
  // and buffers, and AppStore owns where an app lives on the filesystem. It
  // stays true even when the layout changes.
  void download(uint8_t index, const char *assetsDir = nullptr) {
    if (busy() || index >= _count || !_entries) return;
    if (!_net || !_net->connected()) { fail("No WiFi connection"); return; }
    if (!_net->ntpSynced()) { fail("Clock not set - wait for sync"); return; }

    const Entry &e = _entries[index];

    // Checked before a single byte moves. Filling LittleFS mid-install leaves
    // a half-written app AND no room to uninstall it, which is the one failure
    // here that needs a cable to recover from.
    const uint32_t need = e.size + e.assetBytes() + STORE_FREE_MARGIN;
    const uint32_t have = (uint32_t)(LittleFS.totalBytes() - LittleFS.usedBytes());
    if (need > have) {
      snprintf(_error, sizeof(_error), "Needs %uKB, %uKB free",
               (unsigned)(need / 1024), (unsigned)(have / 1024));
      setState(State::Failed);
      Serial.printf("[store] %s: %s\n", e.id, _error);
      return;
    }

    freeBuffer();
    _target     = index;
    _received   = 0;
    _assetIndex = 0;
    _assetDone  = 0;
    _error[0]   = 0;
    strlcpy(_assetsDir, assetsDir ? assetsDir : "", sizeof(_assetsDir));
    setState(State::Downloading);
    _pending = true;
  }

  // Valid only in State::Downloaded. NUL-terminated so it can go straight to
  // AppStore::install() as a C string.
  const char *script() const     { return _buf ? _buf : ""; }
  uint32_t    scriptSize() const { return _received; }
  const Entry &downloaded() const { return at(_target); }

  // Rebuilds the manifest that lands next to the script on the filesystem.
  // Written from the catalog rather than downloaded separately: one fetch
  // instead of two, and the two can never disagree about a version.
  String appJsonFor(uint8_t i) const {
    const Entry &e = at(i);
    String needs = e.needs[0] ? String(e.needs) : String("[]");
    return String("{\n  \"id\": \"") + e.id +
           "\",\n  \"name\": \"" + e.name +
           "\",\n  \"version\": \"" + e.version +
           "\",\n  \"author\": \"" + e.author +
           "\",\n  \"description\": \"" + e.desc +
           "\",\n  \"needs\": " + needs + "\n}\n";
  }

  void release() {
    freeBuffer();
    if (_state == State::Downloaded || _state == State::Failed) setState(State::Ready);
  }

  void cancel() {
    if (_state == State::Downloading) {
      closeHttp();
      freeBuffer();
      if (_out) _out.close();
      _hash.end();
      _inAssets = false;
    }
    _error[0] = 0;
    setState(_count ? State::Ready : State::Idle);
  }

  // ---- state -------------------------------------------------------------

  State       state() const { return _state; }
  bool        busy()  const { return _state == State::Fetching || _state == State::Downloading; }
  const char *error() const { return _error; }
  // Across the WHOLE bundle, not the current file. A per-file percentage on a
  // multi-file download reads as a progress bar that keeps restarting.
  uint8_t percent() const {
    if (!_entries || _target >= _count) return 0;
    const Entry &e = _entries[_target];
    uint32_t total = e.size + e.assetBytes();
    if (!total) return 0;
    uint32_t done = _inAssets ? (e.size + _assetDone + _received) : _received;
    uint32_t p = (uint64_t)done * 100 / total;
    return (uint8_t)(p > 100 ? 100 : p);
  }

  // For a "file 2 of 6" line while assets stream.
  uint8_t assetIndex() const { return _inAssets ? (uint8_t)(_assetIndex + 1) : 0; }
  uint8_t assetTotal() const {
    return (_entries && _target < _count) ? _entries[_target].assetCount : 0;
  }
  uint32_t revision() const { return _revision; }

private:
  void fetchNow() {
    _client.setCACert(Certs::OTA_ROOT_CA);   // same host as OTA, so same root
    _client.setTimeout(8000);

    HTTPClient http;
    http.setTimeout(8000);
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    if (!http.begin(_client, STORE_CATALOG_URL)) { fail("Bad catalog URL"); return; }

    int code = http.GET();
    if (code != HTTP_CODE_OK) {
      snprintf(_error, sizeof(_error), "Catalog HTTP %d", code);
      http.end();
      setState(State::Failed);
      return;
    }

    String body = http.getString();
    http.end();
    parse(body);
  }

  // Everything between "assets": and its closing ']', removed.
  //
  // THIS IS NOT TIDINESS, IT IS CORRECTNESS. Json::str finds the FIRST match
  // for a key and stops. An asset object carries its own "name", "size" and
  // "sha256", so a lookup run over the whole entry can return an ASSET's
  // digest as the SCRIPT's — a perfectly-shaped 64-hex-character answer that
  // is simply the wrong file. The download then fails with "Content does not
  // match hash" pointing at nothing useful.
  //
  // Emitting "assets" last in the generator happens to avoid this today, which
  // is exactly why it is not good enough: correctness would rest on key order
  // in a Python dict, and the first reorder would break it silently. Removing
  // the array makes the flat lookups order-independent.
  //
  // Json.h's own header warns about this: "the failure mode of a half-parser
  // on nested input is a value that looks plausible and is wrong."
  static String withoutAssets(const String &entry) {
    int k = entry.indexOf("\"assets\"");
    if (k < 0) return entry;
    int open = entry.indexOf('[', k);
    if (open < 0) return entry;

    int depth = 0;
    for (int i = open; i < (int)entry.length(); i++) {
      char c = entry[i];
      if (c == '[') depth++;
      else if (c == ']') {
        if (--depth == 0) return entry.substring(0, k) + entry.substring(i + 1);
      }
    }
    return entry;   // unbalanced: leave it alone, the lookups will fail loudly
  }

  // Makes _entries exactly `n` long.
  //
  // SAFE TO FREE HERE because of who can be holding the old block: nobody.
  // This is reached only from parse(), which runs only in State::Fetching, and
  // refresh() refuses to enter that state while a download is in flight — so
  // no download is reading its Entry. AppStore keeps catalog INDICES across a
  // refresh, never an Entry pointer or reference, and at() clamps a stale one.
  //
  // A refresh that finds the same number of apps reuses the block. That is the
  // common case, and it keeps a refresh from churning PSRAM for nothing.
  bool reserveEntries(uint8_t n) {
    if (n != _capacity) {
      if (_entries) { free(_entries); _entries = nullptr; }
      _capacity = 0;
      if (n) {
        _entries = (Entry *)heap_caps_malloc(sizeof(Entry) * n, MALLOC_CAP_SPIRAM);
        if (!_entries) return false;
        _capacity = n;
        Serial.printf("[store] catalog: %u B in PSRAM (%u entries, %u B each)\n",
                      (unsigned)(sizeof(Entry) * n), (unsigned)n,
                      (unsigned)sizeof(Entry));
      }
    }
    // Placement-new so the default member initialisers above actually run —
    // heap_caps_malloc returns raw bytes, not constructed objects.
    for (uint8_t i = 0; i < _capacity; i++) new (&_entries[i]) Entry();
    return true;
  }

  void parse(const String &body) {
    _count = 0;

    // Counted first, so the array can be exactly as long as the catalog. That
    // is a second walk over the text, once per refresh.
    uint8_t want = Json::arrayCount(body, "apps");
    if (want > MAX_ENTRIES) {
      Serial.printf("[store] catalog lists %u+ apps, keeping the first %u\n",
                    (unsigned)want, (unsigned)MAX_ENTRIES);
      want = MAX_ENTRIES;
    }
    if (!reserveEntries(want)) { fail("No PSRAM for catalog"); return; }

    int cursor = 0;
    String entry;

    while (_count < _capacity && Json::arrayNext(body, "apps", cursor, entry)) {
      Entry e;
      // Flat lookups run on the entry with the asset array taken out; the
      // asset array is walked from the ORIGINAL below.
      const String flat = withoutAssets(entry);

      if (!Json::str(flat, "id", e.id, sizeof(e.id)) ||
          !Json::str(flat, "url", e.url, sizeof(e.url))) {
        continue;                    // an entry without these is unusable
      }
      if (!Json::str(flat, "name", e.name, sizeof(e.name))) {
        strlcpy(e.name, e.id, sizeof(e.name));
      }
      Json::str(flat, "version", e.version, sizeof(e.version));
      Json::str(flat, "author",  e.author,  sizeof(e.author));
      Json::str(flat, "description", e.desc, sizeof(e.desc));
      Json::num(flat, "size", e.size);
      Json::str(flat, "sha256", e.sha256, sizeof(e.sha256));
      Json::str(flat, "sig",    e.sig,    sizeof(e.sig));

      // ---- assets ----------------------------------------------------------
      // Walked from `entry`, not `flat`, for the obvious reason.
      //
      // Any problem here rejects the WHOLE APP rather than dropping one asset.
      // An app installed with a frame missing does not fail at install; it
      // fails later inside sprite.load, in someone's render loop, with nothing
      // connecting it back to a truncated catalog entry.
      int aCursor = 0;
      String asset;
      bool badAssets = false;

      while (Json::arrayNext(entry, "assets", aCursor, asset)) {
        if (e.assetCount >= STORE_MAX_ASSETS) {
          Serial.printf("[store] %s: over %u assets, skipping\n",
                        e.id, (unsigned)STORE_MAX_ASSETS);
          badAssets = true;
          break;
        }
        AssetMeta &a = e.assets[e.assetCount];
        if (!Json::str(asset, "name",   a.name,   sizeof(a.name)) ||
            !Json::str(asset, "sha256", a.sha256, sizeof(a.sha256)) ||
            !Json::num(asset, "size",   a.size)) {
          Serial.printf("[store] %s: malformed asset entry, skipping\n", e.id);
          badAssets = true;
          break;
        }
        if (a.size == 0 || a.size > ASSET_MAX_BYTES) {
          Serial.printf("[store] %s: asset %s is %u B, skipping\n",
                        e.id, a.name, (unsigned)a.size);
          badAssets = true;
          break;
        }
        e.assetCount++;
      }
      if (badAssets) continue;

      if (e.assetBytes() > APP_ASSETS_MAX_BYTES) {
        Serial.printf("[store] %s: assets total %u B, over budget, skipping\n",
                      e.id, (unsigned)e.assetBytes());
        continue;
      }

      // "needs" is an array, so it is copied as raw text straight into the
      // app.json written on install — the device never has to interpret it,
      // and ScriptApp reads it back with the same helper either way.
      int nk = entry.indexOf("\"needs\"");
      if (nk >= 0) {
        int o = entry.indexOf('[', nk), c = entry.indexOf(']', o);
        if (o >= 0 && c > o && (c - o) < (int)sizeof(e.needs) - 1) {
          strlcpy(e.needs, entry.substring(o, c + 1).c_str(), sizeof(e.needs));
        }
      }

      if (e.size > STORE_MAX_SCRIPT) continue;   // refuse before downloading

      _entries[_count++] = e;
    }

    Serial.printf("[store] catalog: %u app(s)\n", _count);
    setState(_count ? State::Ready : State::Failed);
    if (!_count) strlcpy(_error, "Catalog is empty", sizeof(_error));
  }

  void beginDownload(uint32_t now) {
    const Entry &e = _entries[_target];

    _client.setCACert(Certs::OTA_ROOT_CA);
    _client.setTimeout(10000);
    _http.setTimeout(10000);
    _http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    if (!_http.begin(_client, e.url)) { fail("Bad app URL"); return; }

    int code = _http.GET();
    if (code != HTTP_CODE_OK) {
      snprintf(_error, sizeof(_error), "Download HTTP %d", code);
      closeHttp();
      setState(State::Failed);
      return;
    }

    // Content-Length is advisory; the cap is not. A server that reports a
    // small size and then streams forever is stopped by _cap in stepDownload.
    int len = _http.getSize();
    _cap = (len > 0 && (uint32_t)len < STORE_MAX_SCRIPT) ? (uint32_t)len : STORE_MAX_SCRIPT;

    // +1 for the NUL that makes this a C string. PSRAM only, deliberately no
    // internal-heap fallback: at up to 128KB (STORE_MAX_SCRIPT), a fallback
    // could claim over half of the ~240KB internal heap that WiFi and BLE
    // depend on concurrently. Failing the download cleanly on a PSRAM
    // shortfall is better than starving the radio stack silently.
    _buf = (char *)heap_caps_malloc(_cap + 1, MALLOC_CAP_SPIRAM);
    if (!_buf) { closeHttp(); fail("Out of memory"); return; }

    _received = 0;
    _lastData = now;
  }

  void stepDownload(uint32_t now) {
    WiFiClient *stream = _http.getStreamPtr();
    if (!stream || !_buf) { abortDownload("Stream lost"); return; }

    size_t avail = stream->available();
    if (avail == 0) {
      if (!stream->connected()) { finish(); return; }   // clean EOF
      if (now - _lastData > STORE_STALL_MS) abortDownload("Transfer stalled");
      return;
    }

    size_t want = avail < (size_t)STORE_CHUNK_BYTES ? avail : (size_t)STORE_CHUNK_BYTES;
    if (_received + want > _cap) want = _cap - _received;
    if (want == 0) { finish(); return; }               // hit the ceiling

    int got = stream->readBytes(_buf + _received, want);
    if (got <= 0) return;

    _received += got;
    _lastData = now;
    bump();

    if (_received >= _cap) finish();
  }

  void finish() {
    closeHttp();
    if (!_buf || _received == 0) { abortDownload("Empty download"); return; }
    _buf[_received] = 0;

    // Verified BEFORE the state changes, so State::Downloaded keeps meaning
    // "there is a script here that is safe to install". AppStore reads
    // script() straight out of that state — if an unverified buffer could
    // reach it, every future caller would have to remember to re-check.
    //
    // The whole script is in one PSRAM buffer, so this hashes a buffer rather
    // than driving the streaming interface the way Ota does.
    const Entry &e = _entries[_target];
    const Signing::Key *usedKey = nullptr;
    Verify::Result vr = Verify::checkBuffer((const uint8_t *)_buf, _received,
                                            e.sha256, e.sig, &usedKey);
    if (vr != Verify::Result::Ok) {
      freeBuffer();
      strlcpy(_error, Verify::resultText(vr), sizeof(_error));
      setState(State::Failed);
      Serial.printf("[store] REFUSED %s: %s (tried %u key(s), active %s)\n",
                    e.id, Verify::resultText(vr), (unsigned)Signing::KEY_COUNT,
                    Signing::ACTIVE_FINGERPRINT);
      return;
    }

    Serial.printf("[store] downloaded %s, %u bytes, signature ok (key %s)\n", e.id,
                  (unsigned)_received, usedKey ? usedKey->label : "?");

    // The script is in hand and verified. If the app ships sidecar files, keep
    // going — State::Downloaded must not mean "ready to install" until they
    // are all present, or AppStore would register an app whose first
    // sprite.load fails.
    if (e.assetCount && _assetsDir[0]) {
      _inAssets   = true;
      _assetIndex = 0;
      _assetDone  = 0;
      setState(State::Downloading);
      _pending = true;                 // beginAsset() on the next update()
      return;
    }

    setState(State::Downloaded);
  }

  // ---- sidecar assets ------------------------------------------------------
  //
  // Assets go STRAIGHT TO FLASH rather than through a PSRAM buffer like the
  // script does. The script is buffered because AppStore::install wants it as
  // one C string; an asset has no such consumer — it is written and then only
  // ever read back by sprite.load. Buffering would mean holding up to a
  // megabyte for no reason, so this streams in STORE_CHUNK_BYTES slices and
  // hashes as it goes, exactly like Ota::stepDownload.
  //
  // Each file lands as "<name>.new" and is renamed only once every asset has
  // verified. That is what keeps an UPGRADE safe: writing directly into a live
  // app's assets/ would leave it holding a mix of two versions if the download
  // died halfway. With the suffix, a failed upgrade leaves the old app intact.

  const AssetMeta &currentAsset() const { return _entries[_target].assets[_assetIndex]; }

  // ".../apps/<id>/main.lua" -> ".../apps/<id>/assets/<name>"
  bool assetUrl(char *out, size_t cap) {
    const Entry &e = _entries[_target];
    String u(e.url);
    int slash = u.lastIndexOf('/');
    if (slash < 0) return false;
    String base = u.substring(0, slash + 1);
    snprintf(out, cap, "%sassets/%s", base.c_str(), currentAsset().name);
    return true;
  }

  void beginAsset(uint32_t now) {
    const AssetMeta &a = currentAsset();

    char url[224];
    if (!assetUrl(url, sizeof(url))) { abortAsset("Bad asset URL"); return; }

    char path[64];
    snprintf(path, sizeof(path), "%s/%s.new", _assetsDir, a.name);
    _out = LittleFS.open(path, "w");
    if (!_out) { abortAsset("Cannot write asset"); return; }

    if (!_hash.begin()) { abortAsset("Could not start hashing"); return; }

    _client.setCACert(Certs::OTA_ROOT_CA);
    _client.setTimeout(10000);
    _http.setTimeout(10000);
    _http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    if (!_http.begin(_client, url)) { abortAsset("Bad asset URL"); return; }

    int code = _http.GET();
    if (code != HTTP_CODE_OK) {
      snprintf(_error, sizeof(_error), "Asset HTTP %d", code);
      abortAsset(_error);
      return;
    }

    _received = 0;
    _lastData = now;
  }

  void stepAsset(uint32_t now) {
    WiFiClient *stream = _http.getStreamPtr();
    if (!stream || !_out || !_chunk) { abortAsset("Stream lost"); return; }

    const AssetMeta &a = currentAsset();

    size_t avail = stream->available();
    if (avail == 0) {
      if (!stream->connected()) { finishAsset(); return; }
      if (now - _lastData > STORE_STALL_MS) abortAsset("Transfer stalled");
      return;
    }

    size_t want = avail < (size_t)STORE_CHUNK_BYTES ? avail : (size_t)STORE_CHUNK_BYTES;
    // The declared size is the ceiling, same as _cap is for the script: a
    // server that streams past it is stopped rather than allowed to fill flash.
    if (_received + want > a.size) want = a.size - _received;
    if (want == 0) { finishAsset(); return; }

    int got = stream->readBytes(_chunk, want);
    if (got <= 0) return;

    if (_out.write(_chunk, (size_t)got) != (size_t)got) {
      abortAsset("Write failed - disk full?");
      return;
    }
    _hash.update(_chunk, (size_t)got);

    _received += got;
    _lastData = now;
    bump();

    if (_received >= a.size) finishAsset();
  }

  void finishAsset() {
    closeHttp();
    _out.close();

    const Entry     &e = _entries[_target];
    const AssetMeta &a = currentAsset();

    uint8_t digest[Verify::SHA256_BYTES];
    if (!_hash.finish(digest)) { abortAsset("Hashing failed"); return; }

    if (_received != a.size) { abortAsset("Asset size mismatch"); return; }

    Verify::Result vr = Verify::checkDigest(digest, a.sha256);
    if (vr != Verify::Result::Ok) {
      Serial.printf("[store] REFUSED %s/%s: %s\n", e.id, a.name,
                    Verify::resultText(vr));
      abortAsset(Verify::resultText(vr));
      return;
    }

    Serial.printf("[store]   asset %s ok (%u B)\n", a.name, (unsigned)_received);
    _assetDone += _received;
    _assetIndex++;

    if (_assetIndex < e.assetCount) {
      setState(State::Downloading);
      _pending = true;                 // next asset on the following update()
      return;
    }

    _inAssets = false;
    Serial.printf("[store] %s: %u asset(s), %u B total\n",
                  e.id, (unsigned)e.assetCount, (unsigned)_assetDone);
    setState(State::Downloaded);
  }

  // Leaves the staged .new files behind; AppStore sweeps them, and leaving
  // them is what lets the old version keep working after a failed upgrade.
  void abortAsset(const char *why) {
    closeHttp();
    if (_out) _out.close();
    _hash.end();
    _inAssets = false;
    freeBuffer();
    strlcpy(_error, why, sizeof(_error));
    setState(State::Failed);
    Serial.printf("[store] %s\n", why);
  }

  void abortDownload(const char *why) {
    closeHttp();
    freeBuffer();
    strlcpy(_error, why, sizeof(_error));
    setState(State::Failed);
    Serial.printf("[store] %s\n", why);
  }

  void setState(State s) { _state = s; _stateSince = millis(); bump(); }
  void bump()            { _revision++; }

  void fail(const char *why) {
    strlcpy(_error, why, sizeof(_error));
    setState(State::Failed);
    Serial.printf("[store] %s\n", why);
  }

  void closeHttp()  { _http.end(); _client.stop(); }
  void freeBuffer() { if (_buf) { free(_buf); _buf = nullptr; } _received = 0; }

  Net             *_net = nullptr;
  WiFiClientSecure _client;
  HTTPClient       _http;

  // PSRAM, sized to the fetched catalog — see reserveEntries(). Null until the
  // first successful fetch, and again after one that lists nothing.
  Entry   *_entries  = nullptr;
  uint8_t  _capacity = 0;        // entries allocated; _count never exceeds it
  uint8_t  _count    = 0;

  // ---- asset download state ----
  File           _out;                 // the .new file currently being written
  uint8_t       *_chunk = nullptr;     // PSRAM, see begin()
  Verify::Sha256 _hash;
  bool           _inAssets   = false;  // which half of the download we are in
  uint8_t        _assetIndex = 0;
  uint32_t       _assetDone  = 0;      // bytes of COMPLETED assets, for percent()
  char           _assetsDir[40] = {0};

  State    _state      = State::Idle;
  uint32_t _stateSince = 0;
  uint32_t _revision   = 0;
  bool     _pending    = false;

  char    *_buf      = nullptr;
  uint32_t _cap      = 0;
  uint32_t _received = 0;
  uint32_t _lastData = 0;
  uint8_t  _target   = 0;

  char _error[64] = {0};
};
