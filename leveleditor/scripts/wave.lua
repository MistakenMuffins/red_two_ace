-- WAVES (2026-12-10: "pre-place flight group spawns, then send them all in at a certain time ... a new trigger
-- zone box, which pre-spawns x number of flock groups on script call, either -> attack player, or 2, go after a
-- targeted trigger zone box"). A WAVE is a trigger zone (the level editor's TRIGGERS, ACTION WAVE): its box is where its
-- flight groups appear, and its target text holds what it sends (_lib\waves.lua): rows of CRAFT x FIGHTERS x GROUPS
-- and ORDERS: after the player, after a placed object (then the player when it is gone), or GO TO a trigger zone (they
-- fly there, circle the zone's middle on a ring RING wide for HOLD seconds, then go after the player: 2026-12-11,
-- "the giant swarm ... just circle the back of the convoy": riding the ring for good, they never fought).
-- Nothing is there until the wave is sent: a SEND WAVE zone (the player flies in, once a play), the mission graph's
-- SEND WAVE event (cutscene.cpp raises events.on("send_wave", name)) or a script's wave.send(name). It can be sent
-- again (each time new groups). With a PATH (2026-12-23, right-click the zone > SPAWN PATH) they appear at its first point
-- and ride it first; the orders come after it. A cutscene's WAVE zone (made in cutscene mode, core.cut_zones) is sent by
-- its cutscene, `at` seconds after it starts; played in the editor, its groups go again when the cutscene ends. The groups are made by core.spawner (a short while apart, never culled) and fly and
-- fight with the game's own AI. Edit the numbers below and press Ctrl+R.
-- GOES OFF WHEN FLOWN INTO (2026-12-24): triggers.lua sends such a wave when the player flies in. It is sent once a play,
-- whoever sends it first. Its groups appear side by side round the zone's middle, or further on in that direction when the
-- player is nearer than APPEAR. ORDERS "hunt": each group goes after the nearest enemy, then the next. With none left it
-- flies with the player, or goes after them when the player is one.
-- A BATTLE CARD (2026-12-24, the level editor's battle_cards.lua) is a WAVE too: battle_when.lua sends it, its groups
-- appear side by side the same way and fly as battle_groups.lua says.
-- ENDLESS (2026-12-24, an order of a battle card): one dies, one replaces it. Each ship gone is followed by one of its type
-- AGAIN_AFTER seconds later (those gone within TOGETHER of each other as one group), from the card or its point of the path, so never
-- more are up than the stack holds. They aren't made in the player's sight: near the card where they don't look, or the path's next
-- place like that; after HIDE_FOR seconds without one, where a first one would be.
-- With TURN AROUND and HUNT (no line, no path; all groups at once) they come just outside the view ahead of the player instead (turn_around.lua).
-- A FLY BY card's ships aren't made here: each card of the stack is a run of core.flyby, as an AMBIENT FLYBYS zone with its
-- standard settings (ENDLESS), or its one group. What is shot down there changes nothing in when the next ones come.
-- THEN (2026-12-24, core.waves "then"): a battle card's ships get other orders, some time after they came, at an event or when
-- their target is destroyed: one moment for the whole stack, also for an ENDLESS card's later ones, which begin with the new orders.
-- Several THENs: one after the other, each on top of what the ones before it changed. Each set of a repeating
-- TIMER has its own. A line to an enemy: they attack it however far, JUST FLY ones too (unless JUST FLY is on the THEN card),
-- and are back on their path when it is gone; any other line: they leave the path; one to a point of a path: they fly that one
-- from there on (an ENDLESS card's later ones still come at the card).
-- Gone: destroyed, or lost (LOST from the player and from what it is after for LOST_AFTER seconds, and no nearer to that).

local spawner = require("core.spawner")
local cutZones = require("core.cut_zones")
local waves = require("core.waves")  -- (the zone's target text: decode / encode)
local flyby = require("core.flyby")
local fly = require("battle_groups")  -- (how a battle card's groups fly; hidden paths)
local turn = require("turn_around")

local EVERY = 0.4        -- seconds between a row's groups appearing
local PATH_GAP = 250     -- with a PATH: world units between one group and the next along it
local STEP = 0.1         -- GO TO: seconds between checks of the groups on their way
local APPEAR = 2000      -- a wave that comes while the player flies: its groups appear at least this far from them
local START_CLEAR = 1000 -- ... and a battle card's that is there from the start
local AGAIN_AFTER = 4    -- ENDLESS: seconds from a ship's end to its replacement
local TOGETHER = 1       -- ... those due within this many seconds come as one group
local HIDE_FOR = 6       -- ... and how long it waits for a place out of sight
local SEEN_FROM = 5000   -- ... further than this from the camera it may be in sight
local ROUND = { 1500, 3000 }  -- ... the rings round the card where one is looked for
local TOO_HIGH = 600     -- ... not where the ground would lift it more than this
local LOST, LOST_AFTER, NEARER = 6000, 20, 500  -- ... (NEARER: it still comes nearer when it made this much in LOST_AFTER)
local LANE = 100         -- world units left free between two groups side by side
local HUNT_STEP = 0.5    -- "hunt": seconds between looks for the next enemy
local WITH_PLAYER = 350  -- "hunt", no enemy left: how far round the player they fly
local HOLD = 3           -- GO TO: seconds they circle the zone once there, before they go after the player
local M = { decode = waves.decode, encode = waves.encode }

local function logf(fmt, ...) log("wave: " .. string.format(fmt, ...)) end

local sent = {}    -- wave name -> times sent this play
local made = {}    -- battle card's zone -> the names of its spawners
local came = {}    -- battle card's zone -> true: it had ships this play
local stacks = {}  -- ENDLESS battle card's zone -> { total (ships it holds), killed, look, tries, kinds = { { row, craft, count (ships),
                   -- most (in one group), names (its spawners), due = { seconds till a replacement, ... }, far, lost } } }
local fallen = {}  -- battle card's zone -> ships shot down of its spawners that are gone
local passing = {} -- FLY BY card's zone -> { runs = { core.flyby's names }, total (ships the stack holds), held }
local sets = {}    -- a battle card with a THEN -> { { t = seconds since it came or its last THEN, since = seconds since its next one's event, nil: it didn't happen, done = THENs behind it, groups = { [handle] = true } }, ... }
local previews = {}  -- spawners of a cutscene played in the editor (not a play): they go when it ends
local up = {}      -- COUNTS AS WAVE number -> spawners of its zones not all shot down yet
local due = {}     -- a cutscene's WAVE zones still to send: { name, at (seconds after its start) }
local cutClock = 0
local hunting = {} -- group handle -> { side = 1 rebel / 2 imperial, target = handle (nil: none), angle, wait }
local seen = {}    -- placed id -> { side, at }: the battle cards' targets as last seen this play
local going = {}   -- group handle -> { zone = name, angle (nil: still flying there) }

