#pragma once
#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include "Config.h"
#include "Json.h"
#include "Settings.h"
#include "Net.h"
#include "Battery.h"

#if !__has_include("Certs.h")
#error "Certs.h is missing. It is COMMITTED - restore it: git checkout Lunette/Certs.h  (running your own fleet? python3 tools/fetch_ca.py - see README)"
#endif
#if !__has_include("Signing.h")
#error "Signing.h is missing. It is COMMITTED - restore it: git checkout Lunette/Signing.h  (running your own fleet? see README - keygen replaces the trust anchor)"
#endif
#include "Certs.h"
#include "Verify.h"

// ---------------------------------------------------------------------------
// Ota — over-the-air firmware updates.
//
// Same contract as Net.h and Bt.h: begin() records intent and returns, and
// update() is pumped from the main loop and never holds it for long. That is
// not a stylistic preference here, it is the whole design constraint — the
// obvious implementation (HTTPUpdate.update(), or a while-loop over the
// socket) blocks for the entire transfer, which on this watch means touch
// stops responding and the screen holds a frozen frame for thirty seconds
// while the user has no idea whether it died.
//
// Instead the download is sliced: each update() call moves at most
// OTA_CHUNK_BYTES from the socket into flash and returns. The render loop
// keeps running at frame rate throughout, so the progress bar moves and the
// watch stays alive.
//
// THE TWO CALLS THAT DO BLOCK, both user-initiated and both documented where
// they happen: the manifest GET (one small file, a few hundred ms — the same
// trade Ams.h makes for its one-time GATT discovery) and Update.end(), which
// finalizes the MD5 and flips the boot partition.
//
// STATES
//   Idle        nothing happening
//   Checking    fetching the manifest
//   UpToDate    manifest version matches LUNETTE_VERSION
//   Available   a different build is offered; waiting for the user
//   Downloading streaming into the inactive OTA slot
//   Verifying   Update.end() — MD5 check and boot-partition flip
//   Ready       success; the watch is about to restart
//   Failed      see error() for why
//
// WHAT "AVAILABLE" MEANS
// The version comparison is string INEQUALITY, not "greater than". That looks
// wrong until you remember what this is for: once the build service exists,
// picking a different set of apps produces a different image at the same
// nominal version. Ordering would make those undetectable, and would make
// rolling the fleet back to a known-good build impossible. Different means
// installable, in either direction.
//
// INTEGRITY, AUTHENTICITY, AND IDENTITY — three checks, three different jobs.
//   MD5        (Update.setMD5) the bytes arrived intact. Catches truncation.
//   SHA-256 +  (Verify.h) the bytes are the ones WE published. Catches a
//   signature  hostile substitution, even by the host itself.
//   pinned CA  (Certs.h) we are talking to the real server at all.
//
// The MD5 alone used to be the whole story, and it was never enough on its
// own: it travels in the same manifest over the same connection, so anything
// able to serve a different image serves a matching MD5 with it. It is kept
// because it fails EARLY and distinctly — "corrupt download" and "signed by
// nobody we trust" are different problems for whoever is holding the watch.
//
// ORDER MATTERS IN verifyAndCommit(). The signature is checked BEFORE
// Update.end(true), because that call flips the boot partition. Verifying
// afterwards would mean the watch had already committed to booting an image
// it was about to reject.
//
// WHAT IS DELIBERATELY NOT CHECKED: version ordering. See the note above about
// inequality-not-ordering — rolling back to an older signed build is a feature
// here, so a downgrade is not treated as an attack. Verify.h says more.
// ---------------------------------------------------------------------------
class Ota {
public:
  enum class State : uint8_t {
    Idle, Checking, UpToDate, Available, Downloading, Verifying, Ready, Failed
  };

  // ---- lifecycle -----------------------------------------------------------

