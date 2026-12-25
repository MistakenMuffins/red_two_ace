-- TURN AROUND (2026-12-24): an order of a battle card (core.waves "turn"). A group that is after the player and was left behind them,
-- out of view, is put just outside the edge of the view ahead, flying the player's way or up to 90 degrees outward: its own attack
-- brings it round at them. As Rebel Strike's attackers (API\research\rebel-strike-spawns; its numbers for the Raid on Bakura).
-- They stay the same ships: handle, health, orders, goals and counts don't notice.
-- A group goes as a whole: only its first ship steers at the player, the others keep their places behind it (OBJflock::Update), so
-- one moved alone would fly back to them.
-- When: every ship of it more than BEHIND behind the player's nose and none in the camera's view, whatever camera that is; the
-- player flies (not in a cutscene, the fly-in or while they are down); at most MOVES ships in EACH seconds in the whole level (a
-- bigger group goes when a turn is free and uses them all). One ship on its own may stay on their tail.
-- Not where something solid is between the player and the spot, or it would be in view after all: then a moment later.
--
--   local turn = require("turn_around")
--   turn.isOn()                 does the player fly now?
--   turn.spots(list)            ENDLESS: a place like that for each of its new groups ({ count, ... }, wave.lua): a list, nil: not now
--   turn.arrived(h)             ... and such a group was made: it gets the heading and speed too

local fly = require("battle_groups")

local STEP = 0.1                 -- seconds between looks
local BEHIND = 60                -- world units behind the player's nose
local AHEAD, AHEAD_MORE = 750, 100  -- how far ahead of the player, and up to so much more
local OUTSIDE = 50               -- up to this far outside the view's edge, and up or down
local MOVES, EACH = 3, 3         -- so many ships in so many seconds
local TURN = 90                  -- degrees outward from the player's heading, at most
local SHIP = 10                  -- a ship's radius against the view
local ASPECT = 16 / 9            -- the picture's width by its height
local SLOWEST = 90               -- units a second: a moved ship has the player's speed, at least this
local TOO_HIGH = 600             -- not where the ground would lift them more than this
local TRIES = 4                  -- spots tried a look
local COMING = 2                 -- seconds a new group's fighters may take to be there

local M = {}
local wait, used, left = 0, 0, 0  -- ships moved in the running EACH seconds, what is left of them
local tail = nil                  -- the group that stays behind the player
local fresh = {}                  -- a new group's handle -> seconds since it was made

local function dot(a, b) return a.x * b.x + a.y * b.y + a.z * b.z end
local function sub(a, b) return { x = a.x - b.x, y = a.y - b.y, z = a.z - b.z } end
local function vec(t) return { x = t[1], y = t[2], z = t[3] } end
-- the directions of a heading in degrees
local function axes(yaw, pitch)
    local a, b = math.rad(yaw or 0), math.rad(pitch or 0)
    return { right = { x = math.cos(a), y = 0, z = -math.sin(a) },
             up = { x = -math.sin(a) * math.sin(b), y = math.cos(b), z = -math.cos(a) * math.sin(b) },
             nose = { x = math.sin(a) * math.cos(b), y = math.sin(b), z = math.cos(a) * math.cos(b) } }
end
local function into(v, f) return { x = dot(v, f.right), y = dot(v, f.up), z = dot(v, f.nose) } end
local function outOf(v, f)
    return { x = f.right.x * v.x + f.up.x * v.y + f.nose.x * v.z, y = f.right.y * v.x + f.up.y * v.y + f.nose.y * v.z,
             z = f.right.z * v.x + f.up.z * v.y + f.nose.z * v.z }
end

function M.isOn()
    return level.playing() and player.exists() and player.get_state() == 0 and not cutscene.playing()
end

-- the player and the camera now; tan: of half the view, corner to corner (however the camera is rolled)
local function look()
    local p, eye = player.position(), camera.get()
    if not (p and eye) then return nil end
    return { p = p, ahead = axes(p.yaw, p.pitch), eye = eye, sees = axes(eye.yaw, eye.pitch).nose,
             tan = math.tan(math.rad(eye.fov or 60) / 2) * math.sqrt(1 + ASPECT * ASPECT) }
end
local function isInView(v, q)
    local d = sub(q, v.eye)
    local f = dot(d, v.sees)
    return f > 0 and math.sqrt(math.max(0, dot(d, d) - f * f)) - SHIP * math.sqrt(1 + v.tan * v.tan) < f * v.tan
end

