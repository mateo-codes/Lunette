#pragma once
#include "App.h"
#include "Theme.h"
#include "UI.h"
#include "Ota.h"

// ---------------------------------------------------------------------------
// UpdateApp — the full-screen face of Ota.h.
//
// Reached from the "Software Update" row in Settings, and hidden from the
// launcher (see menu.hide() in Lunette.ino) because an update screen sitting
// between Snake and Music in the app list is not where anyone looks for it.
//
// This app owns no update logic at all. Ota runs from the main loop whether or
// not this screen is foregrounded, which is deliberate: walking back to the
// watch face mid-download does not cancel the download. All this does is read
// Ota's state each tick and repaint when it changes.
//
// HOW THE REPAINTS ARE DRIVEN
// Ota has no pointer to Display and does not call markDirty(). Instead it
// exposes a revision counter that ticks whenever anything user-visible moves,
// and update() below compares it against the last value it drew. That keeps
// the dirty-gating honest — a download at 43% for two seconds costs nothing —
// without giving a network module a reason to know what a framebuffer is.
//
// SWIPE-UP IS BLOCKED MID-WRITE
// Not to trap the user, but because leaving is meaningless here: the transfer
// continues regardless, and the watch reboots itself the moment it verifies.
// Letting someone navigate away and get yanked out of Snake by a restart is
// worse than the two taps it costs to cancel deliberately.
// ---------------------------------------------------------------------------
class UpdateApp : public App {
public:
  const char *id()   const override { return "update"; }
  const char *name() const override { return "Update"; }

  void attach(const SystemServices &sys) override { _battery = sys.battery; }

  // Ota is deliberately absent from SystemServices — see the note there. The
  // update screen is the one place that legitimately needs it, so it gets it
  // by hand from the sketch rather than through the shared struct every app
  // receives.
  void setOta(Ota *o) { _ota = o; }

  void onEnter() override {
    _lastRevision = 0xFFFFFFFF;   // force a first paint
    if (_ota && !_ota->busy()) _ota->reset();
  }

  void update(uint32_t now) override {
    (void)now;
    if (!_ota) return;
    if (_ota->revision() != _lastRevision) {
      _lastRevision = _ota->revision();
      display->markDirty();
    }
  }

  void render(Arduino_GFX *g) override {
    g->fillScreen(Theme::BG);
    UI::header(g, "SOFTWARE UPDATE");

    if (!_ota) {
      g->setTextColor(Theme::WARN);
      UI::centerText(g, "unavailable", SCREEN_H / 2, 2);
      return;
    }

    _action = UI::Rect{0, 0, 0, 0};
    _secondary = UI::Rect{0, 0, 0, 0};

    switch (_ota->state()) {
      case Ota::State::Idle:        renderIdle(g);        break;
      case Ota::State::Checking:    renderBusy(g, "Checking...");  break;
      case Ota::State::UpToDate:    renderUpToDate(g);    break;
      case Ota::State::Available:   renderAvailable(g);   break;
      case Ota::State::Downloading: renderDownloading(g); break;
      case Ota::State::Verifying:   renderBusy(g, "Verifying...");  break;
      case Ota::State::Ready:       renderReady(g);       break;
      case Ota::State::Failed:      renderFailed(g);      break;
    }
  }

  bool onEvent(const InputEvent &e) override {
    if (!_ota) return false;

    // Nothing leaves this screen while flash is being written. See the header.
    if (_ota->state() == Ota::State::Downloading ||
        _ota->state() == Ota::State::Verifying ||
        _ota->state() == Ota::State::Ready) {
      if (e.type == EventType::Tap &&
          _ota->state() == Ota::State::Downloading &&
          UI::hit(e.x, e.y, _secondary, 6)) {
        _ota->cancel();
      }
      return true;   // consume everything, including swipe-up
    }

    if (e.type != EventType::Tap) return false;   // swipe-up goes to the system

    if (UI::hit(e.x, e.y, _action, 6)) {
      switch (_ota->state()) {
        case Ota::State::Available: _ota->install();  break;
        default:                    _ota->checkNow(); break;
      }
      return true;
    }
    return true;
  }

private:
  // ---- layout --------------------------------------------------------------
  // Every text stack on every state runs down a UI::Column at this gap, which
  // is what replaced the per-state absolute y values (70, 92, 112, 140, 172)
  // this file used to carry. Those were each nudged by eye, so no two states
  // agreed on line spacing; one constant means they now do.
  static const int16_t LINE_GAP = 16;

  // The primary action button is pinned by its BOTTOM edge, not its top.
  // Label lengths differ enough that the box heights do too ("Check Again" at
  // 40, "Download & Install" at 44), and pinning the top made the button
  // appear to jump by a few pixels as the state changed. One baseline for all
  // of them removes that.
  static const int16_t ACTION_BOTTOM = 224;
  static UI::Rect action(int16_t h) {
    return UI::content((int16_t)(ACTION_BOTTOM - h), h);
  }

  // Cancel sits below that baseline, on its own anchor. See renderDownloading.
  static const int16_t CANCEL_Y = 200;

