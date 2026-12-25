-- core.actions: ready-made "action scripts" for cutscenes, trigger zones, mission scripts and mods (2026-12-15).
-- Pure Lua over the mod API. In a mod or level script:
--   local actions = require("core.actions")
--   actions.run("blow_up", handle)                    -- explosions run along the hull, then the big one: gone
--   actions.run("blow_up", handle, { dive = true })   -- the run, then it dives down burning (a Star Destroyer falling)
--   actions.run("ion_shock", handle, { time = 8 })    -- blue sparks over the hull, real ion hits, stunned
--   actions.run("dive_on_fire", handle)               -- catches fire, nose drops, blows up on the ground
--   actions.run("rock", handle, { strength = 1 })     -- a jolt from a nearby blast that settles back
--   actions.run("barrage", nil, { from = {x,y,z}, at = {x,y,z}, radius = 600, count = 12 })
--   actions.run("target_fire", sd, { target = ship, time = 10 })  -- every gun of sd aims at ship and opens fire
--   actions.run("superlaser", handle, { from = {x,y,z} or sky = ..., then_action = "blow_up" })
--   actions.run("weather_snow_heavy", nil, { fade = 5 })  -- whole-level actions take no object (core.weather)
--   actions.run("weather", nil, { type = "rain", amount = "light", fade = 3 })
--   actions.run("destroy_shields", sd, { delay = 2 })   -- its shield domes blow up the game's way (core.destroy)
--   actions.run("destroy_objects", nil, { targets = "12/15:bridge", effects = false })  -- placed ids, removed quietly
--   actions.run("focus_cannon", bwing, { target = sd })  -- B-wing converging laser climbing sd's hull, fires left behind
--   actions.run("hyperspace_out", ship)                -- a flash and a streak, it jumps away along its nose
-- Each returns a run id (actions.stop(id) ends it), or nil and why. actions.list() describes them all.
--   actions.settle("blow_up", handle)                 -- its lasting end at once, quietly (a skipped cutscene)
-- Every run follows its object as it moves. Runs end at mission end. Effect files (objects\effects\, the
-- engine's defaults): sd_hull_blast, sd_core_blast, sd_ion_sparks (this library's), blast, damage_pop, fire_smoke,
-- smoke_plume, sd_fire.

local M = {}

local SD = 0x28
local SD_PARTS = { 0x2A, 0x2B, 0x2C, 0x2E }   -- a Star Destroyer's shield bubbles, bridge, ion cannons, small guns

-- ---- small maths ----
local function rnd(a, b) return a + (b - a) * math.random() end
local function lerp(a, b, t) return a + (b - a) * t end
local function add(a, b) return { a[1] + b[1], a[2] + b[2], a[3] + b[3] } end
local function mul(a, k) return { a[1] * k, a[2] * k, a[3] * k } end
local function dot(a, b) return a[1] * b[1] + a[2] * b[2] + a[3] * b[3] end
local function cross(a, b) return { a[2] * b[3] - a[3] * b[2], a[3] * b[1] - a[1] * b[3], a[1] * b[2] - a[2] * b[1] } end
local function norm(a, def)
    local l = math.sqrt(dot(a, a))
    if l > 1e-9 and l == l and l < math.huge then return mul(a, 1 / l) end
    return def or { 0, 0, 1 }
end
local function turn(v, k, ang)   -- v about the unit axis k by ang radians
    local c, s = math.cos(ang), math.sin(ang)
    return add(add(mul(v, c), mul(cross(k, v), s)), mul(k, dot(k, v) * (1 - c)))
end
local function vec(p)
    if not p then return nil end
    return { p[1] or p.x, p[2] or p.y, p[3] or p.z }
end
local function say(msg) log("actions: " .. msg) end

-- ---- the object a run works on ----

-- its centre, axes and bound radius now (false: gone or hidden)
local function pose(s)
    local i = world.info(s.h)
    local rot = world.get_rotation(s.h)
    if not i or not rot or i.hidden then return false end
    s.c = { i.cx or i.x, i.cy or i.y, i.cz or i.z }
    s.org = { i.x, i.y, i.z }   -- (its origin: emitter offsets and hull points are from here)
    s.r, s.u, s.n = rot.right, rot.up, rot.nose
    if i.radius and i.radius > 0 then s.R = i.radius end
    s.class = i.class
    return true
end

local function newObject(h)
    local s = { h = h, R = 150, age = 0, emitters = {} }
    if not pose(s) then return nil end
    s.wedge = s.class == SD
    return s
end

-- its model's own hull points (world.hull_points: vertices in its axes from its origin), once; false: none
local function hullPoints(s)
    if s.pts ~= nil and (s.pts or s.age < (s.ptsRetry or 0)) then return s.pts end
    local list = world.hull_points and world.hull_points(s.h, 512)
    if not list or #list < 8 then   -- (nil while the disc index is still being read: asked again in a second)
        s.pts, s.ptsRetry = false, s.age + 1
        return false
    end
    local zmin, zmax = math.huge, -math.huge
    for _, p in ipairs(list) do
        local z = p[3] or p.z
        if z < zmin then zmin = z end
        if z > zmax then zmax = z end
    end
    s.pts, s.zmin, s.zmax = list, zmin, zmax
    return list
end

local function fromOrigin(s, x, y, z)
    local o = s.org or s.c
    return { o[1] + s.r[1] * x + s.u[1] * y + s.n[1] * z,
             o[2] + s.r[2] * x + s.u[2] * y + s.n[2] * z,
             o[3] + s.r[3] * x + s.u[3] * y + s.n[3] * z }
end