-- a spot for ships at `offsets` from their first one (in its own directions): their places and its new directions, nil: none
local function find(v, offsets)
    local back = math.min(200, math.sqrt(dot(sub(v.eye, v.p), sub(v.eye, v.p))))
    local d = AHEAD + math.random() * AHEAD_MORE + back + 10
    local side = math.random() < 0.5 and -1 or 1
    -- (not down into the ground after a diving player)
    local f = axes((v.p.yaw or 0) + side * math.random() * TURN, math.max(-20, math.min(45, v.p.pitch or 0)))
    local places, inner = {}, 0
    for i, o in ipairs(offsets) do
        places[i] = outOf(o, f)
        inner = math.max(inner, -side * dot(places[i], v.ahead.right))
    end
    local out = side * ((d + back) * v.tan + SHIP * math.sqrt(1 + v.tan * v.tan) + math.random() * OUTSIDE + inner)
    local n, r = v.ahead.nose, v.ahead.right
    local at = { x = v.p.x + n.x * d + r.x * out, y = v.p.y + n.y * d + (math.random() * 2 - 1) * OUTSIDE, z = v.p.z + n.z * d + r.z * out }
    local lift = 0
    for _, q in ipairs(places) do
        q.x, q.y, q.z = at.x + q.x, at.y + q.y, at.z + q.z
        lift = math.max(lift, fly.overGround({ x = q.x, y = q.y, z = q.z }).y - q.y)
    end
    if lift > TOO_HIGH then return nil end
    for _, q in ipairs(places) do
        q.y = q.y + lift
        if isInView(v, q) or world.raycast(v.p, q) then return nil end
    end
    return places, f
end
local function spot(v, offsets)
    for _ = 1, TRIES do
        local places, f = find(v, offsets)
        if places then return places, f end
    end
end

-- a group's ships that fly, its first one first
local function shipsOf(h)
    local f, out = world.flock(h, { quiet = true }), {}
    for _, m in ipairs(f and f.members or {}) do
        local i = world.info(m.object)
        if i and not i.down then out[#out + 1] = m end
    end
    return out, f
end
local function anyInView(v, ships)
    for _, m in ipairs(ships) do if isInView(v, m) then return true end end
    return false
end
local function spend(n)
    if used == 0 then left = EACH end
    used = used + n
end
-- puts them there, in the order they fly in; false: no spot now
local function bring(v, h, ships, f)
    local first, offsets, turns = ships[1], {}, {}
    local r = world.get_rotation(first.object)
    if not r then return false end
    local was = { right = vec(r.right), up = vec(r.up), nose = vec(r.nose) }
    local reach = (f.spacing or 40) * (f.count or 1) + 100  -- (one far behind its group comes nearer to it)
    for i, m in ipairs(ships) do
        local o = into(sub(m, first), was)
        local k = math.min(1, reach / math.max(1, math.sqrt(dot(o, o))))
        offsets[i] = { x = o.x * k, y = o.y * k, z = o.z * k }
        local own = world.get_rotation(m.object) or r
        turns[i] = { nose = into(vec(own.nose), was), up = into(vec(own.up), was) }
    end
    local places, now = spot(v, offsets)
    if not places then return false end
    local speed = math.max(SLOWEST, player.get_speed and player.get_speed() or 0)
    for i, m in ipairs(ships) do
        local nose, up = outOf(turns[i].nose, now), outOf(turns[i].up, now)
        world.set_rotation(m.object, { nose = { nose.x, nose.y, nose.z }, up = { up.x, up.y, up.z } })
        world.set_position(m.object, places[i])
        world.set_velocity(m.object, nose.x * speed, nose.y * speed, nose.z * speed)
    end
    if game.is_developer() then log(string.format("turn around: group %x (%d ships) to %.0f ahead of the player", h, #ships, dot(sub(places[1], v.p), v.ahead.nose))) end
    return true
end

function M.spots(list)
    local v = used < MOVES and look()
    if not v then return nil end
    local out, n = {}, 0
    for i, g in ipairs(list) do
        local places = spot(v, { { x = 0, y = 0, z = 0 } })
        if not places then return nil end
        out[i], n = places[1], n + g.count
    end
    spend(n)
    return out
end
function M.arrived(h) fresh[h] = 0 end

events.on("update", function(dt)
    dt = dt or 0
    if dt <= 0 then return end
    left = left - dt
    if left <= 0 then used = 0 end
    wait = wait - dt
    if wait > 0 then return end
    wait = STEP
    local list = fly.chasers()
    if #list == 0 and next(fresh) == nil or not M.isOn() then return end
    local v = look()
    if not v then return end
    for h, age in pairs(fresh) do
        local ships, f = shipsOf(h)
        fresh[h] = age + STEP
        if #ships > 0 and not anyInView(v, ships) then bring(v, h, ships, f) end
        if #ships > 0 or age > COMING then fresh[h] = nil end
    end
    local behind, stays = {}, false
    for _, h in ipairs(list) do
        local ships, f = shipsOf(h)
        local isBehind = #ships > 0 and not fresh[h]
        for _, m in ipairs(ships) do
            isBehind = isBehind and dot(sub(m, v.p), v.ahead.nose) < -BEHIND
        end
        if isBehind and not anyInView(v, ships) then
            behind[#behind + 1] = { h = h, ships = ships, f = f }
            stays = stays or h == tail and #ships == 1
        end
    end
    if not stays then tail = nil end
    for _, g in ipairs(behind) do
        if #g.ships == 1 and not tail then tail = g.h end
        if g.h ~= tail and used < MOVES and bring(v, g.h, g.ships, g.f) then spend(#g.ships) end
    end
end)

local function reset() wait, used, left, tail, fresh = 0, 0, 0, nil, {} end
for _, e in ipairs({ "level_play", "level_stop", "level_end" }) do events.on(e, reset) end

return M
