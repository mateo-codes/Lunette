#pragma once
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#include "Config.h"
#include "Settings.h"

// Apple Notification Center Service. Here rather than in Ancs.h because the
// advertising data below solicits it; Ancs.h includes this file.
#ifndef ANCS_SERVICE_UUID
#define ANCS_SERVICE_UUID "7905F431-B5CE-4E99-A40F-4B1E122D00D0"
#endif

// ---------------------------------------------------------------------------
// Bt — BLE HID media remote, on NimBLE-Arduino.
//
// The watch advertises as a Human Interface Device exposing a single Consumer
// Control report: play/pause, next, previous, volume, mute, and the two
// transport keys. iOS, Android, macOS and Windows all have a HID stack built
// in, so there is nothing to install on the phone — you pair it from Settings
// like a keyboard and it drives whatever is playing.
//
// WHY THIS LIBRARY AND NOT THE CORE'S BLE. arduino-esp32 3.3.0 changed the
// default BLE stack to NimBLE, and the core's BLEHIDDevice keeps its HOGP
// enumeration fixes behind `#if CONFIG_BLUEDROID_ENABLED`. Read that literally:
// on a 3.3.0 build the code that makes the CCCD writable during HID enumeration
// does not exist. The phone bonds, connects, never subscribes, and every key
// press comes back ERROR_NO_SUBSCRIBER. h2zero's NimBLEHIDDevice implements
// that properly, which is the entire reason for the dependency.
//
// REQUIRES: NimBLE-Arduino 2.x (Library Manager -> "NimBLE-Arduino"). The 2.x
// API is a hard break from 1.x — setReportMap/getInputReport used to be
// reportMap/inputReport, setScanResponse is now enableScanResponse, and the
// callbacks all take a NimBLEConnInfo&. Code written against 1.x will not
// compile here, and most tutorials online are still 1.x.
//
// DO NOT also include the core's <BLEDevice.h> anywhere in this project.
// NimBLEDevice.h #defines BLEDevice, BLECharacteristic and friends as aliases
// onto its own types; pulling in both gives you a wall of redefinition errors.
//
// WHAT THIS CANNOT DO. HID is one-way: eight bits leave the watch and nothing
// comes back. No track title, no artist, no elapsed time, no idea whether music
// is even playing. Getting any of that means AMS, where the phone is the GATT
// server and the watch reads from it — the next step after this, and much
// easier from here now that we're on NimBLE.
//
// THREADING. Callbacks arrive on the NimBLE host task and only ever set a flag.
// Every call back into the stack happens in update(), on the main loop.
// ---------------------------------------------------------------------------
class Bt {
public:
  enum class State : uint8_t { Off, Discoverable, Connected, Failed };

  // Why we're in State::Failed. These are not the same problem.
  enum class Fail : uint8_t { None, LowHeap, LastBootCrashed };

  // Bit positions in the Consumer Control report. These MUST stay in the same
  // order as the usages in the report map below — the descriptor is what tells
  // the host which bit means what, so the two are one definition in two places.
  enum class Media : uint8_t {
    Next = 0, Prev = 1, PlayPause = 2, Mute = 3,
    VolUp = 4, VolDown = 5, FastForward = 6, Rewind = 7
  };

  void begin(Settings *s) {
    _cfg = s;
    makeName();
    if (!_cfg || !_cfg->btEnabled) return;

    if (_cfg->btStarting()) {
      // The breadcrumb from last boot is still set, so that boot never got past
      // bringing BLE up. Refuse to walk into it again — otherwise this is a
      // reboot loop with no way in to switch it off.
      Serial.println("[bt] last start did not complete - not auto-starting.");
      Serial.println("[bt] turn it on by hand in Settings > Bluetooth to retry.");
      _cfg->setBtStarting(false);
      _state = State::Failed;
      _fail  = Fail::LastBootCrashed;
      return;
    }
    _want = true;
  }

