# Writing Lunette apps

An app is a single Lua file. No build step, no toolchain, no C++. You write
`main.lua` — and run directly.

```lua
function render()
  gfx.clear(theme.BG)
  ui.header('HELLO')
  ui.center_text('Hello World', screen.h // 2, 2, theme.TEXT)
  ui.hint('swipe up to go back')
end
```

That is a complete, installable app.

---

## Contents

- [Quick start](#quick-start)
  - [From a browser, on the watch](#from-a-browser-on-the-watch)
  - [By hand, in the firmware source](#by-hand-in-the-firmware-source)
- [The lifecycle](#the-lifecycle)
- [Six rules that matter](#six-rules-that-matter)
- [API reference](#api-reference)
  - [Lists](#lists)
- [Debugging](#debugging)
  - [Iterating without a reflash](#iterating-without-a-reflash)
- [Working with sprites](#working-with-sprites)
  - [Sidecar sprite files](#sidecar-sprite-files)
- [`app.json`](#appjson)
- [Publishing](#publishing)
- [What you cannot do](#what-you-cannot-do)

---

## Quick start

Two routes onto a watch.
### 1. Directly on the watch thru the Developer Server

The watch serves a page — on your network, or on a Wi-Fi hotspot of its own
when there is no router. Start it from **Settings -> Developer** (**On Wi-Fi**
or **Hotspot**), open the address it shows on a phone or a laptop,
type a name and press **New app**. The watch scaffolds the folder, a valid
`app.json` and a `main.lua` that already draws something, and puts it in the
launcher straight away — no reboot, no toolchain, no flash, no store.

From there the whole cycle is:

```
edit main.lua in the browser -> Run -> read the console
```

**Run** saves the file and opens the app on the watch, restarting it if it was
already open. What it prints, and any error with its line, appears in the
console under the editor. Click an error to jump to the line. The editor
autocompletes the API on this page: type `gfx.` or `sys.`.

Pressing Run from the dev server calls `on_enter`, which re-reads your script from the filesystem
every time the app is entered, so swiping out and back in on the watch works
too. Nothing is cached, and edits survive a reboot.

This is the fastest way to write an app, and for anything you are not
publishing it may be the only way you ever need. See
[Iterating without a reflash](#iterating-without-a-reflash) for the details and
[dev-server.md](dev-server.md) to turn it on.

### 2. Thru a computer flashed into the firmware source

The route for an app you intend to seed into the firmware or publish to the
store — and the only one available on a build without the dev server.

Create a folder named after your app's id:

```
myapp/
  app.json     metadata
  main.lua     the app
```

```json
{
  "id": "myapp",
  "name": "My App",
  "version": "1.0.0",
  "author": "your-name",
  "description": "One line, 39 characters or fewer",
  "needs": []
}
```

```lua
local taps = 0

function on_enter()
  taps = store.get('taps', 0)
end

function render()
  gfx.clear(theme.BG)
  ui.header('MY APP')
  ui.center_text('taps: ' .. taps, screen.h // 2, 2, theme.ACCENT)
  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  if kind == 'tap' then
    taps = taps + 1
    dirty()
    return true
  end
  return false
end

function on_exit()
  store.set('taps', taps)
end
```

To test it before publishing, drop the folder into `lua/` in the firmware
source and run `python3 tools/generate_seed.py`, then flash through the Arduino IDE. It will appear in the
launcher.

---

## The lifecycle

Every function is optional. Define the ones you need.

| Function | When | Budget |
|---|---|---|
| `on_enter()` | every time the app is opened | 100 ms |
| `update(now)` | once per loop, `now` is ms since boot | 20 ms |
| `render()` | when the screen needs repainting | 50 ms |
| `on_event(kind, x, y)` | on a gesture | 30 ms |
| `on_exit()` | when the app is left | 100 ms |

**`on_enter` runs on every visit, not just the first.** Your app's state is
thrown away when you leave and rebuilt when you return — put initialisation
there, not at the top level. Anything that must survive goes in `store`.

`update` runs constantly whether or not anything is happening. `render` runs
only when something asked for it.

---

## Six rules that matter

### 1. Nothing repaints unless you say so

Call `dirty()` when state changes in a way the user should see.

```lua
function on_event(kind)
  if kind == 'tap' then
    count = count + 1
    dirty()          -- without this, the screen never changes
    return true
  end
end
```

Forget it and your app looks frozen. Call it every frame and you burn battery
redrawing an identical picture.

### 2. Don't block

There is no `sleep`. Gate work on your own timer:

```lua
local last = 0
function update(now)
  if now - last < 1000 then return end
  last = now
  -- once a second
  dirty()
end
```

If you overrun your budget the watch **kills your app** and shows an error.
That is a feature: you cannot freeze the device, and you do not have to be
careful to avoid it.

### 3. Services can be nil

```lua
local t = sys.time()
if not t then
  ui.center_text('no clock', 120, 2, theme.WARN)
  return
end
```

`nil` means either the hardware is absent or you did not declare it in `needs`.
Same handling for both.

### 4. Storage is flash, not RAM

Read in `on_enter`, write on a user action or in `on_exit`. **Never** write
from `update` or `render` — flash has a finite erase budget and you will wear
it out.

```lua
function on_exit()
  if score > best then store.set('best', score) end
end
```

### 5. If you take swipe-up, you owe the user a way out

Returning `false` from `on_event` lets the system handle the gesture — that is
how "back" works. Consuming swipe-up removes the only exit, so if you need it
(a game steering with swipes, say), you must provide `quit()` somewhere:

```lua
if kind == 'long_press' then quit() return true end
```

An app that swallows swipe-up with no `quit()` traps the user, and the only
escape is the power button.

### 6. Draw the whole screen every time

`render()` paints into an offscreen buffer, so a full repaint is correct,
flicker-free, and as fast as a partial one. Start with `gfx.clear()` and draw
everything. Do not try to update only the part that changed.

---

## API reference

### Globals

|                        |                                                                 |
|------------------------|-----------------------------------------------------------------|
| `dirty()`              | request a repaint                                               |
| `quit()`               | leave the app (takes effect after the current callback returns) |
| `print(...)`           | write to the serial log and the dev server console              |
| `screen.w`, `screen.h` | 240, 280                                                        |
| `screen.content_w`     | 192 — `screen.w - theme.PAD * 2`                                |

### `theme`

`BG`, `SURFACE`, `TEXT`, `TEXT_DIM`, `ACCENT`, `WARN`, `GOOD`, `PAD`

### `gfx` — drawing

| Call | |
|---|---|
| `gfx.clear(color?)` | fill the screen |
| `gfx.text('text', x, y, size?, color?)` | text at position (x,y) |
| `gfx.fill_rect(x, y, w, h, color?)` | |
| `gfx.fill_round_rect(x, y, w, h, radius?, color?)` | |
| `gfx.rect(x, y, w, h, color?)` | outline |
| `gfx.circle(x, y, r, color?, filled?)` | |
| `gfx.line(x0, y0, x1, y1, color?)` | |
| `gfx.fill_triangle(x0, y0, x1, y1, x2, y2, color?)` | filled triangle |
| `gfx.sprite(data, x, y, w, h, transparent?)` | blit raw RGB565 bytes; `transparent` `false` = opaque, omitted = chroma-key `0xF81F`, a number = custom key |

### `sprite` — sprite data

| Call | |
|---|---|
| `sprite.decode(b64)` | base64 → raw bytes, for use with `gfx.sprite` |
| `sprite.load(name)` | read a `.spr` file from your app's `assets/` folder; returns `data, w, h` — or `nil, message` (see [Sidecar sprite files](#sidecar-sprite-files)) |

Sprites are shipped as base64 text embedded in `main.lua` (see
`tools/png_to_sprite.py`) because Lua source has to be text. Decoding happens
in C, not Lua, so it costs no extra source bytes and no interpreter cycles
against your render budget. For apps with several full-screen or many-frame
sprites, embedding every frame in `main.lua` runs into `STORE_MAX_SCRIPT`
well before it runs into the per-app memory cap — see
[Sidecar sprite files](#sidecar-sprite-files) below for the alternative.

### Working with sprites

`lua-test-apps/spritedemo/main.lua` is the reference app for all of this — a walking,
hopping sprite with two animation frames. If your own sprite app doesn't work,
check it against that one first.

**The pipeline.** Art starts as a PNG on your machine and ends as a base64
string pasted into `main.lua`:

```
your_sprite.png
    │  python3 tools/png_to_sprite.py your_sprite.png --name player
    ▼
local player_w, player_h = 16, 16
local player_b64 = "H/gf+B/4H/gf..."     -- paste this in, do not hand-edit
local player = sprite.decode(player_b64)  -- do this once, not per render()
```

`tools/png_to_sprite.py` quantizes the PNG to RGB565 (the panel's native
format), turns anything with alpha below 128 into a reserved transparent
colour, packs it little-endian, and base64-encodes it. It also refuses
oversized art up front — with a clear message on your machine — rather than
letting it fail later as a mysterious out-of-memory on the watch.

**Decode once, not every frame.** `sprite.decode` costs real interpreter
cycles. Call it in `on_enter` (or at file scope, as `spritedemo` does) and
reuse the decoded bytes in every `render()` — never call it inside `render()`
or `update()`.

**Transparency is a chroma-key, not real alpha.** RGB565 has no alpha
channel, so `png_to_sprite.py` makes a hard choice per pixel: below the alpha
cutoff, the pixel becomes pure magenta (`0xF81F`), and `gfx.sprite()` skips
that exact colour when blitting. That's why:

- transparency in your source art is all-or-nothing per pixel, not a soft
  fade
- if your art *itself* uses that exact magenta, the tool nudges it by one bit
  automatically (and warns) so it doesn't get treated as transparent by
  mistake
- passing `false` as `gfx.sprite`'s 6th argument disables this and blits the
  sprite fully opaque — useful for a full-tile background swap, rare
  otherwise

**Animation is just swapping which decoded sprite you draw**, gated on a
timer in `update()`, the same pattern as any other timed loop in this OS:

```lua
local FRAMES = { player_walk_1, player_walk_2 }
local frame, last_step = 1, 0
local STEP_MS = 140

function update(now)
  if now - last_step >= STEP_MS then
    last_step = now
    frame = frame % #FRAMES + 1
    dirty()   -- still need this, same as any other state change
  end
end

function render()
  gfx.sprite(FRAMES[frame], x, y, SPRITE_W, SPRITE_H)
end
```

**A frequently-redrawn sprite app is exactly what stresses touch the
hardest.** `spritedemo`, `spriteload` and `spritetest` exercise the case of a
`render()`/`dirty()` call on close to every tick — see
the touch-servicing note in `Input.h` if taps ever feel like they're getting
lost in an animated app; that was a real, fixed bug, not something inherent
to sprites, but it's the class of app that would surface it again if it ever
regressed.

**Sizing.** Inline sprites should generally be small — icon or character
scale, not background-filling. `png_to_sprite.py` caps each frame at 140,000
bytes of raw (pre-base64) data by default, and `--raw` mode uses the larger
`ASSET_MAX_BYTES` ceiling instead, since a sidecar file is not competing with
your source. Override either with `--max-bytes`.

A full-screen sprite (240×280) is the extreme case: 134,400 raw bytes,
~179,200 bytes once base64-encoded into `main.lua`. That fits comfortably
under the per-app memory cap (`ScriptApp::MEM_CAP`, 4MB, PSRAM-backed) but
eats a large share of `STORE_MAX_SCRIPT` (2MB) — the ceiling on `main.lua`
itself — on its own. A handful of full-screen frames embedded directly in
source is fine; an animation with many full-screen frames is not, since each
one costs ~179KB of source text on top of whatever logic the app also needs.
See [Sidecar sprite files](#sidecar-sprite-files) for the way around that.

#### Sidecar sprite files

`lua-test-apps/spriteload/main.lua` is the reference app for this section, the same way
`spritedemo` is for inline sprites.

Every sprite frame in `spritedemo` is base64 text pasted into `main.lua` and
decoded once via `sprite.decode()`. That works well for a handful of small
sprites, but it means sprite data and `STORE_MAX_SCRIPT` (the cap on
`main.lua`'s source size) compete directly — an animation with many
full-screen frames can exceed the source-size cap long before it comes
anywhere near the runtime memory cap, since base64 adds ~33% on top of the raw
pixel bytes and every frame has to live in the same file as your actual game
logic.

So a sprite frame can instead live in its own file, in an `assets/` subfolder
next to `main.lua`, rather than as a string literal inside it:

```
myapp/
  app.json
  main.lua
  assets/
    frame_1.spr    raw RGB565 bytes, NOT base64 — no source-text tax
    frame_2.spr
    frame_3.spr
```

**Making the files.** `png_to_sprite.py --raw` writes `.spr` files instead of
a base64 snippet:

```
python3 tools/png_to_sprite.py f1.png f2.png f3.png \
    --raw --name frame -o lua/myapp/assets/
python3 tools/generate_seed.py
```

**Loading them.** `sprite.load(name)` returns `data, w, h`:

```lua
local frames = {}

function on_enter()
  -- Load once, same rule as sprite.decode() — never from render() or update().
  for i, name in ipairs({'frame_1.spr', 'frame_2.spr'}) do
    local data, w, h = sprite.load(name)
    if not data then
      err = w          -- on failure the second value is a MESSAGE, not a width
      return
    end
    frames[i] = { data = data, w = w, h = h }
  end
end

function render()
  local f = frames[1]
  gfx.sprite(f.data, 0, 0, f.w, f.h)
end
```

**The dimensions come from the file, not from you.** A `.spr` starts with an
8-byte header — magic `SPR1`, then width and height as little-endian
`uint16`s — and `sprite.load` returns those. This is deliberate: hand-typed
dimensions drift from the art they describe, and `gfx.sprite`'s length check
cannot catch it. A short buffer fails loudly, but `120x120` typed where
`100x144` was meant has exactly the right byte count and draws garbage.

**`name` is a filename, not a path.** It may use `a-z 0-9 . _ -`, up to 15
characters including the extension, and must not start with a dot. `assets/`
is flat: `/` is not in the accepted set, so there are no subdirectories and no
way to name a file outside your own `assets/` folder. One app cannot read
another's assets, its own `main.lua`, or anything else — the same posture
`store` has, where you reach your own things and have no vocabulary for
anyone else's.

**Failure returns `nil, message`** rather than killing your app, so a missing
or corrupt asset is something you can handle — fall back to a placeholder,
skip an animation, show a message. Watch the return-shape trap in the example
above: the second value is a width on success and a string on failure, so
check the first value before trusting the second.

**Sizes.** Each file is capped at `ASSET_MAX_BYTES` (1MB — one full-screen
240×280 frame is 134,400 bytes, so this fits one many times over), and an
app's whole `assets/` folder at `APP_ASSETS_MAX_BYTES` (4MB). Both are enforced by
`png_to_sprite.py` when you export, by `generate_seed.py` when you build, and
by `sprite.load` at run time.

**Two routes, and they cost very different things.**

| | `lua/<id>/assets/` (seeded) | `store-apps/<id>/assets/` (store) |
|---|---|---|
| Where the bytes end up | compiled into the firmware | on the host, downloaded to LittleFS |
| Who pays | every watch that takes the update | only watches that install the app |
| Cost per byte | ~5 bytes of generated C, plus image size in both OTA slots | none to the firmware |
| Changing the art | rebuild and ship firmware | re-upload the file |

Seeding exists for the bootstrap case: something that has to work on a watch
that has never reached the store. `generate_seed.py` reports what your seeded
assets cost as a share of the firmware image, but does not stop you — anything
genuinely asset-heavy just belongs in `store-apps/` instead.

**Reading a file is slower than decoding a string,** which is why `on_enter`'s
100ms budget does not count time spent blocked on the filesystem — up to a
limit. Loading your frames once is free; re-reading a file every frame will
exhaust that forgiveness and get your app killed, the same as any other
runaway.

**What does not change:** `sprite.decode()` and inline base64 sprites keep
working exactly as they do today — this is an additional path for
larger/animated sprite work, not a replacement. Small icon-scale sprites are
still simplest as a base64 literal in `main.lua`, same as `spritedemo` does
now.

**Publishing assets.** Put them in `store-apps/<id>/assets/` and run
`generate_catalog.py` — the asset list, sizes and checksums go into the catalog
automatically, and the watch downloads each file after the script. Upload the
whole `assets/` folder alongside `main.lua`.

Two limits, both enforced when you publish rather than discovered on the watch:
**32 files** per app (`STORE_MAX_ASSETS`) and **4MB** total
(`APP_ASSETS_MAX_BYTES`). Since the budget went to 4MB the two bind at roughly
the same point: 32 frames at 96×96 is ~590KB and nowhere near it, and
full-screen frames cost 134KB each, so you run out of files at about the same
time you run out of bytes.

**Assets are checksummed, not signed.** Your `main.lua` carries a signature;
each asset carries a SHA-256. The difference is deliberate: a substituted
`.spr` can only produce wrong pixels, since `sprite.load` validates the header
and `gfx.sprite` bounds-checks the blit. What the checksum does catch is the
failure that actually happens — a file on the host drifting out of step with
the catalog that describes it. See [security.md](security.md).

**A failed download leaves the old version working.** Assets arrive as
`<name>.new` and are renamed into place only once every one has verified, so an
upgrade that dies halfway does not leave an app holding half of two versions.

### `ui` — widgets

| Call                                                          |                                                   |
|---------------------------------------------------------------|---------------------------------------------------|
| `ui.header(title)`                                            | dim label, top-left                               |
| `ui.hint(text)`                                               | dim line, bottom                                  |
| `ui.center_text(s, y, size?, color?)`                         | horizontally centred; `y` is the TOP edge         |
| `ui.right_text(s, right_x, y, size?, color?)`                 | right-aligned                                     |
| `ui.text_in(rect, s, size?, align?, inset?, color?)`          | text inside a rect                                |
| `ui.button(x, y, w, h, label, filled?, size?, id?)`           | returns a rect                                    |
| `ui.card(x, y, w, h, color?, id?)`                            | rounded row background, returns a rect            |
| `ui.card(rect, color?, id?)`                                  | same, taking a rect — e.g. one `ui.rows` gave you |
| `ui.panel(x, y, w, h, fill?, outline?, radius?)`              | outlined panel                                    |
| `ui.progress_bar(x, y, w, h, frac, fill?, track?, outlined?)` | `frac` is 0–1                                     |
| `ui.toggle(x, y, on?, id?)`                                   | iOS-style pill                                    |
| `ui.tapped(id, slop?)`                                        | did this event land on that widget?               |
| `ui.hit(x, y, rect, slop?)`                                   | point-in-rect                                     |
| `ui.text_width(s, size?)`                                     | pixels                                            |
| `ui.list(spec?)`                                              | a list table, defaults filled in                  |
| `ui.rows(list)`                                               | `for i, rect in ...`                              |
| `ui.row_at(list, y)`                                          | index under `y`, or `nil`                         |
| `ui.page_count(list)`                                         | how many pages                                    |
| `ui.pager(list, y?)`                                          | draws `<  n/N  >`                                 |
| `ui.page(list, kind)`                                         | handles paging, returns `true` if it did          |

Text is 6×8 pixels per character at size 1, scaling linearly.

#### Text inside a box

`ui.text_in` places text within a rect: vertically centred always, and
horizontally per `align` — `'center'` (the default), `'left'` or `'right'`,
with `inset` pulling it in from whichever edge it aligned to. A misspelled
alignment is an error rather than a silent fall back to centred.

The rect it wants is usually the one `ui.card` just returned, which is what
makes a list row two calls and no arithmetic:

```lua
local row = ui.card(theme.PAD, y, screen.content_w, 28)
ui.text_in(row, name, 1, 'left', 10)
ui.text_in(row, '>', 1, 'right', 10)
```

Written out, the first label would be `ui.center_text`-adjacent bookkeeping —
`y + (28 - 8) // 2` — recomputed by eye every time a row height changes. That
expression is the whole reason this call exists.

Note the rect comes first, unlike `ui.center_text` and `ui.right_text` which
lead with the string. The order matches what you actually have in hand.

`screen.content_w` used above is `screen.w - theme.PAD * 2` — the width of a
full-bleed element inset by the standard padding, which is what nearly every
screen wants and most scripts were spelling out by hand.

#### Tap targets

Give a widget an `id` when you draw it, then ask about it by name in
`on_event`:

```lua
function render()
  ui.button(24, 180, 192, 44, 'Start', true, 1, 'start_btn')
end
function on_event(kind, x, y)
  if kind == 'tap' and ui.tapped('start_btn', 6) then ... end
end
```

The system records where each id was drawn and answers against the last frame
it completed, so there is no rect for you to store, and moving a button in
`render` needs no matching edit in `on_event`. The id is any string you like —
reusing the label is usually enough.

`ui.tapped` tests the point, not the gesture. Check `kind` yourself if a
long-press on the same widget should do something different. An id you didn't
draw this frame reads as `false`, which is what you want for a button that only
appears sometimes — and also means a typo'd id silently never fires, so keep
the two spellings together in your head.

The older style still works and is the right one for anything you draw with raw
`gfx.*` calls, where there's no widget to hang an id on — keep the rect and test
it yourself:

```lua
local btn
function render()
  btn = ui.button(24, 180, 192, 44, 'Start', true)
end
function on_event(kind, x, y)
  if kind == 'tap' and ui.hit(x, y, btn, 6) then ... end
end
```

The two mix freely in one app. Either way, a widget is only tappable after one
frame has fully drawn it, and a little slop helps — the touch panel reports the
release point, which drifts a few pixels.

Up to 32 ids per frame are remembered. That is far more than fits on a 240px
screen; past it the extras simply don't respond, and the serial log says so
once.

#### Lists

A list is a **plain table** you keep, not an object the system holds:

```lua
local list = ui.list{ top = 40, pitch = 34, pager = true }
local files = { 'boot.lua', 'main.lua', 'notes.txt', 'sprite.spr' }

function render()
  gfx.clear()
  ui.header('FILES')
  list.count = #files

  for i, row in ui.rows(list) do
    ui.card(row)
    ui.text_in(row, files[i], 1, 'left', 10)
  end

  ui.pager(list)
  ui.hint(selected or 'swipe up to go back')
end

function on_event(kind, x, y)
  if ui.page(list, kind) then return true end   -- sideways swipe, or an arrow
  local i = ui.row_at(list, y)
  if i then
    selected = files[i]
    dirty()
    return true
  end
  return false
end
```

`ui.list` fills in every field and hands back a table of plain numbers you can
read and edit. `top` and `pitch` are the two worth passing; the rest default:

| field | default | |
|---|---|---|
| `top` | `0` | first row's top edge |
| `pitch` | `0` | row-to-row distance |
| `gap` | `8` | how much of `pitch` is empty, so the card is `pitch - gap` |
| `bottom` | just above the hint line, or above the pager strip if `pager` | the list stops here |
| `pager` | `false` | set it if you call `ui.pager`, so `bottom` leaves room |
| `x`, `w` | `theme.PAD`, `screen.content_w` | |
| `count` | `0` | how many items — set this every frame |
| `page` | `1` | which page is showing |

**Indices are 1-based**, so `files[i]` works with no arithmetic. So are pages.

**How many rows fit is derived, not declared.** It falls out of `top`, `pitch`
and `bottom`, which is what stops a row height you retuned from painting over
whatever is below the list. If you draw no `ui.hint`, pass `bottom = screen.h`
to get the space back.

Set `pager = true` whenever you draw one. `ui.pager` sits just under the list
and the list defaults to ending just above the hint, so without it there is
nothing in between and the arrows land on the hint line.

`ui.page(list, kind)` is the whole of paging: it handles a sideways swipe or a
tap on an arrow `ui.pager` drew, writes the new page into your table, and marks
the display dirty. Forward every event to it and you are done. It returns
`true` for **any** sideways swipe, including at the first and last page — an
unhandled swipe reaches the system back action, so a list that stopped
consuming them at its ends would drop the user out of the app.

`ui.rows` also clamps `list.page` to the current `count` and writes it back, so
a list that shrinks under you can't leave the page number pointing past its own
end.

#### Why lists page instead of scrolling

The touch chip reports a tap once, on release, and everything else as a single
finished gesture. There is no stream of positions while your finger is down, so
a scroll offset that follows it is not something this hardware can produce — by
any app, at any price. Paging is not a simplification of scrolling here; it is
what the panel supports.

Sideways rather than up and down because swipe-up is the system back action
(rule 5). A list that took it would owe the user another way out, and one that
only scrolled downward would be worse than paging.

### `sys` — the watch

Each returns `nil` unless declared in `needs`.

| Call            | Needs     | Returns                                                                          |
|-----------------|-----------|----------------------------------------------------------------------------------|
| `sys.uptime()`  | —         | ms since boot                                                                    |
| `sys.time()`    | `clock`   | `{year, month, day, hour, minute, second, weekday, month_name, day_name, valid}` |
| `sys.battery()` | `battery` | `{percent, volts}`                                                               |
| `sys.imu()`     | `imu`     | `{ax, ay, az, gx, gy, gz}` — g and deg/s                                         |
| `sys.steps()`   | `steps`   | `{steps, cadence, doubling}` — steps since your app opened, steps/min            |
| `sys.wifi()`    | `net`     | `{connected, ssid, rssi}`                                                        |

`sys.time().valid` is false until the clock has been set by NTP or by hand.
Showing a confident wrong time is worse than saying it is unknown.

`sys.steps()` counts only while your app is open. The watch starts counting
from zero when an app that declared `steps` opens and stops when it closes;
there is no all-day count to read. Count steps with this, not by reading
`sys.imu()` in `update()`: the step counter samples at a fixed rate on its own
task, and your `update()` does not run often or evenly enough to catch every
footfall. `doubling` is `true` when the watch is counting one arm swing as two
steps (see `docs/step-detection.md`).

### `sys.alarm` — scheduling alarms

Needs `alarm`. Without it, `sys.alarm` itself is `nil`.

Your app **schedules** alarms; the watch rings them. When one goes off, a
system screen with **Snooze** and **Dismiss** appears over whatever is open and
the buzzer sounds — whether or not your app is running. There are no
callbacks: your script is not running when it rings. Read what happened the
next time your app opens, with `sys.alarm.events()`.

| Call                                                  | Returns                                                            |
|-------------------------------------------------------|--------------------------------------------------------------------|
| `sys.alarm.set{hour, minute, days?, label?, snooze?}` | alarm id, or `nil, reason`                                         |
| `sys.alarm.after(seconds, label?)`                    | one-shot timer; id, or `nil, reason`                               |
| `sys.alarm.at(time, label?)`                          | one-shot at a unix-local time; id, or `nil, reason`                |
| `sys.alarm.list()`                                    | `{ {id, hour, minute, days, label, enabled, snoozed, next}, ... }` |
| `sys.alarm.enable(id, on?)`                           | `true`, or `nil, reason`                                           |
| `sys.alarm.cancel(id)`                                | `true`, or `nil, reason`                                           |
| `sys.alarm.cancel_all()`                              | how many were removed                                              |
| `sys.alarm.events()`                                  | `{ {id, result, at}, ... }` — reading clears them                  |

- `days`: omit for once, `'daily'`, `'weekdays'`, `'weekends'`, a list like
  `{'mon', 'wed', 'fri'}`, or a bitmask (bit 0 = Sunday).
- `snooze`: minutes, 1–60, default 9.
- `label`: up to 19 characters, shown on the ring screen.
- `result` is `'dismissed'`, `'snoozed'` or `'timeout'` (nobody answered for
  five minutes — handled exactly like dismissed).
- Reasons: `'bad time'`, `'bad days'`, `'bad snooze'`, `'too soon'`,
  `'too far'`, `'clock not set'`, `'limit'`, `'full'`, `'no such alarm'`,
  `'expired'`, `'busy'` (that alarm is ringing right now).

Rules:

- **Only your own.** `list`, `enable` and `cancel` only see alarms your app
  made. The user sees all of them in the Alarms app and can delete any.
- **At most 4 per app**, and 16 on the watch in total.
- **No ringing right now.** `after()` needs at least 60 seconds, `after()` and
  `at()` at most a week, and there is no call that rings immediately.
- **Timers need a set clock.** `after()` and `at()` return `nil, 'clock not set'`
  until `sys.time().valid` is true. `set{}` alarms wait until the clock is set.
- **Nothing rings while the watch is off.**
- Uninstalling your app deletes its alarms.

```lua
function on_event(kind, x, y)
  if kind == 'tap' and ui.tapped('tea') then
    local id, err = sys.alarm.after(4 * 60, 'Tea is ready')
    status = id and 'timer set' or err
    dirty()
    return true
  end
end

function on_enter()
  for _, e in ipairs(sys.alarm.events()) do
    if e.result == 'dismissed' then status = 'enjoy your tea' end
  end
end
```

### `sys.media` - the media remote

Needs `media`. Without it, `sys.media` itself is `nil`.

One feature, two transports. **AMS** (Apple Media Service) carries the track
metadata and the richer commands; **HID** carries eight bits and works against
anything. Your app never picks between them - `send` tries AMS and falls back
to HID by itself.

| Call                     | Returns                     |
|--------------------------|-----------------------------|
| `sys.media.state()`      | a table, always (see below) |
| `sys.media.send(action)` | `true`, or `nil, why`       |

`state()` returns a table even with the radio down, because an app still has to
draw "Bluetooth off" - a `nil` there would be indistinguishable from a missing
grant, which is what `nil` means everywhere else in `sys`.

| Field                                 |                                                                  |
|---------------------------------------|------------------------------------------------------------------|
| `available`                           | AMS is up, so the metadata below is real                         |
| `playing`                             | always `false` when `available` is false                         |
| `title`, `artist`, `album`, `player`  | strings; `''` without AMS                                        |
| `duration`, `elapsed`                 | seconds; `elapsed` is extrapolated between phone updates, so it moves smoothly without you polling |
| `volume`, `have_volume`               | 0-1, and whether the phone has actually said                     |
| `connected`, `subscribed`, `ready`    | the BLE link, and whether the phone took the HID service         |
| `enabled`                             | the user has Bluetooth switched on                               |
| `status`                              | one line of human-readable link state                            |

`action` is one of `play_pause`, `next`, `prev`, `vol_up`, `vol_down`, `mute`.
Anything else is `nil, 'bad command'`.

There is deliberately **no `play` or `pause`**. AMS distinguishes them, HID has
only a toggle, and a fallback that silently does the opposite of what was asked
is worse than a toggle that is always a toggle.

On failure `why` is the line you would want to put on screen: `'bluetooth off'`,
`'not connected'`, or `'not subscribed'`. `mute` is HID-only - AMS has no mute
command - so it is the one action that does nothing until the phone has
subscribed.

```lua
function render()
  local m = sys.media.state()
  gfx.clear(theme.BG)
  if m.available then
    ui.center_text(m.title, 34, 2)
    ui.progress_bar(theme.PAD, 82, screen.content_w, 6,
                    m.duration > 0 and m.elapsed / m.duration or 0)
  else
    ui.center_text(m.status, 40, 1, theme.WARN)
  end
  ui.button(90, 150, 60, 40, '>>', false, 1, 'next')
end

function on_event(kind, x, y)
  if kind == 'tap' and ui.tapped('next', 6) then
    local ok, why = sys.media.send('next')
    if not ok then print(why) end
    return true
  end
  return false
end
```

Repaint on a timer only while something is playing - a paused screen costs
nothing. The seeded **Music** app (`lua/music`) is the full worked example.

### `sys.notify` - the phone's notifications

Needs `notify`. Without it, `sys.notify` itself is `nil`.

**This is the most privacy-sensitive permission on the watch.** It reads every
notification the phone shows - who messaged, and what they said. The App Store
says so in plain words before anyone installs an app that asks for it, so only
declare it if reading notifications is what your app is for.

Notifications arrive whether or not your app is running: the watch keeps the
phone's most recent ones (up to 20, in RAM only) in a system store, shows a
banner and buzzes, and your app reads that store back. They come from an
iPhone over ANCS, on the same Bluetooth link the Music app uses; an Android
phone never provides any.

| Call                                   | Returns                                                             |
|----------------------------------------|---------------------------------------------------------------------|
| `sys.notify.count()`                   | `total, unread`                                                     |
| `sys.notify.list()`                    | `{ {id, app, title, subtitle, date, read, category}, ... }` newest first |
| `sys.notify.get(id)`                   | the full record (see below), or `nil` if it is gone                 |
| `sys.notify.markRead(id)`              | `true`, or `false` if it is gone                                    |
| `sys.notify.action(id, which)`         | `true` if the phone was asked; `which` is `'positive'` or `'negative'` |
| `sys.notify.available()`               | `true` while the iPhone's notification service is connected         |
| `sys.notify.focus()`                   | the id a tapped banner asked to open, or `nil` - reading clears it  |
| `sys.notify.generation()`              | a number that changes whenever anything in the store does           |

`get(id)` returns everything `list()` does, plus:

| Field                    |                                                                 |
|--------------------------|-----------------------------------------------------------------|
| `message`                | the body text, up to 255 bytes                                  |
| `posLabel`, `negLabel`   | the phone's own labels for the two actions (`'Answer'`, `'Clear'`...); may be `''` |
| `positive`, `negative`   | whether the phone offers that action at all                     |
| `silent`, `important`    | the phone's flags for this notification                         |

- `id` is the watch's own number, not the phone's. Once the notification is
  cleared on the phone, or the connection drops, its id stops resolving -
  `get` returns `nil` - rather than ever pointing at a different notification.
- `app` is the app's display name; `date` is the phone's local time as
  `'yyyyMMddTHHmmSS'` (`'20260927T140512'`); `category` is one of `'other'`,
  `'incoming_call'`, `'missed_call'`, `'voicemail'`, `'social'`, `'schedule'`,
  `'email'`, `'news'`, `'health'`, `'business'`, `'location'`,
  `'entertainment'`.
- Text is passed through as the phone sent it, which is UTF-8. The watch font
  is ASCII, so replace what it cannot draw (the Notifications app shows how).
- `action` returns `false` when the notification is gone, the phone did not
  offer that action, or it is not connected. Any other `which` is an error.
  There are no replies - iOS does not offer them to accessories.
- Everything is cleared when the phone disconnects; iOS sends the current set
  again when it reconnects.

`focus()` and `generation()` are additions beyond reading: `focus()` is how a
tap on the notification banner opens the Notifications app on that entry, and
`generation()` lets a screen repaint only when something changed instead of
diffing `list()` every frame:

```lua
local gen

function update(now)
  local f = sys.notify.focus()
  if f then open(f) end                       -- a banner was tapped
  if sys.notify.generation() ~= gen then
    gen = sys.notify.generation()
    items = sys.notify.list()
    dirty()
  end
end
```

The seeded **Notifications** app (`lua/notify`) is the full worked example:
list, unread markers, paged message, action buttons.

### `sound` - the buzzer

Needs `sound`. Without it, `sound` itself is `nil`.

| Call                          | Returns / does                                              |
|-------------------------------|-------------------------------------------------------------|
| `sound.tone(hz, ms)`          | one tone; `true`, or `false` if refused                     |
| `sound.play(pattern, loop?)`  | a tune; `true`, or `false` if refused                       |
| `sound.cue(name)`             | `'click'`, `'tick'`, `'success'`, `'error'`, `'notify'`     |
| `sound.note(name)`            | `'A4'` → `440`, or `nil`                                    |
| `sound.stop()`                | stops your sound                                            |
| `sound.playing()`             | `true` while your sound is playing                          |
| `sound.enabled()`             | `false` when the user has switched app sounds off           |

A `pattern` is either a string or a table:

```lua
sound.play('C5:120 E5:120 G5:240 R:60 C6:400')      -- NOTE:MS, R = rest
sound.play({ {523, 120}, {659, 120}, {0, 60} })     -- {hz, ms}, 0 = rest
```

Notes are `A`–`G`, optional `#` or `b`, octave 3–8 (`C#5`, `Bb4`). A plain
number is a frequency (`'440:100'`). Durations are milliseconds.

Limits: 100–8000 Hz, 10–2000 ms a note, 32 notes and 10 seconds a pattern.
Going past one is an error that names the limit — it is a bug in your app.

Rules:

- **Alarms win.** While an alarm is ringing, `tone`, `play` and `cue` return
  `false` and play nothing. A sound interrupted by an alarm does not resume.
- **The user decides.** Volume is the user's setting; there is no call to
  change it. With *Settings > Sound > App sounds* off, calls still succeed
  and `playing()` still reports the pattern's timing, but nothing is heard.
  Check `sound.enabled()` if you want to show a muted icon.
- **Only while you are on screen.** Your sound stops when the user leaves your
  app or the watch goes to sleep.
- **Loops stop after 60 seconds.** Call `play` again to keep going.

```lua
function on_event(kind, x, y)
  if kind == 'tap' and ui.tapped('ok') then
    sound.cue('success')
    return true
  end
end
```

### `store` — persistent data

| Call                      |                     |
|---------------------------|---------------------|
| `store.get(key, default)` |                     |
| `store.set(key, value)`   | numbers and strings |

**The default decides the type.** `store.get('n', 0)` returns an integer;
`store.get('n', 0.0)` returns a float. Numbers are stored as 32-bit floats, so
integers above ~16 million lose exactness — fine for scores and counters.

Your storage is private. No other app can read or write it, and uninstalling
your app deletes it.

### Events

`on_event(kind, x, y)` receives one of:

`tap`, `long_press`, `swipe_up`, `swipe_down`, `swipe_left`, `swipe_right`

`x` and `y` are screen coordinates. **Return `true` if you handled it**,
`false` to pass it to the system.

### Lua standard library

Available: `math`, `string`, `table`, and the usual base functions.

Not available: `io`, `os`, `package`, `debug`, `coroutine`, `load`, `dofile`,
`loadfile`, `require`, `collectgarbage`.

`math.random` is seeded from hardware entropy — you do not need
`math.randomseed`, and calling it will make your app *less* random.

---

## `app.json`

| Field         | Required | Notes                                                          |
|---------------|----------|----------------------------------------------------------------|
| `id`          | yes      | `[a-z0-9_]`, **11 characters max**, must equal the folder name |
| `name`        | yes      | launcher label, 19 chars max, ~10 before it overflows the row  |
| `version`     | yes      | semver; bump it on every release                               |
| `author`      | yes      |                                                                |
| `description` | no       | 39 characters max                                              |
| `needs`       | no       | any of `clock`, `battery`, `imu`, `steps`, `net`, `alarm`, `sound`, `media`, `notify` |

**Never change `id` after release.** It is the key to every user's saved data
for your app. Rename it and that data is orphaned with no migration path.
`name` you can change freely.

The 11-character limit is not arbitrary: your data lives in a storage namespace
called `app_<id>`, and the platform caps those at 15.

`needs` is read when the app is registered — at boot, on install, and on a
store upgrade. Saving `app.json` through the [dev server](dev-server.md) also
re-reads it, so a newly declared library appears the next time you open the
app, no restart needed.

Only declare what you use. `needs` is shown to users before they install, and
anything undeclared returns `nil`.

---

## Publishing

Apps are listed in a `catalog.json` that watches fetch over WiFi.

1. Put your folder in `store-apps/<id>/`
2. Run `python3 tools/generate_catalog.py`
3. Commit `catalog.json` to the repo root and your app under `apps/<id>/main.lua`

The catalog is generated, never hand-written — it carries the real file size
and a signature over your script's bytes, and a stale one is refused by the
watch.

**Your script is signed, and the watch checks it.** `generate_catalog.py`
hashes `main.lua` and signs that hash with the release key; the watch verifies
against the public key in its firmware before the script ever reaches the VM.
Two consequences worth knowing:

- **Edit the script, regenerate the catalog.** Uploading a changed `main.lua`
  without re-running the generator gives every watch
  `Content does not match hash`. `./tools/preflight.sh` catches this before you
  publish.
- **Upload the file the catalog describes.** The signature covers exact bytes,
  so the copy you host and the copy in `store-apps/` must be identical.

To ship an update, bump `version` and regenerate. Watches show an **update**
badge, and installing it **keeps the user's saved data**. Uninstalling does not.

---

## What you cannot do

By design, not by omission:

- **No GPIO, I²C, SPI, or pin access.** Hardware is reached through `sys`.
- **No network.** No sockets, no HTTP.
- **No filesystem.** `store` is your only persistence. The one exception is
  deliberately narrow: [`sprite.load`](#sidecar-sprite-files) reads, and only
  reads, files your own app shipped in its own `assets/` folder. There is no
  write, no listing, no way to name a file outside that folder, and no way to
  reach another app's.
- **No other app's data.**
- **No firmware updates.** Only the user starts those, from Settings.
- **No blocking.** Overrun your budget and you are stopped.
- **No unbounded memory.** ~4 MB per app (PSRAM-backed); past that you get a
  clean out-of-memory error.

The last three are enforced by the runtime, so a buggy or hostile app produces
a dead screen, never a dead watch.

---

## Debugging

`print()` goes to the serial log at 115200 baud, prefixed `[lua]`, and to the
dev server's console, prefixed with your app's id (`[myapp] hello`). The
console also shows every error that stops your script, compile errors
included, and each one links to its line. It's the easier of the two: no
cable, and it keeps the last 4 KB, so output from before you opened the page
is still there.

When your app errors, the watch shows the message with a line number and stops
calling you until re-entered. Common ones:

| Message                               | Cause                                                        |
|---------------------------------------|--------------------------------------------------------------|
| `script exceeded its Nms time budget` | a loop that does not finish — usually a `while` with no exit |
| `not enough memory`                   | past the ~4 MB cap; usually a table growing without bound    |
| `attempt to index a nil value`        | a `sys.*` call returned `nil` — check `needs`                |
| `attempt to call a nil value`         | typo, or a function the sandbox does not provide             |

Errors are contained. The rest of the watch keeps running, and swipe-up still
works — so you can always get out and uninstall.

### Iterating without a reflash

[Quick start](#from-a-browser-on-the-watch) covers the loop itself: browse to
the watch, edit, Run, read the console. The rest of what the page does:

- **Syntax check on every save.** Saving a `.lua` file tells you whether it
  parses, with the line number if it does not. The watch compiles it without
  running it. It saves either way, so a broken file is still yours to fix.
- **Upload, not just edit.** Dropping a `main.lua` into a folder that does not
  exist yet creates the app and registers it live. It is appended to the end
  of the launcher, so look on the last page.
- **Folders and assets.** You can create folders and upload `.spr` files
  beside your script, so sidecar sprites can be swapped without a rebuild.
- **It edits what is running.** The files under `/apps` are the same ones the
  launcher loads, seeded and store-installed apps included — so you can open a
  published app, change a line and see it on the next entry. Your edit sticks
  across reboots; what overwrites it is the thing that installed the app
  shipping a new version (a reflash carrying a changed seed, a store update).

Two things it is not. It is not a way to *publish*: a script edited on the
watch diverges from the copy in `store-apps/`, and the store's signature is
over the published bytes, so a real release still goes through
[Publishing](#publishing). And it is not running until you start it — it ships
compiled in, but nothing listens until you start it from Settings → Developer,
and then only with the code on the watch's screen. Paths are checked by
`WebPaths.h`, and deleting an app's folder is an uninstall, never a raw
delete. See
**[dev-server.md](dev-server.md)**, and
[security.md](security.md#what-it-does-not-cover) for what that costs.

---

## Reference apps

Most of these do **not** ship. `lua-test-apps/` is source to read and borrow
from, not firmware content — the only apps seeded onto a watch are
`lua/music/` and `lua/notify/`. To run one, upload its `app.json` and `main.lua` through
the [dev server](#from-a-browser-on-the-watch), or copy the folder into `lua/`
and reflash.

|                             |                                                          |
|-----------------------------|----------------------------------------------------------|
| `lua/music/`                | the media remote — `sys.media`, six hand-drawn glyphs; seeded |
| `lua/notify/`               | Notifications — `sys.notify`, paged list and detail, actions; seeded |
| `lua-test-apps/apptemplate/` | every lifecycle function, annotated — copy this to start |
| `lua-test-apps/hello/`      | the minimum: draw, tap, store                            |
| `lua-test-apps/listtest/`   | `ui.list` paging, in Lua                                 |
| `lua-test-apps/spritedemo/` | animation from inline base64, via `sprite.decode`        |
| `lua-test-apps/spriteload/` | animation from `assets/*.spr`, via `sprite.load`         |
| `lua-test-apps/spin/`, `hog/` | deliberately broken, to show what containment looks like |
| `store-apps/snakelua/`      | a full game — timed loop, swipes, pause, high score      |
| `store-apps/bigclock/`      | `sys.time()` with the `valid` flag handled               |
| `store-apps/batt/`          | `sys.battery()` and a progress bar                       |
