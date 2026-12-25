-- core.order_voices: a custom level's wingman d-pad order lines (2026-12-23, Hoth replica G8). The voice lines the
-- d-pad wingman menu plays (wingmen.set_order_voices): ASK when it opens, then your order and the wingman's reply for
-- FORM UP, RIGHT, LEAVE and LEFT. Official levels set them by script (action A27, WingmanPageVoicesSet? 7FCD1A94: the
-- nine values are the voice ids themselves, in this order); a custom level keeps its own in level.json editor_data
-- "order_voices", picked in the level editor's LEVEL > ORDER VOICES. In play leveleditor\scripts\wingman_orders.lua
-- sets them (no key: the side's default, as before).
--
--   local ov = require("core.order_voices")
--   ov.decode("ask=2186 form_up=1448/2204 ...")  -- the set_order_voices table (missing lines 0 = none), or nil
--   ov.encode(t)                                 -- back to the text
--   ov.read()                                    -- the running level's table, or nil (none set)
--   ov.write(t)                                  -- keep it (nil: none, the side's default); true, or false and why
--
-- The presets are stock levels' own lines (A27 in their scripts, the words from API\research\sounds\voice-all.txt).

local M = {}

M.KEY = "order_voices"
M.LINES = { "form_up", "right", "leave", "left" }  -- the d-pad: up, right, down, left

M.PRESETS = {
    -- Battle of Hoth (l03 @001A08 #0, the AT-ST stage): "Awaiting your orders." / "Okay guys, let's form up." -
    -- "Copy that, forming a new wing." / "Attack those AT-STs!" - "We copy Luke, we're going after the walkers." /
    -- "Head back to base, guys. You've done all you can." - "We copy, Skywalker, sir. We can't do more." /
    -- "Take out those cannons!" - "We copy Luke, we're going after the cannons."
    { id = "hoth_atst", label = lang.get("CORE_ORDER_VOICES_HOTH_ATST"),
      voices = { ask = 2186, form_up = {1448, 2204}, right = {1451, 2176}, leave = {1458, 2202}, left = {1455, 2199} } },
    -- Battle of Hoth (l03 @001A08 #3, the AT-AT stage): "Attack those walkers!" on RIGHT
    { id = "hoth_atat", label = lang.get("CORE_ORDER_VOICES_HOTH_ATAT"),
      voices = { ask = 2186, form_up = {3109, 2204}, right = {3114, 2175}, leave = {3118, 2213}, left = {3115, 2201} } },
    -- the Vader levels (l16 / l17): "What do you order, Lord Vader?" / "Stay on my wing." - "Forming on your wing,
    -- my lord." / "Attack their fighters!" ... (also the default for an Imperial player with none set)
    { id = "imperial", label = lang.get("CORE_ORDER_VOICES_IMPERIAL"),
      voices = { ask = 696, form_up = {2871, 750}, right = {2866, 751}, leave = {2879, 695}, left = {2872, 754} } },
}

local function id(v)
    v = math.tointeger(tonumber(v) or 0) or 0
    return (v >= 1 and v <= 3947) and v or 0
end

function M.decode(text)
    if type(text) ~= "string" or text == "" then return nil end
    local t = { ask = id(text:match("ask=(%d+)")) }
    for _, k in ipairs(M.LINES) do
        local o, r = text:match(k .. "=(%d+)/(%d+)")
        t[k] = { id(o), id(r) }
    end
    return t
end

function M.encode(t)
    if type(t) ~= "table" then return nil end
    local parts = { ("ask=%d"):format(id(t.ask)) }
    for _, k in ipairs(M.LINES) do
        local l = t[k] or {}
        parts[#parts + 1] = ("%s=%d/%d"):format(k, id(l[1]), id(l[2]))
    end
    return table.concat(parts, " ")
end

function M.read()
    if not (level.get_editor_data and level.current()) then return nil end
    return M.decode(level.get_editor_data(M.KEY))
end

function M.write(t)
    if not level.set_editor_data then return false, "no level.set_editor_data" end
    return level.set_editor_data(M.KEY, M.encode(t))
end

-- a copy of a preset's lines (to edit), or nil
function M.preset(pid)
    for _, p in ipairs(M.PRESETS) do
        if p.id == pid then return M.decode(M.encode(p.voices)) end
    end
    return nil
end

-- the preset these lines are, or nil (edited)
function M.which(t)
    local text = M.encode(t)
    for _, p in ipairs(M.PRESETS) do
        if text and M.encode(p.voices) == text then return p end
    end
    return nil
end

return M