  // ---- intent ------------------------------------------------------------
  // Cheap and safe from a tap handler. Nothing touches the radio until update().
  void enable() {
    _want = true;
    if (_state == State::Failed) {
      _state = State::Off;
      _fail  = Fail::None;
    }
  }
  void disable() { _want = false; }
  void toggle()  { if (_want) disable(); else enable(); }

  // ---- deep-sleep pause/resume --------------------------------------------
  // Lighter than disable()/enable(): those clear `_want`, which is the user's
  // "Bluetooth on/off" preference and would make wakeUp() have to remember
  // whether BLE was actually supposed to come back. deepSleepPause() instead
  // just stops advertising for as long as the radio saves power doing so,
  // leaving `_want` and any live connection's bond alone. A connected central
  // does get dropped (stopAdvertising() disconnects it if one is attached).
  //
  // _pausedForSleep is what makes the pause actually stick. Without it,
  // stopAdvertising() sets _state back to Off, and update()'s own reconcile
  // step reads "_want still true, _state == Off" as "disconnected, please
  // retry" and re-arms advertising on the very next loop tick — observed on
  // hardware as the phone reconnecting and re-subscribing a few seconds into
  // what should have been a quiet deep sleep. Setting this flag makes step 3
  // of update() stand down entirely until deepSleepResume() clears it.
  void deepSleepPause() {
    if (_want && _state != State::Off) stopAdvertising();
    _pausedForSleep = true;
  }
  void deepSleepResume() {
    _pausedForSleep = false;
    if (_want) startAdvertising();
  }

  bool  wanted()    const { return _want; }
  State state()     const { return _state; }
  bool  connected() const { return _state == State::Connected; }
  bool  paired()    const { return _paired; }

  // Connected is enough to try. Whether the key lands is reported by notify()
  // itself, so there's no reason to pre-emptively refuse to send.
  bool ready() const { return _state == State::Connected; }

  // True once the host has written the CCCD on the input report. Until this
  // happens no media key can arrive, however connected everything looks. This
  // is the single most useful bit of state in the whole class.
  bool subscribed() const { return _subscribed; }

  // NimBLE supports bonds properly, unlike the Bluedroid-only path this used
  // to depend on. Kept as a hook in case the stack changes again.
  static bool bondMgmtAvailable() { return true; }

  const char *name()    const { return _name; }
  const char *address() const { return _ready ? _addr : ""; }

  // Exposed for Ams.h and Ancs.h. AMS and ANCS need a GATT *client* toward the
  // phone over this same connection — the phone is the server, we read from it
  // — and NimBLEServer::getClient(connHandle) is how that role reversal is
  // done. Go through peerClient() below rather than calling it directly.
  NimBLEServer *server()     const { return _server; }
  uint16_t      connHandle() const { return _connHandle; }

  // The GATT client toward the phone, for Ams.h and Ancs.h. Use this, NOT
  // server()->getClient(): NimBLE keeps ONE client per server, and every
  // getClient() call runs deleteServices() on it — so a second caller on the
  // same connection frees the first one's remote characteristics under it
  // (dangling pointers, and its notifications stop). Here getClient() runs
  // once per connection handle. Main loop only.
  NimBLEClient *peerClient() {
    const uint16_t h = _connHandle;
    if (!_server || h == BLE_HS_CONN_HANDLE_NONE) return nullptr;
    if (!_peerClient || _peerHandle != h) {
      _peerClient = _server->getClient(h);
      _peerHandle = _peerClient ? h : BLE_HS_CONN_HANDLE_NONE;
    }
    return _peerClient;
  }

  const char *stateText() const {
    switch (_state) {
      case State::Off:          return "off";
      case State::Discoverable: return "ready to pair";
      case State::Connected:
        // "Connected" without a subscription is the failure that looks like
        // success, so it gets its own words.
        return _subscribed ? "connected" : "connected, not subscribed";
      default:
        return (_fail == Fail::LowHeap) ? "unavailable (low memory)"
                                        : "off after a crash - tap to retry";
    }
  }

  bool consumeChange() {
    bool c = _changed;
    _changed = false;
    return c;
  }

