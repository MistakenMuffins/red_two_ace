-- THEN cards on placed units (2026-12-24, core.unit_when) in a play: what a unit does once a THEN's moment is there. unit_when.lua
-- has the cards and the clock, battle_events.lua says when. One after the other, each lasts until another changes it:
--   stop / go      it stands still on its path / rides on at the speed it had. A train too
--   hold / fire    its guns, its parts' and its hard points' are silent / fire again
--   a target       (a line) it attacks that unit, once it is there; `player`: the player. A flight group leaves its path for it, and goes
--                  back when the target is gone. Other units pick their next target themselves, as the game has it
--   leave          a unit with a path rides to its end, anything else that flies goes straight away from the player, up; there it is taken
--                  away: "left" (unit_watch.lua), neither destroyed nor lost
--   heal           it, its parts and hard points, a flight group's fighters: what still stands gets its health back, up to a share
-- A unit made again by a cutscene gets its orders again. STOP makes every unit again as placed (the engine).
--
--   local orders = require("unit_orders")
--   orders.reset()               a play begins or ends
--   orders.give(c, n)            card c (unit_when.lua's: id, path, ids = it and its hard points) gets THEN n's orders
--   orders.bodiesOf(c, part)     the objects it is made of, handles: itself or its fighters, its parts, its hard points; part: only those parts of it
--   orders.look(c, dt)           ten times a second, not in cutscenes
--   orders.hold(c)               each frame: does it stand still?
--   orders.rideOf(id)            its path.followers() entry, nil: none

local waves = require("core.waves")
local Seq = require("core.sequences")
local fly = require("battle_groups")
local watch = require("unit_watch")
local defaultAi = require("default_ai")
local train = require("train")
local destroy = require("core.destroy")

local FLOCK = 0x87
local AWAY = 6000        -- one that flies off is taken away this far from the player ...
local LONGEST = 60       -- ... or after so many seconds
local CLIMB = 0.25       -- how steeply it climbs
local SPEED = 150        -- world units a second for one with no speed of its own

local M = {}
local quiet = {}         -- handle -> { gun number = its ammo }: silent now
local ways = {}          -- the hidden paths made here

local function logf(...) log("unit cards: " .. string.format(...)) end
local function whole(v) return math.tointeger(tonumber(v)) end

local function unitOf(id)
    for _, s in ipairs(world.spawned()) do if whole(s.id) == id then return s end end
end
local function rideOfHandle(h)
    for _, f in ipairs(path.followers()) do if whole(f.target) == whole(h) then return f end end
end
function M.rideOf(id)
    local s = unitOf(id)
    return s and rideOfHandle(s.handle)
end

-- ---- guns -----------------------------------------------------------------------------------------------------------
-- (without ammo the guns don't start, so there is no sound either)
local function silence(h)
    if quiet[h] then return end
    quiet[h] = {}
    for _, g in ipairs(weapon.get_gun_stats(h) or {}) do quiet[h][whole(g.index)] = whole(g.ammo) or -1 end
    world.set_weapons_on(h, false)
    if next(quiet[h]) then weapon.set_gun_stats(h, nil, { ammo = 0 }) end
end
local function unsilence(h)
    if not quiet[h] then return end
    world.set_weapons_on(h, true)
    for i, ammo in pairs(quiet[h]) do weapon.set_gun_stats(h, i, { ammo = ammo }) end
    quiet[h] = nil
end
-- the objects its guns are on: itself, its parts, its hard points
local function gunsOf(c)
    local out = {}
    for _, s in ipairs(world.spawned()) do
        local id, isIts = whole(s.id), false
        for _, k in ipairs(c.ids) do isIts = isIts or k == id end
        if isIts then
            local h = whole(s.handle)
            out[#out + 1] = h
            for _, p in ipairs(s.class ~= FLOCK and world.parts(h) or {}) do
                if not p.gone and p.handle then out[#out + 1] = whole(p.handle) end
            end
        end
    end
    return out
end

function M.bodiesOf(c, part)
    local s = unitOf(c.id)
    if part then return s and destroy.parts_of(s.handle, part) or {} end
    local out = {}
    for _, h in ipairs(gunsOf(c)) do
        local f = s and h == whole(s.handle) and s.class == FLOCK and world.flock(h, { quiet = true })
        for _, m in ipairs(f and f.members or {}) do
            local i = world.info(m.object)
            if i then out[#out + 1] = whole(i.handle) end
        end
        if not f then out[#out + 1] = h end
    end
    return out
end
local function heal(c, share)
    for _, h in ipairs(M.bodiesOf(c)) do
        local hp, full = world.get_health(h), world.get_max_health(h)
        local to = full and math.floor(full * share / 100)
        if hp and hp > 0 and to and hp < to then world.set_health(h, to) end
    end
end

-- ---- attack ---------------------------------------------------------------------------------------------------------
local function attack(c, s, foe)
    if s.class == FLOCK then
        defaultAi.release(s.handle)
        path.stop(s.handle)  -- (its path would keep placing it)
        ai.attack(s.handle, foe)
    else
        for _, h in ipairs(gunsOf(c)) do if weapon.get_gun_stats(h) then ai.attack(h, foe) end end
    end
end
-- a flight group whose target is gone: back onto its path, or round where it is
local function comeBack(s)
    ai.clear_attack(s.handle)
    local f = world.flock(s.handle, { quiet = true })
    local name = s.follow_path
    if f and name and name ~= "" and #(path.points(name) or {}) > 1 then
        local speed = tonumber(s.follow_speed) or 0
        path.follow(s.handle, name, { start = fly.along(name, f), loop = path.closed(name) and true or false, speed = speed > 0 and speed or f.speed and f.speed > 0 and f.speed or SPEED })
    else
        defaultAi.circle(s.handle)
    end
end

-- ---- leave ----------------------------------------------------------------------------------------------------------
local function gone(c)
    watch.leave(c.id)
    for _, id in ipairs(c.ids) do
        Seq.held[id] = (Seq.held[id] or 0) + 1  -- (no later sequence brings it back)
        world.stash(id)
    end
    c.now, c.left = nil, true
    logf("#%d has left", c.id)
end
local function flyOff(c, s)
    local now, flock = c.now, s.class == FLOCK
    local at = flock and world.flock(s.handle, { quiet = true }) or world.info(s.handle)
    if not at then return end
    if flock then ai.clear_attack(s.handle) end
    defaultAi.release(s.handle)
    path.stop(s.handle)
    local from = at.members and at.members[1] or at
    local p = player.exists() and player.position() or nil
    local dx, dz = 0, 0
    if p then dx, dz = from.x - p.x, from.z - p.z end
    local l = math.sqrt(dx * dx + dz * dz)
    if l < 1 then
        local yaw = math.rad(world.facing(s.handle) or 0)
        dx, dz, l = math.sin(yaw), math.cos(yaw), 1
    end
    local speed = math.max(SPEED, at.speed or 0)
    local far = math.max(AWAY * 2, speed * LONGEST)
    local name, pts = "unit_leaves_" .. c.id, {}
    for k = 0, 4 do pts[#pts + 1] = fly.overGround({ x = from.x + dx / l * far * k / 4, y = from.y + CLIMB * far * k / 4, z = from.z + dz / l * far * k / 4 }) end
    path.delete(name)
    if path.new(name, pts) then
        path.group(name, "ai")
        path.show(name, false)
        ways[name] = true
        path.follow(s.handle, name, { speed = speed, loop = false })
    end
    now.t = 0
end
local function leaving(c, s, dt)
    local now = c.now
    if now.rides then
        local f = rideOfHandle(s.handle)
        if not f or f.distance >= (path.length(f.path) or math.huge) - 1 and not (path.next and path.next(f.path)) then gone(c) end
        return
    end
    now.t = now.t + dt
    local at = fly.placeOf(s.handle)
    local p = player.exists() and player.position() or nil
    local far = at and p and math.sqrt((at.x - p.x) ^ 2 + (at.y - p.y) ^ 2 + (at.z - p.z) ^ 2)
    if at and (now.t >= LONGEST or far and far >= AWAY) then gone(c) end
end

-- ---- the orders -----------------------------------------------------------------------------------------------------
local function setRide(c, on)
    local f = M.rideOf(c.id)
    if f and on and c.speed then path.set_speed(f.target, c.speed) end
end
-- c.now on the unit as it is made now
local function apply(c, s)
    local now = c.now
    now.handle, now.given = whole(s.handle), nil
    if now.silent then for _, h in ipairs(gunsOf(c)) do silence(h) end end
    if now.leaves then
        now.rides = s.class ~= FLOCK and (s.follow_path or "") ~= ""
        if not now.rides then flyOff(c, s) end
    end
end
function M.give(c, n)
    if c.left then return end
    if c.path then
        if n.does == "stop" then train.stop(c.path) elseif n.does == "go" then train.go(c.path) end
        return logf("the train on %s: %s", c.path, tostring(n.does))
    end
    if n.does == "heal" and watch.state(c.id) ~= "down" then heal(c, n.share or 100) end
    if n.does == "heal" and not n.order then return logf("#%d: healed up to %d%%", c.id, n.share or 100) end
    c.now = c.now or {}
    local now, does = c.now, n.does
    if does == "stop" then now.stands = true
    elseif (does == "go" or does == "leave") and now.stands then
        now.stands = false
        setRide(c, true)
    end
    if does == "hold" then now.silent = true
    elseif does == "fire" then
        now.silent = false
        for _, h in ipairs(gunsOf(c)) do unsilence(h) end
    end
    if n.order == "target" or does == "player" then now.foe, now.given = does == "player" and "player" or n.tid, nil end
    if does == "leave" then now.leaves, now.foe = true, nil end
    now.handle = nil
    logf("#%d: %s%s", c.id, does or "", n.order == "target" and " attacks #" .. n.tid or "")
end
function M.hold(c)
    if not (c.now and c.now.stands) then return end
    local f = M.rideOf(c.id)
    if f and f.speed ~= 0 then
        c.speed = f.speed
        path.set_speed(f.target, 0)
    end
end
function M.look(c, dt)
    local now = c.now
    local s = now and unitOf(c.id)
    if not s or watch.state(c.id) == "down" then return end
    if now.handle ~= whole(s.handle) then apply(c, s) end
    if now.leaves then return leaving(c, s, dt) end
    if not now.foe then return end
    local foe = now.foe
    if foe ~= "player" then
        local t = unitOf(foe)
        foe = t and watch.state(now.foe) == "up" and fly.isUp(whole(t.handle)) and whole(t.handle) or nil
    elseif not player.exists() then foe = nil end
    if foe and foe ~= now.given then
        attack(c, s, foe)
        now.given = foe
    elseif not foe and now.given and now.foe ~= "player" then
        if s.class == FLOCK then comeBack(s) end
        logf("#%d: its target is gone", c.id)
        now.foe, now.given = nil, nil
    end
end
-- (the player's craft is made again: an order after the old one is given again)
function M.respawned(c) if c.now and c.now.foe == "player" then c.now.given = nil end end

function M.reset()
    for h in pairs(quiet) do if world.info(h) then unsilence(h) end end
    for name in pairs(ways) do path.delete(name) end
    quiet, ways = {}, {}
end

return M