-- a point ON the hull (world) and its offset from the origin in its axes (fx.emitter's attach offset). f: 0 the
-- nose, 0.5 the middle, 1 the tail. The model's own vertices when they can be read (2026-12-15: the rough wedge
-- put fires in the air off a Star Destroyer's edges); else a Star Destroyer is a wedge, anything else an ellipsoid
local function hullAt(s, f, side)
    local pts = hullPoints(s)
    if pts then
        local want = s.zmax - f * (s.zmax - s.zmin)
        local best, bd
        for _ = 1, 24 do
            local p = pts[math.random(#pts)]
            local d = math.abs((p[3] or p.z) - want)
            if not bd or d < bd then best, bd = p, d end
        end
        local x, y, z = best[1] or best.x, best[2] or best.y, best[3] or best.z
        return fromOrigin(s, x, y, z), { x, y, z }
    end
    local R = s.R
    local x, y, z
    side = side or rnd(-1, 1)
    if s.wedge then
        z = R * 0.8 * (1 - 2 * f)
        local wide = math.max(0.02, f)
        x = side * 0.4 * R * wide
        y = rnd(0.2, 1) * 0.1 * R * wide
    else
        z = R * 0.7 * (1 - 2 * f)
        local wide = math.sqrt(math.max(0, 1 - (1 - 2 * f) ^ 2))
        x = side * 0.25 * R * wide
        y = rnd(0, 0.15) * R * wide
    end
    local w = { s.c[1] + s.r[1] * x + s.u[1] * y + s.n[1] * z,
                s.c[2] + s.r[2] * x + s.u[2] * y + s.n[2] * z,
                s.c[3] + s.r[3] * x + s.u[3] * y + s.n[3] * z }
    local o = s.org or s.c
    local d = { w[1] - o[1], w[2] - o[2], w[3] - o[3] }   -- (the offset is from the origin, not the centre)
    return w, { d[1] * s.r[1] + d[2] * s.r[2] + d[3] * s.r[3], d[1] * s.u[1] + d[2] * s.u[2] + d[3] * s.u[3],
                d[1] * s.n[1] + d[2] * s.n[2] + d[3] * s.n[3] }
end

-- its parts that are objects of their own (a Star Destroyer's guns, ion cannons, bridge, shield bubbles)
local function partsOf(s)
    local out, seen = {}, {}
    local list = world.parts(s.h)
    if list and #list > 0 then
        for _, p in ipairs(list) do
            if p.handle and not p.gone and not seen[p.handle] then seen[p.handle] = true; out[#out + 1] = p.handle end
        end
        return out
    end
    if s.class ~= SD then return out end
    for _, h in ipairs(world.objects({ x = s.c[1], y = s.c[2], z = s.c[3], range = s.R * 1.1,
                                        only_classes = SD_PARTS, crafts = false, max = 128 }) or {}) do
        if not seen[h] then seen[h] = true; out[#out + 1] = h end
    end
    return out
end

local function bang(name, p, scale) fx.effect(name, p[1], p[2], p[3], { scale = math.max(0.2, scale) }) end
local function stopFires(s, fade)
    for _, id in ipairs(s.emitters) do fx.emitter_stop(id, fade) end
    s.emitters = {}
end
-- (a big ship carries more fires: 8, up to 14 on a Star Destroyer-sized one)
local function maxFires(s) return math.floor(math.max(8, math.min(14, 6 + (s.R or 150) / 150))) end
local function fireAt(s, off, name, scale)
    if #s.emitters >= maxFires(s) then return end
    local id = fx.emitter(name or "sd_fire", { attach = s.h, offset = off, scale = scale })
    if id then s.emitters[#s.emitters + 1] = id end
end

-- the end of a ship: the big blast from the middle, the ship and its parts removed
local function finishShip(s, size)
    pose(s)
    stopFires(s, 1.0)
    bang("sd_core_blast", s.c, size * s.R / 100 * 0.7)
    world.explode(s.h)
    for _, p in ipairs(s.parts or partsOf(s)) do world.remove(p) end
    world.remove(s.h)
    s.removedAt = s.age
end
-- (a remove that didn't take: once more after a moment). true while it is still to be watched
local function watchRemoved(s)
    if s.age - s.removedAt > 0.3 and not s.checked then
        s.checked = true
        if world.info(s.h) then world.remove(s.h) end
    end
    return s.age - s.removedAt < 0.6
end

-- a skip's end of a ship (settle, 2026-12-18): gone at once, quietly: its parts and it removed
local function removeShip(s)
    for _, p in ipairs(partsOf(s)) do world.remove(p) end
    world.remove(s.h)
end

-- ---- the fall (dive_on_fire, blow_up dive) ----

local function startFall(s, o)
    s.wasPuppet = world.get_puppet(s.h)
    s.startRot = world.get_rotation(s.h)
    world.set_puppet(s.h, true)
    world.set_weapons_on(s.h, false)
    local vx, vy, vz = world.get_velocity(s.h)
    s.vel = { vx or 0, vy or 0, vz or 0 }
    if dot(s.vel, s.vel) < 1 then s.vel = mul(s.n, world.get_speed(s.h) or 0) end
    s.forward = math.max(o.min_speed or 0, dot(s.vel, s.n))
    s.fall = 0
    s.pos = s.pos or { s.c[1], s.c[2], s.c[3] }
    local i = world.info(s.h)
    if i then s.pos = { i.x, i.y, i.z } end
    s.space = terrain.get_height(s.pos[1], s.pos[3]) == nil and not o.gravity_in_space
    s.pitchTo = math.rad(o.pitch or 25) * rnd(0.7, 1)
    s.pitched, s.rolled = 0, 0
    s.rollRate = (math.random() < 0.5 and -1 or 1) * math.rad(rnd(3, 7))
    s.tumbleAxis = norm({ rnd(-1, 1), rnd(-0.3, 0.3), rnd(-1, 1) }, { 1, 0, 0 })
    s.tumbleRate = math.rad(rnd(2, 5))
    s.fallStart = s.age
end

-- one frame of the fall; returns "ground" / "time" when it should end
local function stepFall(s, o, dt)
    local r, u, n = s.r, s.u, s.n
    local t = s.age - s.fallStart
    if not s.space then
        local want = math.min(s.pitchTo - s.pitched, math.max(0, math.rad(6 + 4 * t) * dt))
        if want > 0 then n, u = turn(n, r, want), turn(u, r, want); s.pitched = s.pitched + want end
        local rl = s.rollRate * dt
        if math.abs(s.rolled + rl) <= math.rad(o.roll or 15) then r, u = turn(r, n, rl), turn(u, n, rl); s.rolled = s.rolled + rl end
        s.forward = s.forward * 0.97 ^ dt
        s.fall = math.max(s.fall - (o.gravity or 40) * dt, -(o.max_fall or 350))
        s.vel = add(mul(n, s.forward), { 0, s.fall, 0 })
    else
        local a = s.tumbleRate * dt
        r, u, n = turn(r, s.tumbleAxis, a), turn(u, s.tumbleAxis, a), turn(n, s.tumbleAxis, a)
        s.vel = mul(s.vel, 0.9 ^ dt)
    end
    s.pos = add(s.pos, mul(s.vel, dt))
    n = norm(n); r = norm(cross(u, n), r); u = norm(cross(n, r), u)
    s.r, s.u, s.n = r, u, n
    world.set_rotation(s.h, { right = r, up = u, nose = n })
    world.set_position(s.h, { x = s.pos[1], y = s.pos[2], z = s.pos[3] })
    world.set_velocity(s.h, s.vel[1], s.vel[2], s.vel[3])
    -- its parts ride along (a Star Destroyer's guns are objects of their own)
    if s.partOffsets then
        for p, off in pairs(s.partOffsets) do
            local w = add(add(add(s.pos, mul(r, off[1])), mul(u, off[2])), mul(n, off[3]))
            world.set_position(p, { x = w[1], y = w[2], z = w[3] })
            world.set_rotation(p, { right = r, up = u, nose = n })
        end
    end
    if s.space then
        if t >= (o.space_time or 12) then return "time" end
    else
        for _, k in ipairs({ { 0, 0, 0.8 }, { 0, -0.25, 0 } }) do
            local p = add(add(s.pos, mul(u, k[2] * s.R)), mul(n, k[3] * s.R))
            local gy = terrain.get_height(p[1], p[3])
            if gy and p[2] <= gy then return "ground" end
        end
    end
    if t >= (o.max_time or 45) then return "time" end
end

-- the parts' places in the ship's own axes (taken once, when the fall starts)
local function holdParts(s)
    s.partOffsets, s.partTurn, s.partWasPuppet = {}, {}, {}
    local i = world.info(s.h)
    if not i then return end
    local o = { i.x, i.y, i.z }
    for _, p in ipairs(s.parts or {}) do
        local pi = world.info(p)
        local pr = world.get_rotation(p)
        if pi then
            local d = { pi.x - o[1], pi.y - o[2], pi.z - o[3] }
            s.partOffsets[p] = { dot(d, s.r), dot(d, s.u), dot(d, s.n) }
            if pr then   -- (its own turn, in the ship's axes: a gun turret's facing)
                local function loc(v) return { dot(v, s.r), dot(v, s.u), dot(v, s.n) } end
                s.partTurn[p] = { loc(pr.right), loc(pr.up), loc(pr.nose) }
            end
            s.partWasPuppet[p] = world.get_puppet(p)
            world.set_puppet(p, true)
            world.set_weapons_on(p, false)
        end
    end
end

-- puts the ship and its parts back as they were before the action took them (the action stopped, or the editor
-- put the ship back when its cutscene ended or played again): the parts at their places round the ship as it
-- stands now, let go, guns on; fires out
local function giveBack(s, putBack)
    stopFires(s, 0.3)
    if s.removedAt or not world.info(s.h) then return end
    -- (put back by the editor: its place came back, but a turn the fall set last frame may still land after it, so
    -- its turn from before the fall goes on top)
    if putBack and s.startRot then
        world.set_rotation(s.h, { right = s.startRot.right, up = s.startRot.up, nose = s.startRot.nose })
    end
    local i, rot = world.info(s.h), world.get_rotation(s.h)
    if putBack and s.startRot then rot = s.startRot end
    if s.fallStart and s.wasPuppet ~= nil then world.set_puppet(s.h, s.wasPuppet) end
    world.set_weapons_on(s.h, true)
    for p, off in pairs(s.partOffsets or {}) do
        if world.info(p) then
            if i and rot then
                local r, u, n = rot.right, rot.up, rot.nose
                local w = { i.x + r[1] * off[1] + u[1] * off[2] + n[1] * off[3],
                            i.y + r[2] * off[1] + u[2] * off[2] + n[2] * off[3],
                            i.z + r[3] * off[1] + u[3] * off[2] + n[3] * off[3] }
                world.set_position(p, { x = w[1], y = w[2], z = w[3] })
                local tn = s.partTurn and s.partTurn[p]
                if tn then
                    local function wv(v) return { r[1] * v[1] + u[1] * v[2] + n[1] * v[3], r[2] * v[1] + u[2] * v[2] + n[2] * v[3],
                                                  r[3] * v[1] + u[3] * v[2] + n[3] * v[3] } end
                    world.set_rotation(p, { right = wv(tn[1]), up = wv(tn[2]), nose = wv(tn[3]) })
                end
            end
            world.set_puppet(p, s.partWasPuppet and s.partWasPuppet[p] or false)
        end
    end
    for _, p in ipairs(s.parts or {}) do if world.info(p) then world.set_weapons_on(p, true) end end
    s.partOffsets = nil
end

-- ---- the actions ----

local DEFS = {}

-- blow_up: explosions start small at the nose and run along the hull to the middle, growing; the middle bursts;
-- then the big one from the middle and it is gone (as the Mon Cal cruiser in the Death Star laser scene).
-- dive = true: after the burst it dives down burning (pops all the way) and blows up on the ground
DEFS.blow_up = {
    label = lang.get("CORE_ACTIONS_BLOW_UP"),
    options = { size = 1, run_time = 3, middle_time = 1, final_delay = 1, fires = true, dive = false, pitch = 25,
                roll = 15, gravity = 40, space_time = 12 },
    start = function(s, o)
        s.parts = partsOf(s)
        world.set_weapons_on(s.h, false)
        for _, p in ipairs(s.parts) do world.set_weapons_on(p, false) end
        s.next, s.fireAt = 0, 0.2
    end,
    step = function(s, o, dt)
        if s.removedAt then return watchRemoved(s) end
        local base = (o.size or 1) * s.R / 100
        if s.falling then
            if s.age >= s.next then
                bang(math.random() < 0.3 and "sd_hull_blast" or "damage_pop", hullAt(s, rnd(0, 1)), base * rnd(0.2, 0.45))
                s.next = s.age + rnd(0.15, 0.4)
            end
            local why = stepFall(s, o, dt)
            if why then finishShip(s, o.size or 1) end
            return true
        end
        if not pose(s) then stopFires(s, 0.5) return false end
        local t = s.age
        local run, mid, wait = o.run_time or 3, o.middle_time or 1, o.final_delay or 1
        if t < run then
            local k = t / run
            if t >= s.next then
                local f = math.max(0, 0.5 * k + rnd(-0.03, 0.03))
                bang("sd_hull_blast", hullAt(s, f), base * lerp(0.15, 0.6, k ^ 1.3))
                if math.random() < 0.35 + 0.4 * k then bang("sd_hull_blast", hullAt(s, f * rnd(0.8, 1)), base * lerp(0.1, 0.4, k)) end
                s.next = t + lerp(0.14, 0.05, k)
            end
            if o.fires ~= false and t >= s.fireAt then
                local _, off = hullAt(s, 0.5 * k)
                fireAt(s, off, math.random() < 0.35 and "smoke_plume" or "sd_fire", math.max(0.5, base * 0.25))
                s.fireAt = t + run / (5 + s.R / 250)   -- (a big ship: more fires along the run)
            end
        elseif t < run + mid then
            if t >= s.next then
                bang("sd_hull_blast", hullAt(s, rnd(0.4, 0.62)), base * rnd(0.6, 0.9))
                s.next = t + 0.07
            end
        elseif o.dive then
            s.falling = true
            holdParts(s)
            startFall(s, o)
        elseif t < run + mid + wait then
            if t >= s.next then
                bang("sd_hull_blast", hullAt(s, rnd(0.3, 0.7)), base * rnd(0.25, 0.45))
                s.next = t + rnd(0.15, 0.3)
            end
        else
            finishShip(s, o.size or 1)
        end
        return true
    end,
    stop = function(s, why) if why == "ended" then stopFires(s, 0.5) else giveBack(s, why == "reset") end end,
    settle = removeShip,
}

-- ion_shock: blue sparks crackle over the hull for `time` s; real ion hits (the game's own sparks, stunned, quiet)
-- on the object, or on every part of a Star Destroyer (its hull takes no hits)
DEFS.ion_shock = {
    label = lang.get("CORE_ACTIONS_ION_SHOCK"),
    options = { time = 8, rate = 14, size = 1 },
    start = function(s, o)
        s.parts = partsOf(s)
        s.targets = (#s.parts > 0) and s.parts or { s.h }
        s.next, s.hitAt = 0, 0
    end,
    step = function(s, o, dt)
        local time = o.time or 8
        if s.age >= time then return false end
        if not pose(s) then return false end
        local gap = 1 / (o.rate or 14)
        while s.age >= s.next do
            bang("sd_ion_sparks", hullAt(s, rnd(0.02, 1)), (o.size or 1) * s.R / 120 * rnd(0.7, 1.3))
            s.next = s.next + gap * rnd(0.5, 1.5)
        end
        if s.age >= s.hitAt then
            for _, p in ipairs(s.targets) do
                if world.info(p) then
                    world.damage(p, 1000, nil, "ion")
                    world.set_stunned(p, time - s.age)
                end
            end
            s.hitAt = s.age + 0.5
        end
        return true
    end,
    stop = function(s, why)
        if why ~= "ended" then
            for _, p in ipairs(s.targets or {}) do if world.info(p) then world.set_stunned(p, 0) end end
        end
    end,
}

-- dive_on_fire: fires on the hull, guns quiet, the nose drops and it rolls and sinks faster and faster, pops on the
-- hull; on the ground the big one (space: it drifts and tumbles, then blows)
DEFS.dive_on_fire = {
    label = lang.get("CORE_ACTIONS_DIVE_ON_FIRE"),
    options = { size = 1, pitch = 25, roll = 15, gravity = 40, space_time = 12, fires = 3 },
    start = function(s, o)
        s.parts = partsOf(s)
        -- (a big ship burns more: 2026-12-15 "for bigger ships, a bit more fire and smoke": one more fire per 250 of
        -- its radius, bigger flames, and more catch while it falls)
        local sc = math.max(0.4, math.min(6, s.R / 130)) * (o.size or 1)
        s.fireScale = sc
        for i = 1, (o.fires or 3) + math.floor(s.R / 250) do
            local _, off = hullAt(s, rnd(0.1, 0.9))
            fireAt(s, off, (i % 3 == 1) and "smoke_plume" or (s.wedge and i % 3 == 0) and "sd_fire" or "fire_smoke", sc * rnd(0.8, 1.2))
        end
        s.moreFire = 1.5
        bang("blast", hullAt(s, rnd(0.3, 0.7)), math.max(0.5, math.min(6, s.R / 60)) * (o.size or 1))
        holdParts(s)
        startFall(s, o)
        s.next = 0
    end,
    step = function(s, o, dt)
        if s.removedAt then return watchRemoved(s) end
        if not world.info(s.h) then stopFires(s, 0.5) return false end
        if s.age >= s.next then
            bang(math.random() < 0.25 and "blast" or "damage_pop", hullAt(s, rnd(0, 1)),
                 math.max(0.5, math.min(6, s.R / 60)) * rnd(0.6, 1.2) * (o.size or 1))
            s.next = s.age + rnd(0.25, 0.9)
        end
        if s.age >= s.moreFire then   -- (more of it catches as it falls)
            local _, off = hullAt(s, rnd(0, 1))
            fireAt(s, off, math.random() < 0.4 and "smoke_plume" or "fire_smoke", (s.fireScale or 1) * rnd(0.7, 1.1))
            s.moreFire = s.age + rnd(1.2, 2.2)
        end
        local why = stepFall(s, o, dt)
        if why then finishShip(s, (o.size or 1) * 0.6) end
        return true
    end,
    stop = function(s, why) if why == "ended" then stopFires(s, 0.5) else giveBack(s, why == "reset") end end,
    settle = removeShip,
}

-- rock: a jolt from a nearby blast: it kicks over (roll and pitch) and springs back level over `time` s, still
-- moving along as it was. The object is a puppet meanwhile (let go after, unless it was one already)
DEFS.rock = {
    label = lang.get("CORE_ACTIONS_ROCK"),
    options = { strength = 1, time = 2.5 },
    start = function(s, o)
        s.wasPuppet = world.get_puppet(s.h)
        local i = world.info(s.h)
        s.pos = { i.x, i.y, i.z }
        local vx, vy, vz = world.get_velocity(s.h)
        s.vel = { vx or 0, vy or 0, vz or 0 }
        s.base = { r = s.r, u = s.u, n = s.n }
        local k = (o.strength or 1) * 14 / math.max(1, math.sqrt(s.R / 100))   -- big ships rock less
        s.rollAmp = math.rad(k * (math.random() < 0.5 and -1 or 1) * rnd(0.7, 1))
        s.pitchAmp = math.rad(k * 0.5 * (math.random() < 0.5 and -1 or 1) * rnd(0.5, 1))
        world.set_puppet(s.h, true)
    end,
    step = function(s, o, dt)
        if not world.info(s.h) then return false end
        local T = o.time or 2.5
        local t = s.age
        if t >= T then return false end
        -- a damped swing: up fast, back past level, settling
        local w = math.exp(-3.2 * t / T) * math.sin(math.min(t / 0.12, 1) * math.pi / 2) * math.cos(2 * math.pi * 1.2 * t / T)
        local b = s.base
        local n, u, r = b.n, b.u, b.r
        n, u = turn(n, r, s.pitchAmp * w), turn(u, r, s.pitchAmp * w)
        r, u = turn(r, n, s.rollAmp * w), turn(u, n, s.rollAmp * w)
        s.pos = add(s.pos, mul(s.vel, dt))
        world.set_rotation(s.h, { right = r, up = u, nose = n })
        world.set_position(s.h, { x = s.pos[1], y = s.pos[2], z = s.pos[3] })
        return true
    end,
    stop = function(s)
        if world.info(s.h) and s.base then
            world.set_rotation(s.h, { right = s.base.r, up = s.base.u, nose = s.base.n })
            if not s.wasPuppet then world.set_puppet(s.h, false) end
        end
    end,
}

-- play_effect (2026-12-23): one of the effect files (objects\effects\) at a spot of the ship, riding along with it:
-- at = right up nose from its origin; scale its size; hull = true: moved onto the hull as it is drawn (within 100)
DEFS.play_effect = {
    label = lang.get("CORE_ACTIONS_PLAY_EFFECT"),
    options = { effect = "blast", scale = 1, at = "0 0 0", hull = false },
    start = function(s, o)
        local a = o.at
        if type(a) ~= "table" then
            a = {}
            for n in tostring(o.at or ""):gmatch("[-%d.]+") do a[#a + 1] = tonumber(n) end
        end
        local p = fromOrigin(s, a[1] or 0, a[2] or 0, a[3] or 0)
        fx.effect(tostring(o.effect), p[1], p[2], p[3], { scale = tonumber(o.scale) or 1, attach = s.h, on_hull = o.hull == true or nil })
    end,
    step = function() return false end,
}

-- barrage: big laser bolts from `from` onto random spots round `at` (or round the object), each ending in an
-- explosion that hurts what is there. from = { x, y, z }; at = { x, y, z } or the object; colour, count, every
DEFS.barrage = {
    label = lang.get("CORE_ACTIONS_BARRAGE"),
    options = { count = 12, every = 0.25, radius = 600, colour = "#3cff4c", width = 2, damage = 300, blast_radius = 200,
                size = 1, ground = true },
    point = true,
    target = true,   -- (a cutscene ACTION's AT: the bolts come from the row's object down onto it)
    start = function(s, o)
        s.from = vec(o.from)
        s.left = o.count or 12
        s.next = 0
        s.lastAt = 0
    end,
    step = function(s, o, dt)
        if s.left <= 0 then return s.age < s.lastAt + 4 end   -- (waits for the last bolts to land)
        if s.age < s.next then return true end
        local at = vec(o.at)
        if not at and o.target and o.target ~= "player" then   -- (onto a target object, from the shooter)
            local i = world.info(o.target)
            at = i and { i.cx or i.x, i.cy or i.y, i.cz or i.z }
            if not at then return false end
        end
        local from = s.from
        if s.h and pose(s) then
            if not at then at = s.c elseif not from then from = s.c end
        end
        if not from and at then from = { at[1] + 1500, at[2] + 4000, at[3] + 1500 } end
        if not at or not from then return false end
        local rad = o.radius or 600
        local a, d = rnd(0, 2 * math.pi), rad * math.sqrt(math.random())
        local to = { at[1] + math.cos(a) * d, at[2], at[3] + math.sin(a) * d }
        local size = o.size or 1
        fx.bolt{ from = { x = from[1], y = from[2], z = from[3] }, to = { x = to[1], y = to[2], z = to[3] },
                 colour = o.colour or "#3cff4c", width = o.width or 2, ground = o.ground ~= false,
                 on_hit = function(x, y, z)
                     fx.effect("blast", x, y, z, { scale = 2.5 * size })
                     if (o.damage or 0) > 0 then
                         fx.blast{ x = x, y = y, z = z, radius = o.blast_radius or 200, damage = o.damage, hurt_player = o.hurt_player ~= false }
                     end
                 end }
        s.left = s.left - 1
        s.lastAt = s.age
        s.next = s.age + (o.every or 0.25) * rnd(0.6, 1.4)
        return true
    end,
}

-- superlaser: the Death Star's shot (fx.superlaser) at the object; then_action (e.g. "blow_up") runs on it when
-- the beam arrives. Fields go to fx.superlaser as they are (from, sky, time, ...)
DEFS.superlaser = {
    label = lang.get("CORE_ACTIONS_SUPERLASER"),
    options = { then_action = "blow_up" },
    start = function(s, o)
        local t = {}
        for k, v in pairs(o) do if k ~= "then_action" and k ~= "then_options" then t[k] = v end end
        t.target = s.h
        local h = s.h
        t.on_hit = function()
            if o.then_action and o.then_action ~= "none" and world.info(h) then M.run(o.then_action, h, o.then_options) end
        end
        t.on_end = function() s.done = true end
        if not t.from and not t.sky then
            local c = camera.get()
            if c then t.from = { x = c.x, y = c.y + 8000, z = c.z } end
        end
        local id, why = fx.superlaser(t)
        if not id then s.failed = why end
        s.beam = id
    end,
    step = function(s) return not s.done and not s.failed and s.age < 10 end,
    stop = function(s, why) if why == "stopped" and s.beam then fx.superlaser_stop(s.beam) end end,
    settle = function(s, o)   -- (its then_action's end)
        if o.then_action and o.then_action ~= "none" then M.settle(o.then_action, s.h, o.then_options) end
    end,
}

DEFS.target_fire = {
    label = lang.get("CORE_ACTIONS_TARGET_FIRE"),
    target = true,
    options = { target = nil, time = 0, rate = 2, force = true, after = "player" },
    start = function(s, o)
        local function alive(t) return t == "player" or (t ~= nil and world.info(t) ~= nil) end
        s.alive = alive
        if not alive(o.target) then s.failed = "target_fire needs a target (opts.target: a handle or \"player\")"; return end
        s.parts = partsOf(s)
        s.guns = {}
        for _, p in ipairs(s.parts) do
            local i = world.info(p)
            if i and i.class ~= 0x2A and i.class ~= 0x2B then s.guns[#s.guns + 1] = p end   -- not bubbles / bridge
        end
        s.guns[#s.guns + 1] = s.h                                                     -- its own guns too
        s.next, s.ordered = 0, -10
        say(string.format("target_fire: %d guns on %s", #s.guns, type(o.target) == "string" and o.target or string.format("%08X", o.target)))
    end,
    step = function(s, o, dt)
        if o.time and o.time > 0 and s.age >= o.time then return false end
        if not world.info(s.h) or not s.alive(o.target) then return false end   -- it or the target gone
        if s.age - s.ordered >= 2 then                     -- the order again now and then (the AI can drop it)
            for _, g in ipairs(s.guns) do
                if world.info(g) then
                    pcall(world.set_weapons_on, g, true)
                    local ok, r, why = pcall(ai.attack, g, o.target)
                    if (not ok or r == false) and not s.warnedA then
                        s.warnedA = true; say(string.format("target_fire: ai.attack on %08X: %s", g, tostring(ok and why or r)))
                    end
                end
            end
            s.ordered = s.age
        end
        if o.force and s.age >= s.next and s.age > 0.2 then   -- open fire, also out of their range / cone
            for _, g in ipairs(s.guns) do
                if world.info(g) then
                    local ok, r, why = pcall(weapon.fire, g, 1)
                    if (not ok or r == false) and not s.warnedF then
                        s.warnedF = true; say(string.format("target_fire: weapon.fire on %08X: %s", g, tostring(ok and why or r)))
                    end
                end
            end
            s.next = s.age + 1 / math.max(0.2, o.rate or 2) * rnd(0.8, 1.2)
        end
        return true
    end,
    stop = function(s, why)
        local after = s.o.after
        if after == false then return end
        for _, g in ipairs(s.guns or {}) do
            if world.info(g) then pcall(ai.attack, g, after or "player") end
        end
    end,
}

-- weather (2026-12-17): rain or snow, none to heavy, over the whole level (core.weather's presets; `world`: the
-- object it is on doesn't matter, it runs even when that object is hidden or gone). weather: options type, amount,
-- fade; weather_rain_heavy and the rest: one preset each, for the cutscene graph's ACTION list
local weather = require("core.weather")
local function weatherDef(label, typ, amount)
    return {
        label = label, world = true,
        options = typ and { fade = weather.FADE } or { type = "rain", amount = "heavy", fade = weather.FADE },
        start = function(s, o)
            local ok, why = weather.set(typ or o.type, amount or o.amount, o.fade)
            if not ok then s.failed = "weather: " .. tostring(why) end
        end,
        step = function() return false end,
    }
end
DEFS.weather = weatherDef(lang.get("CORE_ACTIONS_WEATHER"))
DEFS.weather_none = weatherDef(lang.get("CORE_ACTIONS_WEATHER_NONE"), "none", "none")
for _, t in ipairs(weather.TYPES) do
    for _, a in ipairs(weather.AMOUNTS) do
        if a.id ~= "none" then DEFS["weather_" .. t .. "_" .. a.id] = weatherDef(lang.get("CORE_ACTIONS_WEATHER_PRESET", t, a.id), t, a.id) end
    end
end

-- destroy (2026-12-17, "Script Events to destroy specific objects, like shield generators of the SD"): core.destroy.
-- destroy / destroy_<part>: the row's object, or a part of it (part = whole, shields, shield_left, shield_right, belly,
-- bridge, ions, guns, parts, or a world.parts number), after `delay` s; effects = false: removed quietly.
-- destroy_objects: a world action naming its targets (targets = "12/15:shields": placed ids, core.destroy.parse)
local destroy = require("core.destroy")
local function destroyDef(label, part, world_)
    return {
        label = label, world = world_ or nil,
        options = world_ and { targets = "", delay = 0, effects = true } or { part = part or "whole", delay = 0, effects = true },
        start = function(s, o)
            if world_ and #destroy.parse(o.targets) == 0 then s.failed = "destroy_objects: no targets (targets = 12/15:shields)" end
        end,
        step = function(s, o)
            if s.age < (tonumber(o.delay) or 0) then return true end
            if world_ then
                destroy.run(o.targets, { effects = o.effects ~= false })
            else
                local n, why = destroy.run_object(s.h, o.part, o.effects ~= false)
                if not n then say(s.name .. ": " .. tostring(why)) end
            end
            return false
        end,
        settle = not world_ and function(s, o) destroy.run_object(s.h, o.part, false) end or nil,   -- (at once, quietly)
    }
end
DEFS.destroy = destroyDef(lang.get("CORE_ACTIONS_DESTROY"))
DEFS.destroy_shields = destroyDef(lang.get("CORE_ACTIONS_DESTROY_SHIELDS"), "shields")
DEFS.destroy_bridge = destroyDef(lang.get("CORE_ACTIONS_DESTROY_BRIDGE"), "bridge")
DEFS.destroy_ions = destroyDef(lang.get("CORE_ACTIONS_DESTROY_IONS"), "ions")
DEFS.destroy_guns = destroyDef(lang.get("CORE_ACTIONS_DESTROY_GUNS"), "guns")
DEFS.destroy_objects = destroyDef(lang.get("CORE_ACTIONS_DESTROY_OBJECTS"), nil, true)

-- focus_cannon (2026-12-18, thread "Plan the B-wing converging laser mod"): the B-wing's converging laser fired by
-- ANY B-wing (a cutscene puppet, an AI one) at its target (the graph's AT row): a glowing dot lights on each gun tip
-- in turn (dot_interval apart: head, left arm, right arm, lower wing), converge_delay after the last the four send
-- beams into one point in front of the nose (converge_time), then the main beam (fx.beam) shoots from there onto the
-- target's hull for fire_time seconds, its end climbing from `from` to `to`. charge = false: the beam is on at
-- once (no dots: the next scene of the same shot, so each scene plays on its own) (the target's own axes, x its bound
-- radius: right, up, forward; landed on the hull with world.raycast), leaving fires on the hull (fx.emitter riding the
-- target, burning until it is gone) and scorch puffs. damage > 0: what the beam touches takes that much a second.
-- The main beam (beam = "beam", the default) is one fx.beam with the gun beams' soft glow, only thicker (width, glow);
-- beam = "bolts": a stream of the game's own laser bolts instead (weapon.shoot, bolt_look / bolt_length / bolt_speed).
-- Gun tips: the Ship Editor nodes focus_1.. of the AI B-wing (class 0x6D, posed on their model parts), else the tips
-- measured on the B-wing in flight. Same look as mods\bwing_focus_cannon (which fires the player's).
local BWING = 0x6D
local FOCUS_TIPS = { { 0.0, 7.1, 3.0 }, { 5.7, 1.6, 3.8 }, { -5.7, 1.6, 3.8 }, { 0.4, -8.0, 3.7 } }
local function focusTipNodes()
    local out = {}
    if not (nodes and nodes.list) then return out end
    for _, n in ipairs(nodes.list(BWING) or {}) do
        local nm = tostring(n.name or "")
        if nm:sub(1, 6) == "focus_" and nm:sub(1, 11) ~= "focus_point" then out[#out + 1] = n end
    end
    table.sort(out, function(a, b) return tostring(a.name) < tostring(b.name) end)
    return out
end
local function focusTipNow(s, k)
    local n = s.tipNodes[k]
    if n and nodes.to_world then
        local x, y, z = nodes.to_world(s.h, n)
        if x then
            local ox, oy, oz = world.to_local(s.h, x, y, z)
            if ox then return { ox, oy, oz } end
        end
    end
    return s.tips[k]
end
local function snd(id, vol) id = math.floor(tonumber(id) or 0); if id > 0 then pcall(sfx.play, id, vol or 100) end end
local focusFires = {}   -- target handle -> the fires focus_cannon runs left on it (a new charge puts the old ones out)

DEFS.focus_cannon = {
    label = lang.get("CORE_ACTIONS_FOCUS_CANNON"),
    target = true,
    options = { target = nil, charge = true, dot_interval = 0.5, converge_delay = 1, converge_time = 0.25, fire_time = 8.75,
                from = { 0.5, -0.05, 0.05 }, to = { 0.08, 0.32, -0.45 }, ease = true, width = 2, glow = 3, light = true, hold_fire = true, hold_range = 4000, colour = "#ff3a1a", beam = "beam", bolt_look = "red", bolt_speed = 20000, bolt_length = 900,
                focus_distance = 10, fires = true, fire_every = 0.45, fire_effect = "sd_fire", fire_size = 1.6,
                max_fires = 24, hit_effect = "focus_hit", hit_size = 1.5, damage = 0,
                charge_sound = 505, fire_sound = 504, hit_sound = 145 },
    start = function(s, o)
        if not (o.target and world.info(o.target)) then s.failed = "focus_cannon needs a target (AT)"; return end
        s.tipNodes = focusTipNodes()
        s.tips = {}
        for k = 1, math.max(#s.tipNodes, #FOCUS_TIPS) do s.tips[k] = FOCUS_TIPS[k] or FOCUS_TIPS[1] end
        if #s.tipNodes > 0 then for k = #s.tipNodes + 1, #s.tips do s.tips[k] = nil end end
        s.focus = { 0, 0, 0.5 * (s.R or 12) + (o.focus_distance or 10) }
        s.dots, s.lit = {}, 0
        -- a charge starts a new shot: the fires earlier runs left on this target go out (a replayed cutscene); a
        -- run with charge = false goes on from the last one (the next scene of the same shot) and keeps them
        if o.charge ~= false and focusFires[o.target] then
            for _, id in ipairs(focusFires[o.target]) do fx.emitter_stop(id, 0) end
            focusFires[o.target] = nil
        end
        focusFires[o.target] = focusFires[o.target] or {}
        s.fires = focusFires[o.target]
        s.ride = function(off) return { attach = s.h, offset = off } end
        if o.charge ~= false then snd(o.charge_sound, 110) end
        -- hold_fire (2026-12-18: the Star Destroyer's lasers flashed over the shot): the target, its guns and
        -- everything near the B-wing hold their fire while it runs; stop() turns back on only what it turned off
        s.held = {}
        if o.hold_fire ~= false and world.set_weapons_on then
            local seen = {}
            local function hold(x, y, z, range)
                for _, h in ipairs(world.objects({ x = x, y = y, z = z, range = range, max = 256 }) or {}) do
                    if h ~= s.h and not seen[h] then
                        seen[h] = true
                        if world.is_weapons_on(h) and world.set_weapons_on(h, false) then s.held[#s.held + 1] = h end
                    end
                end
            end
            local ti, me = world.info(o.target), world.info(s.h)
            local hr = o.hold_range or 4000
            if ti then hold(ti.x, ti.y, ti.z, math.max(hr, (ti.radius or 500) * 1.5)) end
            if me then hold(me.x, me.y, me.z, hr) end
        end
        say(string.format("focus_cannon: %d tips (%s), target %08X, %d holding fire", #s.tips, #s.tipNodes > 0 and "nodes" or "built in", o.target, #s.held))
    end,
    step = function(s, o, dt)
        if not world.info(s.h) or world.info(s.h).hidden then return false end
        local n, step = #s.tips, o.dot_interval or 0.5
        local convT = math.max(0.05, o.converge_time or 0.25)
        local age = s.age
        if o.charge == false then age = age + (n - 1) * step + (o.converge_delay or 1) + convT end   -- (beam at once)
        -- the dots, one after the other
        while s.lit < n and age >= s.lit * step do
            s.lit = s.lit + 1
            local off = focusTipNow(s, s.lit)
            s.dots[s.lit] = fx.beam{ from = s.ride(off), to = s.ride(off), width = 0.5, colour = o.colour, core = 0.5,
                                     glow = 3, caps = 2.5, light = false }
        end
        local conv0 = (n - 1) * step + (o.converge_delay or 1)
        local k = math.max(0, math.min(1, (age - conv0) / convT))
        local f = s.focus
        for i, id in pairs(s.dots) do
            local tip = focusTipNow(s, i)
            local to = { tip[1] + (f[1] - tip[1]) * k, tip[2] + (f[2] - tip[2]) * k, tip[3] + (f[3] - tip[3]) * k }
            fx.beam_set(id, { from = s.ride(tip), to = s.ride(to), caps = k > 0 and 1.5 or 2.3 + 0.5 * math.sin(age * 18),
                              width = s.main and 0.35 or 0.5, glow = 3 })
        end
        if k > 0 and not s.focusDot then
            s.focusDot = fx.beam{ from = s.ride(f), to = s.ride(f), width = 1.0, colour = o.colour, core = 0.6, glow = 2,
                                  caps = 0.1, light = false }
        end
        if s.focusDot then fx.beam_set(s.focusDot, { caps = 0.1 + 3.5 * k }) end
        if k < 1 then return true end
        -- the main beam
        local t = age - conv0 - convT
        if t >= (o.fire_time or 8.75) then return false end
        local ti = world.info(o.target)
        if not ti then return false end
        local bolts = o.beam ~= "beam"   -- ("bolts": the game's own laser bolts, an option)
        if not s.main and not bolts then
            s.main = fx.beam{ from = s.ride(f), to = s.ride(f), width = o.width or 2, colour = o.colour, core = 0.5,
                              glow = o.glow or 3, caps = 1.8, fade = 0.3, light = o.light ~= false }
        end
        if not s.firing then
            s.firing = true
            snd(o.fire_sound, 127)
            s.tick, s.fireIn, s.soundIn, s.boltIn = 0, 0, 0, 0
        end
        -- where its end is now: from -> to on the target (x its radius), eased, landed on the hull
        local u = math.min(1, t / math.max(0.1, o.fire_time or 8.75))
        if o.ease ~= false then u = u * u * (3 - 2 * u) end
        local R = (ti.radius and ti.radius > 0) and ti.radius or 500
        local a, b = vec(o.from) or { 0.5, 0, 0 }, vec(o.to) or { 0, 0.3, 0 }
        local ox, oy, oz = (a[1] + (b[1] - a[1]) * u) * R, (a[2] + (b[2] - a[2]) * u) * R, (a[3] + (b[3] - a[3]) * u) * R
        local wx, wy, wz = world.to_world(o.target, ox, oy, oz)
        local fx0, fy0, fz0 = world.to_world(s.h, f[1], f[2], f[3])
        if not wx or not fx0 then return true end
        local hit = world.raycast{ from = { fx0, fy0, fz0 }, to = { fx0 + (wx - fx0) * 1.3, fy0 + (wy - fy0) * 1.3, fz0 + (wz - fz0) * 1.3 },
                                   ignore = { s.h } }
        local px, py, pz = wx, wy, wz
        if hit then px, py, pz = hit.x, hit.y, hit.z end
        if s.main then fx.beam_set(s.main, { from = s.ride(f), to = { px, py, pz } }) end
        if bolts then
            -- one long fast bolt as soon as the last one's tail has left the focus: an unbroken line of them, each
            -- ending on the hull with the game's own impact
            s.boltIn = s.boltIn - dt
            if s.boltIn <= 0 then
                local spd, len = o.bolt_speed or 20000, o.bolt_length or 900
                local d = math.sqrt((px - fx0) ^ 2 + (py - fy0) ^ 2 + (pz - fz0) ^ 2)
                spd = math.max(spd, d / 1.5)   -- (it must reach the hull before its range runs out)
                local ok, why = pcall(weapon.shoot, s.h, { from = { fx0, fy0, fz0 }, to = { px, py, pz }, look = o.bolt_look or "red",
                                                          speed = spd, width = o.width or 4, length = math.min(len, 1000), damage = 0 })
                if (not ok or why == false) and not s.warnedBolt then s.warnedBolt = true; say("focus_cannon: weapon.shoot: " .. tostring(why)) end
                s.boltIn = 0.8 * math.min(len, 1000) / spd
            end
        end
        s.tick = s.tick + dt
        if s.tick >= 0.1 then
            fx.effect(o.hit_effect or "focus_hit", px, py, pz, { scale = o.hit_size or 1.5, colour = o.colour })
            if (o.damage or 0) > 0 and hit and hit.handle then world.damage(hit.handle, o.damage * s.tick, s.h) end
            s.tick = 0
        end
        s.soundIn = s.soundIn - dt
        if s.soundIn <= 0 then snd(o.hit_sound, 70); s.soundIn = 0.7 end
        s.fireIn = s.fireIn - dt
        if o.fires ~= false and s.fireIn <= 0 and #s.fires < (o.max_fires or 14) then
            local lx, ly, lz = world.to_local(o.target, px, py, pz)
            if lx then
                local id = fx.emitter(o.fire_effect or "sd_fire", { attach = o.target, offset = { lx, ly, lz }, scale = o.fire_size or 1.6 })
                if id then s.fires[#s.fires + 1] = id end
            end
            s.fireIn = o.fire_every or 0.45
        end
        return true
    end,
    stop = function(s, why)
        for _, id in pairs(s.dots or {}) do fx.beam_stop(id, 0.2) end
        if s.focusDot then fx.beam_stop(s.focusDot, 0.2) end
        if s.main then fx.beam_stop(s.main, 0.3) end
        for _, h in ipairs(s.held or {}) do if world.info(h) then world.set_weapons_on(h, true) end end
        s.held = {}
        -- (the fires stay on the hull: the next scene's run of the same shot keeps adding; a new charge clears them)
    end,
}

-- hyperspace_out (2026-12-18): the object jumps away along its nose: a flash, a streak back to where it was, it
-- covers `distance` in `time` s (slow first, then gone) and is left out there (hide it with the graph's HIDE)
DEFS.hyperspace_out = {
    label = lang.get("CORE_ACTIONS_HYPERSPACE_OUT"),
    moves = true,
    options = { delay = 0, time = 0.45, distance = 30000, streak = true, colour = "#bfe0ff", flash = "hyperspace_flash", sound = 0 },
    start = function(s, o)
        local i = world.info(s.h)
        s.p0 = { i.x, i.y, i.z }
        s.dir = s.n
    end,
    step = function(s, o)
        local t = s.age - (o.delay or 0)
        if t < 0 then
            local i = world.info(s.h)
            if i then s.p0 = { i.x, i.y, i.z } end
            local rot = world.get_rotation(s.h)
            if rot then s.dir = rot.nose end
            return true
        end
        if not s.jumped then
            s.jumped = true
            world.set_puppet(s.h, true)
            if o.flash and o.flash ~= "" then fx.effect(o.flash, s.p0[1], s.p0[2], s.p0[3], { scale = math.max(0.3, (s.R or 12) / 12), colour = o.colour }) end
            snd(o.sound, 110)
            if o.streak ~= false then
                s.streak = fx.beam{ from = s.p0, to = { attach = s.h }, width = math.max(2, (s.R or 12) * 0.35), colour = o.colour,
                                    core = 0.7, glow = 1.5, caps = 0.8, fade = 0.35 }
            end
        end
        local f = math.min(1, t / math.max(0.05, o.time or 0.45))
        local d = (o.distance or 30000) * f ^ 3
        world.set_position(s.h, { x = s.p0[1] + s.dir[1] * d, y = s.p0[2] + s.dir[2] * d, z = s.p0[3] + s.dir[3] * d })
        if f >= 1 then
            if s.streak then fx.beam_stop(s.streak, 0.35) end
            return false
        end
        return true
    end,
    stop = function(s) if s.streak then fx.beam_stop(s.streak, 0.35) end end,
    settle = function(s, o)   -- (a skip: already gone)
        local d = o.distance or 30000
        world.set_position(s.h, { x = s.org[1] + s.n[1] * d, y = s.org[2] + s.n[2] * d, z = s.org[3] + s.n[3] * d })
    end,
}

-- ---- running them ----

local runs, nextId = {}, 1

-- name, a handle (or nil for point actions), options (missing ones: the action's defaults). id, or nil and why
function M.run(name, h, opts)
    local def = DEFS[name]
    if not def then return nil, "no action " .. tostring(name) end
    local o = {}
    for k, v in pairs(def.options or {}) do o[k] = v end
    for k, v in pairs(opts or {}) do o[k] = v end
    local s
    if def.world then
        h = nil
        s = { age = 0, emitters = {} }
    elseif h then
        s = newObject(h)
        if not s then return nil, "no such object" end
    elseif def.point then
        s = { age = 0, emitters = {} }
    else
        return nil, name .. " needs an object"
    end
    s.name, s.o, s.id = name, o, nextId
    nextId = nextId + 1
    def.start(s, o)
    if s.failed then return nil, s.failed end
    runs[s.id] = s
    say(string.format("%s #%d on %s", name, s.id, h and string.format("%08X", h) or "a point"))
    return s.id
end

-- settle (2026-12-18, a skipped cutscene's ACTION): the action's lasting end at once, no effects: blow_up and
-- dive_on_fire: the ship and its parts gone; destroy*: the part destroyed; superlaser: its then_action's end. The rest
-- (ion_shock, rock, barrage, target_fire) leave nothing that lasts. Runs of that object going now end first.
-- true, or false and why
function M.settle(name, h, opts)
    local def = DEFS[name]
    if not def then return false, "no action " .. tostring(name) end
    if not def.settle then return true end
    if not h or not world.info(h) then return false, "no such object" end
    local o = {}
    for k, v in pairs(def.options or {}) do o[k] = v end
    for k, v in pairs(opts or {}) do o[k] = v end
    for id, s in pairs(runs) do
        if s.h == h then
            runs[id] = nil
            local d = DEFS[s.name]
            if d.stop then pcall(d.stop, s, "ended") end
        end
    end
    local s = newObject(h)
    if not s then return false, "no such object" end
    s.name, s.o = name, o
    def.settle(s, o)
    say(string.format("%s settled on %08X (skip)", name, h))
    return true
end

function M.stop(id)
    local s = runs[id]
    if not s then return false end
    runs[id] = nil
    local def = DEFS[s.name]
    if def.stop then def.stop(s, "stopped") end
    return true
end

function M.stop_all() for id in pairs(runs) do M.stop(id) end end

-- the runs going now: { {id, name, handle, age}, ... }; with a handle: only that object's
function M.running(h)
    local out = {}
    for id, s in pairs(runs) do
        if not h or s.h == h then out[#out + 1] = { id = id, name = s.name, handle = s.h, age = s.age } end
    end
    return out
end

-- every action: { {name, label, options = {defaults}, point, target, world}, ... } (target: it takes a second object,
-- opts.target; world: the whole level, no object; cutscene.set_actions takes this list as it is)
function M.list()
    local out = {}
    for name, d in pairs(DEFS) do
        local o = {}
        for k, v in pairs(d.options or {}) do o[k] = v end
        out[#out + 1] = { name = name, label = d.label, options = o, point = d.point or d.world or false, target = d.target or false, world = d.world or false }
    end
    table.sort(out, function(a, b) return a.name < b.name end)
    return out
end

events.on("update", function(dt)
    if not dt or dt <= 0 then return end   -- (paused: everything waits)
    dt = math.min(dt, 0.1)
    for id, s in pairs(runs) do
        s.age = s.age + dt
        -- the editor put it back (its cutscene ended or played again): a jump no flight makes in a frame. The run
        -- ends and gives the ship and its parts back as they were
        local i = s.h and not s.removedAt and not DEFS[s.name].moves and world.info(s.h)   -- (moves: it moves it itself)
        local reset = false
        if i then
            local c = { i.x, i.y, i.z }
            reset = s.last ~= nil and (c[1] - s.last[1]) ^ 2 + (c[2] - s.last[2]) ^ 2 + (c[3] - s.last[3]) ^ 2 > math.max(150, 3000 * dt) ^ 2
            s.last = c
        end
        if reset then
            runs[id] = nil
            say(s.name .. " #" .. id .. ": its object was put back, run ended")
            local def = DEFS[s.name]
            if def.stop then pcall(def.stop, s, "reset") end
        else
            local ok, more = pcall(DEFS[s.name].step, s, s.o, dt)
            if not ok then say(s.name .. " #" .. id .. " failed: " .. tostring(more)) end
            if not ok or not more then
                runs[id] = nil
                local def = DEFS[s.name]
                if def.stop then pcall(def.stop, s, "ended") end
            end
        end
    end
end)

events.on("mission_end", function()
    for _, s in pairs(runs) do stopFires(s, 0.3) end
    runs = {}
end)

return M