  // ---- media keys --------------------------------------------------------
  // A HID key is a press AND a release; a host that only sees the press treats
  // the button as stuck down. The release is deferred to update() rather than
  // done with delay() here, because this runs from a tap handler and 20ms of
  // delay() in the input path is 20ms of frozen UI.
  bool sendMedia(Media m) {
    if (!ready() || !_input) return false;

    _report = (uint8_t)(1u << (uint8_t)m);
    // NimBLE's notify() returns whether it actually went out — much better than
    // the core library, where it returns void and fails silently.
    const bool ok = _input->notify(&_report, 1);
    if (!ok) {
      Serial.printf("[bt] key bit %u REJECTED (subscribed=%d)\n",
                    (unsigned)m, (int)_subscribed);
    }
    _releaseAt = millis() + BT_HID_HOLD_MS;
    return ok;
  }

  // ---- pump --------------------------------------------------------------
  void update(uint32_t now) {
    // 1. Drain events posted by the NimBLE host task.
    if (_connEvent) {
      _connEvent = false;
      _state = State::Connected;
      _resumeAt = 0;
      _changed = true;
      Serial.printf("[bt] host connected (heap %u, %d bond(s))\n",
                    (unsigned)ESP.getFreeHeap(), NimBLEDevice::getNumBonds());
    }
    if (_authEvent) {
      _authEvent = false;
      _changed = true;
      Serial.printf("[bt] link %s\n", _paired ? "encrypted" : "NOT encrypted");
    }
    if (_subEvent) {
      _subEvent = false;
      _changed = true;
      Serial.printf("[bt] host %s the input report\n",
                    _subscribed ? "SUBSCRIBED to" : "unsubscribed from");
    }
    if (_discEvent) {
      _discEvent = false;
      _paired = false;
      _subscribed = false;   // CCCD state is per-connection, not per-bond
      // NimBLE reuses handle values, so the next connection may well get the
      // same one; its remote database must still be discovered afresh.
      _peerClient = nullptr;
      _peerHandle = BLE_HS_CONN_HANDLE_NONE;
      Serial.println("[bt] host disconnected");
      if (_want) {
        _state = State::Discoverable;
        _resumeAt = now + BT_RESUME_MS;   // let the link finish tearing down
      } else {
        _state = State::Off;
        _resumeAt = 0;
      }
      _changed = true;
    }

    // 2. Release a held key.
    if (_releaseAt && now >= _releaseAt) {
      _releaseAt = 0;
      _report = 0;
      if (_input && ready()) _input->notify(&_report, 1);
    }

    // 3. Reconcile actual state with intent. Skipped while _pausedForSleep is
    //    set — otherwise this is exactly the reconnect-after-disconnect path,
    //    and it would re-arm advertising within one loop tick of
    //    deepSleepPause() stopping it, which defeats the entire point of the
    //    pause (and was observed doing exactly that: the phone reconnecting
    //    and re-subscribing seconds into what should have been a quiet
    //    deep sleep).
    if (_pausedForSleep) {
      // do nothing — deepSleepResume() is the only way out of this
    } else if (_want) {
      if (_state == State::Off) {
        startAdvertising();
      } else if (_state == State::Discoverable && _resumeAt && now >= _resumeAt) {
        _resumeAt = 0;
        _advertising->start();
      }
    } else if (_state == State::Discoverable || _state == State::Connected) {
      stopAdvertising();
    }
  }

  void setBatteryLevel(uint8_t pct) {
    if (pct > 100) pct = 100;
    _batteryPct = pct;
    // Second arg is "notify" — only meaningful once someone is listening.
    if (_ready && _hid) _hid->setBatteryLevel(_batteryPct, connected());
  }

