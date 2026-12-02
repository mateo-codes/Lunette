-- Runs forever on purpose.
--
-- render() gets a 50ms budget. The instruction-count hook should kill this
-- every frame: the watch keeps running, the clock keeps ticking, WiFi stays
-- connected, and only this one screen shows an error.
--
-- If opening this app ever hangs or reboots the watch, the sandbox has a hole.
-- spin

function render()
  gfx.clear(theme.BG)
  ui.header('SPIN')
  while true do end
end