local function byId(id)
    for _, s in ipairs(world.spawned()) do
        if s.id == id then return s end
    end
end

-- placed object `id` of the level (not a ship made in play that got the number of one that is gone)
local function placedById(id)
    local s = byId(id)
    return s and s.mod == "level_editor" and s or nil
end

-- can path `name` be flown?
local function isPath(name) return name ~= nil and #(path.points(name) or {}) >= 2 and (path.length(name) or 0) > 1 end

-- WHERE a battle card's groups fly (battle_groups.lua's take): along a path, round their card, a spot or a unit, or at an enemy
local function whereOf(w, z, side)
    local home = { at = { x = z.x, y = z.y, z = z.z }, radius = 0 }
    if isPath(w.path) then
        local s = w.order == "target" and placedById(w.tid)
        local its = s and waves.unitSide(s)
        home.route, home.holds = w.path, true
        home.first = its and its ~= side and math.tointeger(s.handle) or nil
        home.charge = w.charge
        home.joins = w.joins and fly.nodeAt(w.path, w.node) or nil
        return home
    end
    if w.order == "patrol" then return { at = w.spot, radius = 0, holds = true } end
    if w.order ~= "target" then return home end
    local s, last = placedById(w.tid), seen[w.tid]
    local h = s and math.tointeger(s.handle)
    local at, radius = nil, nil
    if h then at, radius = fly.placeOf(h) end
    if at then
        local its = waves.unitSide(s)
        if its and (its == side or waves.howOf(w) == "fly") then return { at = at, radius = radius, follow = h, holds = true } end
        if its then
            home.first = h
            return home
        end
    elseif last and last.side == side then
        return { at = last.at, radius = 0, holds = true }
    end
    logf("target #%d is gone or on no side: as without a spot", w.tid)
    return home
end

-- a battle card's settings from its (next) THEN on
local function after(w, side)
    local n, o = w.next, {}
    for k, v in pairs(w) do o[k] = v end
    local how = waves.howOf(w)
    if n.order == "path" then
        o.order, o.tid, o.spot, o.charge, o.path, o.node, o.joins = "player", 0, nil, nil, n.path, n.node, true
    elseif n.order then
        local s, last = n.order == "target" and placedById(n.tid), n.tid and seen[n.tid]
        local its = s and waves.unitSide(s) or not s and last and last.side or nil
        local own = n.order == "patrol" or its == side
        if not own and how == "fly" and not n.how then how = "range" end
        o.order, o.tid, o.spot, o.charge = n.order, n.tid or 0, n.spot, true
        if own or (n.how or how) == "fly" then o.path, o.node, o.joins = nil, nil, nil end
    end
    o.how, o.next = n.how or how, n.next
    o.shots = o.how == "fly" and (w.shots or n.shots)
    if n.how then o.reach, o.most = n.reach, n.most end
    return o
