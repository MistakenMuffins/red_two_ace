-- WHEN the level editor's battle cards come (2026-12-24; core.waves "when", wave.lua makes the ships):
--   nothing clipped on   with the play: a TEST FLIGHT, a REAL PLAY or a mission at once (its intro shows them), the editor's
--                        PLAY when its clock starts. In a later sequence: when that begins
--   ENTER                the first time the player is in the box round the card, or round the place `there`, that reaches
--                        `area` to each side, up and down: SETTLE seconds with no cutscene on
--                        With units to watch (`who`): once `whoN` of their ships were in the box (arrivals.lua), in the
--                        editor's PLAY too; ENDLESS and FLY BY: while so many are in it
--                        `again`: once more each time they come in, after they were outside with none of its ships left
--                        `near`: the box goes along with that unit; while it isn't there nobody is in it
--                        `gone`: once they were in the box and none of them has been in it for CLEAR seconds (who is destroyed is gone too)
--   TIMER                `time` seconds on the mission clock (cutscene.mission_time: it waits in PAUSE and cutscenes, and is
--                        gone at STOP), counted from its sequence's start. A map without mission events has no such clock
--                        when it is flown: then one of our own, which goes the same way. `again`: every `time` seconds, but not while
--                        that would put more than waves.REPEAT_MAX_GROUPS of its groups in the air
--   EVENT                `delay` seconds after what it waits for (battle_events.lua), on the same clock; not while a cutscene
--                        plays. Two that wait for each other: neither comes. One that waits for nothing: never
--   several of them      the first that is due; with `all` once every one is (ENTER: while the player is in the box)
-- A card on its own (core.waves "cue") has no ships: at its moment it plays its clips, not during a cutscene; a repeating TIMER
-- plays them each time, a repeating ENTER too, but not sooner than CUE_REST after the last time.
-- `endless`: one dies, one replaces it (wave.lua refill). With ENTER (alone, or with `all`) only while the player is in
-- the box: out of it nobody new comes, back in it goes on.
-- A FLY BY card with ENTER goes off with the play too: core.flyby itself waits until the player is in the box, and sends nobody
-- new while they are out of it. Only while its sequence runs.
-- THEN (its ships get other orders): wave.lua advance, by the same clock.
-- The WHEN cards on red objective cards go the same way: goal_when.lua.
-- On a challenge map (2026-12-24) an EVENT can wait for a wave. A card that comes with a wave (core.wave_battles) and is ENDLESS gets
-- nobody new once that wave is over; is the wave skipped, its red ships go and those still to come don't.
--
--   local cards = require("battle_when")
--   cards.is_done(name)   did this battle card's moment come in this play, or something else send it?     cards.stop()   nothing comes any more (a challenge is over)
--
-- Once a play, unless `again`. What a card sets off (clips): battle_clips.lua.

local wave = require("wave")
local waves = require("core.waves")
local cutZones = require("core.cut_zones")
local Seq = require("core.sequences")
local objectives = require("objectives")
local happened = require("battle_events")
local clips = require("battle_clips")
local units = require("unit_when")
local arrivals = require("arrivals")
local goalWhens = require("goal_when")
local waveCards = require("core.wave_battles")

local M = {}

local STEP = 0.1              -- seconds between looks
local SETTLE = 0.25
local CLEAR = 1               -- `gone`: seconds the box has to be empty
local CUE_REST = 10           -- a card on its own with a repeating ENTER: seconds before the player can set it off again

