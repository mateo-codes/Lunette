-- Touch Test -- Lua port of apps/touch/AppTouchTest.h (TouchTestApp).
--
-- Same readout: last X/Y, last gesture kind, crosshair at the touch point.
-- Built to compare side by side against the native version -- if one shows a
-- gesture the other doesn't for the same physical tap, the difference is
-- somewhere between the Lua bindings and the native app, not in Input.h
-- itself (both read from the same Input::poll()).
--
-- ADDED beyond the native version: a running count per event kind. The
-- native app only shows the LAST event, which can't answer "am I actually
-- losing taps" -- only "what was the most recent thing that got through".
-- Counts make a drop visible: spam-tap N times, see how many of each kind
-- actually landed.

local x, y = -1, -1
local last_kind = '-'

local counts = {
  tap = 0, long_press = 0,
  swipe_up = 0, swipe_down = 0, swipe_left = 0, swipe_right = 0,
}

-- Total gestures the system delivered to on_event, regardless of kind --
-- the number to watch against how many times you actually tapped the glass.
local total_events = 0

function on_enter()
  x, y = -1, -1
  last_kind = '-'
  total_events = 0
  for k in pairs(counts) do counts[k] = 0 end
end

function render()
  gfx.clear(theme.BG)
  ui.header('TOUCH TEST')

  gfx.text('X: ' .. x, 24, 50, 2, theme.TEXT)
  gfx.text('Y: ' .. y, 24, 78, 2, theme.TEXT)
  gfx.text(last_kind, 24, 116, 2, theme.ACCENT)

  -- crosshair at the last touch point, same as the native version
  if x >= 0 and y >= 0 then
    gfx.circle(x, y, 14, theme.ACCENT, false)
    gfx.line(x - 20, y, x + 20, y, theme.ACCENT)
    gfx.line(x, y - 20, x, y + 20, theme.ACCENT)
  end

  -- running counts -- the diagnostic the native app doesn't have
  local row = 150
  ui.center_text('events: ' .. total_events, row, 1, theme.TEXT_DIM)
  row = row + 14
  ui.center_text('tap ' .. counts.tap ..
                  '  long ' .. counts.long_press, row, 1, theme.TEXT_DIM)
  row = row + 14
  ui.center_text('up ' .. counts.swipe_up .. ' dn ' .. counts.swipe_down ..
                  ' lf ' .. counts.swipe_left .. ' rt ' .. counts.swipe_right,
                  row, 1, theme.TEXT_DIM)

  ui.hint('swipe up to go back')
end

function on_event(kind, ex, ey)
  x, y = ex, ey
  last_kind = kind
  total_events = total_events + 1
  if counts[kind] ~= nil then
    counts[kind] = counts[kind] + 1
  end
  dirty()

  -- Let swipe_up bubble up to the system back action, same as the native
  -- app's "return e.type != EventType::SwipeUp" -- this is deliberately NOT
  -- consumed so you keep a way out without needing quit().
  return kind ~= 'swipe_up'
end
