-- Hello, from Lua.
--
-- The whole app is this file. No registration, no includes, no build step -
-- it reaches the watch as text and the launcher picks it up.

local taps = 0

function on_enter()
  taps = store.get('taps', 0)
end

function render()
  -- test comment
  gfx.clear(theme.BG)
  ui.header('HELLO')

  ui.center_text('Hello', screen.h // 2 - 20, 3, theme.TEXT)
  ui.center_text('World', screen.h // 2 + 8, 3, theme.TEXT)
  ui.center_text('taps: ' .. taps, screen.h // 2 + 48, 1, theme.ACCENT)

  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  if kind == 'tap' then
    taps = taps + 1
    dirty()          -- nothing repaints unless you ask
    return true
  end
  return false       -- if we get here, let swipe_up (and anything else unhandled) reach the system
end

function on_exit()
  store.set('taps', taps)
end
