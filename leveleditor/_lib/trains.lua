-- Trains (2026-12-15: "In level editor, set down a path, nodes. Right click path -> add train. Fills path with the
-- train rail pieces, and the train at the start of the path. Then a script event can move it"). A train rides one
-- spline path: rail pieces along all of it and its cars (the Maw's prison train) at its start. The level keeps them
-- in level.json editor_data "trains" ("path:cars:speed;..."): the level editor writes them (right-click a path > ADD
-- TRAIN), leveleditor\scripts\train.lua makes the rails and cars from them and runs the trains.
--
--   local trains = require("core.trains")
--   trains.list()              { {path, cars, speed}, ... } of the running level
--   trains.get(path)           that path's train {path, cars, speed}, or nil
--   trains.set(path, t)        adds / changes it (t: {cars, speed}); nil removes it. true, or false and why
--   trains.rename(old, new)    its path was renamed

local M = {}

M.KEY = "trains"
M.CARS, M.MIN_CARS, M.MAX_CARS = 5, 1, 12
M.SPEED = 160  -- (the Maw train's own cruise)

local function decode(s)
    local out = {}
    for item in tostring(s or ""):gmatch("[^;]+") do
        local name, cars, speed = item:match("^([%w_]+):(%d+):([%d%.]+)$")
        if name then
            out[#out + 1] = { path = name, cars = math.max(M.MIN_CARS, math.min(M.MAX_CARS, tonumber(cars))), speed = tonumber(speed) }
        end
    end
    return out
end

local function encode(list)
    local parts = {}
    for _, t in ipairs(list) do parts[#parts + 1] = string.format("%s:%d:%g", t.path, t.cars, t.speed) end
    return #parts > 0 and table.concat(parts, ";") or nil
end

function M.list()
    return decode(level.get_editor_data and level.get_editor_data(M.KEY))
end

function M.get(name)
    for _, t in ipairs(M.list()) do
        if t.path == name then return t end
    end
    return nil
end

function M.set(name, t)
    if not level.set_editor_data then return false, "this engine has no level.set_editor_data" end
    local list, found = M.list(), false
    for i = #list, 1, -1 do
        if list[i].path == name then
            found = true
            if t then
                list[i].cars = t.cars or list[i].cars
                list[i].speed = t.speed or list[i].speed
            else
                table.remove(list, i)
            end
        end
    end
    if not t and found then require("core.unit_when").renameTrain(name, nil) end
    if t and not found then list[#list + 1] = { path = name, cars = t.cars or M.CARS, speed = t.speed or M.SPEED } end
    return level.set_editor_data(M.KEY, encode(list))
end

function M.rename(old, new)
    local t = M.get(old)
    if not t then return end
    require("core.unit_when").renameTrain(old, new)
    M.set(old, nil)
    M.set(new, t)
    local os_ = require("core.object_scripts")
    for _, s in ipairs(world.spawned()) do  -- (the hard points on its cars, scripts\hardpoints.lua)
        local e = os_.entry(s, "hardpoint")
        if e and e.train == old then os_.change(s, "hardpoint", { train = new }) end
    end
end

return M