  // Call right after settings.begin(), and BEFORE bringing up anything
  // expensive — if the previous update is about to be rolled back, the less
  // work done first the better.
  void begin(Settings *s, Net *n, Battery *b) {
    _settings = s;
    _net      = n;
    _battery  = b;

    const esp_partition_t *running = esp_ota_get_running_partition();
    Serial.printf("[ota] running from %s (%uKB slot)\n",
                  running ? running->label : "?",
                  running ? (unsigned)(running->size / 1024) : 0);

    if (!_settings) return;

    // ---- boot breadcrumb — see Settings::setOtaBootState for the states ----
    uint8_t st = _settings->otaBootState();
    if (st == 0) return;

    if (st == 1) {
      // First boot on freshly written firmware. Advance the counter now, so
      // that if this boot never reaches confirmation the NEXT one finds a 2
      // and reverts. Written before anything risky runs, on purpose: a panic
      // three lines from here must still leave the breadcrumb behind.
      _settings->setOtaBootState(2);
      _awaitingConfirm = true;
      Serial.printf("[ota] first boot after update, confirming in %ums\n",
                    (unsigned)OTA_CONFIRM_MS);
      return;
    }

    // st >= 2 — the new image booted at least once and never confirmed.
    Serial.println("[ota] previous update failed to confirm, rolling back");
    _settings->setOtaBootState(0);
    rollback();
  }

  void update(uint32_t now) {
    // Confirmation is checked before anything else so a watch that is busy
    // doing something else still gets its breadcrumb cleared on time.
    if (_awaitingConfirm && now >= OTA_CONFIRM_MS) {
      _awaitingConfirm = false;
      if (_settings) _settings->setOtaBootState(0);
      // Returns ESP_ERR_NOT_SUPPORTED on a stock Arduino core, whose bootloader
      // is not built with rollback enabled. Called anyway so this keeps working
      // unchanged if you ever move to a custom core build; the breadcrumb above
      // is what actually protects the watch today.
      esp_ota_mark_app_valid_cancel_rollback();
      Serial.println("[ota] boot confirmed, update is now permanent");
    }

    switch (_state) {
      case State::Checking:
        // Deferred one beat so the "Checking..." frame reaches the panel
        // before the blocking GET starts. Without this the screen still shows
        // the previous frame while the network call runs, and the watch looks
        // like it ignored the tap.
        if (_pending && now - _stateSince >= UI_SETTLE_MS) {
          _pending = false;
          fetchManifest();
        }
        break;

      case State::Downloading:
        if (_pending && now - _stateSince >= UI_SETTLE_MS) {
          _pending = false;
          beginDownload(now);
        } else if (!_pending) {
          stepDownload(now);
        }
        break;

      // Verifying and Ready are both deferred a beat for the same reason as
      // Checking, and it matters more here: each one ends in a call that never
      // returns to the loop (Update.end() then esp_restart()). Done inline,
      // the frames announcing them would be composed into the framebuffer and
      // then thrown away by the reboot, so the last thing the user ever saw
      // was "Downloading 100%" followed by the watch appearing to crash.
      case State::Verifying:
        if (_pending && now - _stateSince >= UI_SETTLE_MS) {
          _pending = false;
          verifyAndCommit();
        }
        break;

      case State::Ready:
        if (_pending && now - _stateSince >= READY_HOLD_MS) {
          _pending = false;
          Serial.println("[ota] restarting into the new image");
          esp_restart();
        }
        break;

      default:
        break;
    }
  }

  // ---- user actions --------------------------------------------------------

  void checkNow() {
    if (busy()) return;
    if (!_net || !_net->connected()) { fail("No WiFi connection"); return; }
    if (!clockReady()) { fail("Clock not set - wait for sync"); return; }
    _error[0] = 0;
    setState(State::Checking);
    _pending = true;
  }

  // Starts writing. Only meaningful from State::Available.
  void install() {
    if (_state != State::Available) return;
    if (!_net || !_net->connected())  { fail("No WiFi connection"); return; }
    if (!clockReady()) { fail("Clock not set - wait for sync"); return; }

    // Both guards are refusals, not warnings. A brownout during an erase is
    // the one failure mode the boot breadcrumb cannot recover from, because it
    // leaves neither slot valid.
    if (_battery && _battery->percent() < OTA_MIN_BATTERY_PCT) {
      snprintf(_error, sizeof(_error), "Battery below %u%%", (unsigned)OTA_MIN_BATTERY_PCT);
      setState(State::Failed);
      return;
    }
    // TLS needs a working buffer well past what a handshake looks like it
    // should cost, and it is allocated from the same heap BLE is holding. If
    // this trips, turning Bluetooth off in Settings reliably frees enough.
    if (ESP.getFreeHeap() < OTA_MIN_HEAP) {
      snprintf(_error, sizeof(_error), "Low memory - turn off Bluetooth");
      setState(State::Failed);
      return;
    }

    _written = 0;
    _percent = 0;
    setState(State::Downloading);
    _pending = true;
  }