  // ---- per-state screens ---------------------------------------------------

  void renderIdle(Arduino_GFX *g) {
    UI::Column col = UI::column(70, LINE_GAP);
    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), "Current version", 1);
    g->setTextColor(Theme::TEXT);
    UI::textIn(g, col.next(16), LUNETTE_VERSION, 2);
    _action = UI::button(g, action(44), "Check for Updates", true);
    UI::hint(g, "swipe up to go back");
  }

  void renderBusy(Arduino_GFX *g, const char *label) {
    g->setTextColor(Theme::ACCENT);
    UI::centerText(g, label, SCREEN_H / 2 - 8, 2);
  }

  void renderUpToDate(Arduino_GFX *g) {
    UI::Column col = UI::column(96, LINE_GAP);
    g->setTextColor(Theme::GOOD);
    UI::textIn(g, col.next(16), "Up to date", 2);
    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), LUNETTE_VERSION, 1);
    _action = UI::button(g, action(40), "Check Again", false);
    UI::hint(g, "swipe up to go back");
  }

  // The one screen where the column earns its keep: two of the five lines are
  // conditional, and with absolute y values the release-notes line and the
  // battery warning each had a fixed slot — so a build with no notes left a
  // visible hole above the warning. Flowing them closes the gap instead.
  void renderAvailable(Arduino_GFX *g) {
    UI::Column col = UI::column(50, LINE_GAP);

    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), "Available", 1);
    g->setTextColor(Theme::ACCENT);
    UI::textIn(g, col.next(16), _ota->availableVersion(), 2);

    // Size in whole MB with one decimal — enough to answer "is this going to
    // take a minute or ten" without pretending to byte precision.
    char sz[24];
    snprintf(sz, sizeof(sz), "%.1f MB", _ota->sizeBytes() / 1048576.0f);
    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), sz, 1);

    if (_ota->notes()[0]) {
      g->setTextColor(Theme::TEXT);
      UI::textIn(g, col.next(8), _ota->notes(), 1);
    }

    // The battery guard is enforced in Ota::install(), but showing it here
    // means the user learns why before tapping rather than after.
    bool lowBattery = _battery && _battery->percent() < OTA_MIN_BATTERY_PCT;
    if (lowBattery) {
      char warn[40];
      snprintf(warn, sizeof(warn), "Charge above %u%% first", (unsigned)OTA_MIN_BATTERY_PCT);
      g->setTextColor(Theme::WARN);
      UI::textIn(g, col.next(8), warn, 1);
    }

    _action = UI::button(g, action(44), "Download & Install", !lowBattery);
    UI::hint(g, "swipe up to go back");
  }

  void renderDownloading(Arduino_GFX *g) {
    UI::Column col = UI::column(72, LINE_GAP);

    g->setTextColor(Theme::TEXT);
    UI::textIn(g, col.next(16), "Downloading", 2);

    UI::progressBar(g, col.next(16), _ota->progress(),
                    Theme::ACCENT, Theme::SURFACE, true);

    char pct[8];
    snprintf(pct, sizeof(pct), "%u%%", (unsigned)_ota->percent());
    g->setTextColor(Theme::ACCENT);
    UI::textIn(g, col.next(16), pct, 2);

    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), "keep the watch awake", 1);

    // Not on the ACTION_BOTTOM baseline, and deliberately narrower: cancelling
    // a download in progress should not sit exactly where "Download & Install"
    // was a moment ago, under a thumb already moving toward that spot.
    _secondary = UI::button(g, UI::Rect{Theme::PAD + 30, CANCEL_Y,
                                        (int16_t)(SCREEN_W - (Theme::PAD + 30) * 2), 36},
                            "Cancel", false);
  }

  void renderReady(Arduino_GFX *g) {
    g->setTextColor(Theme::GOOD);
    UI::centerText(g, "Installed", SCREEN_H / 2 - 24, 2);
    g->setTextColor(Theme::TEXT_DIM);
    UI::centerText(g, "restarting...", SCREEN_H / 2 + 8, 1);
  }

  void renderFailed(Arduino_GFX *g) {
    UI::Column col = UI::column(76, LINE_GAP);

    g->setTextColor(Theme::WARN);
    UI::textIn(g, col.next(16), "Update failed", 2);

    // Errors are written to fit one line at size 1 (about 39 characters at
    // this width), which is what the 64-byte buffer in Ota is sized for.
    g->setTextColor(Theme::TEXT);
    UI::textIn(g, col.next(8), _ota->error(), 1);

    g->setTextColor(Theme::TEXT_DIM);
    UI::textIn(g, col.next(8), "nothing was changed", 1);

    _action = UI::button(g, action(40), "Try Again", false);
    UI::hint(g, "swipe up to go back");
  }

  Ota     *_ota     = nullptr;
  Battery *_battery = nullptr;

  uint32_t _lastRevision = 0xFFFFFFFF;
  UI::Rect _action    {0, 0, 0, 0};
  UI::Rect _secondary {0, 0, 0, 0};
};