local on = nil       -- "play", "preview" (the editor's PLAY) or nil
local wait = 0
local own = nil      -- seconds the player has had control, not counting cutscenes and PAUSE (nil: not yet)
local onOwn = false  -- the TIMERs and the EVENTs' delays go by it: there is no mission clock
local cards = {}     -- zone name -> { from = the clock when its sequence began, beats = times due so far, inside = seconds, happened = its EVENT did,
                     -- since = the clock when it did, came = the units an ENTER watches (arrivals.lua),
                     -- was = they were in the box, clear = seconds it is empty since (`gone`),
                     -- off = a repeating ENTER went off: true, they have to leave first, false, they did; over = its wave is, rest = seconds a card on its own still waits }

local function start(what)
    on, wait, cards, own, onOwn = what, 0, {}, nil, false
    happened.reset(what ~= nil)
    clips.reset()
    units.start(what ~= nil)
    goalWhens.start(what ~= nil)
end
events.on("level_play", function() start("play") end)
for _, e in ipairs({ "level_stop", "level_end" }) do events.on(e, function() start(nil) end) end
events.on("mission_preview", function(what)
    if what == "start" then start("preview") elseif what == "stop" then start(nil) end
end)

function M.is_done(name) return cards[name] ~= nil and cards[name].done == true or wave.is_sent(name) end
function M.stop() if on then start(nil) end end

local function cardsOfWave(n, fn)
    for _, c in ipairs(on and waveCards.of(math.floor(n)) or {}) do
        cards[c.name] = cards[c.name] or {}
        fn(cards[c.name], c)
    end
end
events.on("challenge_wave_start", function(n) cardsOfWave(n, function(c) c.over = nil end) end)
events.on("challenge_wave_end", function(n, _, _, how)
    cardsOfWave(n, function(c, card)
        c.over = true
        if how == "skipped" and card.w.battle == "red" then
            c.done = true
            wave.remove(card.name)
        end
    end)
end)

-- the running sequence: is this zone in it, is this placed id, its number; nil: it isn't known yet
local function sequenceNow()
    local function all() return true end
    local level_ = level.current()
    if Seq.count() <= 1 or level_ and level_.type == "challenge" then return all, all end  -- (a challenge map runs waves, no sequences)
    local n, count
    if on == "preview" then n, count = tonumber(level.get_editor_data(Seq.VIEW_KEY) or "1") or 1, 2
    else n, count = objectives.sequence() end
    if not n or (count or 1) <= 1 then return nil end
    local map, d = Seq.loadZones(), Seq.load()
    return function(name) return Seq.zoneIn(map, name, n) end, function(id) return Seq.isIn(d, id, n) end, n
end

local function send(name)
    local ok, why = wave.send(name)
    if not ok then log("battle: " .. tostring(why)) end
end

local function boxOf(z, w)
    if w.near then return arrivals.box(w.near, w.area) end
    local at = w.there or z
    return { x = at.x, y = at.y, z = at.z, hx = w.area, hy = w.area, hz = w.area }
end
local function playerAt() return on == "play" and player.exists() and player.position() or nil end
local function isInside(z, w, c, scene)
    if #w.who > 0 then
        if scene then return false end
        c.came = arrivals.look(c.came, w.who, boxOf(z, w))
        return c.came.inside >= (arrivals.need(c.came, w.whoN) or math.huge)
    end
    local p = not scene and playerAt()
    return p and arrivals.is_in(p, boxOf(z, w)) or false
end
-- `gone`: were they in the box, and is none of them now? isIn: isInside's answer
local function isClear(z, w, c, scene, isIn)
    if scene then return false end
    local empty
    if #w.who > 0 then
        c.was = c.was or c.came.n >= (arrivals.need(c.came, w.whoN) or math.huge)
        empty = c.came.inside == 0
    else
        c.was = c.was or (c.inside or 0) >= SETTLE
        empty = not isIn and playerAt() ~= nil
    end
    -- (the unit the box goes along with is gone itself: that clears nothing)
    c.clear = c.was and empty and boxOf(z, w) and (c.clear or -STEP) + STEP or nil
    return (c.clear or 0) >= CLEAR
end

-- a repeating ENTER: is what it set off last over?
local function isOver(z, w, c)
    if w.battle == "cue" then return (c.rest or 0) <= 0 end
    return wave.alive(z.name) == 0
end

-- is the moment of the WHEN card w here? z: where its box is; c: what is kept of it in this play
local function isDue(z, w, c, clock, scene)
    if not w.when then return true end
    local any, all = false, true
    local function add(isTrue) any, all = any or isTrue, all and isTrue end
    if waves.has(w, "timer") then
        if clock then c.from = c.from or clock < 1 and 0 or clock end
        local isTrue = clock ~= nil and clock - c.from >= w.time * ((c.beats or 0) + 1)
        if isTrue and w.again then c.beats = (c.beats or 0) + 1 end
        add(isTrue)
    end
    if waves.has(w, "enter") then
        local isIn = isInside(z, w, c, scene)
        c.inside = isIn and (c.inside or -STEP) + STEP or nil
        if w.gone then add(isClear(z, w, c, scene, isIn))
        elseif w.again and c.off ~= nil then
            if c.off and not isIn and not scene and (#w.who > 0 or player.exists()) and isOver(z, w, c) then c.off = false end
            add(not c.off and (c.inside or 0) >= SETTLE)
        elseif #w.who > 0 then add(not scene and c.came.n >= (arrivals.need(c.came, w.whoN) or math.huge))
        else add((c.inside or 0) >= SETTLE) end
    end
    if waves.has(w, "event") then
        c.happened = c.happened or happened.event(w)
        if c.happened and not scene and clock then c.since = c.since or clock end
        add(c.happened and not scene and (w.delay == 0 or c.since ~= nil and clock ~= nil and clock - c.since >= w.delay))
    end
    if w.all then return all end
    return any
end
local function look(z, w, c, clock, scene)
    if w.when == "enter" and w.how == "flyby" and #w.who == 0 and not (w.near or w.gone) and c.off == nil then
        if on ~= "play" then return end
    elseif not isDue(z, w, c, clock, scene) then
        return
    end
    if w.again and w.when == "enter" then
        c.off = true
    elseif w.again then
        local more = waves.groupsOf(w)
        if wave.alive(z.name) + more > math.max(waves.REPEAT_MAX_GROUPS, more) then return end
    else
        c.done = true
    end
    send(z.name)
end

local FLYING_IN = 8  -- player.get_state(): the game's fly-in, before the player has control
-- the clock the cards go by, nil: none yet
local function clockNow()
    local clock = cutscene.mission_time()
    if (clock == nil) ~= onOwn and (clock or own) then
        onOwn = clock == nil
        for _, c in pairs(cards) do c.from, c.since = nil, nil end
        for _, l in ipairs({ units.list, goalWhens.list }) do
            for _, c in ipairs(l) do c.from, c.since = nil, nil end
        end
        if onOwn then log("battle: no mission clock on this map: the TIMER cards count on one of their own") end
    end
    return clock or own
end

events.on("update", function(dt)
    if not on then return end
    units.hold()
    if on == "play" and not cutscene.playing() and (own or player.exists() and player.get_state() ~= FLYING_IN) then own = (own or 0) + (dt or 0) end
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = math.max(0, wait + STEP)  -- (what a frame was late comes off the next: the THENs' seconds are counted in looks)
    local list, zones = {}, {}
    for _, z in ipairs(trigger.list()) do
        local w = z.action == "wave" and not cutZones.of(z.name) and waves.decode(z.target) or nil
        if w and w.battle then list[z.name], zones[#zones + 1] = w, z end
    end
    if #zones == 0 and #units.list == 0 and #goalWhens.list == 0 then return end
    for _, l in ipairs({ units.list, goalWhens.list }) do
        for _, c in ipairs(l) do list[c.name] = c.w end
    end
    local isIn, isUnitIn, seq = sequenceNow()
    happened.look(list, seq)
    if not isIn then return end
    local clock, scene = clockNow(), cutscene.playing()
    units.look(function(c, w, at) return isDue(at, w, c, clock, scene) end, isUnitIn, seq, clock ~= nil and not scene and STEP or nil, happened)
    goalWhens.look(function(c, w, at) return isDue(at, w, c, clock, scene) end, function(n) return not seq or n == seq end)
    for _, z in ipairs(zones) do
        local w = list[z.name]
        local c = cards[z.name] or {}
        cards[z.name] = c
        if w.how == "flyby" then
            local waits = w.endless and (#w.who > 0 or w.near) and waves.staysInside(w) and not isInside(z, w, c, scene)
            wave.hold(z.name, waits or not isIn(z.name) or w.endless and c.over or false)
        end
        if w.battle == "cue" then
            c.rest = math.max(0, (c.rest or 0) - (scene and 0 or STEP))
            if isIn(z.name) and not c.done and not scene and isDue(z, w, c, clock, scene) then
                c.done = not w.again
                if w.when == "enter" then c.off, c.rest = true, CUE_REST end
                clips.play(w)
            end
        elseif isIn(z.name) then
            -- (the mission graph's SEND WAVE may have been first)
            if w.again and w.when == "enter" and c.off == nil and wave.is_sent(z.name) then c.off = true end
            if not c.done and (w.again or not wave.is_sent(z.name)) then look(z, w, c, clock, scene) end
            if clock and not scene and waves.changes(w) then
                wave.advance(z.name, w, STEP, happened)
            end
            if w.endless and not scene and (own or on == "preview") then
                wave.refill(z.name, w, STEP, not c.over and (not waves.staysInside(w) or isInside(z, w, c, scene)))
            end
        end
        if clock and not scene and w.battle ~= "cue" then clips.look(z.name, w) end
    end
end)

return M
