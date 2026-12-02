#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "Config.h"
#include "Clock.h"
#include "Settings.h"
#include "ApCreds.h"
#include <esp_random.h>

// ---------------------------------------------------------------------------
// Net — WiFi and time sync.
//
// Connecting is exactly the reference sketch, minus the blocking wait:
//
//     WiFi.mode(WIFI_STA);
//     WiFi.begin(ssid, password);
//     ... poll WiFi.status() until WL_CONNECTED
//
// That's it. The only reason it isn't a while-loop is that a 10-second freeze
// would stop rendering and touch polling dead.
//
// Scanning is ASYNC (WiFi.scanNetworks(true, ...), polled via
// WiFi.scanComplete() in update()). It used to be synchronous — passing
// `false` for the *async* argument, which despite an old comment calling it
// "blocking" on purpose, actually just meant "not async", i.e. the call sat
// there for the whole 2-3 second scan with touch, rendering and BLE all
// frozen. That was never the goal; it was a workaround for a real bug: an
// earlier async attempt shared one state enum between scanning and
// connecting, so starting a scan overwrote "Connecting" and the connection
// result was silently discarded. ESP32 also fails a scan outright if
// WiFi.begin() is still resolving — which is precisely what happened, since
// the watch auto-connects at boot and the WiFi screen scans the moment you
// open it.
//
// Scan state and connection state are separate variables (_scanInFlight /
// _scanRequested vs. _state), and update() returns before ever reaching the
// connection switch while a scan is outstanding — so the two still can't
// interact, which was the actual fix both times. What changed is that the
// scan itself no longer blocks the loop while it runs: WiFi.scanComplete()
// is polled once per update() instead, so a "looking for networks..." frame
// stays live and touch keeps working for the whole 2-3 seconds.
// ---------------------------------------------------------------------------
class Net {
public:
  enum class State : uint8_t { Idle, Connecting, Connected, Failed };

  struct Ap {
    char    ssid[33];
    int8_t  rssi;
    bool    secure;
    uint8_t auth;        // wifi_auth_mode_t — WPA3 here explains a lot
    uint8_t channel;
    uint8_t bssid[6];
  };

  static const uint8_t MAX_APS = 12;