  // Clears every bond stored in NVS. A bond is invisible state held on BOTH
  // sides: reflash the watch and it loses its half, after which the phone
  // reconnects, silently fails to encrypt, and every button does nothing while
  // the screen cheerfully reads "connected". Clearing here plus "Forget This
  // Device" on the phone is the cure.
  uint8_t forgetPairings() {
    if (!_ready) return 0;
    const int n = NimBLEDevice::getNumBonds();
    if (n <= 0) return 0;
    NimBLEDevice::deleteAllBonds();
    Serial.printf("[bt] cleared %d bond(s)\n", n);
    _changed = true;
    return (uint8_t)n;
  }

  uint8_t bondCount() const {
    if (!_ready) return 0;
    const int n = NimBLEDevice::getNumBonds();
    return (n > 0) ? (uint8_t)n : 0;
  }

private:
  // ---- name --------------------------------------------------------------
  // Suffixed from the efuse MAC so two watches on a bench are distinguishable
  // in the phone's pairing list. Read from efuse, so it works with radios down.
  void makeName() {
    uint64_t mac = ESP.getEfuseMac();
    snprintf(_name, sizeof(_name), "%s-%04X",
             BT_NAME_PREFIX, (unsigned)(mac & 0xFFFF));
  }

  // ---- stack -------------------------------------------------------------
  bool initStack() {
    uint32_t heap = ESP.getFreeHeap();
    if (heap < BT_MIN_HEAP) {
      Serial.printf("[bt] not starting: %u bytes free, need %u\n",
                    (unsigned)heap, (unsigned)BT_MIN_HEAP);
      _fail = Fail::LowHeap;
      return false;
    }

    Serial.printf("[bt] init as %s (NimBLE, heap %u)\n", _name, (unsigned)heap);

    // Breadcrumb before touching the radio. If anything below panics, the next
    // boot finds this set and declines to auto-start. See Settings.h.
    if (_cfg) _cfg->setBtStarting(true);

    NimBLEDevice::init(_name);

    // Bonding, no MITM, Secure Connections, and no IO capability -> Just Works.
    // The phone shows a "Pair?" prompt with no passkey, which is correct for a
    // device with no keypad. Any other IO capability makes iOS demand a passkey
    // the watch can neither display nor accept.
    NimBLEDevice::setSecurityAuth(true /*bonding*/, false /*mitm*/, true /*sc*/);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    Serial.println("[bt]   .. security configured");

    _server = NimBLEDevice::createServer();
    _server->setCallbacks(new ServerCallbacks(this));
    // We re-arm advertising ourselves, on a timer, in update(). Two things
    // restarting the advertiser is one thing too many.
    _server->advertiseOnDisconnect(false);
    Serial.println("[bt]   .. server created");

    _hid = new NimBLEHIDDevice(_server);
    _input = _hid->getInputReport(BT_HID_REPORT_ID);
    _input->setCallbacks(new InputCallbacks(this));
    Serial.println("[bt]   .. hid device + input report created");

    _hid->setManufacturer("Lunette");
    // sig=0x02 means the vendor ID is a USB-IF ID. These values are the ones
    // the common ESP32 HID projects ship with and iOS is known to accept; a
    // host that dislikes your PnP block simply won't pair.
    _hid->setPnp(0x02, BT_HID_VID, BT_HID_PID, BT_HID_VERSION);
    _hid->setHidInfo(0x00, 0x01);   // country code 0, remote-wake capable

    // Not const: setReportMap takes a non-const pointer.
    uint8_t reportMap[] = {
      0x05, 0x0C,        // Usage Page (Consumer)
      0x09, 0x01,        // Usage (Consumer Control)
      0xA1, 0x01,        // Collection (Application)
      0x85, BT_HID_REPORT_ID,  //   Report ID
      0x15, 0x00,        //   Logical Minimum (0)
      0x25, 0x01,        //   Logical Maximum (1)
      0x75, 0x01,        //   Report Size (1 bit)
      0x95, 0x08,        //   Report Count (8) -> one byte, eight buttons
      0x09, 0xB5,        //   Usage (Scan Next Track)     -> bit 0
      0x09, 0xB6,        //   Usage (Scan Previous Track) -> bit 1
      0x09, 0xCD,        //   Usage (Play/Pause)          -> bit 2
      0x09, 0xE2,        //   Usage (Mute)                -> bit 3
      0x09, 0xE9,        //   Usage (Volume Increment)    -> bit 4
      0x09, 0xEA,        //   Usage (Volume Decrement)    -> bit 5
      0x09, 0xB3,        //   Usage (Fast Forward)        -> bit 6
      0x09, 0xB4,        //   Usage (Rewind)              -> bit 7
      0x81, 0x02,        //   Input (Data, Variable, Absolute)
      0xC0               // End Collection
    };
    _hid->setReportMap(reportMap, sizeof(reportMap));
    _hid->setBatteryLevel(_batteryPct);
    Serial.println("[bt]   .. report map set");

    // In NimBLE 2.x the server starts its services; NimBLEHIDDevice's own
    // startServices() is deprecated and calling it here would be redundant.
    _server->start();
    Serial.println("[bt]   .. services started");

    _advertising = NimBLEDevice::getAdvertising();
    // Advertising the HID service UUID (0x1812, SIG-assigned and fixed) is what
    // makes the phone list this as a pairable accessory rather than ignore it.
    _advertising->addServiceUUID(NimBLEUUID((uint16_t)0x1812));
    _advertising->setAppearance(BT_HID_APPEARANCE);
    _advertising->setName(_name);
    _advertising->enableScanResponse(true);
    _advertising->setPreferredParams(0x06, 0x12);

    // ANCS solicitation: "this accessory wants the phone's Notification
    // Center service". It is what makes iOS show "Share System Notifications"
    // at pairing; without it Ancs.h finds the service but iOS never offers
    // the permission. See Ancs.h.
    //
    // It cannot go in the advertising packet — that is already exactly full.
    // 31 bytes, every AD field costing 2 (length + type) plus its data:
    //   flags                          2 + 1  =  3
    //   16-bit service UUIDs (0x1812)  2 + 2  =  4
    //   appearance                     2 + 2  =  4
    //   name "Lunette-XXXX"            2 + 12 = 14
    //   preferred conn params          2 + 4  =  6
    //                                          ----
    //                                           31
    // (setName() ran before enableScanResponse(), which is why the name is in
    // the advertising packet and not the scan response.) The solicitation is
    // 2 + 16 = 18, so it is the scan response's only field — iOS scans
    // actively, so it always asks for it. Nothing else about pairing changes.
    {
      static const uint8_t AD_SOLICIT_UUIDS128 = 0x15;   // Core Supplement, 1.10
      uint8_t sol[18];
      sol[0] = sizeof(sol) - 1;
      sol[1] = AD_SOLICIT_UUIDS128;
      // NimBLEUUID holds 128-bit UUIDs little-endian, which is the air order.
      memcpy(sol + 2, NimBLEUUID(ANCS_SERVICE_UUID).getValue(), 16);
      NimBLEAdvertisementData scan;
      if (!scan.addData(sol, sizeof(sol)) || !_advertising->setScanResponseData(scan)) {
        Serial.println("[bt]   .. ANCS solicitation NOT set (no notifications prompt)");
      }
    }

    strncpy(_addr, NimBLEDevice::getAddress().toString().c_str(), sizeof(_addr) - 1);
    _addr[sizeof(_addr) - 1] = 0;

    _ready = true;

    // Survived. Clear the breadcrumb so the next boot auto-starts normally.
    if (_cfg) _cfg->setBtStarting(false);

    Serial.printf("[bt] HID ready, addr %s, %d bond(s), heap now %u\n",
                  _addr, NimBLEDevice::getNumBonds(),
                  (unsigned)ESP.getFreeHeap());
    return true;
  }

