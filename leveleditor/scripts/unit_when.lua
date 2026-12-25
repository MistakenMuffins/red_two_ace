-- WHEN cards on placed units (core.unit_when, 2026-12-24) in a play: a TEST FLIGHT, a REAL PLAY, a mission and the editor's
-- PLAY. battle_when.lua says when a card's moment is, as for the battle cards; here is what happens then:
--   appear   until then the unit is put away (world.stash), its hard points with it: not there yet, so no card counts it
--            as destroyed (unit_watch.lua). Then world.unstash makes it again where it is placed, under the same id
--   move     until then it rides its path at speed 0; then at the speed it had. A train: train.go
-- Then its THEN cards, one after the other (unit_orders.lua); without a WHEN card from its sequence's start.
-- Its LOCKED card holds from the start of the play: unit_lock.lua.
-- Another sequence's unit waits until a sequence it is in runs. Once a play. STOP brings everything back (the engine).
--
--   units.start(playing)          a play begins or ends
--   units.hold()                  each frame
--   units.look(due, isIn, seq, dt, happened)    ten times a second: due(card, w, at) = is its moment here; isIn(id), seq: the running
--                                 sequence; dt: seconds since the last look, nil: the clock doesn't run (a cutscene); happened: battle_events.lua
--   units.list                    this play's cards: { { name, id, path, w, done, ... }, ... }

local uw = require("core.unit_when")
local waves = require("core.waves")
local Seq = require("core.sequences")
local objectives = require("objectives")
local attack = require("attack")
local train = require("train")
local orders = require("unit_orders")
local lock = require("unit_lock")

local WAKE = 5         -- seconds a flight group has to come in, its fighters woken then
local FLOCK = 0x87

local M = { list = {} }
local waking = {}      -- placed id -> seconds left
local ready = false    -- the units are held

local function logf(...) log("unit cards: " .. string.format(...)) end
local function whole(v) return math.tointeger(tonumber(v)) end

function M.start(playing)
    M.list, waking, ready = playing and uw.all() or {}, {}, false
    for id in pairs(Seq.held) do Seq.held[id] = nil end
    orders.reset()
    lock.reset()
    if #M.list == 0 then return end
    local parts = {}  -- placed id -> the ids of its hard points
    for _, p in ipairs(world.get_placed("hardpoint")) do
        local parent = whole(p.script.parent) or 0
        parts[parent] = parts[parent] or {}
        table.insert(parts[parent], whole(p.id))
    end
    for _, c in ipairs(M.list) do
        if c.id then
            c.ids = { c.id }
            local i = 1
            while c.ids[i] do  -- (a hard point can have its own)
                for _, id in ipairs(parts[c.ids[i]] or {}) do
                    if #c.ids < 64 then c.ids[#c.ids + 1] = id end
                end
                i = i + 1
            end
            for _, id in ipairs(c.w.when and c.w.does == "appear" and c.ids or {}) do Seq.held[id] = (Seq.held[id] or 0) + 1 end  -- (core.sequences leaves it away too)
        end
    end
end

function M.hold()
    if #M.list == 0 or not (level.playing() or editor.is_scene_playing and editor.is_scene_playing()) then return end
    if not ready then
        ready = true
        logf("%d card(s) wait", #M.list)
    end
    for id in pairs(Seq.held) do world.stash(id) end  -- (one already away: nothing)
    for _, c in ipairs(M.list) do
        if c.id and not c.done and c.w.when and c.w.does == "move" then
            local f = orders.rideOf(c.id)
            if f and f.speed ~= 0 then
                c.speed = f.speed
                path.set_speed(f.target, 0)
            end
        end
        orders.hold(c)
    end
end

local function go(c)
    c.done = true
    if not c.w.when then return end
    if c.path then
        local ok, why = train.go(c.path)
        return logf("the train on %s sets off%s", c.path, ok and "" or ": " .. tostring(why))
    end
    if c.w.does == "move" then
        local f = orders.rideOf(c.id)
        if f and c.speed then path.set_speed(f.target, c.speed) end
        return logf("#%d %s", c.id, f and "sets off" or "has no path to ride")
    end
    for _, id in ipairs(c.ids) do
        Seq.held[id] = Seq.held[id] > 1 and Seq.held[id] - 1 or nil
        if not Seq.held[id] then
            local ok, why = world.unstash(id)
            waking[id] = WAKE
            logf("#%d appears%s", id, ok and "" or ": " .. tostring(why))
        end
    end
    objectives.arrived()  -- (it goes to its spot of the running sequence)
end

-- where card c's unit stands: the middle of an ENTER's box
local function placeOf(c, seq)
    if c.path then
        local h = train.car(c.path, 1)
        return h and world.info(h)
    end
    return seq and Seq.loadSpots(seq)[c.id] or c
end

-- its THENs, and what they made it do
local function advance(c, dt, happened)
    c.at = c.at or { i = 1, t = 0 }
    local n = waves.thens(c.w)[c.at.i]
    if n and happened.due(c.w, c.at.i, c.at, dt) then
        orders.give(c, n)
        c.at = { i = c.at.i + 1, t = 0 }
    end
    if c.id then orders.look(c, dt) end
end

function M.look(due, isIn, seq, dt, happened)
    for _, c in ipairs(M.list) do
        lock.look(c, happened)
        if not c.done and (c.path or isIn(c.id)) then
            local at = (not waves.has(c.w, "enter") or c.w.there) and c or placeOf(c, seq)
            if at and due(c, c.w, at) then go(c) end
        elseif c.done and dt and c.w.next and (c.path or isIn(c.id)) then
            advance(c, dt, happened)
        end
    end
    if next(waking) == nil then return end
    for _, s in ipairs(world.spawned()) do
        local id = whole(s.id)
        if id and waking[id] then
            local f = s.class == FLOCK and world.flock(s.handle, { quiet = true })
            if s.class ~= FLOCK then
                waking[id] = nil
            elseif f and (f.alive or 0) > 0 then
                attack.wake(s.handle)
                waking[id] = nil
            end
        end
    end
    for id, left in pairs(waking) do waking[id] = left > 0.1 and left - 0.1 or nil end
end

events.on("player_respawn", function() for _, c in ipairs(M.list) do orders.respawned(c) end end)

return M
