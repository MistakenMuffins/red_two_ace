-- Cutscene ACTION events (2026-12-15): the scene graph's and the mission graph's ACTION runs an action script of
-- core.actions (leveleditor\_lib\actions.lua) on its row's object. cutscene.cpp raises
-- events.on("cutscene_action", object, action, target, options) at the event's time (target 0: none; options the
-- event's OPTIONS line, "key=value, key=value"; object 0: a world action, as the weather, once for the level). It also gives the graph its ACTION list (cutscene.set_actions).
-- A skip raises "cutscene_action_skip" (same args) for the ones it passes: actions.settle.

local actions = require("core.actions")

-- "time=10, rate=3, dive=true, from=100 2000 -50, colour=#ff4020" -> { time = 10, rate = 3, dive = true,
-- from = {100, 2000, -50}, colour = "#ff4020" }
local function parse(line)
    local o = {}
    for part in string.gmatch(line or "", "[^,;]+") do
        local k, v = string.match(part, "^%s*([%w_]+)%s*=%s*(.-)%s*$")
        if k then
            if v == "true" then o[k] = true
            elseif v == "false" then o[k] = false
            elseif tonumber(v) then o[k] = tonumber(v)
            else
                local x, y, z = string.match(v, "^(%S+)%s+(%S+)%s+(%S+)$")
                if x and tonumber(x) and tonumber(y) and tonumber(z) then o[k] = { tonumber(x), tonumber(y), tonumber(z) }
                else o[k] = v end
            end
        end
    end
    return o
end

local ok, why = pcall(events.on, "cutscene_action", function(object, name, target, options)
    local o = parse(options)
    if target and target ~= 0 then o.target = target end
    local id, err = actions.run(name, object ~= 0 and object or nil, o)   -- (0: a world action, the weather)
    if not id then log(string.format("cutscene ACTION %s on %08X: %s", tostring(name), math.floor(object or 0), tostring(err))) end
end)
if not ok then log("cutscene_action: " .. tostring(why) .. " (an older engine: no ACTION events)") end

-- a skipped cutscene's ACTION (2026-12-18): "cutscene_action_skip", same args: the action's lasting end at once
-- (actions.settle: a blow_up's ship gone, a destroy's part destroyed)
local okSkip = pcall(events.on, "cutscene_action_skip", function(object, name, target, options)
    if not object or object == 0 then return end
    local o = parse(options)
    if target and target ~= 0 then o.target = target end
    local done, err = actions.settle(name, object, o)
    if not done then log(string.format("cutscene ACTION %s (skip) on %08X: %s", tostring(name), math.floor(object), tostring(err))) end
end)
if not okSkip then log("cutscene_action_skip: an older engine (a skip leaves ACTIONs out)") end

if cutscene and cutscene.set_actions then cutscene.set_actions(actions.list()) end