end
-- ... from its THEN number `to` on, w: those from number `from` on
local function afterAll(w, side, from, to)
    for _ = from, to do w = after(w, side) end
    return w
end

-- COUNTS AS WAVE n: the last group of one of its spawners is gone. Every zone with that number sent and nothing of them
-- left: the mission graph's ON WAVE n DESTROYED
local function emptied(n)
    up[n] = (up[n] or 1) - 1
    if up[n] > 0 or not level.playing() then return end
    for _, z in ipairs(trigger.list()) do
        if z.action == "wave" and not sent[z.name] and waves.decode(z.target).counts == n then return end
    end
    logf("wave %d destroyed", n)
    cutscene.wave_destroyed(n)
end

-- where a wave that comes by itself appears: the zone's middle, or `clear` from the player past it, and the direction its
-- groups stand side by side in
local function appearAt(z, clear)
    local at, p = { x = z.x, y = z.y, z = z.z }, player.exists() and player.position() or nil
    local ax, az = 1, 0
    if p then
        local dx, dy, dz = z.x - p.x, z.y - p.y, z.z - p.z
        local flat = math.sqrt(dx * dx + dz * dz)
        if flat < 100 then  -- (over or under the middle: ahead of the player)
            local yaw = math.rad(p.yaw or 0)
            dx, dy, dz, flat = math.sin(yaw), 0, math.cos(yaw), 1
        end
        ax, az = dz / flat, -dx / flat
        local d = math.sqrt((z.x - p.x) ^ 2 + (z.y - p.y) ^ 2 + (z.z - p.z) ^ 2)
        if d < clear then
            local l = math.sqrt(dx * dx + dy * dy + dz * dz)
            at = { x = p.x + dx / l * clear, y = p.y + dy / l * clear, z = p.z + dz / l * clear }
        end
    end
    return at, ax, az
end

-- may a ship be made at p without the player seeing it come?
local function unseen(p)
    local eye = camera.get and camera.get() or nil
    if not eye then return true end
    return (p.x - eye.x) ^ 2 + (p.y - eye.y) ^ 2 + (p.z - eye.z) ^ 2 > SEEN_FROM ^ 2 or not flyby.seen(eye, p)
end
-- a place for groups `wide` across that come again: the card, else near it; and the direction its groups stand side by side in.
-- nil: none out of sight
local function comeBackAt(z, wide)
    local p = player.exists() and player.position() or nil
    local function good(q)
        return unseen(q) and (not p or (q.x - p.x) ^ 2 + (q.y - p.y) ^ 2 + (q.z - p.z) ^ 2 >= (START_CLEAR + wide / 2) ^ 2)
    end
    local ax, az = 1, 0
    if p then
        local dx, dz = z.x - p.x, z.z - p.z
        local flat = math.sqrt(dx * dx + dz * dz)
        if flat > 100 then ax, az = dz / flat, -dx / flat end
    end
    local home = fly.overGround({ x = z.x, y = z.y, z = z.z })
    if good(home) then return home, ax, az end
    for _, r in ipairs(ROUND) do
        local from = math.random(0, 7)
        for k = 0, 7 do
            local a = (from + k) * math.pi / 4
            local q = fly.overGround({ x = z.x + math.sin(a) * r, y = z.y, z = z.z + math.cos(a) * r })
            if q.y - z.y <= TOO_HIGH and good(q) then return q, ax, az end
        end
    end
end

-- where the groups of a battle card on a path begin: how far along it each one is, PATH_GAP apart from the card's node on
-- (an open path too short for that: up to its end). The player nearer than START_CLEAR: from the next place further on, else
-- further back. hide: only out of sight, nil: no such place
local function alongPath(name, node, n, hide)
    local l, closed = path.length(name) or 0, path.closed(name)
    local gap = math.min(PATH_GAP, l / n)
    local span = gap * (n - 1)
    local base = fly.nodeAt(name, node)
    if not closed then base = math.min(base, l - span) end
    local p = player.exists() and player.position() or nil
    local function clear(d)
        for i = 0, n - 1 do
            local a = path.at(name, d + i * gap)
            if (a.x - p.x) ^ 2 + (a.y - p.y) ^ 2 + (a.z - p.z) ^ 2 < START_CLEAR ^ 2 or hide and not unseen(a) then return false end
        end
        return true
    end
    local start = base
    if p and not clear(base) then
        if hide then start = nil end
        for k = 1, math.floor(l / 100) do
            local on = base + k * 100
            if not closed and on > l - span then on = base - (on - (l - span)) end
            if (closed or on >= 0) and clear(on) then
                start = on
                break
            end
        end
    end
    if not start then return nil end
    local out = {}
    for i = 1, n do out[i] = closed and (start + (i - 1) * gap) % l or start + (i - 1) * gap end
    return out