  void cancel() {
    if (_state == State::Downloading || _state == State::Verifying) {
      Update.abort();
      _hash.end();
      closeHttp();
      freeBuffer();
    }
    _error[0] = 0;
    setState(State::Idle);
  }

  // Clears a Failed/UpToDate result back to the neutral screen.
  void reset() {
    if (busy()) return;
    _error[0] = 0;
    setState(State::Idle);
  }

  // ---- state readback ------------------------------------------------------

  State       state() const           { return _state; }
  bool        busy() const            { return _state == State::Checking ||
                                               _state == State::Downloading ||
                                               _state == State::Verifying; }
  uint8_t     percent() const         { return _percent; }
  float       progress() const        { return _percent / 100.0f; }
  const char *error() const           { return _error; }
  const char *availableVersion() const{ return _newVersion; }
  const char *notes() const           { return _notes; }
  uint32_t    sizeBytes() const       { return _total; }
  bool        awaitingConfirm() const { return _awaitingConfirm; }

  // Changes whenever anything user-visible moves. AppUpdate compares this
  // against its own copy to decide when to markDirty(), which keeps Ota free
  // of any dependency on Display.
  uint32_t revision() const { return _revision; }

  static const char *stateName(State s) {
    switch (s) {
      case State::Idle:        return "Idle";
      case State::Checking:    return "Checking";
      case State::UpToDate:    return "Up to date";
      case State::Available:   return "Available";
      case State::Downloading: return "Downloading";
      case State::Verifying:   return "Verifying";
      case State::Ready:       return "Ready";
      case State::Failed:      return "Failed";
    }
    return "?";
  }

private:
  // Long enough for one frame to reach the panel, short enough to read as
  // instant. Sized as roughly 2.5x FRAME_INTERVAL_MS (Config.h) for margin —
  // was hardcoded against a 60fps assumption (~16ms/frame) that no longer
  // holds now that TARGET_FPS is 30 (~33ms/frame); a flat 40ms would leave
  // almost no margin at the new rate.
  static const uint32_t UI_SETTLE_MS = FRAME_INTERVAL_MS * 5 / 2;

  // How long "Installed / restarting..." stays up before the reboot. Long
  // enough to read, and long enough for the NVS write in verifyAndCommit() to
  // have settled — cutting power to a flash write mid-commit is how the
  // breadcrumb itself would get lost.
  static const uint32_t READY_HOLD_MS = 900;

  // ---- the clock, and why TLS needs it -------------------------------------
  //
  // Verifying a certificate means checking it is valid NOW, so it needs a
  // plausible clock. The ESP32 boots at 1970, which is before every
  // certificate ever issued — so the chain fails with a generic handshake
  // error that says nothing about time.
  //
  // This never came up while the firmware used setInsecure(), which skipped
  // validation entirely. It appeared the moment the CA was pinned, and it
  // looks exactly like a broken pin.
  //
  // NOTE WHICH CLOCK. This asks Net, not Clock. Clock is the hardware RTC and
  // backs the watch face; the SYSTEM clock that mbedTLS reads is set only by
  // SNTP, in Net::pumpNtp, and nothing in this firmware calls settimeofday()
  // from the RTC. So a watch can have a perfectly good Clock::valid() and
  // still be at epoch zero as far as TLS is concerned. Gating on Clock::valid()
  // would compile, read more naturally, and be wrong.
  //
  // Which also means: with no RTC backup cell, a cold boot cannot update until
  // it has been on WiFi long enough for SNTP to answer. That is a real
  // constraint, not a bug, and it is why this reports a specific message
  // instead of letting the user watch a TLS error they cannot act on.
  bool clockReady() const { return _net && _net->ntpSynced(); }

