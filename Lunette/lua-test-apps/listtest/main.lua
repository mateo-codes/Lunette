-- List Test -- harness for ui.list, ui.rows, ui.row_at, ui.pager and ui.page.
--
-- Every row shows its own 1-based index on the right. Tap one and the status
-- line reports what ui.row_at returned for that y. THE TWO NUMBERS MUST
-- MATCH: the index printed in the row you touched is what was drawn, and the
-- index in the status line is what the hit test resolved. If they ever
-- disagree, the geometry render() drew and the geometry on_event() tested
-- have come apart, which is the whole class of bug this app exists to catch.
--
-- Long-press cycles the item count through 23 / 7 / 3 / 0. Do it while you
-- are on a late page: ui.rows clamps list.page to the new count and writes it
-- back, so the list should jump to the last page that still exists rather
-- than showing an empty screen. Cycling back up leaves you where the clamp
-- put you -- it does not remember the page you came from, and should not.
--
-- Paging works two ways and both are worth trying: swipe sideways, or tap the
-- arrows ui.pager drew. ui.page() handles both from one call.
--
-- Swipe up is deliberately NOT consumed, so the system back action still
-- works without this app needing quit().

local COUNTS = { 23, 7, 3, 0 }
local which = 1

-- Fixed labels, so an index and its text can be checked against each other by
-- eye. Built once at load, not per frame.
local items = {}
for i = 1, 23 do items[i] = string.format('item %02d', i) end

-- top 62 clears the header (24..32) and the status line; pager = true is what
-- keeps the arrow strip off the hint line by pulling `bottom` up to make room
-- for it. Five rows fall out of the geometry -- nothing here declares five.
local list = ui.list{ top = 62, pitch = 30, gap = 6, pager = true }

local hit_index = nil    -- what ui.row_at returned
local hit_y     = nil    -- the y it was asked about

function on_enter()
  which = 1
  hit_index, hit_y = nil, nil
  list.page = 1
end

function render()
  gfx.clear(theme.BG)
  ui.header('LIST TEST')

  list.count = COUNTS[which]

  for i, row in ui.rows(list) do
    local on = (i == hit_index)
    ui.card(row, on and theme.ACCENT or theme.SURFACE)
    ui.text_in(row, items[i], 1, 'left', 10, on and theme.BG or theme.TEXT)
    ui.text_in(row, tostring(i), 1, 'right', 10, on and theme.BG or theme.TEXT_DIM)
  end

  -- Drawn after the loop on purpose: ui.rows is what clamps list.page, so
  -- reading it before would print the stale page on the frame a shrunken
  -- count takes effect -- which is the exact frame worth looking at.
  local status
  if list.count == 0 then
    status = 'count 0 -- empty list, page ' .. list.page
  elseif hit_index then
    status = 'row_at(' .. hit_y .. ') -> ' .. hit_index .. '  ' .. items[hit_index]
  else
    status = 'tap a row'
  end
  gfx.text(status, theme.PAD, 40, 1, theme.TEXT_DIM)

  gfx.text('n=' .. list.count .. '  page ' .. list.page ..
           '/' .. ui.page_count(list),
           theme.PAD, 50, 1, theme.TEXT_DIM)

  ui.pager(list)
  ui.hint('hold to resize  -  swipe up to exit')
end

function on_event(kind, x, y)
  -- Paging first: this consumes sideways swipes and taps that landed on an
  -- arrow, so neither can be mistaken for a row tap below.
  if ui.page(list, kind) then
    hit_index, hit_y = nil, nil
    dirty()
    return true
  end

  if kind == 'long_press' then
    which = which % #COUNTS + 1
    hit_index, hit_y = nil, nil
    dirty()
    return true
  end

  if kind == 'tap' then
    hit_y = y
    hit_index = ui.row_at(list, y)   -- nil for a tap below a short last page
    dirty()
    return true
  end

  return false   -- swipe_up leaves
end
