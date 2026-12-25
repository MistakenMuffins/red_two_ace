-- TRAINS (2026-12-15): the level's trains (core.trains: right-click a path in the level editor > ADD TRAIN) made and
-- run. Each train is rail pieces along its whole path and its cars (the Maw's prison train: the engine, then prisoner
-- cars) at the path's start, made while the level is edited and played, and made again when its path or its settings
-- change (once the change has settled, SETTLE). The path is only a guide (2026-12-15, "Ignore the paths height. The
-- path is simply a guide. The tracks anchor to the ground itself ... where height occurs, use the different up/down
-- hill tracks"): the track follows the ground under it, flat pieces (pylon feet on the ground) and, where the ground
-- climbs or drops more than half a slope piece's rise, slope pieces up or down; the cars ride a hidden path along the
-- track's top (group "_train": never drawn or saved). They wait at the start until something sets them off:
--   the mission graph's CALL with the path's name (again: it stops), a TRAIN trigger zone, or a script: require("train")
--   go(path [, speed]) / stop(path) / toggle(path) / info(path)
-- A train speeds up and slows down smoothly (ACCEL). An open path's train stops at its end; on a LOOP path it goes round.
-- Its pieces come from the Maw (level 4): rails class 0x54 (gfxmawrail02 flat, gfxmawrail03 the slope), cars class
-- 0x55. Edit the numbers below and press Ctrl+R.

local trains = require("core.trains")

local RAIL_CLASS, CAR_CLASS, FROM = 0x54, 0x55, 4
local FLAT_MODEL, SLOPE_MODEL = "gfxmawrail02", "gfxmawrail03"
local ENGINE_MODEL, CAR_MODEL = "gfxmawtrainengine", "gfxmawtrainprisoner"
local PIECE = 155.8       -- a rail piece's length (gfxmawrail02: z -77.9 .. 77.9)
local RAIL_DROP = 93.3    -- its beam's top is this far over its origin (the cars ride the beam's top)
local FOOT = 44.3         -- its pylon's foot is this far under its origin: the origin sits this high over the ground
-- the slope piece (gfxmawrail03, measured 2026-12-15 against a flat one): the same beam tilted SLOPE degrees about
-- its top middle; spawned at the path's heading it climbs along it, turned round it drops (2026-12-15: the other way
-- made a sawtooth). The Maw's own track climbs ~38 on a ramp
local SLOPE = 14.4
local RISE = PIECE * math.sin(math.rad(SLOPE))  -- (~38.7 a piece)
local RUN = PIECE * math.cos(math.rad(SLOPE))   -- (~150.9 along the ground)
local SETTLE = 0.6        -- seconds a changed path or train must stay the same before the track is made again
local GAP = 27            -- between the cars' middles, along the path
local FRONT = 30          -- the last car's distance from the path's start
local ACCEL = 60          -- world units a second, each second (speeding up and slowing down)
local CHECK = 0.25        -- seconds between looks for changed trains / paths

local M = {}
local function logf(fmt, ...) log("train: " .. string.format(fmt, ...)) end

local built = {}   -- path name -> { sig, gen, rails = {h}, cars = {h}, order = {[n] = h, 1 the engine}, speed (now), target, ended, cfg }
local gen = 0      -- each build's number: a spawn that comes back after its train was made again goes away
local wanted = {}  -- path name -> the speed asked for this play (a train made again, or made later, goes on at it)
local clock = 0
local changed = {} -- path name -> { sig, since }: a change waiting to settle

local function playing()
    return level.current() ~= nil and (level.playing() or (editor and editor.is_scene_playing ~= nil and editor.is_scene_playing()))
end

