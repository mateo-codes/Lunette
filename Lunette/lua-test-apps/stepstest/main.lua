-- sys.steps() - steps counted while this app is open.
--
-- The count starts from zero each time the app opens and stops when it
-- closes; there is no all-day count. Walk around with it on screen and the
-- number should climb, roughly one per footfall.

local s = nil
local last = 0

function on_enter()
  s = sys.steps()
  print('on_enter steps: ' .. tostring(s and s.steps))
end

function update(now)
  -- Twice a second is plenty for a number that changes about that often.
  if now - last >= 500 then
    last = now
    s = sys.steps()
    dirty()
  end
end

function render()
  gfx.clear(theme.BG)
  ui.header('STEPS')

  if not s then
    ui.center_text('no step counter', screen.h // 2 - 10, 2, theme.WARN)
    ui.center_text('is "steps" in needs?', screen.h // 2 + 16, 1, theme.TEXT_DIM)
  else
    ui.center_text(tostring(s.steps), screen.h // 2 - 30, 4, theme.TEXT)
    ui.center_text(string.format('%.0f spm', s.cadence), screen.h // 2 + 16, 2, theme.ACCENT)
    ui.center_text(s.doubling and 'counting swings x2' or 'counting footfalls',
                   screen.h // 2 + 44, 1, theme.TEXT_DIM)
  end

  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  return false
end

function on_exit()
  -- The count is still readable here; the sampler stops right after.
  local e = sys.steps()
  print('on_exit steps: ' .. tostring(e and e.steps))
end
