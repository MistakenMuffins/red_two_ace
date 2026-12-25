-- Which ships got to a point of a path in this play (2026-12-24): what an EVENT card's line to a point waits for (core.waves
-- "path"; battle_events.lua asks). Everything that rides the path counts: placed units, flight groups, battle cards' groups and
-- the cars of a train (its engine is the first). One that sets off from the point counts as well, one that sets off or joins further
-- on doesn't. The last point of an open path: it got to the end. A ship counts once, however often it comes round.
--
--   local passed = require("path_watch")
--   passed.reset()               a play begins or ends
--   passed.want(name, n)         point n of path `name` is watched from now on
--   passed.look()                often, not while a cutscene plays: where the riders are now
--   passed.count(name, n)        how many ships got there so far (a flight group: its fighters)

local fly = require("battle_groups")

local M = {}
local TRACK = "_train_"  -- (scripts\train.lua: the path a train's cars ride, before the name of the train's own)
local NEAR = 5           -- a rider that waits at a point may be this short of where the point was found
local FIRST = 0.3        -- seconds: one seen for the first time began to ride no longer ago than this

local points = {}  -- path -> { [point] = { ships = { [rider] = how many }, on = { [path ridden] = how far along it is } } }
local riders = {}  -- rider -> { path, d = how far along, v = world units a second, t = the clock then }
local clock = 0

function M.reset() points, riders, clock = {}, {}, 0 end
function M.want(name, n)
    points[name] = points[name] or {}
    points[name][n] = points[name][n] or { ships = {}, on = {} }
end
function M.count(name, n)
    local all, p = 0, points[name] and points[name][n]
    for _, k in pairs(p and p.ships or {}) do all = all + k end
    return all
end

-- the points watched on the path a rider is on, nil: none
local function pointsOn(ridden) return points[ridden] or ridden:sub(1, #TRACK) == TRACK and points[ridden:sub(#TRACK + 1)] or nil end
-- how far along the path ridden point n is, nil: that point isn't there
local function placeOf(p, n, ridden)
    if p.on[ridden] == nil then
        local pts = path.points(ridden:sub(1, #TRACK) == TRACK and ridden:sub(#TRACK + 1) or ridden) or {}
        if not pts[n] then p.on[ridden] = false
        elseif points[ridden] == nil then p.on[ridden] = fly.along(ridden, pts[n])
        elseif n == #pts and not path.closed(ridden) then p.on[ridden] = path.length(ridden)
        else p.on[ridden] = fly.nodeAt(ridden, n) end
    end
    return p.on[ridden] or nil
end
-- how many ships a rider is; nil: destroyed or gone
local function shipsOf(h)
    local f = world.flock(h, { quiet = true })
    if f then return (f.alive or 1) > 0 and (f.alive or 1) or nil end
    local i = world.info(h)
    return i and not i.down and 1 or nil
end
-- rider h went along path `ridden` from `from` on to `to`; first: it began there
local function went(h, ridden, from, to, first)
    for n, p in pairs(pointsOn(ridden) or {}) do
        local d = not p.ships[h] and placeOf(p, n, ridden)
        d = d and math.max(0, d - NEAR)
        if d and (d > from or first and d >= from) and d <= to then p.ships[h] = shipsOf(h) end
    end
end

function M.look()
    if next(points) == nil then return end
    local now = {}
    for _, r in ipairs(path.followers()) do
        local h = r.target ~= "camera" and math.tointeger(r.target)
        if h and pointsOn(r.path) then now[h] = r end
    end
    for h, was in pairs(riders) do
        local r = now[h]
        local l, passes = path.length(was.path) or 0, clock - was.t
        local reach = was.v * passes * 2 + 50  -- (as far as it can have come since; twice: it may have speeded up)
        if not (r and r.path == was.path) then
            -- (off that path: over its end, or it left it)
            if l - was.d <= reach and not path.closed(was.path) and shipsOf(h) then went(h, was.path, was.d, l) end
            riders[h] = nil
        elseif r.distance >= was.d then
            went(h, r.path, was.d, r.distance)
        elseif r.speed < 0 then
            for n, p in pairs(pointsOn(r.path)) do
                local d = not p.ships[h] and placeOf(p, n, r.path)
                if d and d < was.d and d >= r.distance - NEAR then p.ships[h] = shipsOf(h) end
            end
        elseif l - was.d <= reach and r.distance <= reach then  -- (round again; else it was put back)
            went(h, r.path, was.d, l)
            went(h, r.path, 0, r.distance, true)
        end
    end
    for h, r in pairs(now) do
        local was = riders[h]
        local v = math.abs(r.speed or 0)
        if not was then went(h, r.path, r.distance - v * FIRST - 1, r.distance, true)
        elseif clock > was.t then v = math.max(v, math.abs(r.distance - was.d) < path.length(r.path) / 2 and math.abs(r.distance - was.d) / (clock - was.t) or 0) end
        riders[h] = { path = r.path, d = r.distance, v = v, t = clock }
    end
end
events.on("update", function(dt) clock = clock + (dt or 0) end)

return M