  void startAdvertising() {
    if (!_ready && !initStack()) {
      _state = State::Failed;
      _want = false;          // don't retry every loop
      _changed = true;
      return;
    }
    _advertising->start();
    _state = State::Discoverable;
    _resumeAt = 0;
    _changed = true;
    Serial.printf("[bt] advertising as %s\n", _name);
  }

  // Stops advertising and drops any live link, leaving the stack up.
  //
  // The tempting alternative is deinit() to reclaim the heap. Don't: re-init
  // after deinit is unreliable once WiFi has taken its allocations, so toggling
  // Bluetooth twice can leave you unable to turn it back on until reboot. A
  // stopped advertiser costs microamps; a stack that won't restart costs the
  // feature.
  void stopAdvertising() {
    if (_ready) {
      _advertising->stop();
      if (_state == State::Connected && _connHandle != BLE_HS_CONN_HANDLE_NONE) {
        _server->disconnect(_connHandle);
      }
    }
    _state = State::Off;
    _paired = false;
    _subscribed = false;
    _resumeAt = 0;
    _changed = true;
    Serial.println("[bt] advertising stopped");
  }

  // ---- callbacks ---------------------------------------------------------
  // All of these run on the NimBLE host task. They set flags and return.
  //
  // Note the signatures: NimBLE 2.x passes a NimBLEConnInfo& everywhere and
  // onDisconnect gained a reason code. 1.x signatures won't override these, and
  // because the base class supplies default bodies a mismatch fails silently
  // rather than at compile time — which is exactly how the previous version of
  // this file ended up never learning it had paired. Hence `override` on all
  // of them: it turns that silent failure into a build error.
  class ServerCallbacks : public NimBLEServerCallbacks {
  public:
    explicit ServerCallbacks(Bt *owner) : _owner(owner) {}