end

-- how many ships a whole group of a row in launch's list has
local function fullOf(w, row, side)
    for _, p in ipairs(waves.parts(w.rows[row.row], side)) do
        if p.craft == row.craft then return p.count end
    end
end

local REBEL = { [0x6C] = true, [0x6D] = true, [0x6E] = true, [0x6F] = true, [0x70] = true }

-- a FLY BY card goes off: a run for each card of the stack, or (a TIMER again) one more group for each
local function passBy(name, z, w, side)
    local s = passing[name] or { runs = {}, total = 0 }
    local first = not passing[name]
    passing[name] = s
    for r, row in ipairs(w.rows) do
        local run = string.format("battle_%s_%d", name, r)
        local was = flyby.info(run)
        local at = w.there or z
        flyby.start(run, {
            zone = waves.staysInside(w) and #w.who == 0 and not w.near and { x = at.x, y = at.y, z = at.z, sx = w.area * 2, sy = w.area * 2, sz = w.area * 2 } or nil,
            craft = row.craft ~= waves.MIXED and waves.craftFor(row.craft, side) or nil, team = side, group = row.count,
            total = not w.endless and (was and was.total or 0) + row.groups or nil,
            fire = w.shots, silent = true, around = not level.playing() and "camera" or nil,
        })
        if first then s.runs[r], s.total = run, s.total + row.count * row.groups end
    end
    sent[name] = (sent[name] or 0) + 1
    logf("%s sent (%d): %d card(s) fly by%s%s", name, sent[name], #w.rows, w.endless and ", endless" or "", w.shots and ", random shots" or "")
end
-- a FLY BY card's runs added up: groups made and those up or still to come, ships shot down
local function passed(s)
    local made_, left, killed = 0, 0, 0
    for _, run in ipairs(s.runs) do
        local i = flyby.info(run)
        if i then
            made_, killed = made_ + i.made, killed + i.killed
            left = left + i.groups + i.pending + math.max(0, (i.total or i.made) - i.made)
        end
    end
    return made_, left, killed
end
-- its sequence isn't the running one: no new groups
function M.hold(name, on)
    local s = passing[name]
    if not s or (s.held or false) == on then return end
    s.held = on
    for _, run in ipairs(s.runs) do if on then flyby.stop(run) else flyby.start(run) end end
end

-- makes zone z's groups, or only the ones in `only` (an ENDLESS card's replacements: { craft, count, groups = 1, row }; hide: not
-- where the player would see them come). false: no place for it
local function launch(name, z, w, only, hide)
    local target, kin = "player", nil
    local level_ = level.current()
    local flySide = waves.sideOf(w, level.playing() and player.get_team and player.get_team() or level_ and level_.side)
    if w.battle and w.how == "flyby" then
        passBy(name, z, w, flySide)
        return true
    end
    local set
    local whole, behind = w, 0  -- (its settings with every THEN; how many of those are behind these groups already)
    if waves.changes(w) then
        sets[name] = sets[name] or {}
        set = only and sets[name][1]
        if not set then
            set = { t = 0, done = 0, groups = {} }
            table.insert(sets[name], set)
        end
        behind = set.done
        w = afterAll(w, flySide, 1, behind)
    end
    local where = w.battle and whereOf(w, z, flySide) or nil
    if where then
        target = "none"
    elseif w.order == "target" then
        local s = byId(w.tid)
        if s then
            target = math.tointeger(s.handle)
            kin = w.kin and { math.tointeger(s.class) } or nil
        else logf("%s: its target #%d is gone: they go after the player", name, w.tid) end
    elseif w.order == "goto" then
        if not trigger.get(w.to) then
            logf("%s: no zone %s to go to: they go after the player", name, tostring(w.to))
        else
            target = "none"
        end
    elseif w.order == "hunt" then
        target = "none"
    end
    -- (an ENDLESS card's later ships that go for the player at once: from ahead of them)
    local ahead = hide and w.turn and waves.howOf(w) == "hunt" and not w.most and w.order == "player" and not where.route and turn.isOn()
    local count = 0
    local onPath = isPath(w.path)
    local rides = onPath and not w.battle
    if w.path and not onPath then logf("%s: no path %s with 2 points or more: they start at the zone", name, w.path) end
    -- (one after another along the path, every row's)
    local every = rides and PATH_GAP / (w.ride > 0 and w.ride or spawner.RIDE_SPEED) or EVERY
    -- the groups to make: a row's, a mixed row's one a kind
    local side, list = flySide, only or {}
    for r, row in ipairs(only and {} or w.rows) do
        for _, p in ipairs(waves.parts(row, side)) do
            if where and where.route and not where.joins then
                for _ = 1, row.groups do list[#list + 1] = { craft = p.craft, count = p.count, groups = 1, row = r } end
            else
                list[#list + 1] = { craft = p.craft, count = p.count, groups = row.groups, row = r }
            end
        end
    end
    if where and where.route and not where.joins then
        local starts = alongPath(where.route, w.node, #list, hide)
        if not starts then return false end
        for i, d in ipairs(starts) do
            local a = path.at(where.route, d)
            list[i].start, list[i].at = d, { x = a.x, y = a.y, z = a.z }
        end
    elseif ahead then
        local spots = turn.spots(list)
        if not spots then return false end
        for i, g in ipairs(list) do g.at = spots[i] end
    elseif (w.enter or w.battle) and not rides then
        local width, x = 0, 0
        for _, g in ipairs(list) do
            g.wide = g.count * w.spacing + LANE
            width = width + g.wide
        end
        local middle, ax, az
        if hide then middle, ax, az = comeBackAt(z, width) else middle, ax, az = appearAt(z, w.battle and not w.when and not only and START_CLEAR or APPEAR) end
        if not middle then return false end
        for _, g in ipairs(list) do
            local off = x + g.wide / 2 - width / 2
            x = x + g.wide
            g.at = fly.overGround({ x = middle.x + ax * off, y = middle.y, z = middle.z + az * off })
        end
    end
    local n = (sent[name] or 0) + 1
    sent[name] = n
    for i, row in ipairs(list) do
        local sname = string.format("wave_%s_%d_%d", name, n, i)
        local mine = REBEL[row.craft] and 1 or 2
        local ok, why = spawner.create {
            then_classes = kin, spacing = w.spacing,
            on_empty = w.counts > 0 and function() emptied(w.counts) end or nil,
            name = sname, path = rides and w.path or nil, ride_speed = w.ride, delay = rides and count * every or 0,
            craft = row.craft, group = row.count, total = row.groups, max_groups = row.groups, every = every,
            place = "point", at = row.at or { x = z.x, y = z.y, z = z.z },
            scatter = row.at and (row.groups > 1 and 200 or 0) or math.max(0, math.min(z.sx, z.sz) / 2 - 50),
            despawn = 0, target = target, target_groups = row.groups,
            on_arrive = where and function(h)
                    fly.take(h, { side = mine, red = w.battle == "red", how = waves.howOf(w), shots = w.shots, reach = w.reach, most = w.most, stack = name,
                                  full = w.endless and fullOf(w, row, side) or nil, turn = w.turn, charge = where.charge, at = where.at, radius = where.radius,
                                  follow = where.follow, first = where.first, holds = where.holds, route = where.route, joins = where.joins, start = row.start })
                    if ahead then turn.arrived(h) end
                    if set then set.groups[h] = true end
                    if set and set.done > behind then M.change(h, z, afterAll(whole, flySide, 1, set.done), flySide, true) end  -- (it was still on its way)
                end
                or w.order == "hunt" and function(h) hunting[h] = { side = mine, wait = 0 } end
                or target == "none" and function(h) going[h] = { zone = w.to } end or nil,
        }
        if ok and w.counts > 0 then up[w.counts] = (up[w.counts] or 0) + 1 end
        if ok and not level.playing() and cutZones.running() then previews[#previews + 1] = sname end
        if ok and w.battle then
            came[name], made[name] = true, made[name] or {}
            table.insert(made[name], sname)
            if w.endless then
                local s = stacks[name] or { total = 0, killed = 0, look = 1, tries = 0, kinds = {} }
                stacks[name] = s
                local kind
                for _, k in ipairs(s.kinds) do
                    if k.row == row.row and k.craft == row.craft then kind = k end
                end
                if not kind then
                    kind = { row = row.row, craft = row.craft, count = 0, most = row.count, names = {}, due = {}, far = {}, lost = 0 }
                    s.kinds[#s.kinds + 1] = kind
                end
                if not only then
                    kind.count, s.total = kind.count + row.count * row.groups, s.total + row.count * row.groups
                end
                table.insert(kind.names, sname)
            end
        end
        if ok then count = count + row.groups else logf("%s: row %d: %s", name, i, tostring(why)) end
    end
    local p, first = where and player.exists() and player.position() or nil, list[1] and list[1].at
    logf("%s sent (%d): %d group(s) in %d row(s)%s, %s%s", name, n, count, #list,
         p and first and string.format(", %.0f from the player", math.sqrt((first.x - p.x) ^ 2 + (first.y - p.y) ^ 2 + (first.z - p.z) ^ 2)) or "",
         onPath and ("along " .. w.path .. ", then ") or "",
         where and string.format("a %s battle card, %s", w.battle, waves.howOf(w))
         or w.order == "hunt" and "after the nearest enemy" or w.order == "goto" and ("to zone " .. w.to) or (target == "player" and "after the player" or ("after #" .. w.tid)))
    return true
end

-- sends wave `name` (a WAVE trigger zone): true, or false and why
function M.send(name)
    local z = trigger and trigger.get(name)
    if not z then return false, "no trigger zone " .. tostring(name) end
    if z.action ~= "wave" then return false, name .. " is not a WAVE zone" end
    local w = waves.decode(z.target)
    if #w.rows == 0 then return false, name .. " has no rows" end
    if (w.enter or w.battle and not w.again) and sent[name] then return false, name .. " has been sent already" end
    launch(name, z, w)
    return true
end

-- (a FLY BY card: its first group was made)
function M.is_sent(name)
    if passing[name] then return passed(passing[name]) > 0 end
    return sent[name] ~= nil
end
-- other orders (settings w) for a group in flight; anew: onto their path at its point, also when it flies that path already
function M.change(h, z, w, side, anew)
    local t = whereOf(w, z, side)
    t.how, t.shots, t.reach, t.most, t.anew = waves.howOf(w), w.shots, w.reach, w.most, anew and t.joins ~= nil
    fly.order(h, t)
end
-- ten times a second for a battle card with a THEN, not while a cutscene plays. happened: battle_events.lua (event, isGone)
function M.advance(name, w, dt, happened)
    local z, thens = trigger.get(name), waves.thens(w)
    if not z then return end
    for _, set in ipairs(sets[name] or {}) do
        local i = set.done + 1
        local n = thens[i]
        if n then
            if happened.due(w, i, set, dt) then
                local level_ = level.current()
                local side = waves.sideOf(w, level.playing() and player.get_team and player.get_team() or level_ and level_.side)
                local new = afterAll(w, side, 1, i)
                logf("%s: THEN %d, %.0f s after %s: %s", name, i, set.t, i > 1 and "the one before it" or "it came", new.how)
                set.done, set.t, set.since = i, 0, nil
                for h in pairs(waves.isChange(n) and set.groups or {}) do
                    if world.flock(h, { quiet = true }) then M.change(h, z, new, side, n.order == "path") end
                end
            end
        end
    end
end

-- a battle card's groups alive or still coming in; its spawners that are done go
function M.alive(name)
    if passing[name] then return (select(2, passed(passing[name]))) end
    local n, left = 0, {}
    for _, s in ipairs(made[name] or {}) do
        local i = spawner.info(s)
        if i and i.groups + i.pending == 0 and i.made >= (i.total or math.huge) then
            fallen[name] = (fallen[name] or 0) + i.killed
            spawner.remove(s)
        elseif i then
            n = n + i.groups + i.pending + math.max(0, (i.total or 0) - i.made - i.pending)
            left[#left + 1] = s
        end
    end
    made[name] = left
    return n
end

-- how many of a battle card's ships are up or on their way in
function M.get_left(name)
    local n = 0
    for _, s in ipairs(made[name] or {}) do
        local i = spawner.info(s)
        if i then n = n + i.alive + math.max(0, (i.total or 0) - i.made) * i.group end
    end
    return n
end
-- ... its flight groups, as handles
function M.get_groups(name)
    local out = {}
    for _, s in ipairs(made[name] or {}) do
        for _, h in ipairs(spawner.groups(s)) do out[#out + 1] = h end
    end
    return out
end
-- a battle card's ships go (nobody shot them down)
function M.remove(name)
    for _, s in ipairs(made[name] or {}) do spawner.remove(s, true) end
    for _, run in ipairs(passing[name] and passing[name].runs or {}) do flyby.remove(run) end
    made[name], stacks[name], passing[name], sets[name] = nil, nil, nil, nil
end

-- a battle card that came, and none of its ships is left (or on its way in). An ENDLESS or FLY BY one: as many were shot down as
-- the stack holds (the lost ones and those that flew off don't count)
function M.is_destroyed(name)
    if passing[name] then return select(3, passed(passing[name])) >= passing[name].total end
    if came[name] == nil then return false end
    local s = stacks[name]
    if s then return s.killed >= s.total end
    return M.alive(name) == 0
end

-- how many of a battle card's ships were shot down so far, all it sent added up
function M.get_killed(name)
    if passing[name] then return (select(3, passed(passing[name]))) end
    if stacks[name] then return stacks[name].killed end
    local n = fallen[name] or 0
    for _, s in ipairs(made[name] or {}) do
        local i = spawner.info(s)
        n = n + (i and i.killed or 0)
    end
    return n
end

-- a FLY BY card that isn't ENDLESS: did all its groups come, and is none here any more (shot down or flown off)?
function M.has_left(name)
    if not passing[name] then return false end
    local n, left = passed(passing[name])
    return n > 0 and left == 0
end

-- ENDLESS: how many ships of a kind are up or on their way in. Its groups that are lost go
local function upOf(k, looks)
    local n, left = 0, {}
    for _, name in ipairs(k.names) do
        local i = spawner.info(name)
        if i then
            n = n + i.alive + (i.pending + math.max(0, (i.total or 0) - i.made)) * i.group
            left[#left + 1] = name
        end
        for _, h in ipairs(i and looks and spawner.groups(name) or {}) do
            local d, p = fly.howFar(h)
            if not d or d <= LOST or p and p <= LOST then
                k.far[h] = nil
            else
                local was = k.far[h] or { t = 0, d = d }
                k.far[h] = was
                was.t = was.t + 1
                if was.t > LOST_AFTER and d > was.d - NEARER then
                    logf("group %x is lost (%.0f away): it goes", h, d)
                    local f = world.flock(h, { quiet = true })
                    k.lost = k.lost + (f and f.alive or 0)
                    world.despawn(h)
                    k.far[h] = nil
                elseif was.t > LOST_AFTER then
                    k.far[h] = nil
                end
            end
        end
    end
    k.names = left
    return n
end
-- ten times a second for an ENDLESS card that came: a new ship for each one gone. may: now (else later)
function M.refill(name, w, dt, may)
    local z, s = trigger.get(name), stacks[name]
    if not (z and s) then return end
    M.alive(name)  -- (its spawners that are done go)
    s.look = s.look - dt
    local looks = s.look <= 0
    if looks then s.look = 1 end
    local ready, list = false, {}
    for _, k in ipairs(s.kinds) do
        for i, t in ipairs(k.due) do k.due[i] = t - dt end
        local n = upOf(k, looks)
        local gone = k.count - n - #k.due
        for _ = 1, gone do
            k.due[#k.due + 1] = AGAIN_AFTER
            if k.lost > 0 then k.lost = k.lost - 1 else s.killed = s.killed + 1 end
        end
        if gone > 0 and game.is_developer() then
            logf("%s: craft %x: %d of %d up, %d of the stack shot down so far, the next in %g s", name, k.craft, n, k.count, s.killed, AGAIN_AFTER)
        end
        -- (the oldest first)
        if k.due[1] and k.due[1] <= 0 then ready = true end
        local come = 0
        while k.due[come + 1] and k.due[come + 1] <= TOGETHER do come = come + 1 end
        k.come = come
        while come > 0 do
            list[#list + 1] = { craft = k.craft, count = math.min(come, k.most), groups = 1, row = k.row }
            come = come - k.most
        end
    end
    if not (ready and may) then return end
    s.tries = s.tries + dt
    if launch(name, z, w, list, s.tries < HIDE_FOR) then
        s.tries = 0
        for _, k in ipairs(s.kinds) do table.move(k.due, k.come + 1, #k.due + k.come, 1) end
    end
end

-- GO TO: each group's leader rides a hidden path to the zone (from where it appeared to a point on a ring round the
-- zone's middle), rides that ring for HOLD seconds, then is let go after the player (the game's own AI fights). Riding a path is what holds a
-- flight group on course: moving its leader by hand (world.set_position) lost to its own idle patrol, which wandered off.
local function drop(h, g)
    fly.dropPaths(g)
    going[h] = nil
end

local wait = 0
local clock = 0
events.on("update", function(dt)
    if next(going) == nil then return end
    clock = clock + (dt or 0)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    for h, g in pairs(going) do
        local z = trigger.get(g.zone)
        local f = world.flock(h, { quiet = true })
        if not (z and f and (f.alive or 1) > 0) then
            drop(h, g)
        elseif not g.approach and not g.loop then
            g.speed = (f.speed and f.speed > 0) and f.speed or fly.SPEED  -- (just made)
            local ok, why = fly.rideTo(h, g, f, z)
            if not ok then
                logf("group %x: can't fly to %s (%s)", h, g.zone, tostring(why))
                drop(h, g)
            end
        elseif g.approach then
            if fly.isThere(h, g) then
                local ok, why = fly.circle(h, g)
                if ok then
                    g.fightAt = clock + HOLD
                    logf("group %x reached %s: it circles there (radius %d) for %g s", h, g.zone, fly.RING, HOLD)
                else
                    logf("group %x: can't circle %s (%s)", h, g.zone, tostring(why))
                    drop(h, g)
                end
            end
        elseif g.fightAt and clock >= g.fightAt then
            path.stop(h)  -- (off its ring, or the path would keep placing it)
            local ok, why = ai.attack(h, "player")
            if group and group.release then group.release(h) end
            logf("group %x at %s goes after the player%s", h, g.zone, ok and "" or (": " .. tostring(why)))
            drop(h, g)
        end
    end
end)

-- HUNT (ORDERS: ATTACK THE NEAREST ENEMY)
events.on("update", function(dt)
    dt = dt or 0
    if next(hunting) == nil or dt <= 0 then return end
    local p = player.exists() and player.position() or nil
    local playerSide = player.get_team and player.get_team() == "imperial" and 2 or 1
    for h, g in pairs(hunting) do
        g.wait = g.wait - dt
        if g.wait <= 0 then
            g.wait = HUNT_STEP
            local f = world.flock(h, { quiet = true })
            if not f then
                hunting[h] = nil
            elseif not (g.target and g.target ~= "player" and fly.isUp(g.target)) then
                local t = fly.nearestEnemy(g.side, f.x, f.y, f.z) or (g.side ~= playerSide and "player" or nil)
                if t and t ~= g.target then
                    local ok, why = ai.attack(h, t)
                    if not ok then logf("group %x: no attack order (%s)", h, tostring(why)) end
                elseif not t and (g.target or not g.angle) then
                    g.angle = p and math.atan(f.x - p.x, f.z - p.z) or 0
                    logf("group %x: no enemy left, it flies with the player", h)
                end
                g.target = t
                g.speed = f.speed and f.speed > 0 and f.speed or fly.SPEED
            end
        end
        if hunting[h] and not g.target and g.angle and p then  -- (its leader goes round them, the fighters follow it)
            g.angle = g.angle + g.speed / WITH_PLAYER * dt
            world.set_position(h, { x = p.x + math.sin(g.angle) * WITH_PLAYER, y = p.y + 60, z = p.z + math.cos(g.angle) * WITH_PLAYER })
        end
    end
end)

-- the player is made again: an order after their old craft is given again
events.on("player_respawn", function()
    for _, g in pairs(hunting) do
        if g.target == "player" then g.target, g.wait = nil, 0 end
    end
end)
-- the battle cards' targets, looked at once a second: where one was when it is destroyed before its card goes off
local lookWait = 0
events.on("update", function(dt)
    lookWait = lookWait - (dt or 0)
    if lookWait > 0 or not (level.playing() or editor and editor.is_scene_playing and editor.is_scene_playing()) then return end
    lookWait = 1
    for _, z in ipairs(trigger.list()) do
        local w = z.action == "wave" and waves.decode(z.target) or nil
        local function note(id)
            local s = placedById(id)
            local at = s and fly.placeOf(math.tointeger(s.handle))
            if at then seen[id] = { side = waves.unitSide(s), at = at } end
        end
        if w and w.battle and w.order == "target" and (w.again or w.endless or w.next or not sent[z.name]) then note(w.tid) end
        for _, n in ipairs(w and waves.thens(w) or {}) do if n.tid then note(n.tid) end end
    end
end)

local function reset()
    for _, g in pairs(going) do fly.dropPaths(g) end
    fly.reset()
    for _, s in pairs(passing) do
        for _, run in ipairs(s.runs) do flyby.remove(run) end
    end
    sent, made, fallen, came, stacks, passing, sets, going, hunting, seen, clock, due, previews, up = {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, 0, {}, {}, {}
end
-- every battle card's ships go and nothing of them is left to do (a challenge is over)
function M.clear()
    for name in pairs(made) do M.remove(name) end
    reset()
end
events.on("level_play", reset)
events.on("level_stop", reset)  -- (the editor's PLAY after a test flight begins anew)
pcall(events.on, "mission_preview", function(what) if what == "stop" then reset() end end)  -- (the editor's PLAY)
events.on("level_end", reset)

-- a cutscene's own WAVE zones
events.on("cutscene_start", function(n)
    due, cutClock = {}, 0
    for _, z in ipairs(trigger.list()) do
        if z.action == "wave" and cutZones.of(z.name) == n then
            due[#due + 1] = { name = z.name, at = waves.decode(z.target).at }
        end
    end
end)
events.on("update", function(dt)
    if #due == 0 or not cutZones.running() then return end
    cutClock = cutClock + (dt or 0)
    for i = #due, 1, -1 do
        if cutClock >= due[i].at then
            local ok, why = M.send(table.remove(due, i).name)
            if not ok then logf("cutscene: %s", tostring(why)) end
        end
    end
end)
events.on("cutscene_end", function()
    due = {}
    if #previews > 0 then up = {} end
    for _, name in ipairs(previews) do spawner.remove(name, true) end
    previews = {}
end)

-- the mission graph's SEND WAVE (cutscene.cpp)
-- (pcall: an engine from before SEND WAVE doesn't know the event)
pcall(events.on, "send_wave", function(name)
    local ok, why = M.send(name)
    if not ok then logf("send_wave: %s", tostring(why)) end
end)

return M
