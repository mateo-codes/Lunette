#pragma once
#include <Arduino.h>
#include <NimBLEDevice.h>
#include "Config.h"
#include "Bt.h"

// ---------------------------------------------------------------------------
// Ams — Apple Media Service client.
//
// This is the piece that turns a blind remote into a watch. HID sends eight
// bits out and learns nothing; AMS lets the watch read what the phone is
// playing — title, artist, album, duration, elapsed time, volume, play state —
// and send richer commands back.
//
// THE ROLE REVERSAL. The watch is a GATT server (it serves the HID service to
// the phone). AMS is the other way round: the iPhone is the server, and we are
// its client, over the SAME connection. NimBLEServer::getClient(connHandle) is
// what makes that possible, and it's the reason this had to wait for the move
// off the core's BLE library.
//
// WHAT IT CANNOT DO. No artwork. AMS has no image attribute — Artist, Album,
// Title and Duration are the entire Track entity. And there is no absolute
// seek: SkipForward/SkipBackward jump by whatever interval the playing app
// chooses (15s in Podcasts), and volume is up/down steps, not a set-to value.
// You can draw a perfectly accurate scrubber, you just can't drag it.
//
// GRACEFUL DEGRADATION. If AMS never appears — an Android phone, a Mac, a
// laptop — nothing breaks. available() stays false, and the Music app keeps
// working as the plain HID remote it already was.
//
// THREADING. The notification callback runs on the NimBLE host task. It writes
// the string buffers directly, which is safe here for one specific reason:
// setStr() writes the new terminator BEFORE the new characters, so a reader on
// the main loop always sees a properly terminated string. It may briefly see a
// mix of old and new characters — one slightly wrong frame, never a crash.
// ---------------------------------------------------------------------------
class Ams {
public:
  // RemoteCommandID values, straight from Apple's AMS reference.
  enum class Command : uint8_t {
    Play = 0, Pause = 1, TogglePlayPause = 2, NextTrack = 3, PreviousTrack = 4,
    VolumeUp = 5, VolumeDown = 6, AdvanceRepeatMode = 7, AdvanceShuffleMode = 8,
    SkipForward = 9, SkipBackward = 10, LikeTrack = 11, DislikeTrack = 12,
    BookmarkTrack = 13,
    None = 0xFF   // "this button has no AMS equivalent, use HID"
  };

  void begin(Bt *bt) { _bt = bt; }

  bool available() const { return _ready; }

  const char *title()  const { return _title; }
  const char *artist() const { return _artist; }
  const char *album()  const { return _album; }
  const char *player() const { return _player; }

  bool  playing()  const { return _state == 1; }   // PlaybackStatePlaying
  float duration() const { return _duration; }
  float volume()   const { return _volume; }
  bool  haveVolume() const { return _haveVolume; }

  // Apple's own extrapolation formula: the phone sends elapsed time and a
  // playback rate once, and the watch works out the rest locally. That's what
  // lets a scrubber move smoothly without polling anything.
  float elapsed(uint32_t now) const {
    if (_duration <= 0.0f) return 0.0f;
    float e = _elapsed + ((float)(now - _elapsedMs) / 1000.0f) * _rate;
    if (e < 0.0f) return 0.0f;
    if (e > _duration) return _duration;
    return e;
  }

  bool consumeChange() {
    bool c = _changed;
    _changed = false;
    return c;
  }

  bool sendCommand(Command c) {
    if (!_ready || !_remoteCmd || c == Command::None) return false;
    const uint8_t v = (uint8_t)c;
    const bool ok = _remoteCmd->writeValue(&v, 1, true);
    if (!ok) Serial.printf("[ams] command %u rejected\n", (unsigned)v);
    return ok;
  }

