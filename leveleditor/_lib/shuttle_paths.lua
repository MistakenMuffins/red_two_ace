-- Shuttle paths (2026-12-16, thread "Overhaul the lander path drop"): shuttles are controlled only by their action
-- scripts (take off / land) and set with paths (right-click > SET LAND / TAKE OFF POINT). Every shuttle
-- action script (LAND / TAKE OFF on any of the three shuttles, DROP AT-AT on the lander 0xA1, DROP AT-ST SLOW / FAST on
-- the AT-ST lander 0xA2) rides one 3-point level path made round the placed craft:
--
--   1  IN    where it comes in from (behind it and higher): it starts the play there
--   2  NODE  the top dot of its line: the flight node over the spot it lands on / drops its cargo on (the craft itself
--            while it isn't LANDED; it and the node move together in level edit)
--   3  END   far out ahead (off the map): it flies there when it is done and is removed
--
-- Players move IN / END and add points (PATHS) to shape the way in and out: the craft RIDES its path (2026-12-16 13:20
-- UTC: a path curved more before the landing was ignored). Points added
-- before the NODE shape the way in, points after it the way out. The NODE is the inner point nearest the craft's
-- flight node (nodeIndex), so added points never take its place. Shared by the level editor
-- (level_editor\obj_scripts.lua: make, nodeIndex) and play (scripts\land_takeoff.lua, scripts\drop_cargo.lua: ride,
-- flyOut).
--
--   local sp = require("core.shuttle_paths")
--   sp.SHAPES[kind]                    { height, inn = {along, up}, out = {along, up} } (along: + ahead / - behind)
--   sp.make(name, node, yaw, kind)     (re)makes path `name`: IN / NODE / END round node {x, y, z}, along yaw (degrees)
--   sp.nodeIndex(name [, near])        the NODE's point number: the inner point nearest `near` {x, y, z} (none: 2)
--   sp.points(name [, near])           in, node, out, node's number (or nil)
--   sp.distanceAt(name, p)             how far along the path the curve passes nearest p {x, y, z}
--   sp.yawAt(name, d)                  degrees: the way the curve heads that far along
--   sp.heading(name [, near])          degrees: the way the curve heads through the NODE (the way it crosses the spot)
--   sp.groundAt(x, z [, fallback])
--   sp.freeName(base)                  base, or base_2, base_3 ... (a name no path has)
--   sp.ride(h, name, {to, speed, slow_to, slow_over, arrive})  rides the path asleep from its start to distance `to`
--                                      (slowing to slow_to over the last slow_over), then lets go of it moving along the
--                                      curve at the speed it had (world.set_velocity) and calls arrive(h, speed)
--   sp.flyOut(h, name [, {node, speed, from, accel}])  from where it is now on through the path's points after the
--                                      NODE that are farther from it than the craft, to END (a hidden path, ridden asleep),
--                                      speeding up from `from` to `speed` over `accel` s; removed at END
--   sp.clear()                         every ride / flyOut ended (Play / Stop)

local M = {}

M.CLEAR = 150  -- IN / END stay at least this far over the ground under them
M.SHAPES = {
    land = { height = 80, inn = { -2000, 500 }, out = { 6000, 1500 } },   -- LAND / TAKE OFF
    atat = { height = 100, inn = { -2400, 400 }, out = { 6000, 1500 } },  -- DROP AT-AT (atat_drop_test's fly-by)
    slow = { height = 80, inn = { -1600, 350 }, out = { 6000, 1500 } },   -- DROP AT-ST SLOW (the original game's)
    -- DROP AT-ST FAST (Rebel Strike's fly-by). IN = RS on-foot Hoth's dive start in flight scale (RS-FLYBY-DROP.md
    -- "The 5-dropship mid-air drop": 2000-2400 out of the drop, 1150-1350 up, a 25-30 degree dive), 2026-12-16 13:31
    -- UTC: matched to Rebel Strike's)
    fast = { height = 110, inn = { -2900, 1250 }, out = { 6000, 1500 } },
}

function M.groundAt(x, z, fallback)
    return (terrain and terrain.get_height and terrain.get_height(x, z)) or fallback
end

function M.freeName(base)
    if not path.points(base) then return base end
    local n = 2
    while path.points(base .. "_" .. n) do n = n + 1 end
    return base .. "_" .. n
end

function M.make(name, node, yaw, kind)
    local shape = M.SHAPES[kind] or M.SHAPES.land
    local y = math.rad(yaw or 0)
    local fx, fz = math.sin(y), math.cos(y)
    local function point(along, up)
        local x, z = node.x + fx * along, node.z + fz * along
        return { x = x, y = math.max(node.y + up, M.groundAt(x, z, node.y) + M.CLEAR), z = z }
    end
    local ok, why = path.new(name, { point(shape.inn[1], shape.inn[2]), { x = node.x, y = node.y, z = node.z },
                                     point(shape.out[1], shape.out[2]) })
    if not ok then return false, why end
    if path.group then path.group(name, "level") end
    return true
end

function M.nodeIndex(name, near)
    local pts = name and name ~= "" and path.points(name)
    if not pts or #pts < 3 then return nil end
    if not near then return 2 end
    local best, bd = 2, math.huge
    for k = 2, #pts - 1 do
        local p = pts[k]
        local d = (p.x - near.x) ^ 2 + (p.y - near.y) ^ 2 + (p.z - near.z) ^ 2
        if d < bd then best, bd = k, d end
    end
    return best
end

function M.points(name, near)
    local k = M.nodeIndex(name, near)
    if not k then return nil end
    local pts = path.points(name)
    return pts[1], pts[k], pts[#pts], k
end

local function d2(q, p) return (q.x - p.x) ^ 2 + (q.y - p.y) ^ 2 + (q.z - p.z) ^ 2 end

function M.distanceAt(name, p)
    local len = path.length(name) or 0
    if len <= 0 then return 0 end
    local step = math.max(5, len / 600)
    local best, bd = 0, math.huge
    local d = 0
    while d <= len do
        local q = path.at(name, d)
        if q then
            local e = d2(q, p)
            if e < bd then best, bd = d, e end
        end
        d = d + step
    end
    local lo, hi = math.max(0, best - step), math.min(len, best + step)  -- (then finer round it)
    for k = 0, 20 do
        local dd = lo + (hi - lo) * k / 20
        local q = path.at(name, dd)
        if q then
            local e = d2(q, p)
            if e < bd then best, bd = dd, e end
        end
    end
    return best
end

-- the curve's direction that far along (unit x, y, z)
local function dirAt(name, d)
    local q = path.at(name, d)
    if not q then return nil end
    local x, y, z = tonumber(q.dx), tonumber(q.dy), tonumber(q.dz)
    if not (x and y and z) then  -- (no direction given: from two places)
        local a, b = path.at(name, math.max(0, d - 5)), path.at(name, d + 5)
        if not (a and b) then return nil end
        x, y, z = b.x - a.x, b.y - a.y, b.z - a.z
    end
    local l = math.sqrt(x * x + y * y + z * z)
    if l < 1e-6 then return nil end
    return x / l, y / l, z / l
end

function M.yawAt(name, d)
    local x, _, z = dirAt(name, d)
    if not x or (math.abs(x) < 1e-6 and math.abs(z) < 1e-6) then return nil end
    return math.deg(math.atan(x, z))
end

function M.heading(name, near)
    local _, node = M.points(name, near)
    if not node then return nil end
    return M.yawAt(name, M.distanceAt(name, node))
end

-- ---- play: riding the path in ----
local rides = {}  -- handle -> { name, to, speed, slowTo, slowOver, arrive, v }

local function smooth(e) return e * e * (3 - 2 * e) end

local function letGo(h, r)
    rides[h] = nil
    path.stop(h)
    if not world.info(h) then return end
    local x, y, z = dirAt(r.name, r.to)
    if x and world.set_velocity then world.set_velocity(h, x * r.v, y * r.v, z * r.v) end  -- (its speed, for the engine's moves)
    log(string.format("shuttle paths: %x rode %s to %.0f, %.0f a second", h, r.name, r.to, r.v))
    if r.arrive then r.arrive(h, r.v) end
end

function M.ride(h, name, opts)
    opts = opts or {}
    rides[h] = nil
    local len = path.length(name) or 0
    local r = { name = name, to = math.min(tonumber(opts.to) or len, len), speed = tonumber(opts.speed) or 300,
                slowTo = tonumber(opts.slow_to), slowOver = tonumber(opts.slow_over) or 0, arrive = opts.arrive }
    r.v = r.speed
    local ok, why = path.follow(h, name, { speed = r.speed, loop = false, hold = true, bank = 1,
        done = function() if rides[h] == r then letGo(h, r) end end })
    if not ok then return false, why end
    rides[h] = r
    log(string.format("shuttle paths: %x rides %s to %.0f of %.0f", h, name, r.to, len))
    return true
end

function M.riding(h) return rides[h] ~= nil end

-- ---- play: the way out to END ----
local outs = {}  -- handle -> { name, speed, from, accel, t }
local PREFIX = "_shout_"

local function endOut(h, o)
    outs[h] = nil
    if o and path.points(o.name) then path.delete(o.name) end
end

function M.flyOut(h, name, opts)
    opts = opts or {}
    local pts = name and name ~= "" and path.points(name)
    local i = world.info(h)
    if not (pts and #pts >= 3 and i) then
        if i then world.despawn(h) end
        return false, "no path END"
    end
    rides[h] = nil
    endOut(h, outs[h])
    local k = math.max(2, math.min(#pts - 1, tonumber(opts.node) or M.nodeIndex(name, i) or 2))
    local node = pts[k]
    -- (where it is; a little along its nose so it doesn't snap round; then the path's own points after the NODE that
    --  are farther from the NODE than it is (the way out as shaped; a fly-by is past the first ones already); END)
    local here = { x = i.x, y = i.y, z = i.z }
    local gone = math.sqrt(d2(here, node))
    local list = { here }
    local y = math.rad(world.facing(h) or M.heading(name) or 0)
    local rest = {}
    for j = k + 1, #pts do
        local p = pts[j]
        if j == #pts or math.sqrt(d2(p, node)) > gone + 150 then rest[#rest + 1] = { x = p.x, y = p.y, z = p.z } end
    end
    local first = math.sqrt(d2(rest[1], here))
    local reach = math.min(400, first * 0.3)
    if reach > 40 then list[#list + 1] = { x = i.x + math.sin(y) * reach, y = i.y + reach * 0.1, z = i.z + math.cos(y) * reach } end
    for _, p in ipairs(rest) do list[#list + 1] = p end
    local o = { name = PREFIX .. string.format("%x", h), speed = tonumber(opts.speed) or 400,
                from = tonumber(opts.from) or 80, accel = tonumber(opts.accel) or 4, t = 0 }
    local ok, why = path.new(o.name, list)
    if not ok then world.despawn(h) return false, why end
    if path.group then path.group(o.name, "ai") end  -- (hidden: not drawn, listed or saved)
    if world.pin then world.pin(h, false) end
    if lander and lander.state and lander.state(h) then lander.gear(h, 1) end  -- (gear up)
    ok, why = path.follow(h, o.name, { speed = o.from, loop = false, hold = true, bank = 1,
        done = function()
            if outs[h] ~= o then return end
            log(string.format("shuttle paths: %x reached END: gone", h))
            endOut(h, o)
            if world.info(h) then world.despawn(h) end
        end })
    if not ok then
        path.delete(o.name)
        world.despawn(h)
        return false, why
    end
    outs[h] = o
    log(string.format("shuttle paths: %x flies out to %s's END through %d of its points", h, name, #rest))
    return true
end

function M.clear()
    for h, o in pairs(outs) do endOut(h, o) end
    outs, rides = {}, {}
end

events.on("update", function(dt)
    dt = dt or 0
    if next(rides) then
        local at = {}
        for _, f in ipairs(path.followers()) do at[f.target] = f end
        for h, r in pairs(rides) do
            local f = at[h]
            if not world.info(h) then
                rides[h] = nil
            elseif f and f.path == r.name then
                local d = tonumber(f.distance) or 0
                if r.slowTo and r.slowOver > 0 then
                    local e = math.max(0, math.min(1, (r.to - d) / r.slowOver))
                    r.v = r.slowTo + (r.speed - r.slowTo) * smooth(e)
                    path.set_speed(h, r.v)
                end
                if d >= r.to - r.v * dt * 0.5 then letGo(h, r) end
            elseif not f then
                letGo(h, r)  -- (it stopped riding: someone else took it)
            end
        end
    end
    for h, o in pairs(outs) do
        if not world.info(h) then
            endOut(h, o)
        elseif o.t < o.accel then
            o.t = math.min(o.accel, o.t + dt)
            path.set_speed(h, o.from + (o.speed - o.from) * smooth(o.t / o.accel))
        end
    end
end)
events.on("level_play", M.clear)
events.on("level_end", M.clear)

return M