  void begin(Settings *s, Clock *c) {
    _settings = s;
    _clock = c;

    // The Arduino status code (WL_DISCONNECTED etc.) is too coarse to debug
    // with — it says "no response" whether the AP is absent, the password is
    // wrong, or the band is unsupported. The IDF disconnect reason says
    // which. Registered up front regardless of radio state: it's just a
    // callback subscription, not something that depends on the interface
    // being up, and setEnabled(true) later must not re-register it.
    WiFi.onEvent(onStaDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

    // WiFi is on by default (see Settings::wifiEnabled), but a watch that's
    // had it switched off in Settings should boot with the radio down, the
    // same way Bt.h declines to advertise when btEnabled is false.
    _enabled = !s || s->wifiEnabled;
    if (!_enabled) {
      WiFi.mode(WIFI_OFF);
      Serial.println("[net] wifi disabled in settings - radio off");
      return;
    }

    configureRadio();

    Serial.printf("[net] mode=%d, free heap %u bytes%s\n",
                  (int)WiFi.getMode(), (unsigned)ESP.getFreeHeap(),
                  ESP.getFreeHeap() < 60000 ? "  <-- LOW, WiFi may fail" : "");

#ifdef WIFI_FORCE_SSID
    // The override has to bypass the saved-network check too, or it never
    // fires on a watch that has never had credentials entered — which is
    // exactly the situation you'd be using it in.
    Serial.println("[net] WIFI_FORCE_SSID is set, ignoring saved network");
    _connectAfterScan = true;
    requestScan();
#else
    if (_settings->wifiAuto && _settings->hasWifi()) {
      // Scan before the first connect. It costs ~3s at boot and buys the
      // target's channel, BSSID and security mode — without which a failure
      // is unattributable, as this exact bug demonstrated.
      _connectAfterScan = true;
      requestScan();
    }
#endif
  }

  // ---- radio enable --------------------------------------------------------
  // Mirrors Bt's enable()/disable()/toggle()/wanted() shape. Off means the
  // STA interface itself goes down — WiFi.mode(WIFI_OFF), not merely "not
  // connected" — so a disabled radio actually stops scanning and stops
  // trying to associate, instead of just hiding the state on screen while it
  // keeps working in the background.
  void setEnabled(bool on) {
    if (on == _enabled) return;
    _enabled = on;

    // While the hotspot is up it owns the radio, and _enabled only records
    // what the STA side should do once it stops. "Off" still means off:
    // switching Wi-Fi off in Settings takes the hotspot down with it rather
    // than leaving a network on the air behind a toggle that says it isn't.
    if (_hosting) {
      if (!on) stopHotspot();
      return;
    }

    if (!on) {
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      _state = State::Idle;
      _ntpSynced = false;
      _ntpRequested = false;
      _scanRequested = false;
      _apCount = 0;
      Serial.println("[net] radio off");
      return;
    }

    configureRadio();
    Serial.println("[net] radio on");
    if (_settings && _settings->wifiAuto && _settings->hasWifi()) {
      _connectAfterScan = true;
      requestScan();
    }
  }

  bool enabled() const { return _enabled; }

  // ---- connection --------------------------------------------------------
  void connect(const char *ssid, const char *pass) {
    if (!_enabled) return;   // nothing to associate with while the radio is off
    if (_hosting) return;    // the radio is an access point right now
#ifdef WIFI_FORCE_SSID
    // Hardcoded override for bench testing — see Config.h. Comment the define
    // out to go back to whatever the Settings app has saved.
    ssid = WIFI_FORCE_SSID;
    pass = WIFI_FORCE_PASS;
#endif
    if (!ssid || !ssid[0]) return;

    strncpy(_ssid, ssid, sizeof(_ssid) - 1);
    _ssid[sizeof(_ssid) - 1] = 0;
    strncpy(_pass, pass ? pass : "", sizeof(_pass) - 1);
    _pass[sizeof(_pass) - 1] = 0;

    _attempt = 0;
    _retryAtMs = 0;
    _ntpRequested = false;
    _ntpSynced = false;
    beginAttempt();
  }

  // One association attempt. Kept separate from connect() so a retry doesn't
  // reset the attempt counter and loop forever.
  void beginAttempt() {
    _attempt++;

    // An open network wants nullptr, not "" — an empty string makes the SDK
    // attempt a WPA handshake against a network that has none.
    const char *pass = _pass[0] ? _pass : nullptr;
    const Ap *a = findAp(_ssid);

    // BSSID pinning was tried and ruled out — attempts 3 and 4 failed
    // identically to the plain ones. Every attempt is plain begin() now, so
    // transmit power is the only thing varying between them.
    if (a) {
      Serial.printf("[net] connecting to \"%s\" (attempt %u/%u) ch%u %s %ddBm\n",
                    _ssid, _attempt, MAX_ATTEMPTS, a->channel,
                    authName(a->auth), (int)a->rssi);
      if (a->auth == WIFI_AUTH_WPA3_PSK) {
        Serial.println("[net]   -> WPA3-only. ESP32 cannot join this; the AP "
                       "needs a WPA2/WPA3 mixed mode or a 2.4GHz WPA2 SSID.");
      }
    } else {
      Serial.printf("[net] connecting to \"%s\" (attempt %u/%u) [no scan data]\n",
                    _ssid, _attempt, MAX_ATTEMPTS);
    }

    // Step the transmit power down on each retry.
    //
    // The failure signature points here: receive works perfectly (the scan
    // reads SSIDs, BSSIDs and RSSI at -56 dBm) while transmit fails (the AP
    // never completes auth). On a board with a small PCB antenna and a
    // modest regulator, full 19.5 dBm output can sag the supply enough to
    // distort the outgoing frame — the AP simply drops it, then reports
    // AUTH_EXPIRE when it gets tired of waiting.
    //
    // Laddering means one flash tells us not just whether power is the
    // problem but which level actually works. Pin it in Config.h afterwards.
    WiFi.setTxPower(txForAttempt(_attempt));

    WiFi.begin(_ssid, pass);

    Serial.printf("[net]   tx power %.2f dBm\n", WiFi.getTxPower() / 4.0f);

    _state = State::Connecting;
    _attemptStartedMs = millis();
  }

  // Scan results we already hold, if this SSID was among them.
  const Ap *findAp(const char *ssid) const {
    for (uint8_t i = 0; i < _apCount; i++) {
      if (strcmp(_aps[i].ssid, ssid) == 0) return &_aps[i];
    }
    return nullptr;
  }

  // wifi_power_t is in quarter-dBm units, hence the /4 when printing.
  static wifi_power_t txForAttempt(uint8_t n) {
#ifdef WIFI_TX_POWER
    (void)n;
    return WIFI_TX_POWER;      // pinned in Config.h once the level is known
#else
    switch (n) {
      case 1:  return WIFI_POWER_11dBm;   // the default, i.e. the suspect: 19.5
      case 2:  return WIFI_POWER_11dBm;
      case 3:  return WIFI_POWER_8_5dBm;
      default: return WIFI_POWER_8_5dBm;    // the value from the report
    }
#endif
  }

  static const char *authName(uint8_t m) {
    switch (m) {
      case WIFI_AUTH_OPEN:            return "open";
      case WIFI_AUTH_WEP:             return "WEP";
      case WIFI_AUTH_WPA_PSK:         return "WPA-PSK";
      case WIFI_AUTH_WPA2_PSK:        return "WPA2-PSK";
      case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/WPA2-PSK";
      case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
      case WIFI_AUTH_WPA3_PSK:        return "WPA3-PSK";
      case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/WPA3-PSK";
      case WIFI_AUTH_WAPI_PSK:        return "WAPI-PSK";
      default:                        return "unknown";
    }
  }

  void disconnect() {
    if (_hosting) return;   // no STA connection to drop; Stop ends the hotspot
    WiFi.disconnect(true);
    _state = State::Idle;
    _ntpSynced = false;
    Serial.println("[net] disconnected");
  }

  State state() const { return _state; }
  bool connected() const { return _state == State::Connected; }

  // ---- deep-sleep modem sleep ---------------------------------------------
  // configureRadio() pins WiFi.setSleep(false) permanently — see the comment
  // there — because modem sleep's extra latency was flaky during association.
  // Deep sleep only ever calls this once already Connected (never mid-scan or
  // mid-attempt), so DTIM-interval receive delay is the only cost paid here,
  // not association risk. deepSleepResume() puts it back to the association-
  // safe setting before anything reconnects.
  void deepSleepPause() {
    if (_state == State::Connected) WiFi.setSleep(true);
  }
  void deepSleepResume() {
    WiFi.setSleep(false);
  }

  const char *stateText() const {
    if (_hosting) return "hotspot on";
    if (!_enabled) return "off";
    switch (_state) {
      case State::Idle:       return "not connected";
      case State::Connecting: return "connecting...";
      case State::Connected:  return "connected";
      case State::Failed:     return _failReason;
    }
    return "?";
  }

  // Returns our own buffer. WiFi.SSID() hands back a temporary String, so
  // returning its c_str() was a dangling pointer waiting to bite.
  const char *ssid() const { return _ssid; }

  IPAddress ip() const { return WiFi.localIP(); }
  int8_t rssi() const { return (int8_t)WiFi.RSSI(); }

  // ---- hotspot -------------------------------------------------------------
  // The watch as its own access point, for the dev server when there is no
  // router — see docs/hotspot.md.
  //
  // AP-ONLY, NOT AP+STA. Starting the hotspot drops any router connection and
  // stopping it brings the STA side back exactly as setEnabled(true) would.
  // Running both at once would pin the AP to the router's channel and let a
  // background reconnect or scan knock the phone off the hotspot — and this
  // file already learned twice what happens when two things steer the radio.
  //
  // _hosting is a separate flag, NOT a fifth State. State describes the STA
  // connection; overloading it is the shared-enum mistake the scan bug came
  // from. update(), connect() and requestScan() all refuse while hosting.
  //
  // Returns nullptr on success or a short reason for a toast.
  const char *startHotspot() {
    if (_hosting) return nullptr;

    const uint32_t heap = ESP.getFreeHeap();
    if (heap < WEB_AP_MIN_HEAP) {
      Serial.printf("[net] hotspot refused: %u bytes free, need %u\n",
                    (unsigned)heap, (unsigned)WEB_AP_MIN_HEAP);
      return "low memory";
    }

    // Stand the STA side down completely. Pending scan/connect intent is
    // dropped rather than deferred — stopHotspot() re-derives it from
    // Settings, the same way setEnabled(true) does.
    _scanRequested    = false;
    _connectAfterScan = false;
    _retryAtMs        = 0;
    if (_scanInFlight) { WiFi.scanDelete(); _scanInFlight = false; }
    if (_enabled) WiFi.disconnect(true);
    _state        = State::Idle;
    _ntpRequested = false;
    _ntpSynced    = false;   // as disconnect() does; resyncs after stopHotspot()

    WiFi.mode(WIFI_AP);

    uint8_t mac[6] = {0};
    WiFi.softAPmacAddress(mac);
    if (!ApCreds::ssidFor(mac, WEB_AP_SSID_PREFIX, _apSsid, sizeof(_apSsid)) ||
        !ApCreds::makePass(hwRandom, _apPass, sizeof(_apPass))) {
      restoreAfterHotspot();
      return "bad hotspot name";
    }

    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1),
                      IPAddress(255, 255, 255, 0));
    if (!WiFi.softAP(_apSsid, _apPass, WEB_AP_CHANNEL, 0 /* not hidden */,
                     WEB_AP_MAX_CLIENTS)) {
      Serial.println("[net] softAP() refused");
      restoreAfterHotspot();
      return "hotspot failed";
    }
    // After softAP(), once the AP interface is actually running. Same
    // supply-sag reasoning as txForAttempt(): full power on this board's
    // regulator has distorted transmit before, and beacons are transmit.
    WiFi.setTxPower(WEB_AP_TX_POWER);