  // ---- pump --------------------------------------------------------------
  void update(uint32_t now) {
    if (!_bt) return;

    // AMS requires an encrypted link. Without pairing, the phone won't even
    // admit the service exists.
    const bool linkUp = _bt->connected() && _bt->paired();

    if (!linkUp) {
      if (_ready || _client || _attempts) reset();
      return;
    }
    if (_ready) return;
    if (_attempts >= AMS_MAX_ATTEMPTS) return;

    if (_nextTry == 0) {
      _nextTry = now + AMS_SETTLE_MS;   // let iOS publish AMS first
      return;
    }
    if (now < _nextTry) return;

    _attempts++;
    if (!discover()) {
      _nextTry = now + AMS_RETRY_MS;
      if (_attempts >= AMS_MAX_ATTEMPTS) {
        Serial.println("[ams] giving up - host has no AMS (not an Apple device?)");
        Serial.println("[ams] media keys still work over HID.");
        _changed = true;
      }
    }
  }

private:
  // Entity and attribute IDs from the AMS reference.
  static const uint8_t ENTITY_PLAYER = 0, ENTITY_QUEUE = 1, ENTITY_TRACK = 2;
  static const uint8_t PLAYER_NAME = 0, PLAYER_PLAYBACK = 1, PLAYER_VOLUME = 2;
  static const uint8_t TRACK_ARTIST = 0, TRACK_ALBUM = 1, TRACK_TITLE = 2, TRACK_DURATION = 3;

  // ---- discovery ---------------------------------------------------------
  // NOTE: this blocks. NimBLE's getService()/getCharacteristic() run discovery
  // synchronously and park the calling task until the phone answers, which is
  // typically 100-400ms. That's a visible hitch in the frame rate, once, just
  // after pairing. Doing it properly would mean a worker task; doing it here
  // means one stutter you'll only ever see on the Music screen. Worth it for
  // how much simpler this is to reason about and debug.
  bool discover() {
    const uint32_t t0 = millis();
    // Bt::peerClient(), never server()->getClient(): that deletes every
    // discovered service on the shared client, ANCS's included (see Bt.h).
    _client = _bt->peerClient();
    if (!_client) {
      Serial.println("[ams] no client handle for this connection");
      return false;
    }

    NimBLERemoteService *svc = _client->getService(NimBLEUUID(AMS_SERVICE_UUID));
    if (!svc) {
      Serial.printf("[ams] service not found (attempt %u/%u)\n",
                    _attempts, (unsigned)AMS_MAX_ATTEMPTS);
      return false;
    }

    _remoteCmd    = svc->getCharacteristic(NimBLEUUID(AMS_REMOTE_CMD_UUID));
    _entityUpdate = svc->getCharacteristic(NimBLEUUID(AMS_ENTITY_UPDATE_UUID));
    if (!_entityUpdate) {
      Serial.println("[ams] entity update characteristic missing");
      return false;
    }

    // Subscribe BEFORE writing. Writing to Entity Update without an active
    // notification subscription earns AMS error 0xA0 (Invalid State), and the
    // registration is silently dropped.
    const bool sub = _entityUpdate->subscribe(
        true,
        [this](NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) {
          onEntityUpdate(d, n);
        });
    if (!sub) {
      Serial.println("[ams] could not subscribe to entity update");
      return false;
    }

    // Tell the phone which entity/attribute pairs we care about. It replies
    // with the current values immediately, then on every change.
    const uint8_t wantTrack[]  = {ENTITY_TRACK, TRACK_ARTIST, TRACK_ALBUM,
                                  TRACK_TITLE, TRACK_DURATION};
    const uint8_t wantPlayer[] = {ENTITY_PLAYER, PLAYER_NAME, PLAYER_PLAYBACK,
                                  PLAYER_VOLUME};
    _entityUpdate->writeValue(wantTrack, sizeof(wantTrack), true);
    _entityUpdate->writeValue(wantPlayer, sizeof(wantPlayer), true);

    _ready = true;
    _changed = true;
    Serial.printf("[ams] ready in %ums%s\n", (unsigned)(millis() - t0),
                  _remoteCmd ? "" : " (no remote command characteristic)");
    return true;
  }

  void reset() {
    _ready = false;
    _client = nullptr;
    _remoteCmd = nullptr;
    _entityUpdate = nullptr;
    _attempts = 0;
    _nextTry = 0;
    _title[0] = _artist[0] = _album[0] = _player[0] = 0;
    _duration = _elapsed = _rate = 0.0f;
    _volume = 0.0f;
    _haveVolume = false;
    _state = 0;
    _changed = true;
  }

