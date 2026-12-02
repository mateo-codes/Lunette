-- Music - the media remote, as a Lua app.
--
-- Ported from the native apps-test/music, which stays as a reference harness.
-- Nothing here touches BLE. The entire radio story is sys.media, granted by
-- "media" in app.json: state() is a snapshot to draw, send() is one of six
-- transport actions that tries AMS and falls back to HID without this file
-- having to know either exists.
--
-- Still no artwork and no draggable scrubber - AMS provides neither. The
-- progress bar is real though: the phone sends elapsed plus a playback rate
-- and the binding extrapolates between updates, so it moves smoothly without
-- this app polling anything.

local FLASH_MS = 140
local MSG_MS   = 2000

local m                    -- last sys.media.state()
local flash, flash_at      -- which button is lit, and since when
local msg, msg_at
local tick_at = 0

-- Rects are both hit area and drawing bounds. Round buttons are circles
-- inscribed in a square rect, which keeps the touch target slightly larger
-- than the visible circle - forgiving in exactly the right direction on a
-- 240px panel you are prodding with a thumb.
--
-- Transport is centred on x=120: 50px circles either side of a 68px hero,
-- with 11px between them. Volume is three pills below.
local BTN = {
  { x =  25, y = 133, w = 50, h = 50, s = 11, round = true,  cmd = 'prev'     },
  { x =  86, y = 124, w = 68, h = 68, s = 14, round = true,  cmd = 'play_pause', primary = true },
  { x = 165, y = 133, w = 50, h = 50, s = 11, round = true,  cmd = 'next'     },
  { x =  24, y = 214, w = 60, h = 40, s =  9, round = false, cmd = 'vol_down' },
  { x =  90, y = 214, w = 60, h = 40, s =  9, round = false, cmd = 'mute'     },
  { x = 156, y = 214, w = 60, h = 40, s =  9, round = false, cmd = 'vol_up'   },
}

-- ---- helpers --------------------------------------------------------------

-- Truncates rather than letting a long title run off the panel.
local function fit(s, max_chars)
  if not s or s == '' then return '' end
  if #s <= max_chars then return s end
  return s:sub(1, max_chars - 2) .. '..'
end

