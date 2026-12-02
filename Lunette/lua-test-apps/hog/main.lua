-- Allocates until the per-app cap stops it.
--
-- The custom allocator refuses past ScriptApp::MEM_CAP and Lua raises an
-- ordinary out-of-memory error. Internal heap is never touched, so WiFi and
-- BLE should not notice at all - watch `free heap` while this runs.

function on_enter()
  local t = {}
  while true do
    t[#t + 1] = string.rep('x', 1000)
  end
end

function render()
  gfx.clear(theme.BG)
  ui.header('HOG')
  -- hog
end