  // ---- notification parsing ----------------------------------------------
  // Format: [EntityID][AttributeID][Flags][value bytes...]
  void onEntityUpdate(const uint8_t *d, size_t n) {
    if (n < 3) return;
    const uint8_t entity = d[0];
    const uint8_t attr   = d[1];
    const uint8_t flags  = d[2];
    const uint8_t *val   = d + 3;
    const size_t   len   = n - 3;

    // Bit 0 means the phone truncated the value to fit the notification. The
    // full text can be fetched from the Entity Attribute characteristic; for a
    // 240px screen the truncated version is already longer than we can draw,
    // so we take it as-is.
    (void)flags;

    if (entity == ENTITY_TRACK) {
      switch (attr) {
        case TRACK_ARTIST: setStr(_artist, sizeof(_artist), val, len); break;
        case TRACK_ALBUM:  setStr(_album,  sizeof(_album),  val, len); break;
        case TRACK_TITLE:  setStr(_title,  sizeof(_title),  val, len); break;
        case TRACK_DURATION: _duration = parseFloat(val, len); break;
        default: return;
      }
      _changed = true;
      return;
    }

    if (entity == ENTITY_PLAYER) {
      switch (attr) {
        case PLAYER_NAME: setStr(_player, sizeof(_player), val, len); break;
        case PLAYER_VOLUME:
          _volume = parseFloat(val, len);
          _haveVolume = true;
          break;
        case PLAYER_PLAYBACK: parsePlayback(val, len); break;
        default: return;
      }
      _changed = true;
    }
  }

  // "state,rate,elapsed" — three comma-separated numbers as text.
  void parsePlayback(const uint8_t *val, size_t len) {
    char buf[48];
    copyToBuf(buf, sizeof(buf), val, len);

    _state = atoi(buf);

    const char *p = strchr(buf, ',');
    if (!p) return;
    _rate = strtof(p + 1, nullptr);

    p = strchr(p + 1, ',');
    if (!p) return;
    _elapsed = strtof(p + 1, nullptr);
    _elapsedMs = millis();
  }

  // strtof, not sscanf: the ESP32 Arduino build commonly links the "nano"
  // formatting variant, where scanf's %f silently does nothing.
  static float parseFloat(const uint8_t *val, size_t len) {
    char buf[24];
    copyToBuf(buf, sizeof(buf), val, len);
    return strtof(buf, nullptr);
  }

  static void copyToBuf(char *dst, size_t cap, const uint8_t *src, size_t n) {
    if (n > cap - 1) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
  }

  // Terminator first, then characters. That ordering is what makes this safe
  // to call from the BLE task while the main loop is drawing: the string is
  // never left unterminated, so a concurrent reader can't run off the end.
  static void setStr(char *dst, size_t cap, const uint8_t *src, size_t n) {
    if (n > cap - 1) n = cap - 1;
    dst[n] = 0;
    for (size_t i = 0; i < n; i++) dst[i] = (char)src[i];
  }

  // ---- state -------------------------------------------------------------
  Bt *_bt = nullptr;

  NimBLEClient               *_client       = nullptr;
  NimBLERemoteCharacteristic *_remoteCmd    = nullptr;
  NimBLERemoteCharacteristic *_entityUpdate = nullptr;

  bool     _ready    = false;
  uint8_t  _attempts = 0;
  uint32_t _nextTry  = 0;

  char _title[64]  = {0};
  char _artist[48] = {0};
  char _album[48]  = {0};
  char _player[24] = {0};

  float    _duration  = 0.0f;
  float    _elapsed   = 0.0f;
  float    _rate      = 0.0f;
  uint32_t _elapsedMs = 0;
  float    _volume    = 0.0f;
  bool     _haveVolume = false;
  int      _state     = 0;   // 0 paused, 1 playing, 2 rewinding, 3 fast fwd

  volatile bool _changed = true;
};