  // ---- manifest ------------------------------------------------------------

  // One blocking GET of a small file. Deliberately not sliced: the manifest is
  // under a kilobyte, so the machinery would cost more than the stall.
  void fetchManifest() {
    _client.setCACert(Certs::OTA_ROOT_CA);
    _client.setTimeout(8000);

    HTTPClient http;
    http.setTimeout(8000);
    // GitHub Releases and most object stores answer with a cross-domain
    // redirect to a signed URL. Strict mode refuses to follow those, which
    // shows up as a bare 302 and looks like a broken link.
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    if (!http.begin(_client, OTA_MANIFEST_URL)) {
      fail("Bad manifest URL");
      return;
    }

    int code = http.GET();
    if (code != HTTP_CODE_OK) {
      snprintf(_error, sizeof(_error), "Manifest HTTP %d", code);
      http.end();
      setState(State::Failed);
      return;
    }

    String body = http.getString();
    http.end();

    char version[40] = {0};
    if (!jsonString(body, "version", version, sizeof(version)) ||
        !jsonString(body, "url", _url, sizeof(_url)) ||
        !jsonString(body, "md5", _md5, sizeof(_md5)) ||
        !jsonNumber(body, "size", _total) || _total == 0) {
      fail("Malformed manifest");
      return;
    }

    // Read but NOT judged here. A manifest missing these is refused at install
    // time, not at check time, so the user still sees which version is being
    // offered and a message naming the real problem — rather than "Malformed
    // manifest", which points at parsing when the actual fault is an unsigned
    // publish. Both fields are cleared first so a second check cannot inherit
    // the previous manifest's signature.
    _sha256[0] = 0;
    _sig[0]    = 0;
    jsonString(body, "sha256", _sha256, sizeof(_sha256));
    jsonString(body, "sig",    _sig,    sizeof(_sig));
    jsonString(body, "notes", _notes, sizeof(_notes));   // optional

    strlcpy(_newVersion, version, sizeof(_newVersion));
    Serial.printf("[ota] manifest: %s (%u bytes) vs running %s\n",
                  _newVersion, (unsigned)_total, LUNETTE_VERSION);

    // Inequality, not ordering — see the header.
    setState(strcmp(_newVersion, LUNETTE_VERSION) == 0 ? State::UpToDate
                                                       : State::Available);
  }

  // ---- download ------------------------------------------------------------

  void beginDownload(uint32_t now) {
    _client.setCACert(Certs::OTA_ROOT_CA);
    _client.setTimeout(10000);
    _http.setTimeout(10000);
    _http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    if (!_http.begin(_client, _url)) { fail("Bad firmware URL"); return; }

    int code = _http.GET();
    if (code != HTTP_CODE_OK) {
      snprintf(_error, sizeof(_error), "Download HTTP %d", code);
      closeHttp();
      setState(State::Failed);
      return;
    }

    // Content-Length is advisory here — the manifest size is what Update sizes
    // the write against — but a mismatch means the manifest and the binary
    // have drifted apart, which is worth refusing rather than half-flashing.
    int len = _http.getSize();
    if (len > 0 && (uint32_t)len != _total) {
      snprintf(_error, sizeof(_error), "Size mismatch: %d vs %u", len, (unsigned)_total);
      closeHttp();
      setState(State::Failed);
      return;
    }

    // Allocated for the duration of the transfer rather than held as a member:
    // 4KB resident forever to support something that runs for thirty seconds a
    // month is not a trade worth making on a part this size.
    _buf = (uint8_t *)malloc(OTA_CHUNK_BYTES);
    if (!_buf) { closeHttp(); fail("Out of memory"); return; }

    // U_FLASH targets the inactive OTA slot; the running one is never touched,
    // which is exactly what makes rollback possible.
    if (!Update.begin(_total, U_FLASH)) {
      snprintf(_error, sizeof(_error), "Update.begin: %s", Update.errorString());
      freeBuffer();
      closeHttp();
      setState(State::Failed);
      return;
    }
    // Must follow begin() — begin() resets the expected digest.
    Update.setMD5(_md5);

    // Hashed as it streams past, because the image is never held in memory:
    // it goes to flash 4KB at a time. The alternative is reading 1.5MB back
    // out of the partition just written, which is slower and can only tell us
    // what flash says rather than what the network sent.
    if (!_hash.begin()) {
      Update.abort();
      freeBuffer();
      closeHttp();
      fail("Could not start hashing");
      return;
    }

    _lastData = now;
    Serial.printf("[ota] writing %u bytes to the inactive slot\n", (unsigned)_total);
  }

