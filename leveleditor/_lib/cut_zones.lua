-- Trigger zones that belong to a cutscene (2026-12-23, John: "have trigger zones placed in cutscene mode (like paths)
-- only be visible for that cutscene"). A zone made in the level editor's cutscene mode is the edited cutscene's: the
-- editor shows it only there while that cutscene is the picked one (zone_filter.lua), and in play it works only while
-- that cutscene plays (scripts\triggers.lua); a WAVE zone of a cutscene is sent by the cutscene itself, `at` seconds
-- after it starts (scripts\wave.lua). Kept in level.json "editor_data" "cut_zones", "zone=<name>;cut=<n>" a line; a zone
-- not named there is the level's.
--
--   local cutZones = require("core.cut_zones")
--   cutZones.of(name)        the cutscene's number, or nil: a level zone (one whose cutscene was deleted is the level's)
--   cutZones.set(name, n)    makes it cutscene n's (nil: the level's); true, or false and why
--   cutZones.rename(from, to)
--   cutZones.any()           the level has cutscene zones
--   cutZones.running()       the cutscene playing now (its number, gaps between its scenes too), or nil

local M = { KEY = "cut_zones" }

local readText, readMap = nil, {}
local function load()
    local text = level and level.get_editor_data and level.get_editor_data(M.KEY) or ""
    if text ~= readText then
        readText, readMap = text, {}
        for name, n in text:gmatch("zone=([%w_]+);cut=(%d+)") do readMap[name] = math.tointeger(tonumber(n)) end
    end
    return readMap
end

local function save(map)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local names, lines = {}, {}
    for name in pairs(map) do names[#names + 1] = name end
    table.sort(names)
    for _, name in ipairs(names) do lines[#lines + 1] = string.format("zone=%s;cut=%d", name, map[name]) end
    local text = table.concat(lines, "\n")
    if #text > 4096 then return false, "too many cutscene zones" end
    return level.set_editor_data(M.KEY, text ~= "" and text or nil)
end

local function copy()
    local map = {}
    for name, n in pairs(load()) do
        if trigger.get(name) then map[name] = n end  -- (zones deleted since: dropped here)
    end
    return map
end

function M.of(name)
    local n = load()[name]
    if n and cutscene and cutscene.get and not cutscene.get(n) then return nil end
    return n
end

function M.set(name, n)
    n = n and math.tointeger(n) or nil
    if load()[name] == n then return true end
    local map = copy()
    map[name] = n
    return save(map)
end

-- (called after trigger.rename)
function M.rename(from, to)
    local n = load()[from]
    if not n then return true end
    local map = copy()
    map[from], map[to] = nil, n
    return save(map)
end

function M.any() return next(load()) ~= nil end

local cur = nil
events.on("cutscene_start", function(n) cur = math.tointeger(n) end)
events.on("cutscene_end", function() cur = nil end)
events.on("level_end", function() cur = nil end)
function M.running() return cur and cutscene.playing() and cur or nil end

return M