    void onConnect(NimBLEServer *, NimBLEConnInfo &info) override {
      _owner->_connHandle = info.getConnHandle();
      _owner->_connEvent  = true;
    }
    void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int) override {
      _owner->_connHandle = BLE_HS_CONN_HANDLE_NONE;
      _owner->_discEvent  = true;
    }
    void onAuthenticationComplete(NimBLEConnInfo &info) override {
      _owner->_paired    = info.isEncrypted();
      _owner->_authEvent = true;
    }
  private:
    Bt *_owner;
  };

  // The whole point of the port. onSubscribe fires when the host writes the
  // CCCD, which is the moment media keys start working.
  class InputCallbacks : public NimBLECharacteristicCallbacks {
  public:
    explicit InputCallbacks(Bt *owner) : _owner(owner) {}
    void onSubscribe(NimBLECharacteristic *, NimBLEConnInfo &,
                     uint16_t subValue) override {
      _owner->_subscribed = (subValue & 0x0001) != 0;   // bit 0 = notifications
      _owner->_subEvent   = true;
    }
  private:
    Bt *_owner;
  };

  // ---- state -------------------------------------------------------------
  Settings *_cfg = nullptr;

  NimBLEServer         *_server      = nullptr;
  NimBLEHIDDevice      *_hid         = nullptr;
  NimBLECharacteristic *_input       = nullptr;
  NimBLEAdvertising    *_advertising = nullptr;
  NimBLEClient         *_peerClient  = nullptr;   // see peerClient()
  uint16_t              _peerHandle  = BLE_HS_CONN_HANDLE_NONE;

  char     _name[20]   = {0};
  char     _addr[20]   = {0};
  bool     _ready      = false;   // stack initialised
  bool     _want       = false;   // user intent
  State    _state      = State::Off;
  Fail     _fail       = Fail::None;
  bool     _changed    = true;
  bool     _pausedForSleep = false;   // see deepSleepPause()
  uint32_t _resumeAt   = 0;
  uint32_t _releaseAt  = 0;
  uint8_t  _report     = 0;
  uint8_t  _batteryPct = 100;

  // Written by the NimBLE host task, read by loop().
  volatile uint16_t _connHandle = BLE_HS_CONN_HANDLE_NONE;
  volatile bool _paired     = false;
  volatile bool _subscribed = false;
  volatile bool _connEvent  = false;
  volatile bool _discEvent  = false;
  volatile bool _authEvent  = false;
  volatile bool _subEvent   = false;
};
