-- ATTACK, an object script for flight groups (2026-12-10, Ison remake: the TIE groups of Ison Corridor's first
-- wave, "as close to how the real game does it"). Read from l02 part 1's scripts on the disc (ISON-ORIGINAL.md):
--   - the groups are not there while a cutscene plays (the original switches them on when the player gets control):
--     each is taken away and made again, the same, when the cutscene ends; then it rides its patrol path (its follow
--     path) from the start;
--   - meanwhile ONE group at a time (one more than HUNT_RANGE from the player) goes after the player for HUNT_TIME
--     seconds, then back to its path, and the next one takes a turn;
--   - after AFTER seconds, or as soon as EARLY_LOSSES groups of the wave are shot down, the whole wave goes for the
--     first target on its list that is still there (the convoy's lead transport), then the next when it is gone;
--   - the last group left, or one with no target left, goes after the player.
-- In the level editor: right-click a flight group > ADD SCRIPTS > ADD ATTACK, then Shift + click each target in order
-- (Shift + click one again takes it off). Groups with the same WAVE number count their losses together.
-- When every group of a wave is shot down, the mission graph's ON WAVE DESTROYED timelines for that wave go off
-- (right-click a group > ADD EVENT > ON WAVE n DESTROYED, or the graph's WHEN menu).
-- Kept with the object (level.json "scripts": { name = "attack", targets = "<placed id>,<placed id>,...", after = 45,
-- hunt = true, wave = 1 }). Edit the numbers below and press Ctrl+R.
-- FIGHTS IN CUTSCENES (2026-12-18, "have the fighting for the far fleet happen in cutscenes"): "cutscenes": true on the
-- script: the group is not taken away while a cutscene plays and keeps its orders, so a battle in the background goes on
-- in the cutscenes (its wave goes in from the start when AFTER is 0: the clock only runs outside cutscenes).

local STEP = 0.25          -- seconds between checks
local AFTER = 45           -- when the script has none: seconds of play before the wave goes for its targets
local HUNT_TIME = 30       -- seconds a group hunts the player before it goes back to its path (the original's 30)
local HUNT_RANGE = 500     -- a group closer than this to the player doesn't take the hunter's turn (the original's 500)
local EARLY_LOSSES = 2     -- groups of a wave shot down that send the wave in before AFTER (the original's 2)

local os_ = require("core.object_scripts")
local Seq = require("core.sequences")

local active = false
local clock = 0            -- seconds of play with no cutscene (the original's timers start when the player gets control)
local waves = {}           -- wave key -> { lost, started, hunter, huntUntil, lastHunter }
local groups = {}          -- handle -> { wave, seen, dead, order (current: "path" / "player" / target handle) }
local wait = 0
local inScene = false      -- a cutscene was playing on the last frame
local parked = {}          -- placed id -> { pose, seq }: a flight group taken away while a cutscene plays, where it was and in which sequence
local back = {}            -- placed id -> the same, with left = seconds to wait: made again, its fighters are still coming in
local BACK_WAIT = 10

local function logf(fmt, ...) log("attack: " .. string.format(fmt, ...)) end
local wake  -- (below)

local function inPlayTest()
    if not level.current() then return false end
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

local function cutscenePlaying() return cutscene and cutscene.playing and cutscene.playing() end

-- the distance along `name` nearest (x, y, z), so a group going back to its path picks it up where it is
local function nearestOn(name, x, y, z)
    local len = path.length(name) or 0
    local best, bestD = 0, math.huge
    for d = 0, len, 100 do
        local p = path.at(name, d)
        if p then
            local dd = (p.x - x) ^ 2 + (p.y - y) ^ 2 + (p.z - z) ^ 2
            if dd < bestD then best, bestD = d, dd end
        end
    end
    return best
end

local function isClosed(name)
    for _, p in ipairs(path.list()) do
        if p.name == name then return p.closed end
    end
    return false
end

-- (sequences: a path of another sequence than the running one isn't ridden, objectives.lua)
local function pathRuns(name)
    local ok, objectives = pcall(require, "objectives")
    return not (ok and type(objectives) == "table" and objectives.path_runs) or objectives.path_runs(name)
end

-- the running sequence (objectives.lua is asked late: it is loaded after this file)
local function sequence()
    local ok, objectives = pcall(require, "objectives")
    return ok and type(objectives) == "table" and objectives.sequence and (objectives.sequence()) or 1
end

local function give(s, g, order, f)
    local name = s.follow_path
    if order == "path" and not (name and name ~= "" and path.length(name) and pathRuns(name)) then order = "none" end
    if g.order == order then return end
    local was = g.order
    g.order = order
    if order == "none" then
        if name and name ~= "" then path.stop(s.handle) end
        return
    end
    if order == "path" then
        local opts = { start = nearestOn(name, f.x, f.y, f.z), loop = isClosed(name) }
        if (tonumber(s.follow_speed) or 0) > 0 then opts.speed = s.follow_speed
        elseif f.speed and f.speed > 0 then opts.speed = f.speed end
        local ok, why = path.follow(s.handle, name, opts)
        logf("group %x (#%d) back on %s%s", s.handle, s.id or 0, name, ok and "" or (": " .. tostring(why)))
        return
    end
    path.stop(s.handle)  -- (off its path, or the path would keep placing it)
    local ok, why = ai.attack(s.handle, order)
    if order == "player" then
        logf("group %x (#%d) goes after the player%s", s.handle, s.id or 0, ok and "" or (": " .. tostring(why)))
    else
        logf("group %x (#%d) goes for %x%s", s.handle, s.id or 0, order, ok and "" or (": " .. tostring(why)))
    end
    if was == nil and group and group.release then group.release(s.handle) end
end

-- the TARGETS text "30,31,32" as a list of placed ids
local function idsOf(text)
    local ids = {}
    for n in tostring(text or ""):gmatch("%d+") do ids[#ids + 1] = math.tointeger(tonumber(n)) end
    return ids
end

local function liveTarget(text, byId)
    for _, id in ipairs(idsOf(text)) do
        local t = byId[math.tointeger(tonumber(id) or 0) or 0]
        if t and world.info(t.handle) then return math.tointeger(t.handle) end
    end
end

local function step(inCutscene)  -- (inCutscene: only the FIGHTS IN CUTSCENES groups get orders)
    local list = world.spawned()
    local byId, mine = {}, {}
    for _, s in ipairs(list) do
        if s.id then byId[s.id] = s end
        local e = os_.entry(s, "attack")
        if e and s.class == 0x87 then mine[#mine + 1] = { s = s, e = e } end
    end
    local p = player.position()
    -- who is still flying, losses per wave
    local alive = {}
    for _, m in ipairs(mine) do
        local s, e = m.s, m.e
        local key = tostring(math.tointeger(tonumber(e.wave) or 1) or 1)
        local w = waves[key]
        if not w then
            w = { lost = 0, started = false, after = math.huge }
            waves[key] = w
        end
        w.after = math.min(w.after, tonumber(e.after) or AFTER)
        local g = groups[s.handle]
        if not g then
            g = { wave = key }
            groups[s.handle] = g
            if group and group.release then group.release(s.handle) end  -- (not held by a flight group controller)
        end
        local f = world.flock(s.handle, { quiet = true })
        m.f, m.w, m.g = f, w, g
        if f and (f.alive or 1) > 0 then
            alive[key] = (alive[key] or 0) + 1
        elseif not g.dead then
            g.dead = true
            w.lost = w.lost + 1
            logf("group %x (#%d) of wave %s shot down (%d lost)", s.handle, s.id or 0, key, w.lost)
        end
    end
    -- a whole wave shot down: the mission graph's ON WAVE DESTROYED timelines for it go off (2026-12-11)
    for key, w in pairs(waves) do
        if not w.destroyed and w.lost > 0 and (alive[key] or 0) == 0 then
            w.destroyed = true
            logf("wave %s destroyed (%d group(s) shot down)", key, w.lost)
            if cutscene and cutscene.wave_destroyed then cutscene.wave_destroyed(tonumber(key)) end
        end
    end
    for key, w in pairs(waves) do
        if not w.started and (clock >= w.after or w.lost >= EARLY_LOSSES) then
            w.started = true
            logf("wave %s goes in (%s)", key, clock >= w.after and string.format("%.0f s", clock) or (w.lost .. " groups lost"))
        end
        if w.hunter and (clock >= w.huntUntil or (groups[w.hunter] and groups[w.hunter].dead)) then
            w.lastHunter, w.hunter = w.hunter, nil
        end
    end
    -- the hunter's turn (before the wave goes in): the group nearest the player that is more than HUNT_RANGE away
    for key, w in pairs(waves) do
        if not w.started and not w.hunter and p then
            local best, bestD = nil, math.huge
            for _, m in ipairs(mine) do
                if m.g.wave == key and not m.g.dead and m.f and m.e.hunt ~= false then
                    local d = math.sqrt((m.f.x - p.x) ^ 2 + (m.f.y - p.y) ^ 2 + (m.f.z - p.z) ^ 2)
                    if m.s.handle == w.lastHunter then d = d + 1e6 end  -- (another one first, when there is one)
                    if d > HUNT_RANGE and d < bestD then best, bestD = m.s.handle, d end
                end
            end
            if best then w.hunter, w.huntUntil = best, clock + HUNT_TIME end
        end
    end
    for _, m in ipairs(mine) do
        local s, e, f, w, g = m.s, m.e, m.f, m.w, m.g
        if f and not g.dead and not (inCutscene and e.cutscenes ~= true) then
            local order
            if w.started then
                order = ((alive[g.wave] or 0) <= 1 and w.lost > 0) and "player" or liveTarget(e.targets, byId) or "player"
            elseif w.hunter == s.handle then
                order = "player"
            else
                order = "path"
            end
            give(s, g, order, f)
        end
    end
end

-- a flight group made again comes with its fighters asleep (the game skips their update: they never fire, and shot
-- they never die, 2026-12-18): wake the group and every fighter
wake = function(h)
    if not world.freeze then return end
    pcall(world.freeze, h, false)
    local f = world.flock(h, { quiet = true })
    local woke, left = 0, 0
    for _, m in ipairs(f and f.members or {}) do
        if m.object and m.asleep then
            local ok, r = pcall(world.freeze, m.object, false)
            if ok and r then woke = woke + 1 else left = left + 1 end
        end
    end
    if woke + left > 0 then logf("group %x: %d fighter(s) woken%s", h, woke, left > 0 and (", " .. left .. " not") or "") end
end

-- the groups made again after a cutscene, once their fighters are there: awake, and where they were (another sequence began:
-- where they are placed)
local function comeBack(dt)
    local placed = Seq.placedById()
    for id, b in pairs(back) do
        b.left = b.left - dt
        local s = placed[id]
        local f = s and world.flock(s.handle, { quiet = true })
        if f and (f.alive or 0) > 0 then
            wake(s.handle)
            if b.pose and b.seq == sequence() then Seq.putPlayed(s, b.pose) end
            back[id] = nil
            logf("group #%d made again as %x", id, s.handle)
        elseif b.left <= 0 then
            back[id] = nil
            logf("group #%d not made again", id)
        end
    end
end

events.on("update", function(dt)
    local now = inPlayTest()
    if now ~= active then
        active = now
        clock, waves, groups, wait, parked, back, inScene = 0, {}, {}, 0, {}, {}, false
    end
    if not active then return end
    if cutscenePlaying() then
        -- (checked when the cutscene starts and then every STEP, not every frame: world.spawned() is not cheap)
        if not inScene then inScene, wait = true, 0 end
        wait = wait - (dt or 0)
        if wait > 0 then return end
        wait = STEP
        -- (as Ison's groups, which the mission switches on only when the player gets control: its fighters would fight
        --  the convoy in the intro, 2026-12-10)
        for _, s in ipairs(world.spawned()) do
            -- (one that is also HIDDEN FOR CUTSCENE stays: the cutscene called it in on purpose, 2026-12-11)
            local e = s.class == 0x87 and os_.entry(s, "attack")
            if e and e.cutscenes ~= true and not os_.entry(s, "hidden") then
                -- (put away under its placed id and brought back under it: its cards, EVENTs and ON DEATH still mean it)
                local id = s.mod == "level_editor" and math.tointeger(s.id)
                local f = id and world.flock(s.handle, { quiet = true })
                local was = f and (f.alive or 0) > 0 and (back[id] or { pose = Seq.poseOf(s), seq = sequence() })
                if was and world.stash(id) then
                    parked[id], back[id] = was, nil
                    logf("group %x (#%d) taken away until the cutscene ends", s.handle, id)
                end
            end
        end
        if ai and ai.attack then step(true) end  -- (the FIGHTS IN CUTSCENES groups keep fighting)
        return
    end
    if inScene then inScene, wait = false, 0 end
    for id, was in pairs(parked) do
        local ok, why = world.unstash(id)
        if ok then back[id], was.left = was, BACK_WAIT else logf("group #%d not made again: %s", id, tostring(why)) end
    end
    parked = {}
    if next(back) then comeBack(dt or 0) end
    clock = clock + (dt or 0)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if ai and ai.attack and not next(back) then step() end  -- (a wave whose groups are on their way back isn't destroyed)
end)
local function reset() clock, waves, groups, parked, back = 0, {}, {}, {}, {} end
events.on("level_play", reset)
events.on("level_end", function()
    active = false
    reset()
end)

return { wake = wake }