  // One slice. Everything here is bounded; nothing waits.
  void stepDownload(uint32_t now) {
    WiFiClient *stream = _http.getStreamPtr();
    if (!stream) { abortDownload("Stream lost"); return; }

    size_t avail = stream->available();
    if (avail == 0) {
      // No bytes right now is normal — the socket is just between packets.
      // Two things make it abnormal: the peer hung up early, or it went quiet
      // for good. The AP dropping mid-transfer produces the second without
      // ever closing the connection, which is why the timer exists.
      if (!stream->connected()) { abortDownload("Connection closed early"); return; }
      if (now - _lastData > OTA_STALL_MS) abortDownload("Transfer stalled");
      return;
    }

    size_t want = avail < (size_t)OTA_CHUNK_BYTES ? avail : (size_t)OTA_CHUNK_BYTES;
    if (_written + want > _total) want = _total - _written;

    int got = stream->readBytes(_buf, want);
    if (got <= 0) return;

    if (Update.write(_buf, got) != (size_t)got) {
      abortDownload(Update.errorString());
      return;
    }
    // Exactly the bytes written, in order — the same sequence the publisher
    // hashed. Nothing is hashed that is not also flashed, and vice versa.
    _hash.update(_buf, (size_t)got);

    _written += got;
    _lastData = now;

    uint8_t pct = (uint8_t)((uint64_t)_written * 100 / _total);
    if (pct != _percent) { _percent = pct; bump(); }

    if (_written >= _total) {
      // Hand off to the Verifying case in update() rather than finishing here,
      // so the screen changes before the blocking part starts.
      freeBuffer();
      setState(State::Verifying);
      _pending = true;
    }
  }

  // THE SIGNATURE IS CHECKED FIRST, AND THAT ORDER IS THE WHOLE POINT.
  //
  // Update.end(true) verifies the MD5 and then MARKS THE NEW SLOT AS BOOTABLE.
  // Once it returns, the watch is committed to starting that image on the next
  // restart. Checking the signature afterwards would mean deciding we do not
  // trust an image the bootloader has already been pointed at — recoverable
  // only by the breadcrumb in begin(), and only after booting the thing we
  // just decided was hostile.
  //
  // So: finish the hash, check it against the manifest, verify the signature
  // against the compiled-in public key, and only then let Update commit. A
  // failure at any step aborts the write, and the running firmware is
  // untouched because U_FLASH only ever wrote to the inactive slot.
  void verifyAndCommit() {
    uint8_t digest[Verify::SHA256_BYTES];
    if (!_hash.finish(digest)) {
      Update.abort();
      closeHttp();
      fail("Hashing failed");
      return;
    }

    const Signing::Key *usedKey = nullptr;
    Verify::Result vr = Verify::check(digest, _sha256, _sig, &usedKey);
    if (vr != Verify::Result::Ok) {
      // Abort BEFORE reporting, so an image that failed verification cannot be
      // left staged by an early return added later.
      Update.abort();
      closeHttp();
      strlcpy(_error, Verify::resultText(vr), sizeof(_error));
      setState(State::Failed);
      // Names the whole trust set, not one key: with more than one anchor,
      // "signed by the wrong key" and "signed by nobody" both land here, and
      // the count is what separates a stale publish from a tampered one.
      Serial.printf("[ota] REFUSED: %s (tried %u key(s), active %s)\n",
                    Verify::resultText(vr), (unsigned)Signing::KEY_COUNT,
                    Signing::ACTIVE_FINGERPRINT);
      return;
    }
    // WHICH key verified, because an image accepted on the recovery anchor is
    // either a rotation or a compromise and should never be silent.
    Serial.printf("[ota] signature ok (key %s %s)\n",
                  usedKey ? usedKey->label : "?",
                  usedKey ? usedKey->fingerprint : Signing::ACTIVE_FINGERPRINT);

    bool ok = Update.end(true);
    closeHttp();

    if (!ok) {
      snprintf(_error, sizeof(_error), "Verify failed: %s", Update.errorString());
      setState(State::Failed);
      return;
    }

    // The breadcrumb goes down BEFORE the restart, never after — there is no
    // "after" if the new image faults during its own boot. save() first so the
    // user's settings are on disk under the old firmware, in case the rollback
    // path ends up being the one that runs.
    if (_settings) {
      _settings->save();
      _settings->setOtaBootState(1);
    }

    Serial.println("[ota] verified and committed");
    setState(State::Ready);
    _pending = true;      // restart happens from the Ready case in update()
  }

