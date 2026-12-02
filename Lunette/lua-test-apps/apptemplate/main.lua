-- App Template -- copy this folder, rename it, fill in the blanks.
--
-- Every lifecycle function below is OPTIONAL -- Lua just leaves undefined
-- ones alone, and the runtime checks with hasFunction() before calling them.
-- Delete what you don't need. This file defines all five so you can see the
-- whole shape at once; docs/writing-apps.md has the full rulebook.
--
-- BEFORE YOU SHIP: rename the id in app.json (folder name must match it,
-- [a-z0-9_]{1,11}), set test to false, and run
-- python3 tools/generate_seed.py to pick it up.

-- ---------------------------------------------------------------------------
-- STATE
-- Locals at file scope. Thrown away every time the app is left and rebuilt
-- fresh in on_enter() -- do NOT rely on top-level initializers running only
-- once, because they run on every visit. Anything that must survive a visit
-- goes through store (see on_exit below).
-- ---------------------------------------------------------------------------

local score = 0

-- ---------------------------------------------------------------------------
-- on_enter() -- runs every time the app is opened, not just the first time.
-- Budget: 100ms. Load persisted state here.
-- ---------------------------------------------------------------------------

function on_enter()
  score = store.get('score', 0)

  -- sys.* calls return nil unless declared in app.json's "needs" AND the
  -- hardware is actually present -- handle both the same way:
  --
  -- local t = sys.time()
  -- if not t then
  --   -- no clock granted, or no RTC on this board
  -- end
end

-- ---------------------------------------------------------------------------
-- update(now) -- runs every loop tick regardless of what's on screen.
-- `now` is milliseconds since boot. Budget: 20ms.
--
-- Gate anything periodic on your own timer -- there is no sleep(), and this
-- runs far more often than you want to act.
-- ---------------------------------------------------------------------------

local last_tick = 0

function update(now)
  if now - last_tick < 1000 then return end   -- once a second, e.g.
  last_tick = now

  -- ... periodic work here ...

  dirty()   -- only if something the user should see actually changed
end

-- ---------------------------------------------------------------------------
-- render() -- called when the screen needs repainting (after dirty()).
-- Budget: 50ms. Draw the WHOLE screen every time -- this paints into an
-- offscreen buffer, so a full repaint is exactly as fast as a partial one
-- and never flickers. Do not try to patch just the changed region.
-- ---------------------------------------------------------------------------

function render()
  gfx.clear(theme.BG)
  ui.header('APP TEMPLATE')

  ui.center_text('score: ' .. score, screen.h // 2, 2, theme.TEXT)
  -- test comment

  -- Drawing primitives:
  --   gfx.fill_rect(x, y, w, h, color?)
  --   gfx.fill_round_rect(x, y, w, h, radius?, color?)
  --   gfx.rect(x, y, w, h, color?)          -- outline
  --   gfx.circle(x, y, r, color?, filled?)
  --   gfx.line(x0, y0, x1, y1, color?)
  --   gfx.text(s, x, y, size?, color?)
  --
  -- Sprites (see lua/spritedemo/ for a full worked example):
  --   local sprite_bytes = sprite.decode(some_b64_string)   -- once, not per-frame
  --   gfx.sprite(sprite_bytes, x, y, w, h, trans?)
  --
  -- Widgets:
  --   ui.button(x, y, w, h, label, filled?, size?, id?)
  --   ui.card(x, y, w, h, color?, id?)
  --   ui.panel(x, y, w, h, fill?, outline?, radius?)
  --   ui.progress_bar(x, y, w, h, frac, fill?, track?, outlined?)
  --   ui.toggle(x, y, on?, id?)
  --   ui.right_text(s, right_x, y, size?, color?)
  --   ui.text_in(rect, s, size?, align?, inset?, color?)
  --   ui.text_width(s, size?)                       -- for your own centering
  --
  -- ui.text_in puts text inside a rect -- vertically centred always,
  -- horizontally per align ('center' default, or 'left'/'right', with inset
  -- pulling it in from that edge). ui.card returns the rect it drew, so a
  -- list row is two calls and no arithmetic:
  --
  --   local row = ui.card(theme.PAD, y, screen.content_w, 28)
  --   ui.text_in(row, 'Settings', 1, 'left', 10)
  --   ui.text_in(row, '>', 1, 'right', 10)
  --
  -- screen.content_w is screen.w - theme.PAD * 2, the width of a full-bleed
  -- element inset by the standard padding.

  -- TAP TARGETS: give the widget an id here, ask ui.tapped(id) in on_event().
  -- The system remembers where it drew, so there is no rect to store between
  -- frames and nothing to keep in sync when the layout moves.
  ui.button(theme.PAD, 180, screen.content_w, 44, 'Add one', true, 1, 'add_btn')

  ui.hint('swipe up to go back')
end

-- ---------------------------------------------------------------------------
-- on_event(kind, x, y) -- one gesture per call. Budget: 30ms.
--
-- kind is one of: tap, long_press, swipe_up, swipe_down, swipe_left,swipe_right
-- Return true if you handled it, false to let the system have it.
-- That's how "swipe up = back" works. If you consume swipe_up (e.g. a
-- game steering with swipes),
-- you MUST give the user another way out, e.g.:
-- if kind == 'long_press' then quit() return true end
--
-- ui.tapped(id, slop?) answers "did THIS event land on the widget I drew
-- under that id last frame?" -- so you never store a rect, and moving a
-- button in render() needs no matching change down here. It tests the point
-- only, not the gesture: check `kind` yourself if a long-press on the same
-- widget should mean something different. A widget you didn't draw this frame
-- reads as false, which is what you want for a conditionally-hidden button.
--
-- x, y and ui.hit(x, y, rect, slop?) still work exactly as before, for
-- anything you draw with raw gfx.* calls that has no widget to attach an id
-- to. Either style is fine; they mix freely.
-- ---------------------------------------------------------------------------

function on_event(kind, x, y)
  if kind == 'tap' and ui.tapped('add_btn', 6) then -- if we tapped the button with id 'add_btn' (with a slop of 6 pixels)
    score = score + 1 -- increment score by 1
    dirty() -- mark the screen as needing to be redrawn
    return true -- we handled the tap event, so return true
  end

  return false   -- if we get here, let swipe_up (and anything else unhandled) reach the system
end

-- ---------------------------------------------------------------------------
-- on_exit() -- runs when the app is left. Budget: 100ms.
--
-- Storage is flash, not RAM -- write here (or on a user action), NEVER from
-- update() or render(). Flash has a finite erase budget.
-- ---------------------------------------------------------------------------

function on_exit()
  store.set('score', score)
end
