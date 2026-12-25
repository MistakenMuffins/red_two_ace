-- BATTLE GROUPS (2026-12-24): how the flight groups of the level editor's battle cards fly once wave.lua has made them.
-- WHERE: round their card (home), round a spot, round a unit, or at one of the other side, or along a path (route).
-- HOW:
--   fly    never shoots, never chases. An enemy unit as WHERE: they circle it. With `shots` a short burst straight ahead now
--          and then (core.flyby's)
--   range  an enemy (the player too) within NOTICE of what they circle is attacked, let go of past GIVE_UP, then back
--   hunt   the whole map: red the player, green the nearest enemy, then the next; none left: green flies with the player.
--          With a spot or a unit of their own side they stay there until an enemy came within NOTICE once
--          With `most` only so many groups of the stack go at once, the others stay where they are until one of those is shot down.
--          An ENDLESS stack's groups count by the ships they have left, so that the new ones, one by one, fill up a group
-- An enemy unit as WHERE is attacked first ("range" and "hunt"), however far; destroyed: as without it.
--
-- With a route they ride it, a closed one round and round; at the end of an open one they circle.
--   fly    stays on it for good (an enemy unit as WHERE: too)
--   range  an enemy within NOTICE of the group is attacked, let go of past GIVE_UP from the route; then back to the route's
--          nearest point and on from there
--   hunt   rides until an enemy came within NOTICE of the group once, then the whole map; none left: back to the route
--   An enemy unit as WHERE is left alone until it is within NOTICE of the group, and so is everybody else; destroyed: as
--   without it.
--
--   local fly = require("battle_groups")
--   fly.take(h, { side = 1 rebel / 2 imperial, red = true (the player's enemy), how, at = {x, y, z}, radius, follow = handle, first = handle, holds })
--       at: what it circles, radius: that unit's size, follow: the unit, first: attacked first, holds: WHERE isn't home,
--       shots = true ("fly" only)
--       route = path name, start = how far along it they begin
--       reach = "range": instead of NOTICE; GIVE_UP and OFF_ROUTE grow with it
--       most, stack = "hunt": how many of the groups with that `stack` go at once (nil: all); full = ships in a whole group (ENDLESS)
--       charge = true: `first` is attacked however far, also from a route (then back to it)
--       joins = how far along the route they get onto it, from wherever they are (none: at the nearest place)
--       turn = true: one of fly.chasers() while it attacks the player (turn_around.lua)
--   fly.order(h, { how, shots, reach, most, at, radius, follow, first, holds, route, joins, charge, anew })   other orders in flight. With the route it
--                          has it stays on it (anew: it gets onto it at `joins` again), else it leaves it
--   fly.nodeAt(name, n)    how far along path `name` its point n is        fly.along(name, p)   ... its place nearest to p is
--   fly.reset()            every group let go
--   fly.howFar(h)          how far its nearest fighter is from what it is after (its enemy, its unit, its place or its route), and
--                          from the player (nil: there is none); nil: can't say
--   fly.chasers()          the groups with `turn` that attack the player now: handles, in order
--   fly.isUp(h) fly.placeOf(h) fly.nearestEnemy(side, x, y, z) fly.overGround(p)
--   fly.rideTo(h, g, from, c, lift) fly.isThere(h, g) fly.circle(h, g) fly.dropPaths(g)     (wave.lua's GO TO uses them)
-- The fighters of a group follow its invisible leader (hidden path, or moved each frame) only while it has no attack order:
-- ai.attack to fight, ai.clear_attack to come back.

local flyby = require("core.flyby")
local waves = require("core.waves")

local M = { RING = 400, SPEED = 150 }  -- the ring they circle on; world units a second for a group with no speed of its own
local RING_POINTS = 12
local OVER_GROUND = 150  -- at least this high over the ground
local LEG = 800          -- on the way to a ring: world units between two looks at the ground below
local LOOK = 0.5         -- seconds between looks for enemies
local HUNT_RANGE = 6000  -- the nearest enemy: how far guns, walkers and ships are looked for (enemy fighters: any distance)
local NOTICE = waves.REACH  -- (1500) an enemy this near to what they circle is attacked
local GIVE_UP = waves.giveUp(NOTICE)  -- (2500) ... and left alone again this far from it
local OFF_ROUTE = 2000   -- on a route: one further from it than this isn't taken on ("range"; between the two, or they would turn
                         -- back and forth where they gave up)
local CLEAR_OF = 150     -- round a big unit: the ring is this much wider than the unit (never smaller than RING)
local ABOVE = 60         -- round a unit: this high over its middle
local ON_ROUTE = 200     -- nearer than this to its route a group goes straight onto it

local groups = {}  -- handle -> what take was given, and: foe = handle / "player" (nil: none), fights = it has an attack
                   -- order, loose = a hunt that has begun, approach, loop, place, angle, speed, wait, riding = on its route,
                   -- goes = one of the `most` that hunt
local freed = {}   -- stack -> true: with `most`, a hunt of it has begun

local function logf(fmt, ...) log("battle: " .. string.format(fmt, ...)) end
local function apart(a, b) return math.sqrt((a.x - b.x) ^ 2 + (a.y - b.y) ^ 2 + (a.z - b.z) ^ 2) end

-- ---- units ----------------------------------------------------------------------------------------------------------
-- a unit that is still in the fight: its world.flock / world.info table, else nil
function M.isUp(h)
    local i = world.info(h)
    if i and i.class == 0x87 then
        local f = world.flock(h, { quiet = true })
        return f and (f.alive or 1) > 0 and f or nil
    end
    return i and not i.down and not i.hidden and i or nil
end
-- where a unit is and its size (a flight group: its first fighter, the leader is invisible), nil: gone
function M.placeOf(h)
    local i = M.isUp(h)
    if not i then return nil end
    local m = i.members and i.members[1] or i
    return { x = m.x, y = m.y, z = m.z }, i.radius or 0
end
function M.overGround(p)
    local g = terrain and terrain.get_height and terrain.get_height(p.x, p.z)
    if g then p.y = math.max(p.y, g + OVER_GROUND) end
    return p
end

-- the nearest enemy of `side` to (x, y, z): a fighter anywhere, else anything else that is not far. The player's own craft
-- is never one (world.objects leaves it out)
local NO_TARGETS = { 0x87, 0x76, 0x0A }  -- (a flight group's invisible leader and two that are no targets)
local FIGHTERS, NOT_THESE = {}, { table.unpack(NO_TARGETS) }
for _, r in ipairs({ { 0x23, 0x27 }, { 0x6C, 0x74 }, { 0x77, 0x7C } }) do
    for c = r[1], r[2] do FIGHTERS[#FIGHTERS + 1], NOT_THESE[#NOT_THESE + 1] = c, c end
end
local function firstEnemy(side, look, counts)  -- (counts(info): may this one be taken? none: all)
    for _, o in ipairs(world.objects(look)) do
        local h = math.tointeger(o)
        local i = M.isUp(h)
        if i and (i.team == 1 or i.team == 2) and i.team ~= side and (not counts or counts(i)) then return h, i end
    end
end
function M.nearestEnemy(side, x, y, z)
    return (firstEnemy(side, { x = x, y = y, z = z, only_classes = FIGHTERS, max = 256 }))
        or (firstEnemy(side, { x = x, y = y, z = z, skip_classes = NOT_THESE, range = HUNT_RANGE, max = 256 }))
end

-- ---- hidden paths ---------------------------------------------------------------------------------------------------
-- Riding a path is what holds a flight group on course: moving its leader by hand lost to its own idle patrol.
local function hidden(name, pts)
    local ok, why = path.new(name, pts)
    if not ok then return false, why end
    path.group(name, "ai")
    path.show(name, false)
    return true
end
-- a closed ring round c, its first point on the side (ax, az); lift(p): moves a point off the ground
local function ring(name, c, ax, az, lift)
    local a = math.atan(ax, az)
    local pts = {}
    for k = 0, RING_POINTS - 1 do
        local t = a + 2 * math.pi * k / RING_POINTS
        pts[#pts + 1] = { x = c.x + math.sin(t) * M.RING, y = c.y, z = c.z + math.cos(t) * M.RING }
        if lift then lift(pts[#pts]) end
    end
    local ok, why = hidden(name, pts)
    if ok then path.closed(name, true) end
    return ok, why
end
function M.dropPaths(g)
    if g.approach then path.delete(g.approach) end
    if g.loop then path.delete(g.loop) end
    g.approach, g.loop = nil, nil
end
local seq = 0
local function wayIn(from, to, l, lift)
    local pts = { { x = from.x, y = from.y, z = from.z } }
    local n = lift and math.max(2, math.min(12, math.ceil(l / LEG))) or 2
    for k = 1, n do
        pts[#pts + 1] = { x = from.x + (to.x - from.x) * k / n, y = from.y + (to.y - from.y) * k / n, z = from.z + (to.z - from.z) * k / n }
        if lift then lift(pts[#pts]) end
    end
    return pts
end
-- group h rides from `from` to the ring round c, entering it on the side it comes from. done: called when it is there (none:
-- ask isThere, often)
function M.rideTo(h, g, from, c, lift, done)
    seq = seq + 1
    local ax, az = from.x - c.x, from.z - c.z
    if ax * ax + az * az < 1 then ax, az = 0, 1 end
    local l = math.sqrt(ax * ax + az * az)
    g.approach = string.format("wave_go_%d", seq)
    g.loop = string.format("wave_ring_%d", seq)
    local ok, why = hidden(g.approach, wayIn(from, { x = c.x + ax / l * M.RING, y = c.y, z = c.z + az / l * M.RING }, l, lift))
    if ok then ok, why = ring(g.loop, c, ax, az, lift) end
    if ok then ok, why = path.follow(h, g.approach, { speed = g.speed, loop = not done, done = done }) end
    return ok, why
end
-- has it ridden its way in?
function M.isThere(h, g)
    for _, r in ipairs(path.followers()) do
        if r.target == h then return r.path ~= g.approach or r.distance >= (path.length(g.approach) or 0) - 30 end
    end
    return true
end
-- off its way in, onto its ring
function M.circle(h, g)
    local ok, why = path.follow(h, g.loop, { speed = g.speed })
    path.delete(g.approach)
    g.approach = nil
    return ok, why
end

-- ---- routes ---------------------------------------------------------------------------------------------------------
local routes = {}  -- path name -> points along it { x, y, z, d = how far along }
local nodes = {}   -- path name -> { [n] = how far along it its point n is }
local function pointsOf(name)
    if not routes[name] then
        local list, l = {}, path.length(name) or 0
        local n = math.max(2, math.min(600, math.ceil(l / 50)))
        for k = 0, n do
            local p = path.at(name, l * k / n)
            if p then list[#list + 1] = { x = p.x, y = p.y, z = p.z, d = l * k / n } end
        end
        routes[name] = list
    end
    return routes[name]
end
-- the point of route `name` nearest to p, and how far it is
local function nearestOn(name, p)
    local best, far = nil, math.huge
    for _, q in ipairs(pointsOf(name)) do
        local d = apart(p, q)
        if d < far then best, far = q, d end
    end
    return best, far
end
-- (the curve goes through its points one after another: each is looked for from the one before)
local function findNode(name, n)
    local pts, l = path.points(name) or {}, path.length(name) or 0
    local step, d = math.max(2, l / 4000), 0
    for k = 2, math.min(n, #pts) do
        d = d + step
        while d < l and apart(path.at(name, d), pts[k]) > step do d = d + step end
        while d + step / 4 < l and apart(path.at(name, d + step / 4), pts[k]) < apart(path.at(name, d), pts[k]) do d = d + step / 4 end
    end
    return math.min(d, l)
end
function M.nodeAt(name, n)
    nodes[name] = nodes[name] or {}
    nodes[name][n] = nodes[name][n] or findNode(name, n)
    return nodes[name][n]
end
function M.along(name, p)
    local q = nearestOn(name, p)
    return q and q.d
end
-- the end of an open route: on straight ahead onto a ring round it
local function atEnd(h, g)
    for _ = 1, 8 do  -- (a NEXT PATH took them on: the last one ended)
        local on = not path.closed(g.route) and path.next and path.next(g.route)
        if not on then break end
        g.route = on
    end
    g.riding = false
    local e = path.at(g.route, path.length(g.route) or 0)
    if not e then return end
    M.rideTo(h, g, { x = e.x + (e.dx or 0), y = e.y, z = e.z + (e.dz or 1) }, e, M.overGround, function() if groups[h] == g and g.approach then M.circle(h, g) end end)
end
local function ride(h, g, start)
    M.dropPaths(g)
    g.joins = nil
    g.riding = path.follow(h, g.route, { speed = g.speed, start = start, loop = false,
                                         done = function() if groups[h] == g and g.riding then atEnd(h, g) end end })
end
-- onto its route: at `start` the first time, later from where it is to where it joins it or the nearest point
local function toRoute(h, g, from)
    if g.start then
        ride(h, g, g.start)
        g.start = nil
        return
    end
    local to, far = nearestOn(g.route, from)
    local at = g.joins and path.at(g.route, g.joins)
    if at then to, far = { x = at.x, y = at.y, z = at.z, d = g.joins }, apart(at, from) end
    if not to then return end
    if far <= ON_ROUTE then return ride(h, g, to.d) end
    seq = seq + 1
    g.approach = string.format("wave_go_%d", seq)
    local pts = wayIn(from, to, far, M.overGround)
    pts[#pts] = { x = to.x, y = to.y, z = to.z }  -- (the route itself may be lower)
    local ok = hidden(g.approach, pts) and path.follow(h, g.approach, { speed = g.speed, loop = false,
        done = function() if groups[h] == g and g.approach then ride(h, g, to.d) end end })
    if not ok then ride(h, g, to.d) end  -- (no path free for the way: at once)
end
-- its route as it is now: a NEXT PATH took it on, or it is gone
local function checkRoute(h, g, from)
    if g.riding then
        local on
        for _, r in ipairs(path.followers()) do
            if r.target == h then on = r.path end
        end
        g.riding, g.route = on ~= nil, on or g.route
    end
    if #(path.points(g.route) or {}) < 2 then
        logf("group %x: its path is gone, it circles there", h)
        M.dropPaths(g)
        g.route, g.riding, g.at = nil, false, { x = from.x, y = from.y, z = from.z }
    end
end

-- ---- who it attacks -------------------------------------------------------------------------------------------------
-- the nearest enemy within NOTICE of what g circles (of the group on a route), the player when they are one
local function reachOf(g) return g.how == "range" and g.reach or NOTICE end
local function byRoute(g, p) return not g.route or g.how ~= "range" or select(2, nearestOn(g.route, p)) <= OFF_ROUTE * reachOf(g) / NOTICE end
local function comesNear(g)
    local reach = reachOf(g) + g.radius
    local best, i = firstEnemy(g.side, { x = g.at.x, y = g.at.y, z = g.at.z, skip_classes = NO_TARGETS, range = reach, max = 256 },
                               function(o) return byRoute(g, o) end)
    if g.red and player.exists() and byRoute(g, player.position()) then
        local d = apart(player.position(), g.at)
        if d <= reach and (not best or d < apart(i, g.at)) then best = "player" end
    end
    return best
end
-- is the enemy it is after still there and not too far?
local function isWorthIt(g)
    local p, far = nil, GIVE_UP * reachOf(g) / NOTICE
    if g.foe == "player" then p = player.exists() and player.position() or nil else p = M.placeOf(g.foe) end
    if not p then return false end
    if g.route then return select(2, nearestOn(g.route, p)) <= far end
    return apart(p, g.at) <= far + g.radius
end
-- a hunt's: the player for red (also while their craft is made again), else the nearest enemy, kept until it is gone
local function prey(g, f)
    if g.red then return (player.exists() or g.foe == "player") and "player" or nil end
    if g.foe and M.isUp(g.foe) then return g.foe end
    return M.nearestEnemy(g.side, f.x, f.y, f.z)
end
-- has its hunt begun?
local function isLoose(g) return g.loose or not g.holds or g.most ~= nil and freed[g.stack] or false end
local function share(g, f) return g.full and math.min(1, (f.alive or 1) / g.full) or 1 end
-- may it hunt now? One that does keeps its place until it is shot down
local function mayGo(h, g, f)
    if not g.most or g.goes then return true end
    local n = share(g, f)
    for k, o in pairs(groups) do
        local up = o.goes and o.stack == g.stack and world.flock(k, { quiet = true })
        if up and (up.alive or 1) > 0 then n = n + share(o, up) end
    end
    g.goes = n < g.most + 0.01
    return g.goes
end
-- what it attacks now, nil: nothing
local function pick(h, g, f)
    if g.how == "fly" then return nil end
    if g.first then
        local at, radius = M.placeOf(g.first)
        if at and g.route and not g.charge then  -- (only when it is near; a hunt doesn't let go of it any more)
            if g.foe == g.first and (g.how == "hunt" or isWorthIt(g)) then return g.first end
            return apart(at, g.at) <= reachOf(g) + radius and byRoute(g, at) and g.first or nil
        end
        if at then return g.first end
        g.first = nil
    end
    if g.how == "hunt" and isLoose(g) then return mayGo(h, g, f) and prey(g, f) or nil end
    if g.foe and isWorthIt(g) then return g.foe end
    local foe = comesNear(g)
    if foe and g.how == "hunt" then
        g.loose = true
        if g.most then freed[g.stack] = true end
        return mayGo(h, g, f) and (prey(g, f) or foe) or nil
    end
    return foe
end

-- ---- flying ---------------------------------------------------------------------------------------------------------
-- JUST FLY: its fighters' own shots are stopped where they leave the gun, whatever their AI aims at (ammo: only during a burst)
local function silence(h, g) flyby.silence(h, g.firing) end
local function attack(h, g, foe)
    if foe == g.foe then return end
    path.stop(h)  -- (off its ring, or the path would keep placing it)
    M.dropPaths(g)
    g.place, g.angle, g.riding = nil, nil, false
    local ok, why = ai.attack(h, foe)
    if not g.fights then logf("group %x attacks %s%s", h, foe == "player" and "the player" or string.format("%x", foe), ok and "" or (": " .. tostring(why))) end
    g.foe, g.fights = foe, true
end
-- the unit it flies round now: its own, or the player for a green hunt with no enemy left
local function unitOf(g)
    if g.follow or g.route then return g.follow end
    if g.how == "hunt" and isLoose(g) and (g.goes or not g.most) and not g.red and player.exists() then return "player" end
end
function M.howFar(h)
    local g, f = groups[h], world.flock(h, { quiet = true })
    if not (g and f) then return nil end
    local p, to = player.exists() and player.position() or nil, nil
    if (g.foe or unitOf(g)) == "player" then
        if not p then return nil end
        to = p
    else
        to = g.foe and M.placeOf(g.foe) or not g.route and g.at or nil
    end
    local far, fromPlayer = math.huge, p and math.huge or nil
    for _, m in ipairs(f.members and #f.members > 0 and f.members or { f }) do
        far = math.min(far, to and apart(m, to) or select(2, nearestOn(g.route, m)))
        if p then fromPlayer = math.min(fromPlayer, apart(m, p)) end
    end
    return far, fromPlayer
end
-- no enemy: along its route, round its place, its unit or on its way there
local function stay(h, g, f)
    local from = f.members and f.members[1] or f
    if g.fights then
        logf("group %x: that enemy is gone or far, it returns", h)
        g.foe, g.fights = nil, false
        ai.clear_attack(h)  -- (its fighters follow nothing else while it lasts)
    end
    if unitOf(g) then
        if not g.place then
            path.stop(h)
            M.dropPaths(g)
            g.place = { x = from.x, y = from.y, z = from.z }
        end
        return
    end
    g.place, g.angle = nil, nil
    if g.route then
        if not (g.riding or g.approach or g.loop) then toRoute(h, g, from) end
        return
    end
    if not g.approach and not g.loop then
        local ok, why = M.rideTo(h, g, from, g.at, M.overGround, function() if groups[h] == g and g.approach then M.circle(h, g) end end)
        if not ok and not g.said then
            g.said = true
            logf("group %x: can't fly to its place (%s)", h, tostring(why))
        end
        if not ok then M.dropPaths(g) end
    end
end
-- round a unit at `at`: each frame its leader goes to the ring round it, then along it (the fighters follow the leader)
local function follow(h, g, at, radius, dt)
    local r, p = math.max(M.RING, radius + CLEAR_OF), g.place
    local dx, dz = p.x - at.x, p.z - at.z
    local flat = math.sqrt(dx * dx + dz * dz)
    if g.angle or flat <= r then
        g.angle = (g.angle or math.atan(dx, dz)) + g.speed / r * dt
        p = { x = at.x + math.sin(g.angle) * r, y = at.y + ABOVE, z = at.z + math.cos(g.angle) * r }
    else
        local k = math.min(1, g.speed * dt / flat)
        p = { x = p.x - dx * k, y = p.y + (at.y + ABOVE - p.y) * k, z = p.z - dz * k }
    end
    g.place = M.overGround(p)
    world.set_position(h, g.place)
    ai.set_patrol_point(h, g.place)
end

function M.take(h, g)
    g.wait, g.radius, g.silenced, g.given = 0, g.radius or 0, g.how == "fly", g.route
    groups[h] = g
    if g.how == "fly" then silence(h, g) end
end
function M.order(h, t)
    local g = groups[h]
    if not g then return end
    if g.firing then weapon.auto(h, false) end
    if g.silenced then flyby.unsilence(h) end
    if not (g.route and t.route == g.given) or t.anew then
        if g.route or t.route or t.at and apart(t.at, g.at) > 1 then  -- (off its route or its old ring: the next look flies it on)
            path.stop(h)
            M.dropPaths(g)
        end
        g.route, g.given, g.joins = t.route, t.route, t.route and t.joins
        g.riding, g.start, g.at, g.radius = false, nil, t.at, t.radius or 0
    end
    g.how, g.shots, g.follow, g.first, g.holds, g.charge = t.how, t.shots, t.follow, t.first, t.holds, t.charge
    g.reach, g.most, g.goes = t.reach, t.most, nil
    if g.stack then freed[g.stack] = nil end
    g.firing, g.loose, g.said, g.foe, g.wait, g.silenced = false, nil, nil, nil, 0, t.how == "fly"
    if g.silenced then silence(h, g) end
end
function M.chasers()
    local out = {}
    for h, g in pairs(groups) do if g.turn and g.fights and g.foe == "player" then out[#out + 1] = h end end
    table.sort(out)
    return out
end
function M.reset()
    for _, g in pairs(groups) do M.dropPaths(g) end
    groups, routes, nodes, freed = {}, {}, {}, {}
end

events.on("update", function(dt)
    dt = dt or 0
    if next(groups) == nil or dt <= 0 then return end
    for h, g in pairs(groups) do
        if g.follow then
            local at, radius = M.placeOf(g.follow)
            if at then
                g.at, g.radius = at, radius
            else
                logf("group %x: the unit it stays with is gone, it circles there", h)
                g.follow, g.radius = nil, 0
            end
        end
        if g.shots then
            g.burstWait = (g.burstWait or 0) - dt
            if g.burstWait <= 0 then
                g.burstWait = flyby.TICK
                flyby.bursts(h, g)
            end
        end
        g.wait = g.wait - dt
        if g.wait <= 0 then
            g.wait = LOOK
            local f = world.flock(h, { quiet = true })
            if not f then
                M.dropPaths(g)
                groups[h] = nil
            elseif (f.alive or 1) > 0 then
                g.speed = f.speed and f.speed > 0 and f.speed or M.SPEED
                if g.how == "fly" then silence(h, g) end
                if g.route then
                    local from = f.members and f.members[1] or f
                    checkRoute(h, g, from)
                    g.at = { x = from.x, y = from.y, z = from.z }
                end
                local foe = pick(h, g, f)
                if foe then attack(h, g, foe) else stay(h, g, f) end
            end
        end
        local unit = groups[h] and g.place and not g.fights and unitOf(g)
        if unit == "player" then follow(h, g, player.position(), 0, dt)
        elseif unit then follow(h, g, g.at, g.radius, dt) end
    end
end)
-- the player is made again: an order after their old craft is given again
events.on("player_respawn", function()
    for _, g in pairs(groups) do
        if g.foe == "player" then g.foe, g.wait = nil, 0 end
    end
end)

return M
