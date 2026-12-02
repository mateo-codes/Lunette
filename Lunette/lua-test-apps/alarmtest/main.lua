-- Alarm Test -- harness for sys.alarm.
--
--   +1 min   sys.alarm.after(60)       -- the shortest a script may ask for
--   +2 min   sys.alarm.after(120)
--   Daily    sys.alarm.set{} at the next whole minute + 2, every day
--   Clear    sys.alarm.cancel_all()
--
-- Leave the app after scheduling: alarms ring from the system, not from here.
-- Come back and the status line shows what sys.alarm.events() reported
-- (dismissed / snoozed / timeout). The list shows this app's alarms only --
-- alarms made in the Alarms app must never appear here.
--
-- Also worth checking by hand:
--   sys.alarm.after(5)  -> nil, "too soon"
--   a fifth alarm       -> nil, "limit"
--   removing this app from Settings > Store deletes its alarms

local status = 'ready'
local alarms = {}

local function refresh()
  alarms = sys.alarm and sys.alarm.list() or {}
end

local function report(ok, err)
  status = ok and ('scheduled #' .. ok) or ('failed: ' .. tostring(err))
  refresh()
  dirty()
end

function on_enter()
  if not sys.alarm then status = 'sys.alarm is nil (needs "alarm")' return end
  local ev = sys.alarm.events()
  if #ev > 0 then
    local parts = {}
    for _, e in ipairs(ev) do parts[#parts + 1] = '#' .. e.id .. ' ' .. e.result end
    status = table.concat(parts, ', ')
  end
  refresh()
end

function render()
  gfx.clear(theme.BG)
  ui.header('ALARM TEST')

  ui.button(24, 36, 92, 32, '+1 min', false, 2, 'a1')
  ui.button(124, 36, 92, 32, '+2 min', false, 2, 'a2')
  ui.button(24, 76, 92, 32, 'Daily', false, 2, 'daily')
  ui.button(124, 76, 92, 32, 'Clear', true, 2, 'clear')

  ui.center_text(status, 118, 1, theme.ACCENT)

  local y = 136
  for _, a in ipairs(alarms) do
    if y > 236 then break end
    local line = string.format('#%d %02d:%02d d=%d %s%s', a.id, a.hour, a.minute,
      a.days, a.enabled and 'on' or 'off', a.snoozed and ' zz' or '')
    ui.card(24, y, 192, 22)
    gfx.text(line, 30, y + 7, 1, theme.TEXT)
    y = y + 26
  end
  if #alarms == 0 then ui.center_text('no alarms', 150, 1, theme.TEXT_DIM) end

  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  if kind ~= 'tap' or not sys.alarm then return false end
  if ui.tapped('a1') then
    report(sys.alarm.after(60, 'one minute'))
  elseif ui.tapped('a2') then
    report(sys.alarm.after(120, 'two minutes'))
  elseif ui.tapped('daily') then
    local t = sys.time()
    if not t or not t.valid then status = 'clock not set' dirty() return true end
    local m = (t.hour * 60 + t.minute + 2) % 1440
    report(sys.alarm.set{ hour = m // 60, minute = m % 60, days = 'daily',
                          label = 'daily test', snooze = 1 })
  elseif ui.tapped('clear') then
    local n = sys.alarm.cancel_all()
    status = 'cleared ' .. tostring(n)
    refresh()
    dirty()
  end
  return true
end
