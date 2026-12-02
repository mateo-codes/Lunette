-- Notifications - the phone's recent notifications, as a Lua app.
--
-- Nothing here touches BLE. The system store (Notifications.h) collects
-- notifications whether or not this app is open; sys.notify, granted by
-- "notify" in app.json, reads them back. Ids are the store's own and simply
-- stop resolving once the phone removes a notification.
--
-- Two screens: a paged list, newest first, and a detail view that pages the
-- full message and offers the phone's own positive/negative actions. Opening
-- an entry marks it read. A tapped banner hands its id over through
-- sys.notify.focus(), which is checked every update so a tap while this app
-- is already open works too.

local MSG_MS = 2000
local WRAP   = 32          -- characters per line at size 1 in screen.content_w
local MONTHS = { 'Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun',
                 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec' }

local N = sys.notify       -- nil without the grant or the service

local items = {}           -- sys.notify.list(), in list view
local cur                  -- sys.notify.get(open_id), in detail view
local open_id              -- nil = list view
local lines = {}           -- cur, wrapped: { {text, color}, ... }
local gen, avail
local msg, msg_at

-- top 40 clears the header. Rows are two lines of size-1 text.
local list = ui.list{ top = 40, pitch = 44, gap = 6, pager = true }

-- The detail body pages through lines the same way the list pages rows.
-- `bottom` is set per frame: it moves up when there are action buttons.
local body = ui.list{ top = 42, pitch = 12, gap = 0, pager = true }
local BODY_BOTTOM_BUTTONS = 188
local BTN_Y, BTN_H = 214, 36

-- ---- text -----------------------------------------------------------------

local function fit(s, max_chars)
  if not s or s == '' then return '' end
  if #s <= max_chars then return s end
  return s:sub(1, max_chars - 2) .. '..'
end

-- The font is ASCII. The typographic marks iOS puts everywhere get their
-- plain equivalents; anything else multibyte becomes one '?' rather than a
-- run of garbage glyphs, and wrapping never splits a character.
local function ascii(s)
  if not s then return '' end
  s = s:gsub('\xE2\x80[\x98\x99]', "'")
       :gsub('\xE2\x80[\x9C\x9D]', '"')
       :gsub('\xE2\x80\xA6', '...')
       :gsub('\xE2\x80[\x93\x94]', '-')
       :gsub('\xC2\xA0', ' ')
       :gsub('[\xC0-\xF7][\x80-\xBF]*', '?')
       :gsub('[\x80-\xFF]', '?')
  return s
end

-- Word wrap into `out`, hard-splitting words longer than a line. Blank lines
-- in the message are kept.
local function wrap(s, color, out)
  for para in (s .. '\n'):gmatch('(.-)\r?\n') do
    local line = ''
    for w in para:gmatch('%S+') do
      local word = w      -- loop variables are const in 5.4
      while #word > WRAP do
        if line ~= '' then out[#out + 1] = { line, color }; line = '' end
        out[#out + 1] = { word:sub(1, WRAP), color }
        word = word:sub(WRAP + 1)
      end
      if line == '' then
        line = word
      elseif #line + 1 + #word <= WRAP then
        line = line .. ' ' .. word
      else
        out[#out + 1] = { line, color }
        line = word
      end
    end
    out[#out + 1] = { line, color }
  end
end

-- ANCS dates are "yyyyMMddTHHmmSS", local phone time.
local function hhmm(d)
  local h, m = (d or ''):match('^%d%d%d%d%d%d%d%dT(%d%d)(%d%d)')
  return h and (h .. ':' .. m) or ''
end

local function long_date(d)
  local mo, da, h, mi = (d or ''):match('^%d%d%d%d(%d%d)(%d%d)T(%d%d)(%d%d)')
  if not mo then return '' end
  return (MONTHS[tonumber(mo)] or '?') .. ' ' .. tonumber(da) .. ', ' .. h .. ':' .. mi
end

local function title_of(e)
  if e.title ~= '' then return ascii(e.title) end
  if e.subtitle ~= '' then return ascii(e.subtitle) end
  return '(no title)'
end

local function flash(text)
  msg, msg_at = text, sys.uptime()
  dirty()
end

-- ---- state ----------------------------------------------------------------

local function has_buttons()
  return cur and avail and (cur.positive or cur.negative)
end

local function build_lines()
  lines = {}
  if cur.title ~= '' then wrap(ascii(cur.title), theme.TEXT, lines) end
  if cur.subtitle ~= '' then wrap(ascii(cur.subtitle), theme.ACCENT, lines) end
  if #lines > 0 and cur.message ~= '' then lines[#lines + 1] = { '', theme.TEXT } end
  if cur.message ~= '' then wrap(ascii(cur.message), theme.TEXT_DIM, lines) end
  if #lines == 0 then lines[1] = { '(empty)', theme.TEXT_DIM } end
end

-- Re-reads whatever the current view shows. Called on entry and whenever the
-- store's generation moves. A detail whose entry is gone (cleared on the
-- phone, or the connection dropped) falls back to the list.
local function reload()
  if not N then return end
  gen, avail = N.generation(), N.available()
  if open_id then
    local fresh = N.get(open_id)
    if fresh then
      local same_text = cur and fresh.title == cur.title
                        and fresh.subtitle == cur.subtitle
                        and fresh.message == cur.message
      cur = fresh
      if not same_text then build_lines(); body.page = 1 end
    else
      open_id, cur = nil, nil
    end
  end
  if not open_id then items = N.list() end
end

local function open(id)
  if not N or not N.get(id) then return end
  open_id, cur = id, nil
  msg = nil
  N.markRead(id)       -- bumps the generation; reload() below catches up
  reload()
  dirty()
end

local function back()
  open_id, cur, msg = nil, nil, nil
  reload()
  dirty()
end

local function act(which)
  local ok = N.action(open_id, which)
  flash(ok and 'sent' or (N.available() and 'not sent' or 'iPhone not connected'))
end

-- ---- screens --------------------------------------------------------------

local function render_list()
  ui.header('NOTIFICATIONS')
  local _, unread = N.count()
  if unread > 0 then
    ui.right_text(unread .. ' new', screen.w - theme.PAD, theme.PAD, 1, theme.ACCENT)
  end

  if #items == 0 then
    if avail then
      ui.center_text('No notifications', 110, 2, theme.TEXT_DIM)
    else
      ui.center_text('iPhone not connected', 104, 1, theme.WARN)
      ui.center_text('connect it over Bluetooth', 122, 1, theme.TEXT_DIM)
    end
    ui.hint(msg or 'swipe up to go back')
    return
  end

  list.count = #items
  for i, row in ui.rows(list) do
    local e = items[i]
    ui.card(row)
    local x = row.x + 18
    if not e.read then
      gfx.circle(row.x + 9, row.y + row.h // 2, 3, theme.ACCENT, true)
    end
    gfx.text(fit(ascii(e.app), 20), x, row.y + 6, 1,
             e.read and theme.TEXT_DIM or theme.ACCENT)
    ui.right_text(hhmm(e.date), row.x + row.w - 8, row.y + 6, 1, theme.TEXT_DIM)
    gfx.text(fit(title_of(e), 27), x, row.y + 21, 1,
             e.read and theme.TEXT_DIM or theme.TEXT)
  end
  ui.pager(list)
  ui.hint(msg or (avail and 'tap to read' or 'iPhone not connected'))
end

local function action_button(x, w, label, filled, id)
  ui.button(x, BTN_Y, w, BTN_H, fit(label, (w - 8) // 12), filled, 2, id)
end

local function render_detail()
  ui.header(fit(ascii(cur.app), 18))
  ui.right_text(long_date(cur.date), screen.w - theme.PAD, theme.PAD, 1, theme.TEXT_DIM)

  local buttons = has_buttons()
  body.bottom = buttons and BODY_BOTTOM_BUTTONS or list.bottom
  body.count = #lines
  for i, row in ui.rows(body) do
    gfx.text(lines[i][1], row.x, row.y + 2, 1, lines[i][2])
  end
  ui.pager(body)

  if buttons then
    local pos = cur.posLabel ~= '' and cur.posLabel or 'OK'
    local neg = cur.negLabel ~= '' and cur.negLabel or 'Dismiss'
    local x, w = theme.PAD, screen.content_w
    if cur.positive and cur.negative then
      local half = (w - 8) // 2
      action_button(x, half, neg, false, 'neg')
      action_button(x + half + 8, half, pos, true, 'pos')
    elseif cur.positive then
      action_button(x, w, pos, true, 'pos')
    else
      action_button(x, w, neg, false, 'neg')
    end
  end

  ui.hint(msg or 'swipe up for the list')
end

-- ---- lifecycle ------------------------------------------------------------

function on_enter()
  open_id, cur, msg = nil, nil, nil
  list.page = 1
  if not N then dirty(); return end
  reload()
  local f = N.focus()
  if f then open(f) end
  dirty()
end

function update(now)
  if msg and (now - msg_at) > MSG_MS then msg = nil; dirty() end
  if not N then return end

  local f = N.focus()
  if f then open(f); return end

  if N.generation() ~= gen or N.available() ~= avail then
    reload()
    dirty()
  end
end

function render()
  gfx.clear(theme.BG)
  if not N then
    ui.header('NOTIFICATIONS')
    ui.center_text('Not available', 110, 2, theme.TEXT_DIM)
    ui.hint('swipe up to go back')
  elseif open_id and cur then
    render_detail()
  else
    render_list()
  end
end

function on_event(kind, x, y)
  if not N then return false end

  if open_id then
    if kind == 'swipe_up' then back(); return true end
    if ui.page(body, kind) then return true end
    if kind == 'tap' then
      if ui.tapped('pos', 6) then act('positive')
      elseif ui.tapped('neg', 6) then act('negative') end
      return true
    end
    return false
  end

  -- Swipe up falls through: the system back action leaves the app.
  if ui.page(list, kind) then return true end
  if kind == 'tap' then
    local i = ui.row_at(list, y)
    if i and items[i] then open(items[i].id) end
    return true
  end
  return false
end
