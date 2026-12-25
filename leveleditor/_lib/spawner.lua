-- Endless enemy spawners (thread "RS TIE spawns", 2026-12-09: "certain trigger zones can cause ties to spawn and
-- come after you, no matter what. They pop in/out as needed"). How Rebel Strike does it, and why it is built like this:
-- API\research\rebel-strike-spawns\RS-TIE-SPAWNS.md (Fondor's cloaking device mission: a group of 3 every 2 s while
-- fewer than 4 are up, each ordered at the player the moment it exists and removed past 6000; Raid on Bakura: a capped
-- number of groups hunting, the next one sent as one dies, some switched onto a transport).
--
--   local spawner = require("core.spawner")      (any mod, and the level editor's scripts; one copy per mod)
--   spawner.create{ ... }  -> name, or nil and why      a spawner (settings below); it runs at once unless active = false
--   spawner.start(name) / spawner.stop(name [, remove_ships])   on / off (off: no new groups; remove_ships: the ones up go)
--   spawner.remove(name [, remove_ships])               it goes (its ships stay unless remove_ships)
--   spawner.set(name, { ...settings })                  changes settings while it runs
--   spawner.info(name)  -> { name, active, inside, groups, alive, made, killed, culled, next_in, ... } or nil
--   spawner.list()      -> { info, ... }
--   spawner.clear()     every spawner of this mod goes, with its ships
--
-- Settings (spawner.create / spawner.set), defaults = Fondor's chasers:
--   name        unique in this mod (default spawner_1, spawner_2, ...)
--   craft       member class (default 0x23 TIE fighter; flight group crafts: 0x23, 0x25, 0x26, 0x27, 0x6C..0x71 ...)
--   group       fighters per group (1-12, default 3); formation (0 V .. 7 wedge, default 0), spacing (default 40)
--   every       seconds between groups (default 2)
--   max_groups  groups up at once (default 4); max_alive: fighters up at once (default none)
--   total       groups it makes in all (default nil: endless)
--   zone        a trigger zone's name (trigger.*): it only spawns while the player is inside (nil: everywhere)
--   place       "around_player" (default: `distance` away, behind or beside the player where it can't be seen pop in,
--               `height` up / down) or "point" (at `at` = { x, y, z }, + up to `scatter` round it)
--   distance    around_player: how far (default 3000); height: { low, high } off the player's (default { -150, 400 })
--   angle       around_player: the arc it may appear in, degrees off the player's nose (default { 110, 250 }: behind)
--   target      "player" (default) or a handle: what the groups go after (the game's own attack order, ai.attack);
--               "none": no order (the game's AI flies them; a mod moves them, e.g. the level editor's WAVE GO TO)
--   target_classes  instead of a handle: a list of classes ({ 0x67 }: rebel transports); each new group's target is the
--               nearest live object of one of them that world.spawn made (none left: the player)
--   then_classes  with a handle: when it is gone, the nearest live object of one of these classes to where it was (and so
--               on; none left: the player)
--   target_groups  with a handle or target_classes: how many groups go for it at once (default 2, Bakura); the rest go
--               for the player, and when the target is gone they go for the next one (none: the player)
--   despawn     a group whose fighters are all further than this from the player is removed (default 6000; 0 never)
--   speed       cruise speed (0: the craft's own)
--   path        a spline path's name (2 points or more): each group appears at its first point and rides it before it
--               gets its order (a LOOP path: it circles there for good). ride_speed: how fast (0: RIDE_SPEED)
--   delay       seconds before the first group
--   on_arrive(handle, sp)  a group has its order: at once, or with a path when it has ridden it
--   on_spawn(handle, sp)  on_kill(sp, n)  on_empty(sp)   callbacks: a group made; n fighters shot down; total reached
--                                                          and the last group gone
-- A group is a flight group (world.spawn class 0x87: the game's invisible leader + its fighters); the game's own AI
-- flies and fights with them. Everything ends with the mission (and on Ctrl+R: this mod's spawned ships go).

local M = {}

local TICK = 0.25          -- seconds between looks (Bakura's director pings every 0.25 s)
local FOLLOW_STEP = 0.5    -- without ai.attack (an engine before it): the group's leader is put on the target this often
local RIDE_SPEED = 165     -- a path's riders: their cruise speed, and how fast they ride it unless ride_speed says
local TAG = "spawner"      -- the object script entry each spawned group carries (world.set_scripts), so default_ai
                           -- leaves it alone and a reload can find this mod's ships

local DEFAULTS = {
    craft = 0x23, group = 3, formation = 0, spacing = 40, every = 2, max_groups = 4, max_alive = nil, total = nil,
    zone = nil, place = "around_player", at = nil, scatter = 0, distance = 3000, height = { -150, 400 },
    angle = { 110, 250 }, target = "player", target_groups = 2, despawn = 6000, speed = 0,
}

local spawners = {}        -- name -> sp
local order = {}           -- names in the order made
local nextId = 1
local wait, followWait = 0, 0
local insideZone = {}      -- zone name -> true while the player is in it

local clock = 0           -- game seconds (the update event's dt: it stops while the game is paused)
local function now() return clock end
local function rand(a, b) return a + math.random() * (b - a) end
local function logf(fmt, ...) log("spawner: " .. string.format(fmt, ...)) end

local function copy(t)
    if type(t) ~= "table" then return t end
    local o = {}
    for k, v in pairs(t) do o[k] = copy(v) end
    return o
end

local function apply(sp, t)
    for k, v in pairs(t) do
        if k ~= "name" then sp[k] = copy(v) end
    end
    sp.group = math.max(1, math.min(12, math.floor(tonumber(sp.group) or 3)))
    sp.every = math.max(0.1, tonumber(sp.every) or 2)
    sp.max_groups = math.max(1, math.floor(tonumber(sp.max_groups) or 4))
    sp.despawn = math.max(0, tonumber(sp.despawn) or 0)
end

-- ---- the player and the zone ----
local function playerPos()
    if not player.exists() then return nil end
    return player.position()
end

-- a cutscene played with no craft in the world (the level editor's PLAY THIS / PLAY ALL): the camera stands in for the
-- player, for the spawners that make their groups at a spot of their own
local function cameraPos()
    local preview = cutscene and cutscene.is_preview and cutscene.is_preview()  -- (the mission graph in the editor's PLAY)
    return cutscene and (preview or cutscene.playing and cutscene.playing()) and camera.get() or nil
end

-- the path sp's groups ride, or nil (none, deleted, a single point)
local function ridePath(sp)
    return sp.path and #(path.points(sp.path) or {}) >= 2 and sp.path or nil
end

local function inZone(sp, p)
    if not sp.zone or sp.zone == "" then return true end
    if insideZone[sp.zone] then return true end
    local z = trigger.get(sp.zone)  -- (a zone made while the player was already in it: no "enter" came)
    if not z then return false end
    return math.abs(p.x - z.x) <= z.sx / 2 and math.abs(p.y - z.y) <= z.sy / 2 and math.abs(p.z - z.z) <= z.sz / 2
end

events.on("trigger", function(name, what, who)
    if who ~= nil then return end
    insideZone[name] = (what == "enter") or nil
end)

-- ---- where a group appears ----
local function spawnPoint(sp, p)
    local ride = ridePath(sp)
    if ride then
        local at = path.at(ride, 0)
        return at.x, at.y, at.z, at.yaw
    end
    if sp.place == "point" and type(sp.at) == "table" then
        local a, r = rand(0, 2 * math.pi), rand(0, tonumber(sp.scatter) or 0)
        local x, y, z = sp.at.x or sp.at[1], sp.at.y or sp.at[2], sp.at.z or sp.at[3]
        return x + math.cos(a) * r, y, z + math.sin(a) * r, math.deg(math.atan(p.x - x, p.z - z))
    end
    -- around the player: an angle off its nose (yaw 0 = +z: forward (sin, cos)), out of its view
    local lo, hi = sp.angle[1] or 110, sp.angle[2] or 250
    local yaw = math.rad((p.yaw or 0) + rand(lo, hi))
    local d = tonumber(sp.distance) or 3000
    local x, z = p.x + math.sin(yaw) * d, p.z + math.cos(yaw) * d
    local y = p.y + rand(sp.height[1] or -150, sp.height[2] or 400)
    local face = math.deg(math.atan(p.x - x, p.z - z))  -- (facing the player: it comes straight in)
    return x, y, z, face
end

-- ---- orders ----
local following = {}       -- group handle -> target spec ("player" / handle), only without ai.attack

local function targetAlive(t)
    if t == "none" then return true end
    if t == "player" then return player.exists() end
    return world.info(t) ~= nil
end

local function giveOrder(h, t)
    if t == "none" then return end
    if ai and ai.attack then
        local ok, why = ai.attack(h, t)
        if not ok then logf("%x: no attack order (%s)", h, tostring(why)) end
        return
    end
    following[h] = t  -- (an engine before ai.attack: its leader goes where the target is, its fighters fight there)
end

local function followStep(dt)
    followWait = followWait - dt
    if followWait > 0 or next(following) == nil then return end
    followWait = FOLLOW_STEP
    for h, t in pairs(following) do
        local x, y, z
        if t == "player" then
            local p = playerPos()
            if p then x, y, z = p.x, p.y, p.z end
        else
            local i = world.info(t)
            if i then x, y, z = i.x, i.y, i.z end
        end
        if x and not world.set_position(h, { x = x, y = y, z = z }) then following[h] = nil end
    end
end

-- the nearest live object of one of `classes` that world.spawn made (nil: none)
local function nearestOf(classes, p)
    local want = {}
    for _, c in ipairs(classes) do want[c] = true end
    local best, bestD
    for _, o in ipairs(world.spawned()) do
        if want[o.class] then
            local i = world.info(o.handle)
            if i then
                local d = (i.x - p.x) ^ 2 + (i.y - p.y) ^ 2 + (i.z - p.z) ^ 2
                if not bestD or d < bestD then best, bestD = math.tointeger(o.handle), d end
            end
        end
    end
    return best
end

-- a group's target now: the spawner's ship (its handle target, or the nearest of target_classes) while one lives and
-- fewer than target_groups groups go for ships; else the player
local function pickTarget(sp, p, was)
    if sp.target == "none" then return "none" end
    local t
    if type(sp.target_classes) == "table" and #sp.target_classes > 0 then
        t = p and nearestOf(sp.target_classes, p)
    elseif sp.target ~= nil and sp.target ~= "player" and targetAlive(sp.target) then
        t = sp.target
    elseif type(sp.then_classes) == "table" and type(sp.target) == "number" then
        t = nearestOf(sp.then_classes, was or sp.target_at or p)
    end
    if not t then return "player" end
    local n = 0
    for _, g in pairs(sp.groups) do
        if g.target ~= "player" then n = n + 1 end
    end
    return n < (tonumber(sp.target_groups) or 2) and t or "player"
end

-- ---- the way in: a group rides sp.path, then gets its order (given before, it leaves the path at once) ----
local function arrive(sp, h, g)
    if g.riding then
        g.riding = false
        world.set_speed_scale(h, 1)
        path.stop(h)  -- (off the path, or it would keep placing the group)
        logf("%s: group %x off its path", sp.name, h)
    end
    giveOrder(h, g.target)
    if sp.on_arrive then
        local ok, e = pcall(sp.on_arrive, h, M.info(sp.name))
        if not ok then logf("%s: on_arrive: %s", sp.name, tostring(e)) end
    end
end

local function ride(sp, h, g, name)
    g.riding = true
    local ok, why = path.follow(h, name, { speed = g.cruise, loop = false, done = function()
        if sp.groups[h] == g and g.riding then arrive(sp, h, g) end
    end })
    if ok then
        -- (faster than their cruise speed only as a whole: riding ahead of its fighters, the leader would lose them)
        local k = (tonumber(sp.ride_speed) or 0) > 0 and sp.ride_speed / g.cruise or 1
        world.set_speed_scale(h, math.max(0.1, math.min(10, k)))
    else
        logf("%s: group %x can't ride %s (%s)", sp.name, h, name, tostring(why))
        g.riding = false
    end
    return ok
end

local function onPath(h)
    for _, r in ipairs(path.followers()) do
        if r.target == h then return true end
    end
    return false
end

-- ---- making and removing groups ----
local function aliveCount(sp)
    local n = 0
    for _, g in pairs(sp.groups) do n = n + g.alive end
    return n + sp.pending * sp.group
end

local function groupCount(sp)
    local n = sp.pending
    for _ in pairs(sp.groups) do n = n + 1 end
    return n
end

local function removeGroup(sp, h, why)
    local g = sp.groups[h]
    sp.groups[h] = nil
    following[h] = nil
    world.despawn(h)  -- (false when it is already gone)
    if why == "culled" then sp.culled = sp.culled + 1 end
    logf("%s: group %x %s (%d up, %d shot down so far)", sp.name, h, why, groupCount(sp), sp.killed)
    if g and sp.total and sp.made >= sp.total and groupCount(sp) == 0 and sp.on_empty then
        local ok, e = pcall(sp.on_empty, M.info(sp.name))
        if not ok then logf("%s: on_empty: %s", sp.name, tostring(e)) end
    end
end

local function spawnGroup(sp, p)
    local x, y, z, face = spawnPoint(sp, p)
    local serial = sp.serial
    local t = pickTarget(sp, p)
    sp.pending = sp.pending + 1
    sp.made = sp.made + 1
    local rides = ridePath(sp)
    local cruise = (tonumber(sp.speed) or 0) > 0 and sp.speed or rides and RIDE_SPEED or 0
    local ok, why = world.spawn {
        class = 0x87, x = x, y = y, z = z, yaw = face, act = true,
        flock = { craft = sp.craft, count = sp.group, formation = sp.formation or 0, spacing = sp.spacing or 40,
                  speed = cruise },
        done = function(h, w)
            if spawners[sp.name] ~= sp or sp.serial ~= serial then  -- (removed or cleared while it was being made)
                if h then world.despawn(h) end
                return
            end
            sp.pending = math.max(0, sp.pending - 1)
            if not h then
                sp.made = sp.made - 1
                logf("%s: no group (%s)", sp.name, tostring(w))
                return
            end
            if world.set_scripts then world.set_scripts(h, { { name = TAG, spawner = sp.name } }) end
            local g = { alive = sp.group, target = t, born = now(), cruise = cruise }
            sp.groups[h] = g
            if not (rides and ridePath(sp) and ride(sp, h, g, sp.path)) then arrive(sp, h, g) end
            if sp.on_spawn then
                local okc, e = pcall(sp.on_spawn, h, M.info(sp.name))
                if not okc then logf("%s: on_spawn: %s", sp.name, tostring(e)) end
            end
        end,
    }
    if not ok then
        sp.pending = sp.pending - 1
        sp.made = sp.made - 1
        logf("%s: can't spawn (%s)", sp.name, tostring(why))
    end
end

-- one look at a spawner: fighters lost, groups too far, targets gone, then maybe a new group
local function step(sp, p)
    local first = sp.then_classes and type(sp.target) == "number" and world.info(sp.target)
    if first then sp.target_at = { x = first.x, y = first.y, z = first.z } end
    for h, g in pairs(sp.groups) do
        local f = world.flock(h, { quiet = true })
        local alive = f and f.alive or 0
        if f and alive == 0 and now() - g.born < 2 then  -- (its fighters may still be coming in: not shot down)
            alive = g.alive
        elseif alive < g.alive then
            local n = g.alive - alive
            sp.killed = sp.killed + n
            g.alive = alive
            if sp.on_kill then
                local ok, e = pcall(sp.on_kill, M.info(sp.name), n)
                if not ok then logf("%s: on_kill: %s", sp.name, tostring(e)) end
            end
        end
        if alive == 0 then
            removeGroup(sp, h, "shot down")
        elseif sp.despawn > 0 then
            local far = true
            for _, m in ipairs(f.members or {}) do
                local dx, dy, dz = m.x - p.x, m.y - p.y, m.z - p.z
                if dx * dx + dy * dy + dz * dz <= sp.despawn * sp.despawn then far = false break end
            end
            if far and not g.riding and now() - g.born > 1 then removeGroup(sp, h, "culled") end  -- (Fondor: "too far from the player")
        end
        local at = sp.then_classes and type(g.target) == "number" and world.info(g.target)
        if at then g.at = { x = at.x, y = at.y, z = at.z } end  -- (where it is: the next one is picked from there)
        if sp.groups[h] and g.target ~= "player" and not targetAlive(g.target) then  -- (Bakura: the next ship, or the player)
            g.target = "player"
            g.target = pickTarget(sp, p, g.at)
            if not g.riding then giveOrder(h, g.target) end
        end
        if sp.groups[h] and g.riding and now() - g.born > 2 and not onPath(h) then arrive(sp, h, g) end  -- (its path deleted)
    end
    if not sp.active then return end
    sp.inside = inZone(sp, p)
    if not sp.inside then return end
    if now() < sp.next_at then return end
    if sp.total and sp.made >= sp.total then return end
    if groupCount(sp) >= sp.max_groups then return end
    if sp.max_alive and aliveCount(sp) + sp.group > sp.max_alive then return end
    sp.next_at = now() + sp.every
    spawnGroup(sp, p)
end

events.on("update", function(dt)
    dt = dt or 0
    clock = clock + dt
    followStep(dt)
    wait = wait - dt
    if wait > 0 or next(spawners) == nil then return end
    wait = TICK
    -- (no craft: in edit mode, dead, between parts; spawns wait, but a cutscene's go on)
    local p = playerPos()
    local c = not p and cameraPos() or nil
    if not (p or c) then return end
    for _, name in ipairs(order) do
        local sp = spawners[name]
        if sp and (p or (not sp.zone and (ridePath(sp) or sp.place == "point"))) then step(sp, p or c) end
    end
end)

-- the player is made again (a death, a test flight's FLY): groups after the player get the new craft as their target
local function reorder()
    for _, sp in pairs(spawners) do
        for h, g in pairs(sp.groups) do
            if g.target == "player" and not g.riding then giveOrder(h, "player") end
        end
    end
end
events.on("player_respawn", reorder)
events.on("level_play", reorder)

-- the mission (or a custom level's test) ended: its objects are gone, and so are the spawners
local function reset()
    if next(spawners) ~= nil then logf("mission over: %d spawner(s) gone", #order) end
    spawners, order, following, insideZone = {}, {}, {}, {}
end
events.on("mission_end", reset)
events.on("level_end", reset)
events.on("level_stop", reset)
pcall(events.on, "mission_preview", function(what) if what == "stop" then reset() end end)  -- (the editor's PLAY)

-- Ctrl+R: the ships this mod's spawners made before the reload go (the new copy of this file knows nothing of them)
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
function M.create(t)
    t = t or {}
    local name = t.name
    if name == nil then
        repeat name = "spawner_" .. nextId nextId = nextId + 1 until not spawners[name]
    end
    name = tostring(name)
    if spawners[name] then return nil, "there is already a spawner " .. name end
    local sp = copy(DEFAULTS)
    sp.name = name
    apply(sp, t)
    if t.on_spawn ~= nil then sp.on_spawn = t.on_spawn end
    if t.on_arrive ~= nil then sp.on_arrive = t.on_arrive end
    if t.on_kill ~= nil then sp.on_kill = t.on_kill end
    if t.on_empty ~= nil then sp.on_empty = t.on_empty end
    sp.active = t.active ~= false
    sp.groups, sp.pending, sp.made, sp.killed, sp.culled = {}, 0, 0, 0, 0
    sp.next_at, sp.serial, sp.inside = now() + (tonumber(sp.delay) or 0), 1, false
    spawners[name] = sp
    order[#order + 1] = name
    logf("%s: made (%d x %02X every %.1f s, up to %d groups%s%s, despawn %.0f)", name, sp.group, sp.craft, sp.every,
         sp.max_groups, sp.total and (", " .. sp.total .. " in all") or ", endless",
         sp.zone and (", zone " .. sp.zone) or "", sp.despawn)
    return name
end

function M.set(name, t)
    local sp = spawners[name]
    if not sp then return false, "no spawner " .. tostring(name) end
    apply(sp, t or {})
    if t and t.active ~= nil then sp.active = t.active ~= false end
    return true
end

local function removeShips(sp)
    for h in pairs(sp.groups) do
        following[h] = nil
        world.despawn(h)
    end
    sp.groups = {}
    sp.serial = sp.serial + 1  -- (groups still being made go as they come)
    sp.pending = 0
end

function M.start(name)
    local sp = spawners[name]
    if not sp then return false, "no spawner " .. tostring(name) end
    sp.active = true
    return true
end

function M.stop(name, remove_ships)
    local sp = spawners[name]
    if not sp then return false, "no spawner " .. tostring(name) end
    sp.active = false
    if remove_ships then removeShips(sp) end
    return true
end

function M.remove(name, remove_ships)
    local sp = spawners[name]
    if not sp then return false, "no spawner " .. tostring(name) end
    if remove_ships then removeShips(sp) else
        for h in pairs(sp.groups) do following[h] = nil end
        sp.serial = sp.serial + 1
    end
    spawners[name] = nil
    for i, n in ipairs(order) do
        if n == name then table.remove(order, i) break end
    end
    logf("%s: removed", name)
    return true
end

function M.clear()
    for _, name in ipairs(copy(order)) do M.remove(name, true) end
end

function M.info(name)
    local sp = spawners[name]
    if not sp then return nil end
    local groups, alive = 0, 0
    for _, g in pairs(sp.groups) do groups, alive = groups + 1, alive + g.alive end
    return { name = sp.name, active = sp.active, inside = sp.inside, groups = groups, pending = sp.pending,
             alive = alive, made = sp.made, killed = sp.killed, culled = sp.culled,
             next_in = math.max(0, sp.next_at - now()), total = sp.total, max_groups = sp.max_groups,
             craft = sp.craft, group = sp.group, every = sp.every, zone = sp.zone, place = sp.place,
             despawn = sp.despawn, target = sp.target, chase = sp.chase, ordered = (ai and ai.attack) and "ai.attack" or "follow" }
end

function M.list()
    local o = {}
    for _, name in ipairs(order) do o[#o + 1] = M.info(name) end
    return o
end

-- the handles of a spawner's groups now (for a mod that wants to do more with them)
function M.groups(name)
    local sp = spawners[name]
    if not sp then return {} end
    local o = {}
    for h in pairs(sp.groups) do o[#o + 1] = h end
    return o
end

-- a level editor ENDLESS TIES zone keeps its settings in the zone's target text (saved with the level's triggers):
-- "craft=35,group=3,every=2,max=4,despawn=6000,dist=3000[,total=10][,chase=transport][,px=..,py=..,pz=..][,path=name][,ride=300]" (any left
-- out: the defaults above). total: groups in all (0 / none: endless); chase: a kind of ship they go after besides the
-- player (M.CHASE_KINDS; none: only the player); px/py/pz: a fixed spawn spot (none: around the player). decode gives
-- spawner.create's names (total, chase + target_classes, at = {x, y, z} with place = "point"). (An older zone's
-- "tid=" placed id is ignored: the player.)
local KEYS = { craft = "craft", group = "group", every = "every", max = "max_groups", despawn = "despawn",
               dist = "distance", total = "total", ride = "ride_speed" }
-- CHASE's kinds, in the editor's cycle order: name, classes, label (0x65 Nebulon-B frigate, 0x66 blockade runner,
-- 0x67 rebel transport)
M.CHASE_KINDS = {
    { "transport", { 0x67 }, lang.get("CORE_SPAWNER_CHASE_TRANSPORT") },
    { "blockade", { 0x66 }, lang.get("CORE_SPAWNER_CHASE_BLOCKADE") },
    { "frigate", { 0x65 }, lang.get("CORE_SPAWNER_CHASE_FRIGATE") },
    { "any", { 0x65, 0x66, 0x67 }, lang.get("CORE_SPAWNER_CHASE_ANY") },
}
M.ZONE_DEFAULTS = { craft = 0x23, group = 3, every = 2, max_groups = 4, despawn = 6000, distance = 3000,
                    total = false, chase = false, target_classes = false, place = "around_player", at = false, path = false, ride_speed = 0 }  -- (false: off; spawner.set clears it)

function M.decode(text)
    local t = copy(M.ZONE_DEFAULTS)
    local at = {}
    text = tostring(text or "")
    for k, v in text:gmatch("(%a+)=([%-%d%.]+)") do
        if KEYS[k] then t[KEYS[k]] = tonumber(v)
        elseif k == "px" or k == "py" or k == "pz" then at[k:sub(2)] = tonumber(v) end
    end
    local chase = text:match("chase=(%a+)")
    for _, c in ipairs(M.CHASE_KINDS) do
        if c[1] == chase then t.chase, t.target_classes = c[1], copy(c[2]) end
    end
    t.path = text:match(",path=([%w_]+)") or false
    if t.total == 0 then t.total = false end
    if at.x and at.y and at.z then t.place, t.at = "point", at end
    return t
end

function M.encode(t)
    t = t or {}
    local function n(v) return tostring(math.tointeger(v) or v) end
    local function r(v) return tostring(math.floor(v + 0.5)) end
    local s = string.format("craft=%s,group=%s,every=%s,max=%s,despawn=%s,dist=%s", n(t.craft or 0x23), n(t.group or 3),
        n(t.every or 2), n(t.max_groups or 4), n(t.despawn or 6000), n(t.distance or 3000))
    if t.total and t.total > 0 then s = s .. ",total=" .. n(t.total) end
    if t.chase then s = s .. ",chase=" .. t.chase end
    if t.place == "point" and type(t.at) == "table" and t.at.x then
        s = s .. string.format(",px=%s,py=%s,pz=%s", r(t.at.x), r(t.at.y), r(t.at.z))
    end
    if t.path then s = s .. ",path=" .. t.path end
    if (t.ride_speed or 0) > 0 then s = s .. ",ride=" .. r(t.ride_speed) end
    return s
end

M.TAG = TAG
M.RIDE_SPEED = RIDE_SPEED
return M
