-- What the EVENT cards of the level editor's battle cards wait for (2026-12-24; core.waves "event"), watched through a play.
-- Each line of a card (core.waves "ons") goes to one of these:
--   a placed unit      destroyed (a flight group: its last fighter; unit_watch.lua), hit by anybody, so many of a flight group destroyed,
--                      or every part of one kind of it (core.destroy's names)
--   a battle card      everything it sent so far shot down. One that never came isn't destroyed; one that comes again and
--                      again (a TIMER) counts the first time none of its ships is left, an ENDLESS one once
--                      as many were shot down as the stack holds. With a number: so many of its ships shot down, all it sent added up
--   an objective card  done (objectives.is_done), or so many of what it is on destroyed (objectives.get_lost)
--   a point of a path  a ship that rides the path got there, or so many of them did (path_watch.lua)
--   a challenge map's wave  it begins, or is cleared (also skipped): the events of cutscene.challenge_wave
--   nothing, a number  so many flying crafts of the player's enemies destroyed, by anybody, since the running sequence began
-- What happened stays so until the play ends. Nothing is looked at while a cutscene plays: its start can make the placed
-- objects again.
--
--   local happened = require("battle_events")
--   happened.reset(playing)         a play begins, or ends
--   happened.look(list, seq)        ten times a second: list = every battle card's settings (waves.decode) by zone name; seq: the
--                                   running sequence, nil: there is only one
--   happened.event(w)               has the EVENT of these settings (or of a LOCKED card, w.lock) happened: one of its lines, with w.all every one?
--   happened.due(w, i, at, dt)      is the moment of w's THEN i here? Asked every dt seconds; at: { t = 0 } when the one before it went
--                                   off, kept by the caller
--   happened.isGone(id)             is that placed unit destroyed (what a THEN waits for with "done")?
--   happened.destroyed(name)        is all that this battle card sent gone?
--   happened.killed(name, n)        were n of its ships shot down (all it holds, if that is less)?

local wave = require("wave")
local waves = require("core.waves")
local objectives = require("objectives")
local watch = require("unit_watch")
local passed = require("path_watch")
local destroy = require("core.destroy")

local M = {}
local FLOCK = 0x87
local MISSING = 5  -- looks in a row a unit has none of those parts: one that is made again has them a moment later

local units = {}   -- placed id -> { gone, hit, wantsHit, lost = the most of it that were destroyed, parts = { [kind] = looks without one } }
local cards = {}   -- zone name -> true: destroyed
local goals = {}   -- an objective card's key -> the most of its targets that were destroyed
local stacks = {}  -- the last look's list
local moments = {} -- "2b", "2c" -> true: wave 2 of a challenge map began, is cleared
local kills, during = 0, nil  -- enemy crafts destroyed since sequence `during` began

-- (the editor's PLAY can begin a wave a moment before the play is known here: those go when it ends)
function M.reset(playing)
    if not playing then moments = {} end
    units, cards, goals, stacks, kills, during = {}, {}, {}, {}, 0, nil
    passed.reset()
end

function M.look(list, seq)
    if seq ~= during then kills, during = 0, seq end
    stacks = list
    if cutscene.playing() then return end
    for name, w in pairs(list) do
        local thens = waves.thens(w)
        for i, n in ipairs(thens) do
            local id = n.done and waves.targetBefore(w, i)
            if id then units[id] = units[id] or { lost = 0 } end
        end
        for _, e in ipairs(waves.events(w)) do  -- (its EVENT, its THENs' and its LOCKED card)
            for _, l in ipairs(e.ons) do
                if l.unit then
                    units[l.unit] = units[l.unit] or { lost = 0 }
                    units[l.unit].wantsHit = units[l.unit].wantsHit or l.hit
                    if l.part then
                        units[l.unit].parts = units[l.unit].parts or {}
                        units[l.unit].parts[l.part] = units[l.unit].parts[l.part] or 0
                    end
                elseif l.goal and l.n then
                    goals[l.goal] = math.max(goals[l.goal] or 0, objectives.get_lost(l.goal))
                elseif l.path then
                    passed.want(l.path, l.node)
                end
            end
        end
        if not cards[name] and wave.is_destroyed(name) then cards[name] = true end
    end
    passed.look()
    for id, u in pairs(units) do
        u.gone = u.gone or watch.state(id) == "down"
        local up, all = watch.count(id)
        u.lost = math.max(u.lost, all - up)
        local s = u.parts and watch.unit(id)
        for part, n in pairs(s and u.parts or {}) do
            if n < MISSING then u.parts[part] = destroy.has_part(s.handle, part) and #destroy.parts_of(s.handle, part) == 0 and n + 1 or 0 end
        end
    end
end

function M.isGone(id) return units[id] ~= nil and units[id].gone or false end
function M.destroyed(name) return cards[name] == true end
function M.killed(name, n)
    local w = stacks[name]
    return w ~= nil and wave.get_killed(name) >= math.min(n, waves.ships(w) or n)
end
local function isTrue(l)
    if l.any then return kills >= l.n end
    if l.wave then return moments[l.wave] == true end
    if l.path then return passed.count(l.path, l.node) >= (l.n or 1) end
    if l.card then
        if l.n then return M.killed(l.card, l.n) end
        return M.destroyed(l.card)
    end
    if l.goal then
        if l.n then return (goals[l.goal] or 0) >= l.n end
        return objectives.is_done(l.goal)
    end
    local u = units[l.unit]
    if u and l.part then return u.gone or (u.parts and u.parts[l.part] or 0) >= MISSING end
    return u ~= nil and (u.gone or l.hit and u.hit or l.n ~= nil and u.lost >= l.n) or false
end
function M.event(w)
    local n = 0
    for _, l in ipairs(w.ons) do if isTrue(l) then n = n + 1 end end
    return n > 0 and (not w.all or n == #w.ons)
end
function M.due(w, i, at, dt)
    local n = waves.thens(w)[i]
    at.t = at.t + dt
    local now = at.t >= n.time - 0.001
    if n.done then
        local id = waves.targetBefore(w, i)
        now = id ~= nil and M.isGone(id)
    end
    if n.event then
        if at.since or M.event(n) then at.since = (at.since or 0) + dt end
        local event = at.since ~= nil and at.since > n.delay
        if not n.timed then now = event elseif n.all then now = now and event else now = now or event end
    end
    return now
end

for event, moment in pairs({ challenge_wave_start = "b", challenge_wave_end = "c" }) do
    events.on(event, function(n) moments[string.format("%d", math.floor(n)) .. moment] = true end)
end

-- is the object with that handle this unit, or a fighter of it?
local function isPartOf(s, h)
    if s.class ~= FLOCK then return math.tointeger(s.handle) == h end
    local f = world.flock(math.tointeger(s.handle), { quiet = true })
    for _, m in ipairs(f and f.members or {}) do
        local i = world.info(m.object)
        if i and i.handle == h then return true end
    end
    return false
end
events.on("object_hit", function(e)
    if next(units) == nil or cutscene.playing() then return end
    local h = math.tointeger(e.handle)
    for id, u in pairs(units) do
        local s = u.wantsHit and not u.hit and watch.unit(id)
        if s and isPartOf(s, h) then u.hit = true end
    end
end)
events.on("object_destroyed", function(class, _, enemy)
    if enemy and waves.isShip(class) and not cutscene.playing() then kills = kills + 1 end
end)

return M