  void abortDownload(const char *why) {
    Update.abort();
    _hash.end();          // safe if no digest was in flight
    freeBuffer();
    closeHttp();
    strlcpy(_error, why, sizeof(_error));
    setState(State::Failed);
    Serial.printf("[ota] failed: %s\n", why);
  }

  // ---- rollback ------------------------------------------------------------

  void rollback() {
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    if (!other) {
      Serial.println("[ota] no alternate partition - staying put");
      return;
    }

    // A factory-fresh watch has never written its second slot, so it holds
    // erased flash. Booting into that is a brick that only USB recovers, so
    // check for the ESP image magic byte first — the difference between a
    // rollback and a very bad afternoon.
    uint8_t magic = 0;
    if (esp_partition_read(other, 0, &magic, 1) != ESP_OK || magic != 0xE9) {
      Serial.printf("[ota] %s holds no valid image - staying put\n", other->label);
      return;
    }

    if (esp_ota_set_boot_partition(other) == ESP_OK) {
      Serial.printf("[ota] reverting to %s\n", other->label);
      delay(100);
      esp_restart();
    }
    Serial.println("[ota] could not set boot partition - staying put");
  }

  // ---- helpers -------------------------------------------------------------

  void setState(State s) { _state = s; _stateSince = millis(); bump(); }
  void bump()            { _revision++; }

  void fail(const char *why) {
    strlcpy(_error, why, sizeof(_error));
    setState(State::Failed);
    Serial.printf("[ota] %s\n", why);
  }

  void closeHttp()   { _http.end(); _client.stop(); }
  void freeBuffer()  { if (_buf) { free(_buf); _buf = nullptr; } }

  // The JSON helpers these used to define live in Json.h now — app manifests
  // needed the same four lines.
  static bool jsonString(const String &src, const char *key, char *out, size_t cap) {
    return Json::str(src, key, out, cap);
  }
  static bool jsonNumber(const String &src, const char *key, uint32_t &out) {
    return Json::num(src, key, out);
  }

  Settings *_settings = nullptr;
  Net      *_net      = nullptr;
  Battery  *_battery  = nullptr;

  WiFiClientSecure _client;
  HTTPClient       _http;
  uint8_t         *_buf = nullptr;

  State    _state      = State::Idle;
  uint32_t _stateSince = 0;
  uint32_t _revision   = 0;
  bool     _pending    = false;
  bool     _awaitingConfirm = false;

  uint32_t _total   = 0;
  uint32_t _written = 0;
  uint8_t  _percent = 0;
  uint32_t _lastData = 0;

  Verify::Sha256 _hash;

  char _url[200]       = {0};
  char _md5[33]        = {0};
  // 64 hex chars + NUL. Sized exactly, so a longer field is truncated here and
  // then fails the length check in Verify::check rather than being silently
  // accepted as a prefix.
  char _sha256[65]     = {0};
  // ASN.1 DER ECDSA-P256 signatures run 70-72 bytes, so 144 hex chars is the
  // real maximum; 161 leaves room and still bounds the copy.
  char _sig[161]       = {0};
  char _newVersion[40] = {0};
  char _notes[64]      = {0};
  char _error[64]      = {0};
};
