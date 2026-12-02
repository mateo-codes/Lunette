# lua-test-apps

Demo and stress apps. **Nothing here is built or shipped.**

`tools/generate_seed.py` only reads `lua/`, so these are not in the firmware
image and do not cost a watch an app slot. They are source to read, borrow
from, and put on a watch when you actually want them.

|                 |                                                                 |
|-----------------|-----------------------------------------------------------------|
| `hello/`        | the minimum: draw, tap, store                                   |
| `listtest/`     | `ui.list` paging, in Lua                                        |
| `spritedemo/`   | animation from inline base64, via `sprite.decode`               |
| `spriteload/`   | animation from `assets/*.spr`, via `sprite.load`                |
| `spritetest/`   | redraw-heavy sprite work — the case that stresses touch hardest |
| `touchtest/`    | raw gesture reporting, for checking the panel                   |
| `alarmtest/`    | `sys.alarm` — timers, a daily alarm, events, per-app scoping    |
| `soundtest/`    | `sound` — cues, tunes, loops, and an alarm taking over a loop   |
| `stepstest/`    | `sys.steps()` — a live step count while the app is open         |
| `spin/`, `hog/` | deliberately broken — a runaway loop and a runaway allocation   |

## Putting one on a watch

Through the [dev server](../docs/dev-server.md), which needs no reflash: create
the app from the browser, paste or upload `main.lua` over the scaffold, and
press **Run**. The deliberately broken ones (`spin/`, `hog/`) show their errors
in the console there.
`spriteload/` also needs its `assets/*.spr` files uploaded into an `assets/`
folder beside the script.

Or, to bake one into the firmware, copy the folder into `lua/`, run
`python3 tools/generate_seed.py`, and flash.

## About `spin/` and `hog/`

These exist to attack the sandbox: `spin` never returns from a loop, `hog`
allocates without bound. Both should get you a contained error screen with the
rest of the watch still running, and swipe-up should still work. If either one
ever takes the watch down, that is a real bug.

They are the reason `SEED_TEST_APPS` exists, and the reason they live here
rather than in `lua/` — hostile-by-design apps are a poor thing to find
preinstalled.

## About `spriteload/`

It used to be in `store-apps/`, so it was also the one shipped app exercising
the catalog's asset-download path. Nothing covers that path now — worth
remembering before trusting it in a release.
