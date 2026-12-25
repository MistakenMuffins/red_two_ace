-- OBJECTIVES (2026-12-18, thread "Design the medal system", step M1): runs a regular custom mission's objectives and
-- lose rules (core.objectives: level.json editor_data "objectives" / "lose"; the level editor's OBJECTIVES & MEDALS
-- window writes them). Only while the level is played (from the menus, or the editor's FLY / TEST FLIGHT), and only
-- when the level has objectives or lose rules; challenge maps run their own (challenge.lua).
--
-- The clock is the mission graph's (cutscene.mission_time: 0 = the player gets control; cutscenes and pauses don't
-- count). Every STEP each objective still open is checked (core.objectives lists the types). The pause screen shows
-- them (level.set_objective, the first 5: primaries first; a done one gets the tick). WON: every primary done.
-- LOST: a primary fails (its FAIL TEXT), out of lives (lose "lives"), or the mission time limit (lose "time"). Then
-- MISSION COMPLETE / MISSION FAILED and the reason in the middle of the screen, and after END_DELAY the award screen
-- (level.win / level.lose) with the reason, each objective DONE / FAILED / MISSED, the time and the kills. In an
-- editor test flight a toast shows instead and the test stops.
-- Scripts in leveleditor\scripts mark SCRIPT objectives: require("objectives").done(id) / .fail(id [, text]).
-- SEQUENCES (2026-12-19, dark UI plan step 6; core.sequences): a level in parts. Only the running sequence's objectives
-- are checked and shown; their time limits count from its start. Its primaries all done: its END CUTSCENE, then the
-- next sequence's objects (the ones not in it put away, the ones in both made again as placed unless they KEEP ITS
-- STATE), its START CUTSCENE, its objectives. The last one done = won. A mission starts at sequence 1, every play from
-- the level editor at the sequence it shows. require("objectives").next_sequence() skips on (Keypad Enter in the editor).
-- OBJECTIVE CARDS (2026-12-19, dark UI plan step 7): DESTROY COUNT counts kills of a kind / side after its card
-- shows; PROTECT may have ALLOWED LOSSES; a card ticked SHOWS AFTER THE ONE BEFORE is hidden (not checked) until the
-- goal card before it in its sequence is over, and its time counts from then; DESTROY / PROTECT on a flight group or
-- flock count its crafts. Red cards fail the mission at once: MUST SURVIVE (a target down), STAY INSIDE (out of the
-- zone 5 s after being in it), TIME LIMIT; ALL SEQUENCES ones in every sequence. They are never goals.
-- GOALS ON BATTLE CARDS (2026-12-24): DESTROY, COUNT, PROTECT and MUST SURVIVE on a stack count its ships by what wave.lua says
-- was shot down; before they came all of them stand. A stack without an end (ENDLESS, a repeating TIMER): COUNT and PROTECT
-- count on and on, a DESTROY is done as an EVENT's line to it is. Ships of a FLY BY that flew off can't be destroyed any more
-- REACH and STAY INSIDE with targets (2026-12-24) watch those units instead of the player (arrivals.lua)
-- RED CARDS WITH WHEN CARDS (2026-12-24, goal_when.lua) count only from their moment on, or until it: before it (after it) nothing of them
-- is checked or shown. What was lost before doesn't count, a TIME LIMIT's seconds begin then
-- AREAS THAT GO ALONG WITH A UNIT (2026-12-24, core.objectives "on"): REACH, STAY INSIDE, KEEP OUT; the zone only says how big
-- A TIME LIMIT that counts shows its time left at the top of the picture (the shortest one)
-- A BATTLE CARD's EVENT (2026-12-24) asks is_done(key) here. The editor's PLAY runs no objectives: there it is worked out for
-- the cards that can be done without a player (PREVIEW_TYPES), from the start of the PLAY.
-- Logs: tag "objectives:" in lua.log. Edit the numbers below and press Ctrl+R.

