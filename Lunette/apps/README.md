# Writing a built-in (native) app

> **Looking to write an app for the store?** You want
> **[docs/writing-apps.md](../docs/writing-apps.md)** instead — Lua apps that
> install over WiFi with no build step and no firmware access.
>
> This document covers **native C++ apps compiled into the firmware**. They run
> at full speed with direct access to every subsystem, and they are also
> unsandboxed: a native app can hang the loop or write any GPIO. That is fine
> for first-party code, and the reason third-party apps are Lua.
>
> Rule of thumb: if it does not need to be compiled in, it should not be.

An app is **one folder**. It contains a header file with your code and an
`app.json` describing it. Nothing outside your folder needs to change — the
generator reads `apps/` and writes the registration for you.

---

## Quick start

```bash
cp -r apps/template apps/steps          # 1. copy the template
```

2. Open `apps/steps/AppTemplate.h`, rename it to `AppSteps.h`, and rename the
   class `TemplateApp` → `StepsApp`. Set `id()` to `"steps"` and `name()` to
   `"Steps"`.

3. Rename `app.json.example` → `app.json` and fill it in:

```json
{
  "id": "steps",
  "name": "Steps",
  "class": "StepsApp",
  "header": "AppSteps.h",
  "version": "1.0.0",
  "author": "your-name",
  "description": "Daily step count",
  "needs": ["imu"],
  "hidden": false
}
```

4. Regenerate and build:

```bash
python3 tools/generate_apps.py
```

5. Flash from the Arduino IDE. Your app appears in the launcher on its own.

There is no step where you edit `Lunette.ino`.

---

## Folder layout

```
apps/steps/
  app.json        required — the catalog entry
  AppSteps.h      required — your app, header-only
  README.md       optional
```

Header-only, no `.cpp`. The generator emits `#include "apps/steps/AppSteps.h"`
and one static instance; a separate translation unit would need build-system
changes it can't make.

---

## `app.json` reference

| Field         | Required | Notes                                                                                                |
|---------------|----------|------------------------------------------------------------------------------------------------------|
| `id`          | yes      | Stable slug. `[a-z0-9_]`, **11 characters max**. Must equal the folder name and what `id()` returns. |
| `name`        | yes      | Launcher label. ~10 chars before it overruns the row.                                                |
| `class`       | yes      | Your C++ class name.                                                                                 |
| `header`      | yes      | Filename inside your folder.                                                                         |
| `version`     | yes      | Semver. Bump on every release.                                                                       |
| `author`      | yes      | Your name or handle.                                                                                 |
| `description` | no       | One line, shown in the catalog.                                                                      |
| `needs`       | no       | Which services you use: `clock`, `net`, `bt`, `ams`, `settings`, `battery`, `imu`, `steps`.          |
| `hidden`      | no       | `true` keeps it out of the launcher (for apps reached from elsewhere).                               |

**Why 11 characters.** Your saved data lives in an NVS namespace called
`app_<id>`. NVS caps namespaces at 15. The generator rejects anything longer,
and `AppManager` rejects it again at boot.

**Never change `id` after release.** It's the key to every user's stored data
for your app. Rename it and that data is orphaned — there's no migration path.
`name` you can change whenever you like.

---

## The contract

```cpp
class StepsApp : public App {
public:
  const char *id()   const override { return "steps"; }
  const char *name() const override { return "Steps"; }

  void attach(const SystemServices &sys) override { _imu = sys.imu; }

  void onEnter() override {}                    // every time it comes forward
  void onExit()  override {}                    // on the way out
  void update(uint32_t now) override {}         // logic, once per loop
  void render(Arduino_GFX *g) override {}       // paint the whole frame
  bool onEvent(const InputEvent &e) override { return false; }
};
```

`onEnter()` runs on **every** visit, not just the first — reset per-session
state there, not in the constructor. The object is reused.

---

## Five rules that actually matter

**1. Nothing repaints on its own.** Call `display->markDirty()` when state
changes in a way the user should see. Forget it and your app looks frozen.
Call it every loop and you burn battery redrawing identical frames.

**2. Never block.** No `delay()`, no busy-waits, no synchronous network calls
in `update()`. The loop drives touch, WiFi, BLE and rendering for the *whole
watch* — a stall in your app freezes all of it. Gate work on your own timer:

```cpp
if (now - _lastTick >= 1000) { _lastTick = now; /* ... */ }
```

**3. Any service can be null.** The IMU is absent on some board revisions, BLE
is off unless the user enabled it, and a build may exclude a subsystem
entirely. Null-check and degrade — an app that says "no IMU" is fine, one that
shows a blank screen is a bug.

**4. Storage is flash, not RAM.** `storage()` gives you `Preferences` scoped to
`app_<id>`. Read in `onEnter()`, write on a user action, **never** from
`update()` or `render()`. NVS has a finite erase budget. Snake's rule is the
one to copy: one write per game, and only on a genuine high score.

