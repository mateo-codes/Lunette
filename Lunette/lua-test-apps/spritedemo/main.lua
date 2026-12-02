-- Sprite Demo -- the minimum viable animated player.
--
-- Reference app for gfx.sprite() / sprite.decode(), the same role hello/
-- plays for store/tap. If a sprite-drawing app you're writing does not work,
-- check it against this one first.
--
-- THE SPRITE DATA below is what tools/png_to_sprite.py emits -- paste its
-- output in verbatim, decode once, keep the decoded bytes around. Decoding is
-- cheap but there is no reason to pay for it every render() when it never
-- changes.
--
-- ANIMATION. Two 16x16 frames (legs together / legs apart) alternated on a
-- timer in update(), same pattern as any other timed loop: gate on `now`,
-- call dirty() only when something actually changed.
--
-- MOVEMENT. Swipe left/right sets direction and nudges speed; the player
-- walks on its own via update(). Tap makes it hop. Swipe up is NOT consumed,
-- so the system's back gesture still works -- no quit() needed here, unlike
-- a game that steers with swipes.

-- ---- sprite data (from: python3 tools/png_to_sprite.py walk1.png walk2.png --name player_walk) ----
-- Base64 wrapped across lines by png_to_sprite.py so this stays readable
-- instead of one line scrolling off-screen. sprite.decode() ignores the
-- newlines -- see LuaVm.h's l_spriteDecode, which already skipped any
-- non-base64 byte before this change; the generator was the only side that
-- needed updating.

local player_walk_1_w, player_walk_1_h = 16, 16 -- given by png_to_sprite.py
local player_walk_1_b64 = [[
H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+JT+lP6U/h/4H/gf
+B/4H/gf+B/4H/gf+B/4H/gf+JT+lP6U/pT+lP4f+B/4H/gf+B/4H/gf+B/4H/gf+B/4lP6U/pT+
lP6U/h/4H/gf+B/4H/gf+B/4H/gf+B/4H/iU/pT+lP6U/pT+H/gf+B/4H/gf+B/4H/gf+B/4H/gf
+B/4lP6U/pT+H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/42zvbO9s72zsf+B/4H/gf+B/4H/gf+B/4
H/gf+B/4H/jbO9s72zvbOx/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+Ns72zvbO9s7H/gf+B/4H/gf
+B/4H/gf+B/4H/gf+B/42zvbO9s72zsf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/jbO9s72zvbOx/4
H/gf+B/4H/gf+B/4H/gf+B/4H/gf+EcpRykf+EcpRykf+B/4H/gf+B/4H/gf+B/4H/gf+B/4RylH
KR/4RylHKR/4H/gf+B/4H/gf+B/4H/gf+B/4H/hHKUcpH/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4
H/gf+EcpRykf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/g=
]]
local player_walk_1 = sprite.decode(player_walk_1_b64)

local player_walk_2_w, player_walk_2_h = 16, 16 -- given by png_to_sprite.py 
local player_walk_2_b64 = [[
H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+JT+lP6U/h/4H/gf
+B/4H/gf+B/4H/gf+B/4H/gf+JT+lP6U/pT+lP4f+B/4H/gf+B/4H/gf+B/4H/gf+B/4lP6U/pT+
lP6U/h/4H/gf+B/4H/gf+B/4H/gf+B/4H/iU/pT+lP6U/pT+H/gf+B/4H/gf+B/4H/gf+B/4H/gf
+B/4lP6U/pT+H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/42zvbO9s72zsf+B/4H/gf+B/4H/gf+B/4
H/gf+B/4H/jbO9s72zvbOx/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+Ns72zvbO9s7H/gf+B/4H/gf
+B/4H/gf+B/4H/gf+B/42zvbO9s72zsf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/jbO9s72zvbOx/4
H/gf+B/4H/gf+B/4H/gf+B/4H/gf+EcpRykf+EcpRykf+B/4H/gf+B/4H/gf+B/4H/gf+B/4RylH
KR/4RylHKR/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/hHKUcpH/gf+B/4H/gf+B/4H/gf+B/4
H/gf+B/4H/gf+EcpRykf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/gf+B/4H/g=
]]
local player_walk_2 = sprite.decode(player_walk_2_b64)

local FRAMES     = { player_walk_1, player_walk_2 }
local SPRITE_W   = player_walk_1_w
local SPRITE_H   = player_walk_1_h

local GROUND_Y   = screen.h - 60
local STEP_MS    = 140     -- animation frame swap interval
local MOVE_MS    = 16      -- position update interval (~60fps feel)
local WALK_SPEED = 2       -- px per MOVE_MS tick

local x, dir, frame
local last_step, last_move
local hop, hop_v, grounded

function on_enter()
  x = (screen.w - SPRITE_W) // 2
  dir = 1
  frame = 1
  last_step = 0
  last_move = 0
  hop = 0
  hop_v = 0
  -- Tracked separately from "hop == 0", which the physics only passes
  -- through for a single ~16ms tick per hop -- checking it directly in
  -- on_event made spam-tapping land a hop maybe 8% of the time. grounded is
  -- set the instant a landing happens and cleared the instant a hop starts,
  -- so a tap has the FULL ~180ms of hang time to register, not one tick of it.
  grounded = true
end

function update(now)
  if now - last_step >= STEP_MS then
    last_step = now
    frame = frame % #FRAMES + 1
    dirty()
  end

  if now - last_move >= MOVE_MS then
    last_move = now
    x = x + dir * WALK_SPEED
    if x < 0 then x, dir = 0, 1 end
    if x > screen.w - SPRITE_W then x, dir = screen.w - SPRITE_W, -1 end

    -- simple hop physics: a tap sets hop_v negative, gravity pulls it back
    if hop ~= 0 or hop_v ~= 0 then
      hop = hop + hop_v
      hop_v = hop_v + 1
      if hop >= 0 then hop, hop_v, grounded = 0, 0, true end
    end
    dirty()
  end
end

function render()
  gfx.clear(theme.BG)
  ui.header('SPRITE DEMO')

  gfx.sprite(FRAMES[frame], x, GROUND_Y + hop, SPRITE_W, SPRITE_H)

  -- ground line so the hop and walk read clearly against something
  gfx.line(0, GROUND_Y + SPRITE_H, screen.w, GROUND_Y + SPRITE_H, theme.TEXT_DIM)
  
  ui.center_text('grounded: ' .. tostring(grounded), 40, 1,
                  grounded and theme.GOOD or theme.WARN)
  ui.hint('swipe to steer, tap to hop')
end

function on_event(kind, x_ev, y_ev)
  if kind == 'tap' then
    if grounded then
      hop_v = -6
      grounded = false
    end
    dirty()   -- redraw so the debug counters update even mid-air
    return true
  end
  if kind == 'swipe_right' then
    dir = -1
    return true
  end
  if kind == 'swipe_left' then
    dir = 1
    return true
  end
  -- swipe_up / swipe_down / long_press are NOT handled here, so they fall
  -- through to the system -- this app never needs quit() because it never
  -- takes the user's only way out.
  return false
end
