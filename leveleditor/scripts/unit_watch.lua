-- Which of the level's placed units were there, are there and are destroyed in this play (2026-12-24). A unit counts as
-- destroyed only once it was there: one that comes later (HIDDEN FOR CUTSCENE, put away by world.stash: another sequence's,
-- a group ATTACK takes away during a cutscene) is not destroyed before it came. The objective cards (objectives.lua) and the
-- EVENT cards (battle_events.lua) both go by it. For TEST FLIGHT, REAL PLAY, a mission and the editor's PLAY.
--
--   local watch = require("unit_watch")
--   watch.add(id)            placed id `id` is looked at from now on (state and count do it too), LOOK times a second
--   watch.state(id)          "up"      it is there and stands
--                            "coming"  it isn't there yet, or was put away for now: neither standing nor destroyed
--                            "down"    it was there and is destroyed (an AT-AT: has fallen)
--                            "left"    it left the battle (unit_orders.lua): neither standing there nor destroyed
--                            "out"     it doesn't come: deleted from the level, or the game couldn't make it
--   watch.leave(id)          it leaves now: what of it stands stays so in count
--   watch.count(id)          standing, in all: a flight group's fighters, else 1 (coming: all standing; out: 0, 0)
--   watch.ships(id)          where its ships are: { { key, x, y, z }, ... } and its handle; nil: it isn't there (yet)
--   watch.unit(id)           its world.spawned entry, nil: not there

local LOOK = 0.1   -- seconds between looks
local GONE = 0.5   -- seconds a unit must be missing to be destroyed: one that is made again is away for a moment
local LATE = 10    -- seconds without a cutscene a unit nobody holds back has to appear
local FLOCK = 0x87

local M = {}
local on = false
local wait = 0
local units = {}   -- placed id -> { state, looks = in a row it stood there, seen, missing = seconds, alive, size, unit }
local hidden = {}  -- placed id -> true: HIDDEN FOR CUTSCENE, it may come at any time

local function start(playing)
    on, wait, units, hidden = playing, 0, {}, {}
    if not playing or not world.get_placed then return end
    for _, p in ipairs(world.get_placed("hidden")) do hidden[math.tointeger(p.id)] = true end
end
events.on("level_play", function() start(true) end)
for _, e in ipairs({ "level_stop", "level_end" }) do events.on(e, function() start(false) end) end
events.on("mission_preview", function(what)
    if what == "start" then start(true) elseif what == "stop" then start(false) end
end)

-- true: it stands, false: dead but still there, nil: not there (a flight group: its fighters are still coming in, or gone)
local function stands(u, s)
    local h = math.tointeger(s.handle)
    if s.class == FLOCK then
        local f = world.flock(h, { quiet = true })
        if not f or (f.alive or 0) == 0 then return nil end
        u.alive, u.size = f.alive, math.max(u.size, f.count or 0, f.alive)
        return true
    end
    local i = world.info(h)
    if not i then return nil end
    return not i.down and (i.health == nil or i.health > 0)
end

local function look(dt)
    local placed, away = {}, {}
    for _, s in ipairs(world.spawned()) do
        local id = math.tointeger(s.id)
        if id and units[id] then placed[id] = s end
    end
    for _, id in ipairs(world.stashed and world.stashed() or {}) do away[math.tointeger(id)] = true end
    local scene = cutscene.playing()
    for id, u in pairs(units) do
        local s = placed[id]
        if u.state == "left" then goto next end
        local up = nil
        if s then up = stands(u, s) end
        u.unit = s
        if up then
            -- (two looks in a row: a HIDDEN FOR CUTSCENE unit is there for a frame before the engine takes it away)
            u.looks, u.missing, u.state = u.looks + 1, 0, "up"
            u.seen = u.seen or u.looks > 1
        elseif away[id] then
            u.looks, u.missing, u.seen, u.state = 0, 0, false, "coming"
        else
            u.looks = 0
            -- (a cutscene's START RESET makes the placed units again: nobody is missed while it plays)
            if not scene then u.missing = u.missing + dt end
            if u.seen then
                if up == false or u.missing >= GONE then u.state = "down" end
            else
                u.state = (hidden[id] or u.missing < LATE) and "coming" or "out"
            end
        end
        ::next::
    end
end

events.on("update", function(dt)
    if not on or next(units) == nil then return end
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = LOOK
    look(LOOK)
end)

-- a save state from before a unit came: it isn't there yet, not destroyed
events.on("state_loaded", function()
    local there = {}
    for _, s in ipairs(world.spawned()) do if s.id then there[math.tointeger(s.id)] = true end end
    for id, u in pairs(units) do
        if u.state == "up" and not there[id] then u.seen, u.looks, u.missing, u.state = false, 0, 0, "coming" end
    end
end)

function M.add(id)
    units[id] = units[id] or { state = "coming", looks = 0, seen = false, missing = 0, size = 1 }
    return units[id]
end
function M.state(id) return M.add(id).state end
function M.leave(id)
    local u = M.add(id)
    u.state, u.unit = "left", nil
end
function M.unit(id) return M.add(id).unit end
function M.ships(id)
    local u = M.add(id)
    if not (u.seen and u.state == "up" and u.unit) then return nil end
    local h = math.tointeger(u.unit.handle)
    if u.unit.class ~= FLOCK then
        local i = world.info(h)
        return i and { { key = id, x = i.x, y = i.y, z = i.z } }, h
    end
    local f = world.flock(h, { quiet = true })
    if not f then return nil end
    local out = {}
    for _, m in ipairs(f.members or {}) do out[#out + 1] = { key = m.object, x = m.x, y = m.y, z = m.z } end
    return out, h
end
function M.count(id)
    local u = M.add(id)
    if u.state == "out" then return 0, 0 end
    if u.state == "down" then return 0, u.size end
    return (u.state == "up" or u.state == "left") and u.alive or u.size, u.size
end

return M
