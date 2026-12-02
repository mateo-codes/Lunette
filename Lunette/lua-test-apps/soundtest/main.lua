-- Sound Test -- harness for the `sound` binding.
--
-- Row 1: the built-in cues.
-- Row 2: a tune from a note string, a tune from a {hz, ms} table, a loop.
-- Row 3: Stop, and "Alarm+loop": schedules an alarm in 60 s and starts the
--        loop. When the alarm fires, the ring must take over; the loop must
--        not come back afterwards.
--
-- Also check by hand:
--   Settings > Sound > App sounds off  -> "enabled: no", taps are silent
--   start the loop and swipe up         -> sound stops with the app
--   start the loop and tap PWR (sleep)  -> sound stops
--   leave the loop alone                -> it stops by itself after 60 s
--   "Bad"                               -> an error screen naming the problem

local status = 'ready'
local was_playing = false

local TUNE  = 'C5:120 E5:120 G5:120 C6:300'
local TABLE = { {523, 90}, {0, 40}, {659, 90}, {0, 40}, {784, 180} }
local LOOP  = 'E5:150 G5:150 A5:150 R:150 A5:150 G5:150 E5:300 R:300'

local function did(name, ok)
  status = name .. (ok and '' or ' (refused)')
  dirty()
end

function update(now)
  -- repaint while playing so the status line tracks sound.playing()
  if sound and sound.playing() ~= was_playing then
    was_playing = sound.playing()
    dirty()
  end
end

function render()
  gfx.clear(theme.BG)
  ui.header('SOUND TEST')

  if not sound then
    ui.center_text('sound is nil (needs "sound")', 120, 1, theme.WARN)
    return
  end

  local w, h = 60, 34
  ui.button(24,  36, w, h, 'click',   false, 1, 'click')
  ui.button(90,  36, w, h, 'success', false, 1, 'success')
  ui.button(156, 36, w, h, 'error',   false, 1, 'error')

  ui.button(24,  76, w, h, 'notify',  false, 1, 'notify')
  ui.button(90,  76, w, h, 'Tune',    false, 1, 'tune')
  ui.button(156, 76, w, h, 'Table',   false, 1, 'table')

  ui.button(24,  116, w, h, 'Loop',   false, 1, 'loop')
  ui.button(90,  116, w, h, 'Stop',   true,  1, 'stop')
  ui.button(156, 116, w, h, 'Bad',    false, 1, 'bad')

  ui.button(24, 156, 192, h, 'Alarm in 60s + loop', false, 1, 'alarm')

  ui.center_text(status, 204, 1, theme.ACCENT)
  ui.center_text('A4 = ' .. tostring(sound.note('A4')) ..
                 '   enabled: ' .. (sound.enabled() and 'yes' or 'no') ..
                 '   playing: ' .. (sound.playing() and 'yes' or 'no'),
                 220, 1, theme.TEXT_DIM)

  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  if kind ~= 'tap' or not sound then return false end
  for _, c in ipairs({ 'click', 'success', 'error', 'notify' }) do
    if ui.tapped(c) then did(c, sound.cue(c)) return true end
  end
  if ui.tapped('tune') then
    did('tune (string)', sound.play(TUNE))
  elseif ui.tapped('table') then
    did('tune (table)', sound.play(TABLE))
  elseif ui.tapped('loop') then
    did('loop', sound.play(LOOP, true))
  elseif ui.tapped('stop') then
    sound.stop()
    did('stopped', true)
  elseif ui.tapped('bad') then
    sound.tone(9000, 100)          -- raises: above 8000 Hz
  elseif ui.tapped('alarm') then
    if not sys.alarm then status = 'needs "alarm" too' dirty() return true end
    local id, err = sys.alarm.after(60, 'sound test')
    if not id then status = 'alarm: ' .. tostring(err) dirty() return true end
    did('alarm #' .. id .. ' + loop', sound.play(LOOP, true))
  end
  return true
end