-- what a train is made from: its cars and its path's points (a change makes it again; its speed doesn't)
local function signature(t)
    local parts = { t.cars, tostring(path.closed(t.path)) }
    for _, p in ipairs(path.points(t.path) or {}) do
        parts[#parts + 1] = string.format("%.1f,%.1f,%.1f", p.x, p.y, p.z)
    end
    return table.concat(parts, "|")
end

local function clear(name)
    local b = built[name]
    if not b then return end
    for _, h in ipairs(b.cars) do
        for _, c in ipairs(world.children and world.children(h) or {}) do world.detach(c) end  -- (its guns would die with it)
        path.stop(h)
        world.despawn(h)
    end
    for _, h in ipairs(b.rails) do world.despawn(h) end
    if b.track then path.delete(b.track) end
    built[name] = nil
end

local function ground(x, z) return terrain.get_height(x, z) or 0 end

-- the track along the guide path `name` (its x and z only): { pieces = { {model, x, y, z, yaw}, ... }, top = { {x, y, z}, ... } }
-- (top: the beam's top at each piece's ends, for the cars' path). Each piece looks at the ground one piece on: more
-- than half a RISE above the track, a slope piece up; below, one down; else a flat piece
local function layTrack(name)
    local len = path.length(name) or 0
    local function at(d) return path.at(name, math.max(0, math.min(len, d))) end
    -- the first point on the curve past distance d that is `span` away (along the ground) from (x, z): its distance
    -- along the path and place (2026-12-15, "have them physically connect at the ends": each piece runs from one such
    -- point to the next, a chord of the curve, so it starts exactly where the last one ended)
    local function chordEnd(d, x, z, span)
        local prev, step = d, 4
        while prev < len do
            local nd = math.min(len, prev + step)
            local q = at(nd)
            local h = math.sqrt((q.x - x) ^ 2 + (q.z - z) ^ 2)
            if h >= span then
                local pq = at(prev)
                local ph = math.sqrt((pq.x - x) ^ 2 + (pq.z - z) ^ 2)
                local f = h > ph and (span - ph) / (h - ph) or 1
                local fd = prev + (nd - prev) * f
                return fd, at(fd)
            end
            prev = nd
        end
        return len, at(len)  -- (the path ends first: the last piece runs on past it in a straight line)
    end
    local a0 = at(0)
    local top = ground(a0.x, a0.z) + FOOT + RAIL_DROP
    local out = { pieces = {}, top = { { x = a0.x, y = top, z = a0.z } } }
    local d, px, pz = 0, a0.x, a0.z
    while d < len - 1 and #out.pieces < 250 do
        local _, ahead = chordEnd(d, px, pz, PIECE)
        local want = ground(ahead.x, ahead.z) + FOOT + RAIL_DROP
        local span, dy = PIECE, 0
        if want - top > RISE / 2 then span, dy = RUN, RISE
        elseif top - want > RISE / 2 then span, dy = RUN, -RISE end
        local nd, e = chordEnd(d, px, pz, span)
        local dx, dz = e.x - px, e.z - pz
        local h = math.sqrt(dx * dx + dz * dz)
        if h < 1 then break end
        local ex, ez = px + dx / h * span, pz + dz / h * span  -- (the path's last bit: a full piece all the same)
        local yaw = math.deg(math.atan(dx, dz))
        out.pieces[#out.pieces + 1] = {
            model = dy == 0 and FLAT_MODEL or SLOPE_MODEL, x = (px + ex) / 2, y = top + dy / 2 - RAIL_DROP, z = (pz + ez) / 2,
            yaw = dy < 0 and (yaw + 180) or yaw,  -- (spawned along its way the slope climbs: turned round, it drops)
        }
        d, px, pz, top = nd, ex, ez, top + dy
        out.top[#out.top + 1] = { x = ex, y = top, z = ez }
    end
    return out
end

-- world.spawn holds at most 32 waiting spawns and refuses the rest (2026-12-15: a long track lost its last pieces and
-- its cars): the pieces wait here and go to it a few at a time
local INFLIGHT = 8
local todo, inflight = {}, 0
local function spawnLater(b, spec) todo[#todo + 1] = { b = b, spec = spec } end
local function feed()
    while inflight < INFLIGHT and #todo > 0 do
        local job = table.remove(todo, 1)
        if built[job.b.cfg.path] == job.b then  -- (a train made again or removed: its old pieces are dropped)
            local done = job.spec.done
            job.spec.done = function(h, why)
                inflight = math.max(0, inflight - 1)
                done(h, why)
            end
            if world.spawn(job.spec) then
                inflight = inflight + 1
            else
                job.spec.done = done
                table.insert(todo, 1, job)
                return
            end
        end
    end
end

local function setSpeed(b, v)
    b.speed = v
    for _, h in ipairs(b.cars) do path.set_speed(h, v) end
end

local function build(t, sig)
    clear(t.path)
    gen = gen + 1
    local b = { sig = sig, gen = gen, rails = {}, cars = {}, order = {}, speed = 0, target = playing() and wanted[t.path] or 0, cfg = t }
    built[t.path] = b
    local name, my = t.path, gen
    local loop = path.closed(name) and true or false
    local track = layTrack(name)
    -- the cars' path: the track's top (hidden, never saved)
    b.track = "_train_" .. name
    path.new(b.track, track.top)
    if path.group then path.group(b.track, "_train") end
    if loop then path.closed(b.track, true) end
    local len = path.length(b.track) or 0
    local function mine(h)  -- (false: this build was replaced while it spawned)
        if built[name] and built[name].gen == my then return true end
        world.despawn(h)
        return false
    end
    for i = 0, t.cars - 1 do
        local start = math.min(len, FRONT + (t.cars - 1 - i) * GAP)  -- (the engine, car 0, leads)
        local at = path.at(b.track, start)
        spawnLater(b, {  -- (the cars first: the train is there while its track is still being laid)
            class = CAR_CLASS, from = FROM, model = i == 0 and ENGINE_MODEL or CAR_MODEL, x = at.x, y = at.y, z = at.z,
            yaw = at.yaw, frozen = true,
            done = function(h, why)
                if not h then return logf("%s: car %d: %s", name, i + 1, tostring(why)) end
                if not mine(h) then return end
                b.cars[#b.cars + 1] = h
                b.order[i + 1] = h
                local ok, err = path.follow(h, b.track, {
                    speed = b.speed, start = start, loop = loop, bank = 0, ground = false,
                    done = i == 0 and function()  -- (the engine reached the end: the whole train stops there)
                        b.ended, b.target = true, 0
                        setSpeed(b, 0)
                        logf("%s: at the end", name)
                    end or nil,
                })
                if not ok then logf("%s: car %d: %s", name, i + 1, tostring(err)) end
            end,
        })
    end
    local slopes = 0
    for _, pc in ipairs(track.pieces) do
        if pc.model == SLOPE_MODEL then slopes = slopes + 1 end
        spawnLater(b, {
            class = RAIL_CLASS, from = FROM, model = pc.model, x = pc.x, y = pc.y, z = pc.z, yaw = pc.yaw, frozen = true,
            done = function(h, why)
                if not h then return logf("%s: rail: %s", name, tostring(why)) end
                if mine(h) then b.rails[#b.rails + 1] = h end
            end,
        })
    end
    logf("%s: %d rail pieces (%d slopes), %d cars (track %.0f long%s)", name, #track.pieces, slopes, t.cars, len, loop and ", a loop" or "")
end

-- every CHECK seconds: the level's trains made (again) when new or changed, gone when removed
local function sync()
    if not level.current() then
        for name in pairs(built) do clear(name) end
        return
    end
    local want = {}
    for _, t in ipairs(trains.list()) do
        if #(path.points(t.path) or {}) >= 2 then
            want[t.path] = true
            local sig = signature(t)
            if built[t.path] and built[t.path].sig == sig then
                built[t.path].cfg, changed[t.path] = t, nil
            elseif not built[t.path] then
                build(t, sig)  -- (new: at once)
            else
                local c = changed[t.path]
                if not c or c.sig ~= sig then changed[t.path] = { sig = sig, since = os.clock() }
                elseif os.clock() - c.since >= SETTLE then
                    changed[t.path] = nil
                    build(t, sig)
                end
            end
        end
    end
    for name in pairs(built) do
        if not want[name] then clear(name) end
    end
end

-- sets the train on path `name` off at `speed` (its own when left out). true, or false and why
function M.go(name, speed)
    local b, t = built[name], trains.get(name)
    if not t then return false, "no train on " .. tostring(name) end
    wanted[name] = speed or t.speed
    if not b then return true end  -- (not made yet: it sets off once it is)
    if b.ended then return false, name .. ": the train is at the end of its path" end
    b.target = wanted[name]
    logf("%s: off at %.0f", name, b.target)
    return true
end
function M.stop(name)
    if not trains.get(name) then return false, "no train on " .. tostring(name) end
    wanted[name] = 0
    local b = built[name]
    if not b then return true end
    b.target = 0
    logf("%s: stopping", name)
    return true
end
function M.toggle(name)
    if (wanted[name] or 0) > 0 then return M.stop(name) end
    return M.go(name)
end
-- the handle of car n (1: the engine) of the train on path `name`, or nil; and the other way round: path, n (or nil)
function M.car(name, n) return built[name] and built[name].order[n] end
function M.carOf(h)
    for name, b in pairs(built) do
        for n, car in pairs(b.order) do
            if car == h then return name, n end
        end
    end
end
-- {speed, target, cars, rails, ended} or nil
function M.info(name)
    local b = built[name]
    if not b then return nil end
    return { speed = b.speed, target = b.target, cars = #b.cars, rails = #b.rails, ended = b.ended or false }
end

events.on("update", function(dt)
    dt = dt or 0
    feed()
    clock = clock + dt
    if clock >= CHECK then
        clock = 0
        sync()
    end
    for _, b in pairs(built) do
        if b.speed ~= b.target then
            local step = ACCEL * dt
            local v = b.speed < b.target and math.min(b.target, b.speed + step) or math.max(b.target, b.speed - step)
            if not playing() then v = 0 end  -- (edited: they wait at the start)
            setSpeed(b, v)
        end
    end
end)

-- Play makes the level's objects again; Stop removes every spawned one: the trains are made fresh, at their start
local function fresh()
    for name in pairs(built) do clear(name) end
    wanted = {}
    todo, inflight = {}, 0  -- (Stop / Play / a new level drop the waiting spawns)
    clock = CHECK
end
events.on("level_play", fresh)
events.on("level_stop", fresh)
pcall(events.on, "mission_preview", function(what) if what == "stop" then fresh() end end)  -- (the editor's PLAY)
events.on("level_start", fresh)
events.on("level_end", fresh)

-- the mission graph's CALL with a train's path name: it sets off (again: it stops)
pcall(events.on, "mission_call", function(name)
    if trains.get(name) and playing() then
        local ok, why = M.toggle(name)
        if not ok then logf("CALL %s: %s", name, tostring(why)) end
    end
end)

return M
