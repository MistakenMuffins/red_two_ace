-- Ambient flybys (2026-12-17, the level editor's AMBIENT FLYBYS zone, group SPAWNER): while the player is in a zone,
-- flight groups keep appearing near them in formation, make a pass by them (a few random bursts of fire), then climb
-- or peel away and are removed once the camera can't see them. A battle going on around the player.
-- SIDE "enemy": the other side's craft (TIEs for a Rebel player, Rebel craft for an Imperial one: player.get_team);
-- "allied": the player's own side's.
--
--   local flyby = require("core.flyby")     (any mod; one copy per mod)
--   flyby.start(name, { zone, side, kind, group, every, max_groups, fire })   makes or changes one; runs at once
--   flyby.stop(name [, remove_ships])        no new groups (remove_ships: the ones up go now)
--   flyby.info(name) -> { name, active, inside, groups, made, ... } or nil;  flyby.clear(): all go, with their ships
--   flyby.decode(text) / flyby.encode(t)     the level editor zone's settings in its target text:
--                                            "side=enemy,kind=0,group=3,every=8,max=2,fire=1"
--   flyby.remove(name)                       it goes, with its ships
--   flyby.silence(h [, bursts])              a group's own AI doesn't shoot (given again and again: its fighters come in over
--                                            some frames; bursts: flyby.bursts still can)
--   flyby.unsilence(h)                       it shoots again
--   flyby.bursts(h, g)                       now and then a short burst straight ahead, as a passing group's: call it every
--                                            flyby.TICK seconds; g: a table of the caller's for that group (g.silenced:
--                                            flyby.silence was given)
--   flyby.KINDS                              { { kind, label }, ... } (0 MIXED, 1 FIGHTER, 2 INTERCEPTOR, 3 BOMBER)
--
-- Settings: zone (a trigger zone's name: groups come only while the player is inside it; nil: everywhere), side,
-- kind (0 mixed: one of the side's three per group), group (fighters, 1-12), every (s between groups), max_groups (up at
-- once), fire (random bursts while passing). The level editor's FLY BY battle cards (scripts\wave.lua) run here too, with:
-- zone as a box { x, y, z, sx, sy, sz }, craft (a class, instead of kind), team ("rebel" / "imperial", instead of side), total
-- (groups in all, nil: endless), silent (no shot at all without fire), around = "camera" (it passes that, not the player).
-- A group: world.spawn class 0x87 (the game's flight group), its leader flown by ai.control / ai.steer_to (the fighters follow in formation), weapon.auto for the bursts.

local M = {}

local TICK = 0.2
local TAG = "flyby"            -- the object script entry its groups carry (default_ai leaves them alone; Ctrl+R finds them)
local AHEAD = { 450, 950 }     -- the pass point: this far ahead of the player ...
local ACROSS = { 150, 450 }    -- ... this far to one side ...
local UP = { -60, 220 }        -- ... and this far up / down
local HEAD_ON_FROM = 3200      -- a head-on pass starts this far from the pass point (ahead of the player)
local OVERTAKE_FROM = 1700     -- an overtaking pass starts this far behind it
local PASSED = 350             -- this close to the pass point (or past it): it leaves
local LEAVE = 3000             -- it flies this far on past the pass point ...
local CLIMB = { 700, 1600 }    -- ... climbing this much (or peeling off to the side as far)
local SEEN = 7000              -- further than this from the camera: out of sight
local HALF_VIEW = 70           -- degrees off the camera's heading still in sight (generous: any fov, any aspect)
local NEAR = 1200              -- never removed nearer than this to the player
local MAX_AGE = 45             -- seconds: then removed as soon as it is out of sight, whatever it is doing

M.KINDS = { { 0, lang.get("CORE_FLYBY_MIXED") }, { 1, lang.get("CORE_FLYBY_FIGHTER") }, { 2, lang.get("CORE_FLYBY_INTERCEPTOR") },
            { 3, lang.get("CORE_FLYBY_BOMBER") } }
local CRAFT = {  -- [team][kind] = class
    rebel = { 0x6E, 0x6C, 0x6F },     -- X-wing, A-wing, Y-wing
    imperial = { 0x23, 0x25, 0x26 },  -- TIE fighter, TIE interceptor, TIE bomber
}
M.ZONE_DEFAULTS = { side = "enemy", kind = 0, group = 3, every = 8, max_groups = 2, fire = true }

local runs, order = {}, {}
local clock, wait = 0, 0
local function rand(a, b) return a + math.random() * (b - a) end
local function logf(fmt, ...) log("flyby: " .. string.format(fmt, ...)) end
local function copy(t)
    local o = {}
    for k, v in pairs(t) do o[k] = v end
    return o
end

local function apply(fb, t)
    for k, v in pairs(t or {}) do if k ~= "name" then fb[k] = v end end
    fb.side = fb.side == "allied" and "allied" or "enemy"
    fb.kind = math.max(0, math.min(3, math.floor(tonumber(fb.kind) or 0)))
    fb.group = math.max(1, math.min(12, math.floor(tonumber(fb.group) or 3)))
    fb.every = math.max(1, tonumber(fb.every) or 8)
    fb.max_groups = math.max(1, math.min(4, math.floor(tonumber(fb.max_groups) or 2)))
    fb.fire = fb.fire ~= false
end

-- the class a new group flies: the side's craft of its kind (0: any of the three)
local function craftOf(fb)
    if fb.craft then return fb.craft end
    local mine = player.get_team and player.get_team() == "imperial" and "imperial" or "rebel"
    local team = fb.team or fb.side == "allied" and mine or (mine == "imperial" and "rebel" or "imperial")
    local list = CRAFT[team]
    return list[fb.kind > 0 and fb.kind or math.random(#list)]
end

local function inZone(fb, p)
    if not fb.zone or fb.zone == "" then return true end
    local z = type(fb.zone) == "table" and fb.zone or trigger.get(fb.zone)
    if not z then return false end
    return math.abs(p.x - z.x) <= z.sx / 2 and math.abs(p.y - z.y) <= z.sy / 2 and math.abs(p.z - z.z) <= z.sz / 2
end

-- in the camera's sight: not too far, and within HALF_VIEW degrees of its heading (heading only: any pitch)
local function seen(c, m)
    local dx, dy, dz = m.x - c.x, m.y - c.y, m.z - c.z
    local d = math.sqrt(dx * dx + dy * dy + dz * dz)
    if d > SEEN then return false end
    local h = math.sqrt(dx * dx + dz * dz)
    if h < 1 then return true end
    local yaw = math.rad(c.yaw or 0)
    return (dx * math.sin(yaw) + dz * math.cos(yaw)) / h > math.cos(math.rad(HALF_VIEW))
end

local function removeGroup(fb, h, why)
    local g = fb.groups[h]
    fb.groups[h] = nil
    if g and g.firing and weapon and weapon.auto then weapon.auto(h, false) end
    if ai and ai.release then pcall(ai.release, h) end
    world.despawn(h)
    logf("%s: group %x %s", fb.name, h, why)
end

local function spawnGroup(fb, p)
    local yaw = math.rad(p.yaw or 0)  -- (yaw 0 = +z: forward (sin, cos), right (cos, -sin))
    local fx, fz, rx, rz = math.sin(yaw), math.cos(yaw), math.cos(yaw), -math.sin(yaw)
    local side = math.random() < 0.5 and -1 or 1
    local ahead, across = rand(AHEAD[1], AHEAD[2]), side * rand(ACROSS[1], ACROSS[2])
    local pass = { x = p.x + fx * ahead + rx * across, y = p.y + rand(UP[1], UP[2]), z = p.z + fz * ahead + rz * across }
    local speedNow = fb.around ~= "camera" and player.get_speed and player.get_speed() or 0
    local a, from, speed
    if math.random() < 0.5 then  -- head on: from ahead, across the player's path at an angle
        a = yaw + math.pi - side * math.rad(rand(20, 55))
        from, speed = HEAD_ON_FROM, 260
    else                         -- overtaking: from behind, a little across
        a = yaw + side * math.rad(rand(5, 30))
        from, speed = OVERTAKE_FROM, math.max(260, speedNow + 170)
    end
    local dir = { x = math.sin(a), z = math.cos(a) }
    local x, z = pass.x - dir.x * from, pass.z - dir.z * from
    local y = pass.y + rand(-80, 120)
    local serial = fb.serial
    fb.pending = fb.pending + 1
    fb.made = fb.made + 1
    local ok, why = world.spawn {
        class = 0x87, x = x, y = y, z = z, yaw = math.deg(a), act = true,
        flock = { craft = craftOf(fb), count = fb.group, formation = math.random(0, 1) == 0 and 0 or 7, spacing = 45, speed = speed },
        done = function(h, w)
            if runs[fb.name] ~= fb or fb.serial ~= serial then
                if h then world.despawn(h) end
                return
            end
            fb.pending = math.max(0, fb.pending - 1)
            if not h then
                if fb.total then fb.made = fb.made - 1 end
                return logf("%s: no group (%s)", fb.name, tostring(w))
            end
            if world.set_scripts then world.set_scripts(h, { { name = TAG, flyby = fb.name } }) end
            fb.groups[h] = { phase = "in", pass = pass, dir = dir, side = side, born = clock, speed = speed,
                             firing = false, fire_until = 0 }
            if ai and ai.control then
                ai.control(h, { speed = speed })
                ai.steer_to(h, pass.x, pass.y, pass.z, speed)
            end
        end,
    }
    if not ok then
        fb.pending, fb.made = fb.pending - 1, fb.made - 1
        logf("%s: can't spawn (%s)", fb.name, tostring(why))
    end
end

function M.silence(h, bursts_)  -- (with no ammo the guns don't start: no sound)
    world.set_weapons_on(h, false)
    weapon.set_gun_stats(h, nil, { ammo = bursts_ and -1 or 0 })
end
function M.unsilence(h)
    world.set_weapons_on(h, true)
    weapon.set_gun_stats(h, nil, { ammo = -1 })
end
function M.bursts(h, g)
    if g.firing and clock >= g.fire_until then
        weapon.auto(h, false)
        g.firing = false
        if g.silenced then M.silence(h) end
    elseif not g.firing and math.random() < 0.15 then
        if g.silenced then M.silence(h, true) end  -- (no ammo, no shot)
        weapon.auto(h, true, rand(3, 6))
        g.firing, g.fire_until = true, clock + rand(0.4, 1.0)
    end
end

-- how many of its fighters were shot down since the last look
local function count(fb, g, alive)
    if g.alive and alive < g.alive then fb.killed = fb.killed + g.alive - alive end
    g.alive = alive
end

-- one look at a group: passing (steered at the pass point, random bursts), leaving (climbing or peeling away), gone
-- once out of sight
local function stepGroup(fb, h, g, p, c)
    local f = world.flock(h, { quiet = true })
    count(fb, g, f and f.alive or 0)
    if fb.silent and not fb.fire and f then M.silence(h) end
    if not f or (f.alive or 0) == 0 and clock - g.born > 2 then return removeGroup(fb, h, "shot down") end
    if g.phase == "in" then
        local dx, dz = g.pass.x - f.x, g.pass.z - f.z
        if dx * dx + dz * dz < PASSED * PASSED or dx * g.dir.x + dz * g.dir.z < 0 then
            g.phase = "out"
            local climb = math.random() < 0.6
            local up = climb and rand(CLIMB[1], CLIMB[2]) or rand(0, 300)
            local off = climb and 0 or g.side * rand(CLIMB[1], CLIMB[2])
            local ox, oz = g.pass.x + g.dir.x * LEAVE + g.dir.z * off, g.pass.z + g.dir.z * LEAVE - g.dir.x * off
            if ai and ai.steer_to then ai.steer_to(h, ox, g.pass.y + up, oz, g.speed + 60) end
            if g.firing then weapon.auto(h, false) g.firing = false end
        elseif fb.fire and weapon and weapon.auto then
            M.bursts(h, g)
        end
    end
    -- out of sight (every fighter) and not near the player: gone
    local visible, near = false, false
    for _, m in ipairs(f.members or {}) do
        if c and seen(c, m) then visible = true end
        local dx, dy, dz = m.x - p.x, m.y - p.y, m.z - p.z
        if dx * dx + dy * dy + dz * dz < NEAR * NEAR then near = true end
    end
    if not visible and not near and (g.phase == "out" or clock - g.born > MAX_AGE) then removeGroup(fb, h, "flew off") end
end

events.on("update", function(dt)
    clock = clock + (dt or 0)
    wait = wait - (dt or 0)
    if wait > 0 or next(runs) == nil then return end
    wait = TICK
    local craft = player.exists() and player.position() or nil
    local c = camera.get and camera.get() or nil
    for _, name in ipairs(order) do
        local fb = runs[name]
        local p = craft
        if fb and fb.around == "camera" then p = c end
        if fb and p then
            for h, g in pairs(fb.groups) do stepGroup(fb, h, g, p, c) end
            fb.inside = fb.active and inZone(fb, p)
            local n = fb.pending
            for _ in pairs(fb.groups) do n = n + 1 end
            if fb.inside and clock >= fb.next_at and n < fb.max_groups and (not fb.total or fb.made < fb.total) then
                fb.next_at = clock + fb.every * rand(0.75, 1.25)
                spawnGroup(fb, p)
            end
        end
    end
end)

local function removeShips(fb)
    for h in pairs(copy(fb.groups)) do removeGroup(fb, h, "removed") end
    fb.serial = fb.serial + 1
    fb.pending = 0
end

local function reset()
    if next(runs) ~= nil then logf("mission over: %d flyby zone(s) gone", #order) end
    runs, order = {}, {}
end
events.on("mission_end", reset)
events.on("level_end", reset)
events.on("level_stop", reset)
pcall(events.on, "mission_preview", function(what) if what == "stop" then M.clear() end end)  -- (the editor's PLAY)

-- Ctrl+R: this mod's flyby ships from before the reload go
if world.spawned and mod and mod.name then
    for _, s in ipairs(world.spawned()) do
        if s.mod == mod.name and type(s.scripts) == "table" then
            for _, e in ipairs(s.scripts) do
                if e.name == TAG then world.despawn(s.handle) break end
            end
        end
    end
end

-- ---- the API ----
function M.start(name, t)
    name = tostring(name)
    local fb = runs[name]
    if not fb then
        fb = copy(M.ZONE_DEFAULTS)
        fb.name, fb.groups, fb.pending, fb.made, fb.killed, fb.serial, fb.next_at = name, {}, 0, 0, 0, 1, 0
        runs[name] = fb
        order[#order + 1] = name
        logf("%s: made", name)
    end
    apply(fb, t)
    fb.active = true
    return name
end

function M.stop(name, remove_ships)
    local fb = runs[name]
    if not fb then return false, "no flyby " .. tostring(name) end
    fb.active = false
    if remove_ships then removeShips(fb) end
    return true
end

function M.remove(name)
    local fb = runs[name]
    if not fb then return end
    removeShips(fb)
    runs[name] = nil
    for i, n in ipairs(order) do if n == name then table.remove(order, i) break end end
end

function M.info(name)
    local fb = runs[name]
    if not fb then return nil end
    local groups = 0
    for _ in pairs(fb.groups) do groups = groups + 1 end
    return { name = fb.name, active = fb.active, inside = fb.inside, groups = groups, pending = fb.pending, made = fb.made, killed = fb.killed, total = fb.total,
             side = fb.side, kind = fb.kind, group = fb.group, every = fb.every, max_groups = fb.max_groups, fire = fb.fire,
             zone = fb.zone }
end

function M.clear()
    for _, fb in pairs(runs) do removeShips(fb) end
    runs, order = {}, {}
end

function M.decode(text)
    local t = copy(M.ZONE_DEFAULTS)
    text = tostring(text or "")
    local side = text:match("side=(%a+)")
    if side then t.side = side == "allied" and "allied" or "enemy" end
    for k, key in pairs({ kind = "kind", group = "group", every = "every", max = "max_groups" }) do
        local v = tonumber(text:match(k .. "=([%d%.]+)"))
        if v then t[key] = v end
    end
    t.group = math.min(6, t.group)  -- (a zone's slider)
    local fire = text:match("fire=(%d)")
    if fire then t.fire = fire ~= "0" end
    return t
end

function M.encode(t)
    t = t or {}
    local function n(v) return tostring(math.tointeger(v) or v) end
    return string.format("side=%s,kind=%s,group=%s,every=%s,max=%s,fire=%d", t.side == "allied" and "allied" or "enemy",
        n(t.kind or 0), n(t.group or 3), n(t.every or 8), n(t.max_groups or 2), t.fire == false and 0 or 1)
end

M.TAG, M.TICK = TAG, TICK
M.seen = seen  -- (seen(camera.get(), point): could the player see it there?)
return M
