-- Dropped walkers' walk (2026-12-18, thread "paths from AT-ST and AT-AT drops"): what a walker a drop has just put on
-- the ground (a lander's DROP AT-AT / AT-ST, scripts\drop_cargo.lua) walks once it is down. One of three, in order:
--   1. its drop's WALK PATH (the drop script's `walk` field, a level path's name; the editor makes one with each DROP,
--      starting on the drop spot, M.make): it joins that path at its nearest point ahead (a walker that landed past
--      the start doesn't walk back to it) and walks it to the end
--   2. none set (AUTO): the nearest point of a level path within NEAR of where it landed: it walks there and on along
--      that path to its end
--   3. no path near: a short walk straight ahead (FORWARD, by its class: out of the box / clear of the drop) and stop
-- Each walker gets its own script path ("_dropwalk_<handle>", group "_dropwalk": level.save leaves it out) and rides
-- it with path.follow (ground: its own walk speed, its head aims and fires as on any path, 2.145; an AT-AT stands at
-- the end, 2.158). The script path goes when the walk ends, the walker dies or the play stops (M.clear).
-- Paths a walker never picks on its own (AUTO): script paths ("_..."), other modes' paths (cutscene), any placed
-- object's action script path (a lander's IN > NODE > END, LAND / TAKE OFF), a train's rails and a path a placed
-- object rides. A WALK PATH named by hand is taken whatever it is.
--
--   local dw = require("core.drop_walk")
--   dw.choices([keep])                the level paths a walk can take (sorted; the editor's WALK PATH list; keep: a path
--                                     to list even though a drop names it)
--   dw.send(handle, how [, opts])     how: the WALK PATH name, or "" / nil for AUTO. opts: { yaw = the way it faces
--                                     (degrees; default its own), near = NEAR }. -> what it walks ("path NAME from
--                                     point k" / "forward"), or nil and why
--   dw.clear()                        every walk stops and its script path goes
--   dw.make(name, spot, yaw, class)   (re)makes level path `name`: a straight walk from spot {x, z} along yaw (degrees),
--                                     LENGTH[class] long in 3 points over the ground (the editor's ready-made WALK PATH)

local M = {}

M.NEAR = 1000                 -- AUTO: a level path's point this close to where it landed is joined
M.FORWARD = { [0x9B] = 300, [0x9C] = 150, [0x9D] = 120 }  -- no path: how far it walks straight on (AT-AT, AT-ST, AT-PT)
M.FORWARD_DEFAULT = 150
M.GROUP = "_dropwalk"
M.LENGTH = { [0x9B] = 600, [0x9C] = 400, [0x9D] = 400 }  -- a ready-made walk path's length (AT-AT, AT-ST, AT-PT)
M.LIFT = 30                   -- its points this high over the ground (as a path point dropped in PATHS)

local walks = {}              -- handle -> script path name

local function used()
    -- the paths something else already owns (AUTO leaves them alone)
    local out = {}
    for _, s in ipairs(world.spawned()) do
        if type(s.scripts) == "table" then
            for _, e in ipairs(s.scripts) do
                if type(e) == "table" then
                    if type(e.path) == "string" and e.path ~= "" then out[e.path] = true end
                    if type(e.walk) == "string" and e.walk ~= "" then out[e.walk] = true end  -- (another drop's walk)
                end
            end
        end
        if path.attached and s.mod == "level_editor" then
            local a = path.attached(s.handle)
            if a and a.path then out[a.path] = true end
        end
    end
    local ok, trains = pcall(require, "core.trains")
    if ok and trains and trains.list then
        for _, t in ipairs(trains.list()) do out[t.path] = true end
    end
    return out
end

-- the level paths a walk can take: the level mode's, not a script's own nor one something else owns (above)
function M.choices(keep)
    local out, skip = {}, used()
    if keep then skip[keep] = nil end  -- (the drop's own WALK PATH, listed while it is picked)
    for _, p in ipairs(path.list() or {}) do
        local g = tostring(p.group or "level")
        if g == "level" and (p.points or 0) >= 2 and not skip[p.name] then out[#out + 1] = p.name end
    end
    table.sort(out)
    return out
end

-- a path point as { x, y, z } (path.points gives { x =, y =, z = })
local function xyz(q) return { q.x or q[1], q.y or q[2], q.z or q[3] } end

local function d2(a, b)
    local dx, dz = a[1] - b.x, a[3] - b.z
    return dx * dx + dz * dz
end

-- the point of `pts` it joins from p: the nearest, or the next one when p is already past it along the path
local function joinAt(pts, p)
    local best, k = math.huge, 1
    for j, q in ipairs(pts) do
        local d = d2(xyz(q), p)
        if d < best then best, k = d, j end
    end
    if k < #pts then
        local a, b = xyz(pts[k]), xyz(pts[k + 1])
        if (p.x - a[1]) * (b[1] - a[1]) + (p.z - a[3]) * (b[3] - a[3]) > 0 then k = k + 1 end
    end
    return k
end

-- AUTO: the nearest point of a free level path within `near` of p -> name, point number
local function nearest(p, near)
    local best, bestName, bestK = near * near, nil, nil
    for _, name in ipairs(M.choices()) do
        for k, q in ipairs(path.points(name) or {}) do
            local d = d2(xyz(q), p)
            if d < best then best, bestName, bestK = d, name, k end
        end
    end
    return bestName, bestK
end

local function stop(h)
    local name = walks[h]
    walks[h] = nil
    if name and path.points(name) then path.delete(name) end
end

function M.send(h, how, opts)
    opts = opts or {}
    local i = world.info(h)
    if not i then return nil, "no such object" end
    stop(h)
    local here = { i.x, i.y, i.z }
    local pts, what = { here }, nil
    how = tostring(how or "")
    local pp = how ~= "" and path.points(how)
    if pp and #pp >= 2 then
        local k = joinAt(pp, i)
        for j = k, #pp do pts[#pts + 1] = xyz(pp[j]) end
        what = string.format("path %s from point %d", how, k)
    else
        if how ~= "" then log(string.format("drop walk: %x: no path %s (AUTO instead)", h, how)) end
        local name, k = nearest(i, tonumber(opts.near) or M.NEAR)
        if name then
            local src = path.points(name)
            k = joinAt(src, i)
            for j = k, #src do pts[#pts + 1] = xyz(src[j]) end
            what = string.format("path %s from point %d", name, k)
        end
    end
    if not what then  -- (no path: straight on, out of the box / clear of the drop)
        local yaw = math.rad(tonumber(opts.yaw) or world.facing(h) or 0)
        local d = M.FORWARD[i.class or 0] or M.FORWARD_DEFAULT
        pts = { here, { i.x + math.sin(yaw) * d, i.y, i.z + math.cos(yaw) * d } }
        what = "forward"
    end
    -- (its first point is where it stands: the walk starts from its feet)
    local name = string.format("_dropwalk_%x", h)
    local ok, why = path.new(name, pts)
    if not ok then return nil, why end
    path.group(name, M.GROUP)
    walks[h] = name
    ok, why = path.follow(h, name, { loop = false, done = function()
        if walks[h] == name then walks[h] = nil end
        if path.points(name) then path.delete(name) end
    end })
    if not ok then
        stop(h)
        return nil, why
    end
    log(string.format("drop walk: %x walks %s", h, what))
    return what
end

function M.make(name, spot, yaw, class)
    local len = M.LENGTH[class or 0] or 400
    local r = math.rad(tonumber(yaw) or 0)
    local pts = {}
    for n = 0, 2 do
        local x, z = spot.x + math.sin(r) * len * n / 2, spot.z + math.cos(r) * len * n / 2
        local gy = terrain and terrain.get_height and terrain.get_height(x, z) or spot.y or 0
        pts[#pts + 1] = { x, gy + M.LIFT, z }
    end
    local ok, why = path.new(name, pts)
    if not ok then return false, why end
    path.group(name, "level")
    return true
end

-- walkers gone (shot down mid-walk): their script paths go
function M.tidy()
    for h in pairs(walks) do
        if not world.info(h) then stop(h) end
    end
end

function M.clear()
    for h in pairs(walks) do stop(h) end
    walks = {}
end

return M