    _hosting = true;
    Serial.printf("[net] hotspot \"%s\" up on %s ch%u, heap %u -> %u\n",
                  _apSsid, WiFi.softAPIP().toString().c_str(),
                  (unsigned)WEB_AP_CHANNEL, (unsigned)heap,
                  (unsigned)ESP.getFreeHeap());
    return nullptr;
  }

  void stopHotspot() {
    if (!_hosting) return;
    WiFi.softAPdisconnect(true);
    _hosting = false;
    _apPass[0] = 0;   // single-use; never shown again once the network is gone
    Serial.println("[net] hotspot down");
    restoreAfterHotspot();
  }

  bool        hosting()   const { return _hosting; }
  const char *apSsid()    const { return _hosting ? _apSsid : ""; }
  const char *apPass()    const { return _hosting ? _apPass : ""; }
  uint8_t     apClients() const {
    return _hosting ? (uint8_t)WiFi.softAPgetStationNum() : 0;
  }

  // The address a browser should use: the AP's own while hosting, the DHCP
  // lease otherwise. Read live from the radio in both cases.
  IPAddress serveIp() const {
    return _hosting ? WiFi.softAPIP() : WiFi.localIP();
  }

  // ---- scanning ----------------------------------------------------------
  // Asks for a scan. The actual scan starts on a later update() so the
  // caller gets one frame on screen first, and then runs asynchronously —
  // see startScan() — so the watch stays responsive for its whole duration.
  void requestScan() {
    if (!_enabled) return;   // no radio to scan with
    // AP-only mode cannot scan. Whatever the last scan found stays in _aps,
    // which is deliberate: it is the list a phone on the hotspot picks from.
    if (_hosting) return;
    _scanRequested = true;
    _scanRequestedMs = millis();
  }

  // True from requestScan() until collectScanResults() (or a final failure)
  // lands — covers both the ~100ms pre-scan delay and the scan itself, so the
  // WifiList screen shows "looking for networks..." for the whole stretch
  // instead of just the first 100ms of it.
  bool scanning() const { return _scanRequested || _scanInFlight; }
  // "0 networks" and "the driver refused" look identical in the UI otherwise,
  // and they need completely different fixes.
  bool scanFailed() const { return _scanFailed; }
  uint8_t apCount() const { return _apCount; }
  const Ap &ap(uint8_t i) const { return _aps[i < _apCount ? i : 0]; }

  // ---- ntp ---------------------------------------------------------------
  bool ntpSynced() const { return _ntpSynced; }
  void requestNtp() {
    if (_state != State::Connected) return;
    _ntpRequested = false;
    _ntpSynced = false;
  }

  // ---- pump --------------------------------------------------------------
  // Returns true when something changed that the UI should repaint for.
  bool update(uint32_t now) {
    // Hotspot first: while it is up, nothing here may touch the radio — no
    // scans, no reconnects, no NTP. That is the whole reason it is AP-only.
    if (_hosting) return false;
    if (!_enabled) return false;   // radio is down; nothing to pump
    bool changed = false;

    // A pending scan waits ~100ms so the "scanning..." frame has been drawn
    // and flushed before startScan() touches the radio — WiFi.scanNetworks(),
    // even the async form, stalls the loop for a handful of ms while it hands
    // the request to the driver.
    if (_scanRequested && elapsed(now, _scanRequestedMs, 100)) {
      _scanRequested = false;
      _scanRetried = false;   // fresh scan gets its own one-shot retry budget
      startScan();
      return true;
    }

    // A scan is in flight. WiFi.scanComplete() is the async poll: -1 means
    // still running, -2 means the driver refused it, >=0 is the network
    // count. Checked every update() so the loop keeps rendering and polling
    // touch the whole time the radio is off doing the scan — this is the
    // actual fix for the multi-second freeze doScan() used to cause, since
    // WiFi.scanNetworks(true, ...) (this file used to pass false, i.e.
    // synchronous, despite the misleading "blocking" comment that used to be
    // here) hands the scan to the driver and returns immediately instead of
    // blocking until it finishes.
    if (_scanInFlight) {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) return false;   // still going, nothing to do

      if (n == WIFI_SCAN_FAILED) {
        // Bouncing the interface clears whatever state it was stuck in; one
        // retry is enough in practice. Same recovery doScan() used to do,
        // just reached from the poll instead of inline.
        if (!_scanRetried) {
          _scanRetried = true;
          Serial.println("[net] scan refused, resetting radio and retrying");
          WiFi.mode(WIFI_OFF);
          delay(100);
          WiFi.mode(WIFI_STA);
          WiFi.setSleep(false);
          delay(200);
          startScan();
          return true;
        }
        Serial.println("[net] scan refused twice, giving up");
        _scanFailed = true;
        _apCount = 0;
        _scanInFlight = false;
      } else {
        collectScanResults(n);
        _scanInFlight = false;
      }

      if (_connectAfterScan) {
        _connectAfterScan = false;
#ifdef WIFI_FORCE_SSID
        connect(nullptr, nullptr);
#else
        connect(_settings->wifiSsid, _settings->wifiPass);
#endif
      }
      return true;
    }

    switch (_state) {
      case State::Connecting: {
        wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) {
          _state = State::Connected;
          Serial.printf("[net] connected on attempt %u, IP %s\n",
                        _attempt, WiFi.localIP().toString().c_str());
          changed = true;
          break;
        }

        // Waiting out the gap between attempts. The radio needs a moment
        // after a failed auth before it will cleanly try again.
        if (_retryAtMs) {
          if (elapsed(now, _retryAtMs, 0)) { _retryAtMs = 0; beginAttempt(); }
          break;
        }

        if (elapsed(now, _attemptStartedMs, ATTEMPT_TIMEOUT_MS)) {
          if (_attempt < MAX_ATTEMPTS) {
            // A single AUTH_EXPIRE (reason 2) on the first try is routine on
            // ESP32 — the AP just didn't answer the auth frame in time. It
            // almost always associates on a retry, which is the thing that
            // went missing when auto-reconnect was removed.
            Serial.println("[net] no association, retrying");
            WiFi.disconnect();
            _retryAtMs = now + RETRY_GAP_MS;
          } else {
            _failReason = reasonFor(st);
            Serial.printf("[net] gave up after %u attempts: %s (status %d)\n",
                          _attempt, _failReason, (int)st);
            WiFi.disconnect();
            _state = State::Failed;
            changed = true;
          }
        }
        break;
      }

      case State::Connected: {
        if (WiFi.status() != WL_CONNECTED) {
          Serial.println("[net] connection lost");
          _state = State::Idle;
          _ntpSynced = false;
          return true;
        }
        changed |= pumpNtp(now);
        break;
      }

      default:
        break;
    }

    return changed;
  }