local function mmss(sec)
  if not sec or sec < 0 then sec = 0 end
  local t = math.floor(sec)
  return string.format('%d:%02d', t // 60, t % 60)
end

-- Everything that changes what is on screen. Deliberately NOT elapsed: it
-- moves continuously, so diffing it would mark the screen dirty every single
-- frame and undo the whole point of rule 1. The one-second tick below is what
-- makes the progress bar advance.
local function changed(a, b)
  if not a or not b then return a ~= b end
  return a.available  ~= b.available
      or a.playing    ~= b.playing
      or a.title      ~= b.title
      or a.artist     ~= b.artist
      or a.player     ~= b.player
      or a.duration   ~= b.duration
      or a.volume     ~= b.volume
      or a.have_volume ~= b.have_volume
      or a.connected  ~= b.connected
      or a.subscribed ~= b.subscribed
      or a.ready      ~= b.ready
      or a.enabled    ~= b.enabled
      or a.status     ~= b.status
end

-- ---- glyphs ---------------------------------------------------------------

-- Nudged right by a couple of pixels: a triangle's visual centre of mass sits
-- left of its bounding box, so a mathematically centred play icon looks off.
local function glyph_play(cx, cy, s, c)
  gfx.fill_triangle(cx - s + 3, cy - s, cx - s + 3, cy + s, cx + s - 1, cy, c)
end

local function glyph_pause(cx, cy, s, c)
  local w = (s >= 13) and 5 or 4
  gfx.fill_rect(cx - w - 3, cy - s, w, 2 * s, c)
  gfx.fill_rect(cx + 3, cy - s, w, 2 * s, c)
end

-- Both symbols together: the command is a toggle and we do not know the state.
local function glyph_play_pause(cx, cy, s, c)
  gfx.fill_triangle(cx - s, cy - s, cx - s, cy + s, cx - 2, cy, c)
  gfx.fill_rect(cx + 2, cy - s, 3, 2 * s, c)
  gfx.fill_rect(cx + 7, cy - s, 3, 2 * s, c)
end

local function glyph_skip(cx, cy, s, c, forward)
  local bar = 3
  if forward then
    gfx.fill_triangle(cx - s, cy - s, cx - s, cy + s, cx + s - bar - 1, cy, c)
    gfx.fill_rect(cx + s - bar, cy - s, bar, 2 * s, c)
  else
    gfx.fill_triangle(cx + s, cy - s, cx + s, cy + s, cx - s + bar + 1, cy, c)
    gfx.fill_rect(cx - s, cy - s, bar, 2 * s, c)
  end
end

local function glyph_plus(cx, cy, s, c)
  gfx.fill_rect(cx - s, cy - 2, 2 * s, 4, c)
  gfx.fill_rect(cx - 2, cy - s, 4, 2 * s, c)
end

local function glyph_minus(cx, cy, s, c)
  gfx.fill_rect(cx - s, cy - 2, 2 * s, 4, c)
end

local function glyph_mute(cx, cy, s, c)
  gfx.fill_rect(cx - s, cy - s // 3, s // 2, (2 * s) // 3, c)
  gfx.fill_triangle(cx - s // 2, cy, cx - 1, cy - s, cx - 1, cy + s, c)
  gfx.line(cx + 3, cy - s + 1, cx + s, cy + s - 1, c)
  gfx.line(cx + 4, cy - s + 1, cx + s + 1, cy + s - 1, c)
end

local function glyph(i, cx, cy, s, c)
  if i == 1 then
    glyph_skip(cx, cy, s, c, false)
  elseif i == 2 then
    -- With AMS we know the real playback state, so the button shows the action
    -- it will perform. Without it we cannot know, so it shows both symbols
    -- rather than guessing and being wrong half the time.
    if not (m and m.available) then glyph_play_pause(cx, cy, s, c)
    elseif m.playing            then glyph_pause(cx, cy, s, c)
    else                             glyph_play(cx, cy, s, c) end
  elseif i == 3 then glyph_skip(cx, cy, s, c, true)
  elseif i == 4 then glyph_minus(cx, cy, s, c)
  elseif i == 5 then glyph_mute(cx, cy, s, c)
  elseif i == 6 then glyph_plus(cx, cy, s, c)
  end
end

-- ---- screen ---------------------------------------------------------------

local function render_now_playing()
  -- Which app is playing: quiet, and the only thing not about the track.
  ui.center_text(m.player ~= '' and m.player or 'MUSIC', 14, 1, theme.TEXT_DIM)
  ui.center_text(fit(m.title, 16), 34, 2, theme.TEXT)
  ui.center_text(fit(m.artist, 32), 58, 1, theme.ACCENT)

  local frac = (m.duration > 0) and (m.elapsed / m.duration) or 0
  ui.progress_bar(theme.PAD, 82, screen.content_w, 6, frac,
                  theme.ACCENT, theme.SURFACE, false)

  gfx.text(mmss(m.elapsed), theme.PAD, 94, 1, theme.TEXT_DIM)
  if m.duration > 0 then
    ui.right_text(mmss(m.duration), screen.w - theme.PAD, 94, 1, theme.TEXT_DIM)
  end

  -- Volume, sitting just above the buttons that change it. Only drawn once the
  -- phone has actually told us a level - an invented one is worse than none.
  if m.have_volume then
    ui.progress_bar(theme.PAD, 202, screen.content_w, 4, m.volume,
                    theme.TEXT_DIM, theme.SURFACE, false)
  end
end

local function render_status()
  ui.center_text('MUSIC', 14, 1, theme.TEXT_DIM)

  local live = m and m.ready
  local sub  = m and m.subscribed
  local label, colour

  if live and sub then          label, colour = 'Remote', theme.TEXT
  elseif live then              label, colour = 'Not subscribed', theme.WARN
  elseif m and m.enabled then   label, colour = 'Waiting...', theme.WARN
  else                          label, colour = 'Bluetooth off', theme.WARN end

  ui.center_text(label, 40, 2, colour)
  ui.center_text((live and sub) and 'no track info from this host'
                 or (m and m.status or 'no media service'),
                 66, 1, theme.TEXT_DIM)
end

local function render_buttons()
  local live = m and (m.ready or m.available)
  for i, b in ipairs(BTN) do
    local hot = (flash == i)
    local fill, ink

    if b.primary then
      -- The hero is accent-filled at rest, so a press has to go lighter rather
      -- than darker to read as a change.
      fill, ink = (hot and theme.TEXT or theme.ACCENT), theme.BG
    else
      fill = hot and theme.ACCENT or theme.SURFACE
      ink  = hot and theme.BG or (live and theme.TEXT or theme.TEXT_DIM)
    end

    if b.round then
      gfx.circle(b.x + b.w // 2, b.y + b.h // 2, b.w // 2, fill, true)
    else
      gfx.fill_round_rect(b.x, b.y, b.w, b.h, b.h // 2, fill)
    end
    glyph(i, b.x + b.w // 2, b.y + b.h // 2, b.s, ink)
  end
end

-- ---- lifecycle ------------------------------------------------------------

function on_enter()
  flash, msg = nil, nil
  m = sys.media and sys.media.state()
  dirty()
end

function update(now)
  if flash and (now - flash_at) > FLASH_MS then flash = nil; dirty() end
  if msg   and (now - msg_at)   > MSG_MS   then msg   = nil; dirty() end
  if not sys.media then return end

  local fresh = sys.media.state()
  if changed(m, fresh) then
    m = fresh
    dirty()
  end

  -- Repaint once a second while playing so the progress bar and elapsed time
  -- actually move. Only while playing: a paused screen costs nothing.
  if fresh and fresh.playing and (now - tick_at) >= 1000 then
    tick_at = now
    m = fresh
    dirty()
  end
end

function render()
  gfx.clear(theme.BG)

  if m and m.available then render_now_playing() else render_status() end
  render_buttons()

  -- Shares the hint line, because the buttons want every other row.
  if msg then ui.center_text(msg, screen.h - 18, 1, theme.WARN) end
end

function on_event(kind, x, y)
  if kind ~= 'tap' then return false end   -- swipe up falls through to back

  for i, b in ipairs(BTN) do
    if ui.hit(x, y, b, 4) then
      local ok, why = nil, 'no media service'
      if sys.media then ok, why = sys.media.send(b.cmd) end
      if ok then
        flash, flash_at, msg = i, sys.uptime(), nil
      else
        msg, msg_at = why, sys.uptime()
      end
      dirty()
      return true
    end
  end
  return true
end