local O = require("core.objectives")
local okSeq, Seq = pcall(require, "core.sequences")
local defaultAi = require("default_ai")
local objectScripts = require("core.object_scripts")
local watch = require("unit_watch")
local arrivals = require("arrivals")
local waves = require("core.waves")
local whens = require("goal_when")
-- core.destroy reads the targets (placed ids, parts); a build without it gets a small stand-in (whole objects and
-- part numbers only)
local okDestroy, destroy = pcall(require, "core.destroy")
if not okDestroy then
    destroy = {
        parse = function(text)
            local out = {}
            for e in string.gmatch(tostring(text or ""), "[^/%s]+") do
                local id, part = string.match(e, "^(%d+):?([%w_]*)$")
                id = tonumber(id)
                if id and id > 0 then out[#out + 1] = { id = math.tointeger(id), part = part ~= "" and part ~= "whole" and part or nil } end
            end
            return out
        end,
        placed = function(id)
            for _, s in ipairs(world.spawned()) do if s.id == id then return s end end
        end,
        parts_of = function(h, part)
            local out, n = {}, tonumber(part)
            for _, p in ipairs(world.parts and world.parts(h) or {}) do
                if p.handle and not p.gone and (part == "parts" or p.index == n) then out[#out + 1] = p.handle end
            end
            return out
        end,
    }
end

local STEP = 0.25        -- seconds between checks
local END_DELAY = 4      -- seconds from the result to the award screen
local SCAN_MAX = 512     -- world.objects' most
local CONTROL_WAIT = 12  -- seconds after the craft is there with no mission clock (the fly-in) before our own clock starts
local OUTSIDE_SECS = 5   -- STAY INSIDE: seconds out of the zone before the mission fails
local LOST_SECS = 1      -- REACH with units: seconds too few of them must be left before it fails (one made again is away for a moment)
local NO_END = 1000000   -- the ships of a stack without an end
local CLOCK, LOW = "time_limit", 30   -- the TIME LIMIT's panel; red from so many seconds on
local FLOCK = 0x87       -- a flight group / flock's invisible leader (its crafts count, world.flock)

local function logf(fmt, ...) log("objectives: " .. string.format(fmt, ...)) end

local S              -- this run's state
local active = false
-- (2026-12-23) a level that starts in play mode makes its placed objects over its first frames (world.spawned is
-- empty on the frame it starts, then fills): the run waits until their count holds for PLACED_STILL seconds, or
-- PLACED_WAIT seconds at most (a level with none)
local PLACED_WAIT, PLACED_STILL = 5, 0.5
local waitPlaced, stillFor, lastPlaced = 0, 0, -1
local api = {}       -- what other scripts call (returned at the end)

local function editorRun()
    local cur = level.current()
    return cur ~= nil and cur.editor == true
end

local function fresh()
    S = { list = {}, lose = nil, wait = 0, deaths = 0, over = false, goals = "", started = false, result = nil,
          seq = 1, seqs = 1, seqT0 = nil, phase = nil, d = nil, order = {}, floored = {}, paths = nil, waiting = {},
          spots = nil, settleLeft = nil, sceneWait = 0 }
end
local function seqCount() return okSeq and Seq.count() or 1 end
-- is this objective's sequence the one running?
local function now(st) return (st.o.seq or 1) == S.seq end
local function red(st) return O.isRed and O.isRed(st.o) or false end
-- is it watched now? (its sequence runs; a red ALL SEQUENCES card always)
local function watched(st) return now(st) or (red(st) and st.o.allseq == 1) end
-- a red card with WHEN cards: does it count now? (goal_when.lua)
local function counts(st) return st.o.when == "" or whens.is_due(st.o.key) ~= (st.o.ends == 1) end
fresh()

local function fmtTime(sec)
    sec = math.floor((sec or 0) + 0.5)
    return string.format("%d:%02d", sec // 60, sec % 60)
end

-- the big centre texts (OBJECTIVE COMPLETE, NEW OBJECTIVE, RETURN TO THE AREA, MISSION COMPLETE / FAILED): off
-- (2026-12-19: no announcement text for goals, winning or failing; the pause screen and the end screen say it)
local ANNOUNCE = false
local function announce(text, secs, color)
    if ANNOUNCE and hud and hud.announce then hud.announce({ text = text, secs = secs or 2, color = color }) end
end

-- (down: destroyed, or an AT-AT that has fallen, as the original missions count it; world.info's `down`)
local function alive(h)
    if not h then return false end
    local i = world.info(h)
    return i ~= nil and not i.down and (i.health == nil or i.health > 0)
end

local function playerSide()
    return player.get_team and player.get_team() == "imperial" and 2 or 1
end

-- ---- the checks ----
local function sideTeam(side)
    if side == "rebel" then return 1 elseif side == "imperial" then return 2 end
    return playerSide() == 1 and 2 or 1  -- "enemy": the player's enemies
end

local function countSide(o)
    local team, n = sideTeam(o.side), 0
    for _, h in ipairs(world.objects({ max = SCAN_MAX }) or {}) do
        local i = world.info(h)
        if i and i.team == team and not i.down and (i.health == nil or i.health > 0) and (o.what == "all" or i.craft) then n = n + 1 end
    end
    return n
end

-- is a placed unit in the running sequence?
local function isHere(id) return not (active and S.seqs > 1 and not Seq.isIn(S.d, id, S.seq)) end
-- a battle card's ships that stand or are still to come, how many there are, and how many of the first flew off (a FLY BY's).
-- 0, 0: the card was deleted, or belongs to another sequence and never came
local function stackUp(name, kind)
    local wave = require("wave")  -- (loaded long before; here, so that its events keep their turn)
    local z = trigger and trigger.get(name)
    local w = z and z.action == "wave" and waves.decode(z.target)
    if not w or active and S.seqs > 1 and not wave.is_sent(name) and not Seq.zoneIn(Seq.loadZones(), name, S.seq) then return 0, 0, 0 end
    local killed, all = wave.get_killed(name), waves.ships(w)
    if not all and kind ~= "destroy" then return NO_END - killed, NO_END, 0 end
    all = all or waves.size(w)
    local up = math.max(0, all - killed)
    if kind == "destroy" or kind == "count" then
        if wave.is_destroyed(name) then up = 0 elseif not waves.ships(w) then up = math.max(1, up) end
    end
    return up, all, w.how == "flyby" and waves.ships(w) and wave.has_left(name) and up or 0
end
-- how many of the targets still stand, and how many there are (a flight group / flock: its crafts, each one). A target that
-- hasn't come yet still stands (unit_watch.lua). One that can't come is left out: deleted from the level, or not in the
-- running sequence. none: there are targets, and every one is left out. off: how many flew off (stackUp) or left (unit_watch.lua)
local function targetsUp(o)
    local list = O.entries(o.targets)
    local up, all, off = 0, 0, 0
    for _, e in ipairs(list) do
        if e.card then
            local n, of, away = stackUp(e.card, o.type)
            up, all, off = up + n, all + of, off + away
        elseif isHere(e.id) then
            local n, of = watch.count(e.id)
            local s = e.part and watch.state(e.id) == "up" and watch.unit(e.id)
            if e.part then n, of = math.min(n, 1), math.min(of, 1) end
            if s then
                n = 0
                for _, p in ipairs(destroy.parts_of(s.handle, e.part)) do
                    if alive(p) then n = 1 break end
                end
            end
            up, all, off = up + n, all + of, off + (watch.state(e.id) == "left" and n or 0)
        end
    end
    return up, all, all == 0 and #list > 0, off
end
local function watchTargets(o)
    for _, e in ipairs(destroy.parse(o.targets)) do watch.add(e.id) end
    if o.on > 0 then watch.add(o.on) end
end
-- a card's area now: its zone's box, or one as big round the unit it goes along with (nil: that isn't there)
local function areaOf(o, z)
    local hx, hy, hz = (z.sx or 600) / 2, (z.sy or 300) / 2, (z.sz or 600) / 2
    if o.on > 0 then return arrivals.box(o.on, hx, hy, hz) end
    return { x = z.x, y = z.y, z = z.z, hx = hx, hy = hy, hz = hz }
end
local function isPlayerIn(o, z)
    if o.on == 0 then return z.inside end
    local p = player.exists() and player.position()
    return p and arrivals.is_in(p, areaOf(o, z)) or false
end
-- the unit an area goes along with is destroyed, gone or was never there
local function isAreaLost(o)
    local s = o.on > 0 and watch.state(o.on)
    return s == "down" or s == "left" or s == "out"
end
-- a REACH / STAY INSIDE that watches units: where they are, looked at now (arrivals.lua); nil: not now
local function lookAt(st, z)
    if cutscene and cutscene.playing and cutscene.playing() then return nil end
    local ids = {}
    for _, e in ipairs(destroy.parse(st.o.targets)) do
        if isHere(e.id) then ids[#ids + 1] = e.id end
    end
    st.came = arrivals.look(st.came, ids, areaOf(st.o, z))
    return st.came
end

-- MUST SURVIVE: its targets' objects (handles; a flight group / flock: each member's object), and each one's placed id
local FLOOR = 10
local function mustObjects(o)
    local out, ids = {}, {}
    for _, e in ipairs(destroy.parse(o.targets)) do
        local s = destroy.placed(e.id)
        if s and s.class == FLOCK then
            local f = world.flock and world.flock(math.tointeger(s.handle), { quiet = true })
            for _, m in ipairs(f and f.members or {}) do
                if m.object then out[#out + 1] = m.object ids[#out] = e.id end
            end
        elseif s and s.handle then
            out[#out + 1] = s.handle
            ids[#out] = e.id
        end
    end
    return out, ids
end
-- a health floor under each of the card's living objects, so none can die (MUST SURVIVE; a PROTECT's when its next loss
-- fails the mission): the placed id of one shot down to its floor, or nil
local function floorHit(st)
    local list, ids = mustObjects(st.o)
    for k, h in ipairs(list) do
        local i = world.info(h)
        if i and i.health and i.health > 0 then
            -- (its floor: FLOOR, or half its health when that is less; a weak object isn't failed at once)
            local fl = S.floored[h]
            if not fl then
                fl = math.max(1, math.min(FLOOR, math.floor(i.health / 2)))
                if fl >= i.health then fl = nil  -- (health 1: no room for a floor; dying still fails it)
                elseif world.set_min_health and world.set_min_health(h, fl) then
                    S.floored[h] = fl
                    st.held = st.held or {}
                    st.held[h] = true
                else fl = nil end
            end
            if fl and i.health <= fl then return ids[k] end
        end
    end
end
-- a PROTECT that is over (held until its time), or that may lose one again: its floors off
local function letGo(st)
    for h in pairs(st.held or {}) do
        if world.set_min_health then pcall(world.set_min_health, h, nil) end
        S.floored[h] = nil
    end
    st.held = nil
end
-- ON OBJECTIVE LOST (2026-12-23, John: "objective lost (1,2,3 etc) -> play sound", as Ison's own transports counter): how
-- many of a PROTECT / MUST SURVIVE card's targets were seen and are down now goes to the mission graph, whose timelines
-- for that card and number start. Two looks in a row must agree (an object being made again is gone for a moment), but
-- the loss that fails the card counts at once
local function countLost(st)
    local o = st.o
    if not (O.countsLosses(o) and (o.key or 0) > 0 and cutscene and cutscene.objective_lost) then return end
    if cutscene.playing and cutscene.playing() then return end
    local up, all = targetsUp(o)
    local down = all - up + (st.fellId and 1 or 0) - (st.before or 0)
    if down <= (st.toldLost or 0) then st.lookLost = nil return end
    if st.lookLost ~= down and st.state ~= "failed" then st.lookLost = down return end
    st.toldLost = down
    logf("#%d %s: %d lost", o.id, o.name, down)
    cutscene.objective_lost(o.key, down)
end
-- KEEP OUT: how many ships got into its area so far, each one once, and the last one's name for the log. Targets: those objects
-- (a flight group: each craft); none: any standing object of the card's side, but not the unit the area goes along with
local function keepOutCount(st, z)
    local o, box = st.o, areaOf(st.o, z)
    local got = st.got or { n = 0, isIn = {} }  -- (isIn: the ones that count already, by handle)
    st.got = got
    for h in pairs(got.isIn) do
        if not world.info(h) then got.isIn[h] = nil end  -- (another object may get that handle)
    end
    if not box then return got.n, got.who end
    local own = {}
    for _, h in ipairs(o.on > 0 and mustObjects({ targets = tostring(o.on) }) or {}) do
        local i = world.info(h)
        if i then own[i.handle or h] = true end
    end
    local function look(h, i)
        local key = i.handle or h
        if got.isIn[key] or own[key] or not arrivals.is_in(i, box) then return end
        got.isIn[key], got.n, got.who = true, got.n + 1, string.format("%x (class %02X)", h, i.class or 0)
    end
    if o.targets ~= "" then
        for _, h in ipairs(mustObjects(o)) do
            local i = alive(h) and world.info(h)
            if i then look(h, i) end
        end
        return got.n, got.who
    end
    local team = sideTeam(o.side)
    local reach = math.sqrt(box.hx * box.hx + box.hy * box.hy + box.hz * box.hz)
    for _, m in ipairs(box.at or { box }) do
        for _, h in ipairs(world.objects({ x = m.x, y = m.y, z = m.z, range = reach, max = SCAN_MAX }) or {}) do
            local i = world.info(h)
            if i and i.team == team and not i.down and (i.health == nil or i.health > 0) then look(h, i) end
        end
    end
    return got.n, got.who
end
-- the floors this run set: taken off when it stops
local function unfloor()
    if not (S and S.floored and world.set_min_health) then return end
    for h in pairs(S.floored) do pcall(world.set_min_health, h, nil) end  -- (h -> its floor)
    S.floored = {}
end

local function isDone(st) return st.state == "done" end

local function setState(st, state, why)
    if st.state ~= "open" then return end
    st.state, st.why = state, why
    local o = st.o
    logf("#%d %s %s (%s)", o.id, o.name, state, why or "")
    if state == "done" and o.type == "protect" then letGo(st) end
    if state == "done" then
        announce(lang.get(o.kind == "bonus" and "OBJ_BONUS_COMPLETE" or "OBJ_COMPLETE"), 2)
    end
end

local function check(st, t, mt)
    local o = st.o
    if st.state ~= "open" then return end
    t = t - (st.shownAt or 0)  -- (a card that shows after the one before: its time from then)
    if o.type == "count" and o.targets ~= "" then  -- (on objects: n of them down, or all there are)
        local up, all, none, off = targetsUp(o)
        if none then return setState(st, "done", "none of its targets is in the level") end
        if all == 0 then return end
        local need = math.min(o.n, all)
        if all - up >= need then return setState(st, "done", (all - up) .. " destroyed") end
        if all - off < need then return setState(st, "failed", off .. " flew off") end
        st.left = need - (all - up)
    elseif o.type == "count" then
        st.killed = st.killed or 0
        if st.killed >= o.n then return setState(st, "done", st.killed .. " destroyed") end
        st.left = o.n - st.killed
    elseif o.type == "must" then
        -- (2026-12-19: a health floor, the object never dies: held at FLOOR, and reaching it fails the mission;
        -- the same live object stays for the fail cutscene)
        st.fellId = floorHit(st)
        if st.fellId then return setState(st, "failed", "a must-survive target is down") end
        local up, all = targetsUp(o)
        if all > 0 and all - up > (st.before or 0) then return setState(st, "failed", "a must-survive target is down") end
        return
    elseif o.type == "inside" then
        local z = o.zone ~= "" and trigger and trigger.get(o.zone)
        if not z then return end
        if o.targets ~= "" then
            local c = lookAt(st, z)
            if not c then return end
            st.outAt = c.outside > 0 and (st.outAt or S.clock or t) or nil
            if st.outAt and (S.clock or t) - st.outAt >= OUTSIDE_SECS then return setState(st, "failed", "a unit left " .. o.zone) end
            return
        end
        if o.on > 0 and not areaOf(o, z) then st.outAt = nil return end  -- (the unit it has to stay near isn't there)
        local isIn = isPlayerIn(o, z)
        if isIn then
            st.inSeen, st.outAt = true, nil
        elseif st.inSeen and player.exists() then
            st.outAt = st.outAt or S.clock
            if not st.warned then st.warned = true announce(lang.get("OBJ_RETURN_TO_AREA"), 2, "red") end
            if S.clock - st.outAt >= OUTSIDE_SECS then return setState(st, "failed", "left " .. o.zone) end
        end
        if isIn then st.warned = nil end
        return
    elseif o.type == "keepout" then
        local z = o.zone ~= "" and trigger and trigger.get(o.zone)
        if not z then return end
        local n, who = keepOutCount(st, z)
        if n > o.losses then return setState(st, "failed", string.format("%s entered %s, number %d", who, o.zone, n)) end
        return
    elseif o.type == "timelimit" then
        local tt = o.allseq == 1 and mt - (st.from or 0) or t
        st.rest = math.max(0, math.ceil(o.secs - tt))
        if tt >= o.secs then return setState(st, "failed", "out of time") end
        st.left = nil
        return
    elseif o.type == "destroy_all" then
        local n = countSide(o)
        if n > 0 then st.seen = true end
        if st.seen and n == 0 then return setState(st, "done", "none left") end
        st.left = st.seen and n or nil  -- (none seen yet: no count on the pause screen)
    elseif o.type == "destroy" then
        local up, all, none, off = targetsUp(o)
        if none then return setState(st, "done", "none of its targets is in the level") end
        if all == 0 then return end  -- (no targets picked: only a script can end it)
        if up == 0 then return setState(st, "done", "all down") end
        if off > 0 then return setState(st, "failed", off .. " flew off") end
        st.left = up
    elseif o.type == "protect" then
        local up, all = targetsUp(o)
        if all > 0 and all - up > (o.losses or 0) then return setState(st, "failed", "a protected target is down") end
        -- (2026-12-23) with a FAIL CUTSCENE: once its next loss fails the mission, the ones left don't blow up but are
        -- held like a MUST SURVIVE; the one shot down to its floor fails it and is still there for the cutscene
        if O.anyFailScene(o) and up > 0 and all - up == (o.losses or 0) then
            st.fellId = floorHit(st)
            if st.fellId then return setState(st, "failed", "a protected target is down") end
        elseif st.held then
            letGo(st)
        end
        if o.time > 0 and t >= o.time then return setState(st, "done", "held until " .. fmtTime(o.time)) end
        return  -- (no time: it never fails = it holds; the end of the mission sees it done)
    elseif o.type == "reach" then
        local z = o.zone ~= "" and trigger and trigger.get(o.zone)
        if z and isAreaLost(o) then
            st.lostAt = st.lostAt or t
            if t - st.lostAt >= LOST_SECS then return setState(st, "failed", "the unit to get near is gone") end
        elseif z and o.targets ~= "" then
            local c = lookAt(st, z)
            if not c then return end
            local need = arrivals.need(c, o.n)
            if need and c.n >= need then return setState(st, "done", c.n .. " reached " .. o.zone) end
            if not need or c.n + c.left < need then
                st.lostAt = st.lostAt or t
                if t - st.lostAt >= LOST_SECS then return setState(st, "failed", need and "too few are left to reach " .. o.zone or "none of its units is in the level") end
            else
                st.lostAt = nil
            end
            st.left = need and o.n > 1 and need - c.n or nil
        elseif z and isPlayerIn(o, z) then return setState(st, "done", "reached " .. o.zone) end
    elseif o.type == "survive" then
        if t >= o.secs then return setState(st, "done", "survived " .. fmtTime(o.secs)) end
    end
    if o.time > 0 and t >= o.time then setState(st, "failed", "out of time") end
end

-- ---- the pause screen ----
local function pauseGoals()
    if not (level and level.set_objective) then return end
    local rows, key = {}, {}
    for _, st in ipairs(S.list) do  -- (primaries first: the list is sorted that way)
        local o = st.o
        if watched(st) and st.shown ~= false and counts(st) and not (o.hidden == 1 and st.state ~= "done") then
            local text = red(st) and lang.get("OBJ_PAUSE_MUST", o.name) or o.kind == "bonus" and lang.get("OBJ_PAUSE_BONUS", o.name) or o.name
            if st.state == "failed" then text = lang.get("OBJ_PAUSE_FAILED", text) end
            if st.left and st.state == "open" and o.type ~= "protect" and not red(st) then text = lang.get("OBJ_PAUSE_LEFT", text, st.left) end
            rows[#rows + 1] = { text = text, state = st.state == "done" and "done" or "shown" }
            key[#key + 1] = text .. rows[#rows].state
        end
    end
    key = table.concat(key, "|")
    if key == S.goals then return end
    S.goals = key
    for n = 1, O.PAUSE_ROWS do level.set_objective(n, rows[n] or { text = "" }) end
end

-- ---- the TIME LIMIT's clock ----
local clockShown = nil
local function showClock()
    local rest = nil
    for _, st in ipairs(S and not S.over and not S.phase and S.list or {}) do
        if st.rest and st.isOn and watched(st) then rest = math.min(rest or st.rest, st.rest) end
    end
    if rest == clockShown or not (hud and hud.panel) then return end
    clockShown = rest
    if not rest then return hud.close_panel(CLOCK) end
    hud.panel(CLOCK, { anchor = "top", align = "center", x = 0, y = 24, scale = 1.6, rows = { { { text = fmtTime(rest), color = rest <= LOW and "red" or "white" } } } })
end

-- ---- the end ----
local function finish(won, reason)
    if S.over then return end
    S.over = true
    local t = S.t or 0
    -- a primary PROTECT with no time that still stands is done with the win
    for _, st in ipairs(S.list) do
        if won and st.state == "open" and st.o.type == "protect" and now(st) then st.state = "done" end
    end
    local ok, stats = pcall(mission.stats)
    stats = ok and type(stats) == "table" and stats or {}
    -- the medal stats (M3): our own time, deaths and bonus count; the game's kills, accuracy, friendlies, targeting
    local bonus = 0
    for _, st in ipairs(S.list) do
        if st.o.kind == "bonus" and st.state == "done" then bonus = bonus + 1 end
    end
    local ms = { time = t, kills = stats.kills, accuracy = stats.accuracy, friendlies = stats.friendlies_lost,
                 deaths = S.deaths, bonus = bonus, targeting_score = stats.targeting }
    local medals = O.medals()
    local medal = O.earned(ms, medals, won)
    S.result = { won = won, reason = reason, time = t, kills = stats.kills, accuracy = stats.accuracy, stats = ms,
                 medal = medal, medals = O.anyMedals(medals) }
    logf("%s (%s) at %s; kills %s, accuracy %s, friendlies lost %s, deaths %d, bonus %d, targeting %s %% (%s s, %s uses); medal %s",
         won and "WON" or "LOST", reason or "", fmtTime(t), tostring(stats.kills), tostring(stats.accuracy),
         tostring(stats.friendlies_lost), S.deaths, bonus, tostring(stats.targeting), tostring(stats.targeting_seconds), tostring(stats.targeting_uses),
         medal > 0 and O.TIERS[medal][2] or "none")
    -- a won editor test keeps its stats for the MEDALS tab's AUTO-FILL (SAVE keeps them with the level)
    if won and editorRun() and not S.skipped then O.saveLastRun(ms) end
    pauseGoals()
    announce(won and lang.get("MISSION_COMPLETE") or lang.get("OBJ_MISSION_FAILED_WHY", string.upper(reason or "")), END_DELAY, not won and "red" or nil)
    S.endAt = S.clock + END_DELAY
end

local function award()
    local r = S.result
    if editorRun() then
        local t = r.won and lang.get("MISSION_COMPLETE") or lang.get("OBJ_MISSION_FAILED_WHY", r.reason or "")
        if r.medals and r.won then t = lang.get("OBJ_WITH_MEDAL", t, r.medal > 0 and O.TIERS[r.medal][2] or lang.get("OBJ_MEDAL_NONE")) end
        if hud and hud.toast then hud.toast(lang.get("EDITOR_TEST", t)) end
        S.stopAt = S.clock + 2
        return
    end
    -- the award screen: 13 texts, 8 lines (a centred line takes one text, a label + value two)
    local lines, texts = {}, 0
    local function add(line, cost)
        if #lines >= 8 or texts + cost > 13 then return false end
        lines[#lines + 1] = line
        texts = texts + cost
        return true
    end
    if not r.won and r.reason then add(string.upper(r.reason), 1) end
    -- the medal (M3; M4 draws it): ACE stays ??? until earned, shown only after a GOLD
    if r.won and r.medals then
        add({ lang.get("OBJ_MEDAL"), r.medal > 0 and O.TIERS[r.medal][2] or lang.get("OBJ_MEDAL_NONE") }, 2)
    end
    for _, st in ipairs(S.list) do
        local o = st.o
        local v = lang.get(st.state == "done" and "OBJ_DONE" or st.state == "failed" and "OBJ_FAILED" or (o.kind == "bonus" and "OBJ_MISSED" or "OBJ_NOT_DONE"))
        if (o.seq or 1) <= S.seq and not red(st) and not st.spare and not (o.hidden == 1 and st.state ~= "done") then
            if not add({ string.upper(o.kind == "bonus" and lang.get("OBJ_END_BONUS", o.name) or o.name):sub(1, 34), v }, 2) then break end
        end
    end
    add({ lang.get("TIME"), fmtTime(r.time) }, 2)
    if r.kills then add({ lang.get("ENEMIES_DESTROYED"), r.kills }, 2) end
    local info = { title = lang.get(r.won and "MISSION_COMPLETE" or "MISSION_FAILED"), lines = lines }
    -- the richer end screen (M4; an engine without it shows the lines above): the reason, the medal, the objectives
    -- with ticks, the stats in the colour of the medal each made, and NEXT (ACE stays ??? until a GOLD)
    info.reason = not r.won and r.reason or nil
    local medals = O.medals()
    if r.won and r.medals then
        info.medal = r.medal
        info.new_best = r.newBest == true
        local nxt = nil
        for i = r.medal + 1, 4 do
            if O.tierSet(medals, i) then nxt = i break end
        end
        if nxt == 4 and r.medal >= 3 then info.next = lang.get("OBJ_NEXT_SECRET")
        elseif nxt and nxt < 4 then info.next = lang.get("OBJ_NEXT", O.TIERS[nxt][2]) end
    end
    info.goals = {}
    for _, st in ipairs(S.list) do
        local o = st.o
        if (o.seq or 1) <= S.seq and not red(st) and not st.spare and not (o.hidden == 1 and st.state ~= "done") then
            info.goals[#info.goals + 1] = { text = o.name, state = st.state == "done" and "done" or st.state == "failed" and "failed" or "missed",
                                            bonus = o.kind == "bonus" }
        end
    end
    info.stats = {}
    local ms = r.stats or {}
    for _, stat in ipairs(O.STATS) do
        local id = stat[1]
        local used = false
        for i = 1, 4 do used = used or medals[id][i] ~= nil end
        if ms[id] ~= nil and (used or id == "time" or id == "kills") and #info.stats < 8 then
            local tier = 0
            for i = 1, (r.medal == 4 and 4 or 3) do
                if medals[id][i] ~= nil and O.meets(id, ms[id], medals[id][i]) then tier = i end
            end
            info.stats[#info.stats + 1] = { label = stat[2], value = O.fmtStat(id, ms[id]), tier = r.won and tier or 0 }
        end
    end
    if r.won then level.win(info) else level.lose(info) end
end

-- the next sequence (its primaries done): its END CUTSCENE first; update() does the rest once it is over.
-- orWin: the last sequence's primaries done -> its END CUTSCENE too, then MISSION COMPLETE (2026-12-21: the last
-- END CUTSCENE was skipped, finish(true) came straight away)
local function nextSeq(why, orWin)
    if S.phase or S.over then return false end
    local last = S.seq >= S.seqs
    if last and not orWin then return false end
    for _, st in ipairs(S.list) do  -- (a PROTECT with no time that still stands held)
        if now(st) and st.state == "open" and st.o.type == "protect" and st.o.time == 0 then st.state = "done" end
    end
    local s = S.d and S.d.seqs[S.seq]
    logf("sequence %d done (%s)", S.seq, why or "")
    S.phase, S.goals = last and "won" or "end", ""
    if s and (s.finish or 0) > 0 and cutscene and cutscene.play then
        local ok, w = cutscene.play(s.finish)
        if not ok then logf("sequence %d: END CUTSCENE %d didn't play (%s)", S.seq, s.finish, tostring(w)) end
    end
    return true
end
-- (an editor test: the editor shows the running sequence's paths; nil: over)
local function tellRun(n)
    if editorRun() and level.set_editor_data and level.get_editor_data(Seq.RUN_KEY) ~= n then level.set_editor_data(Seq.RUN_KEY, n) end
end
-- a placed object's path: does it run in the sequence now? (core.sequences "seq_paths"; one not named there: always)
local function pathRuns(name)
    return not active or S.seqs <= 1 or not S.paths or Seq.pathIn(S.paths, name, S.seq)
end
-- the riders: one whose path isn't in the running sequence stops and waits; it sets off from the path's start when a
-- sequence of the path runs. (One made again starts riding by itself, spline_path.cpp. ATTACK groups: attack.lua)
local function riders(list)
    if next(S.paths) == nil then return end
    local rides = {}
    for _, f in ipairs(path.followers()) do rides[f.target] = f.path end
    for _, s in ipairs(list) do
        local own, on = s.follow_path, rides[s.handle]
        if on and not pathRuns(on) then
            path.stop(s.handle)
            S.waiting[s.handle], on = true, nil
            logf("sequence %d: #%s waits (%s isn't in it)", S.seq, tostring(s.id), on or own or "its path")
        end
        if S.waiting[s.handle] and not on and own and own ~= "" and pathRuns(own) and not objectScripts.entry(s, "attack") then
            S.waiting[s.handle] = nil
            local a = path.attached and path.attached(s.handle) or {}
            local ok, why = path.follow(s.handle, own, { speed = a.speed or a.own_speed or 200, loop = false })
            logf("sequence %d: #%s rides %s%s", S.seq, tostring(s.id), own, ok and "" or (": " .. tostring(why)))
        end
    end
end
-- the running sequence's world, looked at while objects come in (its start, a cutscene: its START RESET makes the placed
-- ones again as saved, wherever the editor's sequence had them): another sequence's go away, its own riders ride, each
-- on its spot
local function settle()
    local list = {}
    for _, s in ipairs(world.spawned()) do
        local id = s.mod == "level_editor" and math.tointeger(s.id)
        if id and id > 0 then
            if Seq.isIn(S.d, id, S.seq) then list[#list + 1] = s else world.stash(id) end
        end
    end
    riders(list)
    local put = Seq.applySpots(S.d, S.seq, false, S.spots)
    S.spots.first = false
    if put > 0 then logf("sequence %d: %d object(s) on their spots", S.seq, put) end
end
local function settleSoon(first)
    S.settleLeft = 180
    if first then S.spots = { done = {}, home = S.spots and S.spots.home or {}, first = true, put = function(s) defaultAi.moved(s.handle) end } end
end
-- the running sequence's own player start (core.sequences "seq_start_<n>"): the craft goes there, and comes back there
-- when it is shot down (stay: only that, the play put the craft where it is)
local function toStart(stay)
    local s = Seq.loadStart(S.seq)
    if not s then return end
    if player.set_respawn then player.set_respawn { x = s.x, y = s.y, z = s.z, yaw = s.yaw, pitch = 0 } end
    if stay then return end
    local ok = player.set_position { x = s.x, y = s.y, z = s.z, yaw = s.yaw, pitch = 0 }
    logf("sequence %d: player start %.0f %.0f %.0f%s", S.seq, s.x, s.y, s.z, ok and "" or " (no craft to move)")
end
-- (update, each frame while S.phase: the end cutscene over -> the world as the next sequence -> its start cutscene over)
local function seqPhase()
    if cutscene and cutscene.playing and cutscene.playing() then return end
    if S.phase == "fail" then  -- (a red card's FAIL CUTSCENE over: the mission is lost)
        S.phase = nil
        return finish(false, S.failWhy)
    end
    if S.phase == "won" then  -- (the last sequence's END CUTSCENE over, or none: the mission is won)
        S.phase = nil
        return finish(true)
    end
    if S.phase == "end" then
        local from, to = S.seq, S.seq + 1
        Seq.graph(S.d, to)  -- (the mission graph: the old one's timelines stop, the new one's start with its control)
        local gone, back, again = Seq.show(S.d, from, to, true)
        S.seq, S.seqT0 = to, nil
        pauseGoals()  -- (its goals at once: ON ALL OBJECTIVES DONE looks at them)
        tellRun(tostring(to))
        settleSoon(true)  -- (objects with a spot of their own in it go there, its riders set off)
        logf("sequence %d starts: %d object(s) put away, %d in, %d made again", to, gone, back, again)
        local s = S.d.seqs[to]
        toStart()  -- (before its start cutscene: nobody sees the jump)
        S.phase = "start"
        if s and (s.start or 0) > 0 and cutscene and cutscene.play then
            local ok, w = cutscene.play(s.start)
            if not ok then logf("sequence %d: START CUTSCENE %d didn't play (%s)", to, s.start, tostring(w)) end
        end
        return
    end
    toStart()  -- (again once its start cutscene is over: the craft may have flown on)
    S.phase, S.goals = nil, ""
end

-- the running sequence's goal cards in their order: one ticked SHOWS AFTER THE ONE BEFORE is hidden until the goal
-- card before it is over (done, or a failed bonus); then it shows, its time from now. A PROTECT with no time is never over
-- before the end: the goal card before that one counts
local function reveal(tt)
    local prev = nil
    for _, st in ipairs(S.order) do
        if now(st) and not red(st) then
            local was = st.shown
            st.shown = st.o.after ~= 1 or prev == nil or prev.state ~= "open"
            if st.shown and was == false then
                st.shownAt = tt
                logf("#%d %s shows", st.o.id, st.o.name)
                announce(lang.get("OBJ_NEW_OBJECTIVE", string.upper(st.o.name)), 3)
            end
            if not (st.o.type == "protect" and st.o.time == 0) then prev = st end
        end
    end
end

-- is a craft of that class in the air? (a FAIL CUTSCENE by who is there: bombers on their way, or only TIEs)
local function flying(class)
    for _, h in ipairs(world.objects({ only_classes = { class }, max = SCAN_MAX }) or {}) do
        local i = world.info(h)
        if i and i.class == class and alive(h) and not i.hidden then return true end
    end
    return false
end
-- a FAIL CUTSCENE's stand-in: the cutscene was made with one of the card's ships, but any of them may be the one that
-- fell: that one takes the part of the first of the others (the dead ones first) the cutscene shows
local function playFail(st, scene)
    if not st.fellId or not cutscene.objective_lost then return cutscene.play(scene) end  -- (an older build: no stand-ins)
    local dead, living = {}, {}
    for _, e in ipairs(destroy.parse(st.o.targets)) do
        if e.id ~= st.fellId then
            local s = destroy.placed(e.id)
            local list = s and alive(s.handle) and living or dead
            list[#list + 1] = e.id
        end
    end
    for _, id in ipairs(living) do dead[#dead + 1] = id end
    return cutscene.play(scene, { stand_in = st.fellId, stands_for = dead })
end

local function step(t)
    if S.over or S.phase then return end
    S.seqT0 = S.seqT0 or t
    local tt = t - S.seqT0  -- (objective times count from the sequence's start)
    reveal(tt)
    for _, st in ipairs(S.list) do
        local isOn = watched(st) and st.shown ~= false and counts(st)
        if isOn and st.o.when ~= "" and not st.isOn then  -- (from now on)
            st.shownAt, st.from = st.o.ends == 0 and tt or nil, st.o.ends == 0 and t or nil
            if st.o.type == "must" and st.o.ends == 0 then
                local up, all = targetsUp(st.o)
                st.before = all - up
            end
        elseif st.isOn and not isOn then letGo(st) end
        st.isOn = isOn
        if isOn then
            check(st, tt, t)
            countLost(st)
        end
    end
    -- lost? (a primary failed, or a red card)
    for _, st in ipairs(S.list) do
        if st.state == "failed" and (st.o.kind == "primary" or red(st)) then
            local why = st.failText or (st.o.fail ~= "" and st.o.fail or O.defaultFail(st.o))
            -- (2026-12-21) its FAIL CUTSCENE plays first; MISSION FAILED once it is over (seqPhase)
            local scene, class = 0, nil
            if cutscene and cutscene.play then scene, class = O.failScene(st.o, flying) end
            if scene > 0 then
                local ok, w = playFail(st, scene)
                if ok then
                    logf("%s failed: FAIL CUTSCENE %d (%s)", st.o.name, scene, class and string.format("class 0x%02X is flying", class) or "its own")
                    S.phase, S.failWhy = "fail", why
                    return
                end
                logf("%s: FAIL CUTSCENE %d didn't play (%s)", st.o.name, scene, tostring(w))
            end
            return finish(false, why)
        end
    end
    if S.lose.lives > 0 and S.deaths >= S.lose.lives then return finish(false, S.lose.lives_text) end
    if S.lose.time > 0 and t >= S.lose.time then return finish(false, S.lose.time_text) end
    -- won? every primary done, or one where the sequence says ANY (a PROTECT with no time counts once the rest are); with
    -- sequences: the running one's,
    -- then the next one starts (the last one: won)
    local primaries, open = 0, 0
    for _, st in ipairs(S.list) do
        if st.o.kind == "primary" and now(st) and not red(st) then
            local holds = st.o.type == "protect" and st.o.time == 0 and st.state == "open"
            if not holds then
                primaries = primaries + 1
                if not isDone(st) then open = open + 1 end
            end
        end
    end
    if primaries > 0 and (open == 0 or open < primaries and Seq.isAny(S.d, S.seq)) then
        for _, st in ipairs(S.list) do  -- (ANY: the ones left weren't needed)
            if st.o.kind == "primary" and now(st) and st.state == "open" and not red(st) then st.spare = true end
        end
        if nextSeq("its primaries done", true) then return end
        return finish(true)
    end
    pauseGoals()
end

local function begin()
    S.list, S.lose = {}, O.loseRules()
    for _, o in ipairs(O.list()) do
        o.seq = math.min(o.seq or 1, S.seqs)
        S.list[#S.list + 1] = { o = o, state = "open" }
    end
    S.order = {}
    for i, st in ipairs(S.list) do S.order[i] = st end  -- (the cards' own order: SHOWS AFTER THE ONE BEFORE)
    for _, st in ipairs(S.list) do
        if st.o.after == 1 and not red(st) then st.shown = false end
    end
    table.sort(S.list, function(a, b)
        if red(a) ~= red(b) then return red(b) end  -- (red cards last on the pause screen)
        if a.o.kind ~= b.o.kind then return a.o.kind == "primary" end
        return a.o.id < b.o.id
    end)
    logf("%d objective(s), lives %d, time limit %s, sequence %d of %d", #S.list, S.lose.lives,
         S.lose.time > 0 and fmtTime(S.lose.time) or "none", S.seq, S.seqs)
    if level.clear_objectives then level.clear_objectives() end
    S.started = true
    pauseGoals()
end

local function stopRun()
    unfloor()
    if S then S.over = true showClock() end
    if S and S.started and level and level.clear_objectives then level.clear_objectives() end
end

-- DESTROY COUNT: kills of its kind (class) or side while its card shows (the side: "enemy" = the event's enemy flag;
-- rebel / imperial: the class's team is gone with it, so the player's side decides). An AT-AT counts when it falls
-- (atat_fell), not again when its head is shot (2026-12-22: the event's values came as one table, so nothing counted)
local ATAT = 0x9B
local previews = {}  -- the editor's PLAY (previewDone, below): the cards asked for so far, by key
local function countOn(st, class, enemy)
    local o = st.o
    if not (o and o.type == "count" and o.targets == "" and st.state == "open") then return end
    local hit
    if o.class > 0 then hit = class == o.class
    elseif o.side == "enemy" then hit = enemy == true
    else hit = (sideTeam(o.side) ~= playerSide()) == (enemy == true) end
    if hit then st.killed = (st.killed or 0) + 1 end
    return hit
end
local function countKill(class, enemy)
    for _, st in pairs(previews) do countOn(st, class, enemy) end
    if not active or S.over or S.phase or not S.started then return end
    for _, st in ipairs(S.list) do
        if now(st) and st.shown ~= false and countOn(st, class, enemy) then S.goals = "" end  -- (the pause screen's count)
    end
end
local PREVIEW_TYPES = { destroy = true, count = true, destroy_all = true, survive = true, protect = true }
local function previewDone(key)
    local t = not level.playing() and cutscene.mission_time()
    if not t then return false end
    local st = previews[key]
    if not st then
        st = { state = "open" }
        for _, o in ipairs(O.list()) do
            if o.key == key and (PREVIEW_TYPES[o.type] or O.watches(o)) then
                o.scene, o.alt = 0, ""  -- (nothing is held for a FAIL CUTSCENE)
                st.o = o
                watchTargets(o)
            end
        end
        previews[key] = st
    end
    if st.o then check(st, t, t) end
    return isDone(st)
end
events.on("mission_preview", function(what) if what ~= "cutscene" then previews = {} end end)

events.on("object_destroyed", function(class, by_player, enemy, handle)
    local felled = S and S.felled  -- ([handle] = true: AT-ATs counted at their fall; a new play starts a new S)
    if class == ATAT and handle and felled and felled[handle] then felled[handle] = nil return end
    countKill(class, enemy)
end)
events.on("atat_fell", function(e)
    local i = e and world.info(e.handle)
    if not (i and S) then return end
    S.felled = S.felled or {}
    S.felled[e.handle] = true
    countKill(ATAT, i.enemy)
end)

events.on("player_died", function()
    if active and not S.over then
        S.deaths = S.deaths + 1
        logf("player down (%d)", S.deaths)
    end
end)

events.on("update", function(dt)
    local cur = level.current()
    local want = cur ~= nil and cur.type ~= "challenge" and level.playing() and (O.any() or seqCount() > 1)
    if want and not active then
        local n = #(world.spawned and world.spawned() or {})
        waitPlaced = waitPlaced + (dt or 0)
        if n > 0 and n == lastPlaced then stillFor = stillFor + (dt or 0) else stillFor = 0 end
        lastPlaced = n
        if waitPlaced < PLACED_WAIT and stillFor < PLACED_STILL then want = false end
    elseif not want then
        waitPlaced, stillFor, lastPlaced = 0, 0, -1
    end
    if want ~= active then
        if not want then stopRun() end
        if not want and okSeq and level.set_editor_data and level.get_editor_data(Seq.RUN_KEY) then level.set_editor_data(Seq.RUN_KEY, nil) end
        active = want
        fresh()
        S.clock = 0
        if active then
            for _, o in ipairs(O.list()) do watchTargets(o) end
            logf("play starts (%s, %s)", cur.id, editorRun() and "editor test" or "mission")
            -- the sequence it starts at, and the world as that one (core.sequences)
            if okSeq then
                S.d = Seq.load()
                S.seqs = #S.d.seqs
                local from = 1
                if editorRun() and level.get_editor_data then
                    from = tonumber(level.get_editor_data(Seq.VIEW_KEY) or "1") or 1
                end
                S.seq = math.max(1, math.min(S.seqs, math.tointeger(from) or 1))
                tellRun(S.seqs > 1 and tostring(S.seq) or nil)
                if S.seqs > 1 then
                    Seq.graph(S.d, S.seq)
                    if S.seq > 1 then toStart(true) end
                    local gone, back = Seq.show(S.d, nil, S.seq, false)
                    logf("sequence %d of %d: %d object(s) put away, %d in", S.seq, S.seqs, gone, back)
                    S.paths = Seq.loadPaths()
                    settleSoon(true)
                end
            end
        end
    end
    if not active then return end
    S.clock = (S.clock or 0) + (dt or 0)
    showClock()
    -- (2026-12-21) the objects with a spot of their own in the sequence moved there, once each, with whatever damage they
    -- have; a destroyed one isn't there and stays gone. Looked for a while: the ones made again come in over some frames.
    -- While a cutscene plays every 5th frame, and a while after it
    if S.spots then
        local scene = cutscene and cutscene.playing and cutscene.playing()
        if scene and not S.settleLeft then settleSoon() end
        if S.settleLeft then
            if not scene then S.settleLeft = S.settleLeft > 1 and S.settleLeft - 1 or nil end
            S.sceneWait = scene and ((S.sceneWait or 0) + 1) % 5 or 0
            if S.spots.first or S.sceneWait == 0 then settle() end
        end
    end
    if S.stopAt and S.clock >= S.stopAt then
        S.stopAt = nil
        if level.playing() then level.stop() end
        return
    end
    if S.endAt then
        if S.clock >= S.endAt then S.endAt = nil; award() end
        return
    end
    if S.phase then return seqPhase() end
    -- the clock: the mission graph's (cutscene.mission_time) where it runs; a map without one gets our own, started
    -- once the player's craft is there and CONTROL_WAIT went by with no mission clock (cutscenes don't count)
    -- the list (and the pause screen's rows) as soon as the player's craft is there, before the clock runs
    if not S.started and player.exists() and player.position() then begin() end
    local t = cutscene and cutscene.mission_time and cutscene.mission_time()
    if t == nil then
        if cutscene and cutscene.playing and cutscene.playing() then return end
        if not S.ownAt then
            if not (player.exists() and player.position()) then return end
            S.seenAt = S.seenAt or S.clock
            if S.clock - S.seenAt < CONTROL_WAIT then return end
            S.ownAt = S.clock
            logf("no mission clock: our own from now")
        end
        S.own = (S.own or 0) + (dt or 0)
        t = S.own
    end
    if not S.started then begin() end
    S.t = t
    S.wait = S.wait - (dt or 0)
    if S.wait > 0 then return end
    S.wait = STEP
    step(t)
end)

events.on("level_end", function()
    stopRun()
    active = false
    fresh()
end)

-- ---- for other scripts (SCRIPT objectives, and anything else) ----
local function find(id)
    for _, st in ipairs(S.list) do if st.o.id == id then return st end end
end
function api.done(id)
    local st = active and find(id)
    if not st then return false, "no such objective running" end
    setState(st, "done", "script")
    return true
end
function api.fail(id, text)
    local st = active and find(id)
    if not st then return false, "no such objective running" end
    st.failText = text
    setState(st, "failed", "script")
    return true
end
function api.state(id)
    local st = find(id)
    return st and st.state or nil
end
-- is the objective card with that number of its own (core.objectives "key") done?
function api.is_done(key)
    if not active then return previewDone(key) end
    for _, st in ipairs(S.list) do if st.o.key == key then return isDone(st) end end
    return false
end
-- how many of what that card is on are destroyed (a flight group: its crafts); a DESTROY COUNT on no objects: its kills so far
function api.get_lost(key)
    local st = previews[key]
    if active then
        st = nil
        for _, x in ipairs(S.list) do if x.o.key == key then st = x end end
    elseif not st then
        previewDone(key)
        st = previews[key]
    end
    if not (st and st.o) then return 0 end
    if st.o.targets == "" then return st.killed or 0 end
    local up, all = targetsUp(st.o)
    return all - up
end
function api.result() return S.result end
-- (sequences) the running one ends now as if its primaries were done: its END CUTSCENE, then the next one. false: the
-- last one runs (or none)
function api.next_sequence()
    if not active then return false, "not running" end
    return nextSeq("a script")
end
-- Level editor only: the running sequence ends as won, with its END CUTSCENE, and the next one starts (the last one: the
-- test is won). Nothing while a cutscene plays or before the player has control
local function skipSequence()
    if not active or not editorRun() or S.seqs <= 1 or S.over or S.phase or not S.t then return end
    if cutscene and cutscene.playing and cutscene.playing() then return end
    S.skipped = true
    if not nextSeq("skipped", true) or not (hud and hud.toast) then return end
    hud.toast(S.seq < S.seqs and lang.get("SEQ_SKIPPED", S.seq + 1) or lang.get("SEQ_SKIPPED_LAST", S.seq))
end
if editor then
    input.bind("sequence_skip", { key = "Keypad Enter", label = "Level editor: skip to the next sequence (while playing)", editor = true }, skipSequence)
end
-- does a placed object ride path `name` now? (false: it belongs to other sequences than the running one)
function api.path_runs(name) return pathRuns(name) end
-- a placed object comes in later (unit_when.lua): it goes to its spot of the running sequence
function api.arrived()
    if active and S.spots then settleSoon() end
end
function api.sequence() return S.seq, S.seqs end  -- (M3 / M4: the medal and the end screen read it)

return api