**5. Don't sample a sensor from `update()` if its data has a deadline.** Your
`update()` runs at the render loop's rate, which is set by `display.flush()`'s
blocking SPI transfer and whatever else got pumped that pass. That is fine for
reading a value; it is not fine for anything that has to catch a transient.

Counting steps from `update()` is exactly how the Run app came to report half a
run's distance. Use `sys.steps` (`StepSampler`), which reads the IMU on its own
fixed-rate task and hands you a coherent `StepSnapshot`:

```cpp
void attach(const SystemServices &s) override { _steps = s.steps; }
...
StepSnapshot snap = _steps ? _steps->snapshot() : StepSnapshot{};
```

`sys.imu` is still the right choice if you genuinely want raw acceleration
(`AppImuTest` does). See `docs/step-detection.md` for the full account.

**5. Leave swipe-up alone.** Returning `false` from `onEvent()` lets the system
handle the gesture — that's how "back" works. Consume the gestures you use;
never consume `SwipeUp`.

---

## Drawing

Screen is **240 × 280**. `render()` paints into a framebuffer in PSRAM, not the
panel, so `fillScreen()` plus a full repaint is correct and flicker-free. Don't
hand-roll partial redraws — they aren't faster here and they leave artifacts.

Colors come from `Theme.h`, never literal RGB565, so a restyle stays one file:
`BG`, `SURFACE`, `TEXT`, `TEXT_DIM`, `ACCENT`, `WARN`, `GOOD`, and `PAD` for
edge padding.

Shared widgets in `UI.h` — use these before writing new geometry:

|                                     |                                  |
|-------------------------------------|----------------------------------|
| `header(g, "TITLE")`                | dim label, top-left              |
| `hint(g, "swipe up to go back")`    | dim line, bottom                 |
| `centerText(g, s, y, size)`         | horizontally centered            |
| `rightText(g, rightX, y, s, size)`  | right-aligned                    |
| `button(g, x,y,w,h, label, filled)` | returns a `Rect` for hit-testing |
| `card(g, x,y,w,h)`                  | rounded row background           |
| `progressBar(g, x,y,w,h, frac)`     | 0.0–1.0                          |
| `toggleSwitch(g, x,y, on)`          | iOS-style pill                   |
| `hit(px,py, rect, slop)`            | point-in-rect                    |

Keep the `Rect` that `button()` returned and test it in `onEvent()`, rather
than restating the geometry:

```cpp
_btn = UI::button(g, 24, 180, 192, 44, "Start", true);   // in render()
if (UI::hit(e.x, e.y, _btn, 4)) { /* ... */ }            // in onEvent()
```

Gestures: `Tap`, `LongPress`, `SwipeUp`, `SwipeDown`, `SwipeLeft`,
`SwipeRight`. `e.x` / `e.y` are panel coordinates.

---

## Before you submit

- [ ] `python3 tools/generate_apps.py --check` passes
- [ ] Compiles with no new warnings
- [ ] `id` is ≤ 11 chars, matches the folder name and `id()`
- [ ] No `delay()` over a few ms anywhere in `update()` or `onEvent()`
- [ ] No direct `pinMode` / `digitalWrite` / `Wire` / `SPI` — go through services
- [ ] Every service pointer null-checked before use
- [ ] No writes to NVS from `update()` or `render()`
- [ ] Swipe-up is not consumed (Unless you allow the user another way to exit the app)
- [ ] Colors from `Theme`, not literals
- [ ] Runs for a few minutes without the frame rate dropping

Budget: `AppManager::MAX_APPS` is 127 and that ceiling is **shared** — core
apps, generated native apps, and installed Lua apps all register into the same
list.

```
127  AppManager::MAX_APPS
  6  core (watch face, launcher, Settings, Update, Store,
     Installed Apps)                                       — always present
  N  native apps from apps/          (currently 2)
  M  Lua apps on the filesystem      (seeded + store-installed)
```

`ScriptApps::MAX` used to cap Lua apps separately; it is now defined as
`MAX_APPS`, so the shared budget above is the only one. When it fills, the
extra app is **rejected at boot with a serial log line and no other symptom**
— it simply is not in the launcher.
That was silent until recently; `registerAll` now names every app it could not
take and prints a summary count.

---

## How this reaches a watch

A native app is part of the firmware, so it ships the way the firmware does:
run `./tools/preflight.sh`, build, export, and publish a **signed** OTA update
(`tools/generate_manifest.py`). Every watch that takes the update gets the app;
none of them can remove it.

Because it rides inside the firmware image, a native app inherits the firmware's
signature — there is nothing extra to sign, and equally no way to ship one
without signing the whole image. See [docs/security.md](../docs/security.md).

That is the tradeoff. Native apps are fast and unrestricted and permanent.
Store apps are sandboxed and installable and removable. **Anything a Lua app
can express should be a Lua app** — see
[docs/writing-apps.md](../docs/writing-apps.md).

Native is the right choice when an app needs something the bindings do not
expose: a driver, a background task, or per-frame work too heavy for the VM.
When that happens, consider whether the right fix is a new *binding* rather
than a new native app — one binding serves every store app that follows.
