-- core.weather: the level editor's weather presets (2026-12-17, "weather events": rain or snow, none to heavy, from a
-- cutscene, a trigger zone or any action script). Pure Lua over env.set_weather, which fades: to NONE the rain or
-- snow fades out and stops; a new type (rain after snow, or after none) comes in from nothing.
--
--   local weather = require("core.weather")
--   weather.set("rain", "heavy", 5)        -- a storm builds over 5 s (true, or false and why)
--   weather.set("none")                    -- clears at once (fade 0)
--   weather.encode("snow", "light", 3)     -- "snow@light@3": a WEATHER zone's target
--   weather.decode("snow@light@3")         -- "snow", "light", 3 (missing / unknown parts: rain, heavy, 3)
--
-- The amounts are the WORLD > WEATHER panel's own presets (mod.lua uses these), looked at in game: LIGHT a drizzle or
-- a few flakes, MEDIUM steady rain or snow, HEAVY a storm or a blizzard (snow at 1 closes the view to about 1,800).
-- Each also sets the wind (x, x * 0.3) so heavy weather slants; NONE leaves the wind as it is.
--
-- In the level editor a change is only for the test: the level's own weather (as SAVE keeps it) comes back when the
-- TEST FLIGHT / REAL PLAY stops (level_stop), or when a cutscene previewed while editing ends (cutscene_end).

local M = {}

M.TYPES = { "rain", "snow" }
M.AMOUNTS = {
    { id = "none", label = lang.get("CORE_WEATHER_NONE"), amount = 0, info = lang.get("CORE_WEATHER_NONE_TIP") },
    { id = "light", label = lang.get("CORE_WEATHER_LIGHT"), amount = 0.3, wind = 10, info = lang.get("CORE_WEATHER_LIGHT_TIP") },
    { id = "medium", label = lang.get("CORE_WEATHER_MEDIUM"), amount = 0.6, wind = 50, info = lang.get("CORE_WEATHER_MEDIUM_TIP") },
    { id = "heavy", label = lang.get("CORE_WEATHER_HEAVY"), amount = 1, wind = 140, info = lang.get("CORE_WEATHER_HEAVY_TIP") },
}
M.FADE = 3   -- seconds, when nothing says

local byId = {}
for _, a in ipairs(M.AMOUNTS) do byId[a.id] = a end
function M.amount(id) return byId[id] end

-- the weather before the first change of an editor test (false: none to put back), and the level mode then
local before, beforeMode = nil, nil
local function keep()
    local mode = level and level.mode and level.mode()
    if before == nil and mode and env.get_weather then before, beforeMode = env.get_weather() or false, mode end
end
local function restore()
    local w = before
    before, beforeMode = nil, nil
    if not w then return end
    if w.type == "none" then env.set_weather({ type = "none" }, 0)
    else env.set_weather({ type = w.type, amount = w.amount, wind = { w.wind[1], w.wind[2] }, colour = w.colour }, 0) end
    log("weather: back to the level's own (" .. w.type .. ")")
end
if events and events.on then
    pcall(events.on, "level_stop", restore)
    pcall(events.on, "mission_preview", function(what) if what == "stop" then restore() end end)  -- (the editor's PLAY)
    pcall(events.on, "cutscene_end", function() if beforeMode == "edit" then restore() end end)
    pcall(events.on, "level_start", function() before, beforeMode = nil, nil end)
    pcall(events.on, "level_end", function() before, beforeMode = nil, nil end)
end

-- type ("rain" / "snow"; "none" = amount none), amount id, fade seconds. true, or false and why
function M.set(typ, amount, fade)
    if not (env and env.set_weather) then return false, "no env.set_weather" end
    keep()
    local a = byId[amount or "heavy"]
    if typ == "none" then a = byId.none end
    if not a then return false, "amount must be none, light, medium or heavy" end
    fade = tonumber(fade) or 0
    if a.id == "none" then return env.set_weather({ type = "none" }, fade) end
    if typ ~= "rain" and typ ~= "snow" then return false, "type must be rain, snow or none" end
    return env.set_weather({ type = typ, amount = a.amount, wind = { a.wind, a.wind * 0.3 } }, fade)
end

function M.encode(typ, amount, fade)
    return string.format("%s@%s@%s", typ, amount, tostring(math.tointeger(fade) or fade))
end
function M.decode(target)
    local t, a, f = string.match(tostring(target or ""), "^(%a*)@?(%a*)@?([%d%.]*)$")
    if t ~= "rain" and t ~= "snow" then t = "rain" end
    if not byId[a or ""] then a = "heavy" end
    return t, a, tonumber(f) or M.FADE
end

return M