private:
  // Everything begin() sets on the radio itself, factored out so
  // setEnabled(true) can redo it after WIFI_OFF without duplicating the
  // comments that explain why each call is here. WiFi.mode(WIFI_OFF) resets
  // this configuration, so it has to be re-applied every time the radio
  // comes back up, not just once at boot.
  void configureRadio() {
    WiFi.mode(WIFI_STA);

    // NOT setAutoReconnect(true). That was the scan bug: after a failed
    // connect the SDK retries the association forever in the background, and
    // esp_wifi_scan_start refuses to run while the STA is mid-connect — it
    // returns WIFI_SCAN_FAILED (-2) instantly, which is exactly what the
    // serial log showed. WiFi.disconnect() doesn't help; auto-reconnect just
    // re-arms. We drive reconnection ourselves in update() instead, so there
    // is exactly one thing steering the radio.
    WiFi.setAutoReconnect(false);

    // Modem sleep introduces enough latency to make association flaky on some
    // APs. A watch this size isn't winning on power anyway.
    WiFi.setSleep(false);

    // Default is a fast scan: take the first BSSID advertising the SSID and
    // stop looking. On a mesh or an extender that can mean trying to auth
    // against the weakest radio in the house. Sweep every channel and pick
    // the strongest instead — this is a common cure for AUTH_EXPIRE.
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);

    // Arduino core 3.x refuses anything below WPA2 by default. Routers in
    // WPA/WPA2 mixed mode get rejected before the handshake even starts.
    WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);
  }

  // Puts the radio back the way the user left it: STA with auto-connect if
  // Wi-Fi is enabled, fully off if it is not. configureRadio() re-applies
  // everything WIFI_OFF / a mode change resets.
  void restoreAfterHotspot() {
    if (!_enabled) {
      WiFi.mode(WIFI_OFF);
      return;
    }
    configureRadio();
    if (_settings && _settings->wifiAuto && _settings->hasWifi()) {
      _connectAfterScan = true;
      requestScan();
    }
  }

  static uint32_t hwRandom() { return esp_random(); }

  // Per attempt, not overall. 8s is comfortably longer than a successful
  // association takes; four tries covers the flaky-first-auth case without
  // leaving the user staring at "connecting..." forever.
  static const uint32_t ATTEMPT_TIMEOUT_MS = 8000;
  static const uint8_t  MAX_ATTEMPTS       = 4;
  // Long enough for WiFi.disconnect() to actually land. Re-arming too soon is
  // what produces "sta is connecting, cannot set config" — the begin() is
  // rejected and the attempt silently reuses the previous config.
  static const uint32_t RETRY_GAP_MS       = 1000;
  static const uint32_t NTP_TIMEOUT_MS     = 15000;

  // Every elapsed-time test in this file goes through here. Plain unsigned
  // subtraction is only safe when `since` is genuinely in the past, and a
  // blocking call inside update() breaks that assumption — the difference
  // wraps to ~4.3 billion and every timeout fires at once. The signed cast
  // makes a future timestamp read as negative, which is the sane answer.
  static bool elapsed(uint32_t now, uint32_t since, uint32_t ms) {
    return (int32_t)(now - since) >= (int32_t)ms;
  }

  // Fires the scan and returns immediately. Actual results are picked up
  // later by update()'s _scanInFlight poll via WiFi.scanComplete() — this
  // used to be one function (doScan()) that called WiFi.scanNetworks(false,
  // ...) and blocked on it for the whole 2-3 second scan, freezing touch,
  // rendering and BLE the entire time. The `false` there is the `async`
  // argument, not a "blocking" flag despite the comment that used to sit on
  // that line — passing false is what turned this into a synchronous call.
  // async=true here is the actual fix: it hands the request to the driver
  // and returns in a few ms, and the driver reports progress through
  // WiFi.scanComplete() instead of a return value.
  void startScan() {
    Serial.println("[net] scanning...");

    // Stand the radio down first. A scan is rejected outright if the STA is
    // still trying to associate, and an abandoned connect attempt is the
    // normal state to be in when you open the WiFi screen to go find a
    // different network.
    if (_state == State::Connecting || _state == State::Failed) {
      WiFi.disconnect(false, false);
      delay(100);
      if (_state == State::Connecting) _state = State::Idle;
    }
    WiFi.scanDelete();

    WiFi.scanNetworks(true /* async */, true /* show hidden */);
    _scanInFlight = true;
    // NOT resetting _scanRetried here — this function is also called for the
    // one-shot retry after WIFI_SCAN_FAILED, and resetting it there would let
    // a scan that fails twice in a row retry forever. Only the fresh,
    // user-requested path (below, in update()) clears it.
  }

  // Called once WiFi.scanComplete() reports n >= 0 fresh results.
  void collectScanResults(int n) {
    Serial.printf("[net] %d networks\n", n);
    _scanFailed = false;

    _apCount = 0;
    for (int i = 0; i < n && _apCount < MAX_APS; i++) {
      String s = WiFi.SSID(i);
      if (s.length() == 0) continue;         // hidden, nothing to tap

      // Mesh systems advertise one SSID from several radios; without this the
      // list is five copies of the same network.
      bool dup = false;
      for (uint8_t j = 0; j < _apCount; j++) {
        if (s.equals(_aps[j].ssid)) { dup = true; break; }
      }
      if (dup) continue;

      strncpy(_aps[_apCount].ssid, s.c_str(), sizeof(_aps[0].ssid) - 1);
      _aps[_apCount].ssid[sizeof(_aps[0].ssid) - 1] = 0;
      Ap &a = _aps[_apCount];
      a.rssi    = (int8_t)WiFi.RSSI(i);
      a.auth    = (uint8_t)WiFi.encryptionType(i);
      a.secure  = (a.auth != WIFI_AUTH_OPEN);
      a.channel = (uint8_t)WiFi.channel(i);
      const uint8_t *b = WiFi.BSSID(i);
      if (b) memcpy(a.bssid, b, 6); else memset(a.bssid, 0, 6);

      // The security mode is the thing worth reading here: an ESP32 cannot
      // join a WPA3-only network, and the failure it produces looks exactly
      // like a bad password.
      Serial.printf("  %-22s %4d dBm  ch%-3u %-14s %02X:%02X:%02X:%02X:%02X:%02X\n",
                    a.ssid, a.rssi, a.channel, authName(a.auth),
                    a.bssid[0], a.bssid[1], a.bssid[2],
                    a.bssid[3], a.bssid[4], a.bssid[5]);
      _apCount++;
    }
    WiFi.scanDelete();
  }

  bool pumpNtp(uint32_t now) {
    if (!_ntpRequested) {
      configTime(0, 0, NTP_SERVER_1, NTP_SERVER_2);
      _ntpRequested = true;
      _ntpStartedMs = now;
      return false;
    }
    if (_ntpSynced || !elapsed(now, _lastNtpCheckMs, 500)) return false;
    _lastNtpCheckMs = now;

    // The SDK's clock starts at 1970, so any plausible modern epoch means
    // SNTP has answered.
    time_t t = time(nullptr);
    if (t > 1700000000L) {
      _clock->setFromUtc((uint32_t)t, _settings->effectiveTzMinutes());
      _ntpSynced = true;
      Serial.println("[net] time synced");
      return true;
    }
    if (elapsed(now, _ntpStartedMs, NTP_TIMEOUT_MS)) {
      _ntpRequested = false;      // retry
      _ntpStartedMs = now;
    }
    return false;
  }

  static const char *reasonFor(wl_status_t st) {
    switch (st) {
      case WL_NO_SSID_AVAIL:  return "network not found";
      case WL_CONNECT_FAILED: return "wrong password";
      case WL_CONNECTION_LOST:return "connection lost";
      case WL_DISCONNECTED:   return lastReasonText();
      default:                return "failed";
    }
  }

  // Fires on every association failure, with the IDF's reason code. This is
  // the log line that actually identifies the problem.
  // Defined in-class, so it is implicitly inline and its function-local
  // static is shared across translation units. A plain static member would
  // need an out-of-line definition, which a header-only class can't have.
  static const char *&lastReasonText() {
    static const char *v = "no response";
    return v;
  }

  static void onStaDisconnected(WiFiEvent_t, WiFiEventInfo_t info) {
    uint8_t r = info.wifi_sta_disconnected.reason;
    const char *&txt = lastReasonText();
    switch (r) {
      case 201: txt = "AP not found";      break;  // NO_AP_FOUND
      case 202: txt = "auth failed";       break;  // AUTH_FAIL
      case 203: txt = "assoc failed";      break;  // ASSOC_FAIL
      case 204: txt = "handshake timeout"; break;
      case 205: txt = "connection failed"; break;
      case 15:  txt = "wrong password";    break;  // 4WAY_HANDSHAKE_TIMEOUT
      case 2:   txt = "auth expired";      break;
      default:  txt = "disconnected";      break;
    }
    Serial.printf("[net] disconnect reason %u (%s)\n", r, txt);
    if (r == 201) {
      Serial.println("[net]   -> SSID not on air. Check spelling, and note "
                     "ESP32 is 2.4GHz only: a 5GHz-only SSID is invisible.");
    } else if (r == 202 || r == 15) {
      Serial.println("[net]   -> AP answered but rejected us: password.");
    }
  }

  Settings *_settings = nullptr;
  Clock    *_clock    = nullptr;

  bool        _enabled = true;   // radio on/off, independent of connection state
  State       _state = State::Idle;
  char        _ssid[33] = {0};
  char        _pass[65] = {0};   // kept so a retry doesn't need the caller
  const char *_failReason = "failed";
  uint32_t    _attemptStartedMs = 0;
  uint32_t    _retryAtMs = 0;
  uint8_t     _attempt = 0;

  Ap       _aps[MAX_APS];
  uint8_t  _apCount = 0;
  bool     _scanRequested = false;
  bool     _scanInFlight  = false;   // true between startScan() and a scanComplete() result
  bool     _scanRetried   = false;   // one retry per scan on WIFI_SCAN_FAILED, see update()
  bool     _scanFailed = false;
  bool     _connectAfterScan = false;
  uint32_t _scanRequestedMs = 0;

  bool     _ntpRequested = false;
  bool     _ntpSynced    = false;
  uint32_t _ntpStartedMs = 0;
  uint32_t _lastNtpCheckMs = 0;

  bool     _hosting = false;
  char     _apSsid[33] = {0};
  char     _apPass[ApCreds::PASS_LEN + 1] = {0};
};
