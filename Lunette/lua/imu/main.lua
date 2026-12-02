-- IMU -- live readout of the QMI8658, plus steps from the system counter.
--
-- Lua replacement for the native apps-test/imu/AppImuTest.h, and the
-- built-in stand-in for the Run app (parked in apps-test/run on 2026-12-01).
--
-- One deliberate difference from the native version: the step count comes
-- from sys.steps(), i.e. the real StepSampler task running at a fixed rate,
-- NOT from a counter fed by update(). The native app kept its own counter at
-- render-loop rate, which disagreed with the real one by design. This one
-- shows the same number any Lua running app would get.
--
-- sys.steps() starts from zero each time this app opens.

local REFRESH_MS = 100         -- ~10 Hz is plenty to read by eye
local BAR_MAX_G  = 3.0         -- |a| bar scale: a firm shake maxes it out

local s, st = nil, nil
local last = 0

local function sample()
  s  = sys.imu()
  st = sys.steps()
end

function on_enter()
  last = 0
  sample()
end

function update(now)
  if now - last >= REFRESH_MS then
    last = now
    sample()
    dirty()
  end
end

local function axis(label, v, y)
  gfx.text(string.format('%s %+6.2f', label, v), theme.PAD, y, 2, theme.TEXT)
end

function render()
  gfx.clear(theme.BG)
  ui.header('IMU')

  if not s then
    ui.center_text('QMI8658', 100, 2, theme.WARN)
    ui.center_text('not found', 124, 2, theme.WARN)
    ui.hint('swipe up to go back')
    return
  end

  gfx.text('ACCEL (g)', theme.PAD, 44, 1, theme.ACCENT)
  axis('X', s.ax, 58)
  axis('Y', s.ay, 78)
  axis('Z', s.az, 98)

  gfx.text(string.format('GYRO  %+5.0f %+5.0f %+5.0f deg/s', s.gx, s.gy, s.gz),
           theme.PAD, 122, 1, theme.TEXT_DIM)

  local mag = math.sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az)
  ui.progress_bar(theme.PAD, 138, screen.content_w, 14,
                  math.min(mag / BAR_MAX_G, 1), theme.ACCENT, theme.SURFACE, true)
  gfx.text(string.format('|a| %.2fg', mag), theme.PAD, 156, 1, theme.TEXT_DIM)

  gfx.text('STEPS', theme.PAD, 176, 1, theme.ACCENT)
  if st then
    gfx.text(tostring(st.steps), theme.PAD, 190, 3, theme.TEXT)
    local cad = (st.cadence and st.cadence > 0)
                and string.format('cadence %.0f spm', st.cadence) or 'cadence --'
    if st.doubling then cad = cad .. '  x2' end
    gfx.text(cad, theme.PAD, 220, 1, theme.TEXT_DIM)
  else
    gfx.text('unavailable', theme.PAD, 190, 2, theme.TEXT_DIM)
  end

  ui.hint('swipe up to go back')
end

function on_event(kind, x, y)
  return kind ~= 'swipe_up'
end
