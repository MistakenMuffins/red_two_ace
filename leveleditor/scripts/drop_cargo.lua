-- DROP CARGO (2026-12-16; reworked the same day, thread "Overhaul the lander path drop"): the Imperial landers' cargo
-- drops, each on its own path IN > NODE > END (core.shuttle_paths): the Imperial lander has DROP AT-AT, the
-- AT-ST lander DROP AT-ST SLOW and DROP AT-ST FAST, the fast one identical to the old trigger zone's Rebel Strike
-- drop. So the three drops are the engine's proven moves, only started from the
-- path instead of a trigger zone:
--
--   atat       (lander 0xA1, DROP AT-AT) mods\atat_drop_test's carry ("nearly perfect", 2026-12-16): an AT-AT made
--              asleep and carried HANG under the lander, the engine's fly-by (ai._flyby) across the spot, let go as the
--              fly-by starts to leave, falling with the box's numbers (half the lander's speed, drag 1/s, gravity 200),
--              woken on the ground with the step-out pose (LANDER-CARGO-SWAP.md)
--   atst_slow  (AT-ST lander 0xA2, DROP AT-ST SLOW) the original game's drop: ai.drop_cargo, as the old DROP CARGO zone:
--              it flies in and lands on the spot, its box drops, the doors open, an AT-ST walks out, it takes off
--   atst_fast  (AT-ST lander 0xA2, DROP AT-ST FAST) Rebel Strike's fly-by drop: ai.flyby_drop with its defaults, as
--              the old FLY-BY DROP zone (RS-FLYBY-DROP.md: the U-shaped swoop, braking to 0.3 x cruise with the nose
--              flared, the box let go HEIGHT over the spot while still moving, speeding off climbing)
--
-- The lander starts the play on IN (its path's first point) and sets off after DELAY s (or on
-- require("core.object_scripts").wake(handle, "drop") with WAIT FOR CALL, or a RUN ACTION SCRIPT zone). It RIDES its
-- path (2026-12-16 13:20 UTC: a path's shape was ignored before): SLOW all the
-- way to the NODE (the top dot of its line in level edit; the spot under it is where the cargo lands), slowing to a
-- hover there, then lands; FAST / AT-AT until HANDOFF before the NODE at the fly-by's cruise, then the engine's fly-by
-- (the RS swoop and brake line) crosses the spot the way the path heads through the NODE. When it is done it flies on
-- along the path's points after the NODE to END (core.shuttle_paths.flyOut) and is removed there. cargo.dropped(handles, ship, spot) fires when the cargo is
-- out. The AT-ST lander's box: shuttle.cpp carries it (always 30 under it) and keeps a dropped one until Stop.
-- WALK (2026-12-18, thread "paths from AT-ST and AT-AT drops"): once down, the walker walks (core.drop_walk): the
-- drop's WALK PATH (`walk`, a level path's name), else (AUTO, "") the nearest level path's point near where it landed
-- and on along that path, else a short walk straight on out of the box; it stands at the end and fights.
-- CUTSCENES (2026-12-18): a lander the playing cutscene works on (FREEZE, MOVE ... on its row) waits on IN; a MOVE on
-- its own drop path is its call: the cutscene lets go of it (cutscene.release) and the drop sets off at the MOVE's time.
-- (The cutscene's old DROP CARGO / FLY-BY DROP events are retired.) A lander no cutscene event names drops on its DELAY.
--
-- Edit the numbers below and press Ctrl+R.

local os_ = require("core.object_scripts")
local sp = require("core.shuttle_paths")
local dw = require("core.drop_walk")

local G, DRAG = 200, 1     -- the cargo box's own fall (OBJimperialLanderBox::Update); the carried AT-AT falls the same
local OUT_ACCEL = 4        -- seconds it takes to speed up on the way out to END
local OUT = { atat = 450, atst_slow = 300, atst_fast = 500 }  -- its speed on the way out
local SCAN = 0.1
local IN_SPEED = { atat = 500, atst_slow = 300, atst_fast = 500 }  -- its speed riding its path in (fly-bys: their cruise)
local SLOW_TO, SLOW_OVER = 50, 700  -- SLOW: it slows to SLOW_TO over the NODE, eased over the last SLOW_OVER
local HANDOFF = 2200       -- FAST / AT-AT: this far before the NODE the engine's fly-by takes over (its curve and brake line)
local WALK_AFTER = 1       -- seconds a landed walker stands before it walks (an AT-AT wakes, an AT-ST is out of its box)

local runs = {}   -- lander handle -> its run
local gen = 0     -- grows each clear (a walk timer from an earlier play does nothing)
local made = {}   -- every walker a drop made this play (AT-ATs and AT-STs): removed when the play or scene ends
local active, wait = false, 0

local function inPlay()
    if not level.current() then return false end
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

local function num(v, d) v = tonumber(v) return v ~= nil and v or d end

-- a RUN ACTION SCRIPT zone names this placed craft (trigger target "id:<placed id>@..."): it waits for that call
-- (2026-12-16: else it set off before the player was in the zone)
local function zoneCalls(id)
    if not (trigger and trigger.list and id and id > 0) then return false end
    for _, z in ipairs(trigger.list()) do
        if z.action == "craft_action" and tonumber(tostring(z.target or ""):match("^id:(%d+)")) == id then return true end
    end
    return false
end
local function say(r, text) log(string.format("drop cargo: %x %s", r.h, text)) end

-- a walker of this drop is down: it walks (core.drop_walk), WALK_AFTER s later. One made after its play or scene
-- ended (an engine drop's box still landing) is removed at once (2026-12-18: replayed cutscenes piled walkers up)
local function walk(r, c, g)
    if g ~= gen then
        if world.info(c) then world.despawn(c) end
        return
    end
    made[c] = true
    timer.after(WALK_AFTER, function()
        if g ~= gen or not world.info(c) then return end
        local what, why = dw.send(c, r.walk, { yaw = r.yaw })
        if not what then say(r, "its walker can't walk: " .. tostring(why)) end
    end)
end

-- its kind (levels saved before the overhaul: style / cargo)
local function kindOf(s, e)
    local k = tostring(e.kind or "")
    if k == "atat" or k == "atst_slow" or k == "atst_fast" then return k end
    if s.class == 0xA1 then return "atat" end
    return e.style == "fast" and "atst_fast" or "atst_slow"
end

local function out(r)
    if r.out then return end
    r.out = true
    local ok, why = sp.flyOut(r.h, r.path, { node = r.node, speed = OUT[r.kind] or 400, from = r.kind == "atst_slow" and 60 or 250, accel = OUT_ACCEL })
    if not ok then say(r, "out: " .. tostring(why)) end
end

-- ---- DROP AT-AT: the carried walker (atat_drop_test) ----
local function carry(r)
    local i = world.info(r.h)
    if not (i and r.cargo) then return end
    local rot = world.get_rotation(r.h)
    r.yaw = rot and rot.yaw or r.yaw
    world.set_position(r.cargo, { x = i.x, y = i.y - r.hang, z = i.z })
    world.set_rotation(r.cargo, { yaw = r.yaw or 0, pitch = 0, roll = 0 })
end

local function makeAtat(r)
    local i = world.info(r.h)
    if not i then return end
    local gy = sp.groundAt(i.x, i.z, i.y - 100)
    r.making = true
    -- (made awake on the ground under it, so one update builds its pose, then put to sleep and carried)
    local ok, why = world.spawn { class = 0x9B, act = true, ground = true, x = i.x, y = gy, z = i.z, yaw = r.yaw or 0,
        done = function(c, err)
            r.making = false
            if not c then return say(r, "AT-AT spawn failed: " .. tostring(err)) end
            if runs[r.h] ~= r then world.despawn(c) return end
            r.cargo = c
            made[c] = true
            world.set_asleep(c, true)
            world.set_team(c, "imperial")
            carry(r)
        end }
    if ok == false then r.making = false say(r, "AT-AT spawn refused: " .. tostring(why)) end
end

local function atatStep(r, dt)
    if r.stage == "carry" then
        if not (r.cargo and world.info(r.cargo)) then r.stage = "done" return end
        carry(r)
        if ai.flyby_stage(r.h) == "leave" or ai.landing(r.h) ~= "flyby" then
            local x, y, z = world.get_velocity(r.h)
            r.v = { x = num(x, 0) * 0.5, y = num(y, 0) * 0.5, z = num(z, 0) * 0.5 }  -- (LanderBoxRelease: half its speed)
            r.stage, r.t = "fall", 0
            say(r, "lets go of the AT-AT")
        end
    elseif r.stage == "fall" then
        local a = world.info(r.cargo)
        if not a then r.stage = "done" return end
        local v = r.v
        v.x, v.z = v.x - v.x * DRAG * dt, v.z - v.z * DRAG * dt
        v.y = v.y - v.y * DRAG * dt - G * dt
        local x, y, z = a.x + v.x * dt, a.y + v.y * dt, a.z + v.z * dt
        local gy = sp.groundAt(x, z)
        if (gy and y <= gy) or r.t > 20 then
            gy = gy or y
            world.set_position(r.cargo, { x = x, y = gy, z = z })
            world.set_rotation(r.cargo, { yaw = r.yaw or 0, pitch = 0, roll = 0 })
            world.set_asleep(r.cargo, false)  -- (awake: its walk state keeps it on the ground from now on)
            if fx and fx.ground_dust then fx.ground_dust(x, z, 70) end  -- (2026-12-18: the AT-AT fall's impact dust)
            world.set_team(r.cargo, "imperial")
            world.pose(r.cargo, "stand")
            r.stage = "done"
            say(r, "AT-AT down and awake")
            walk(r, r.cargo, gen)
            if cargo and cargo.dropped then cargo.dropped({ r.cargo }, r.h, r.spot) end
        else
            world.set_position(r.cargo, { x = x, y = y, z = z })
        end
    end
    -- (the lander: on to END once its fly-by is over)
    if r.stage ~= "carry" and world.info(r.h) and ai.landing(r.h) ~= "flyby" then out(r) end
end

-- ---- the start ----
-- the drop itself (the engine's move), once it has ridden its path in
local function start(r)
    r.riding = false
    if runs[r.h] ~= r or not world.info(r.h) then return end
    world.set_asleep(r.h, false)
    -- (a fly-by starts at the speed it has (shuttle.cpp startFlyby reads +0xC0): one that sets off from IN without a
    --  ride first would start from a standstill, so it is given its cruise along its nose; RS's dropships are at cruise)
    if r.kind ~= "atst_slow" and (world.get_speed(r.h) or 0) < 100 and world.set_velocity then
        local v, y = IN_SPEED[r.kind] or 500, math.rad(world.facing(r.h) or r.yaw or 0)
        world.set_velocity(r.h, math.sin(y) * v, 0, math.cos(y) * v)
    end
    local spot = { x = r.spot.x, z = r.spot.z, yaw = r.spot.yaw }
    local ok, why
    local g = gen
    if r.kind == "atst_slow" then
        -- (the old DROP CARGO zone: lands on the spot HEIGHT over it, the box drops, an AT-ST walks out, it takes off)
        ok, why = ai.drop_cargo(r.h, spot, { hover = r.height, ["then"] = function() out(r) end, done = function(out)
            for _, c in ipairs(out or {}) do walk(r, c, g) end
        end })
    elseif r.kind == "atst_fast" then
        -- (the old FLY-BY DROP zone: ai.flyby_drop with its RS defaults; HEIGHT is the ship's over the spot)
        ok, why = ai.flyby_drop(r.h, spot, { height = r.height, ["then"] = function() out(r) end, done = function(out)
            for _, c in ipairs(out or {}) do walk(r, c, g) end
        end })
    else
        ok, why = ai._flyby(r.h, spot.x, spot.z, spot.yaw, { height = math.max(r.height, r.hang + 40) })
        r.stage = "carry"
    end
    if not ok then
        r.broken = true
        return say(r, "can't set off: " .. tostring(why))
    end
    say(r, "drops (" .. r.kind .. ")")
end

local function go(r)
    if r.going then return end
    r.going, r.t = true, 0
    local to = r.kind == "atst_slow" and r.nodeD or (r.nodeD - HANDOFF)
    if to < 300 then return start(r) end  -- (too short a way in to ride: straight into the drop)
    r.riding = true
    local ok, why = sp.ride(r.h, r.path, { to = to, speed = IN_SPEED[r.kind] or 400,
        slow_to = r.kind == "atst_slow" and SLOW_TO or nil, slow_over = SLOW_OVER, arrive = function() start(r) end })
    if not ok then
        say(r, "can't ride its path: " .. tostring(why))
        return start(r)
    end
    say(r, string.format("sets off (%s), riding %s to %.0f", r.kind, r.path, to))
end

-- a lander with DROP CARGO seen for the first time in this play: on IN facing the NODE, waiting
local function adopt(s, e)
    local h = s.handle
    local name = tostring(e.path or "")
    -- (its NODE: the path's inner point nearest it, where it was placed)
    local i = world.info(h)
    local inn, node, _, k = sp.points(name, i and { x = i.x, y = i.y, z = i.z } or nil)
    if not inn then
        runs[h] = { h = h, broken = true }
        return log(string.format("drop cargo: %x has no drop path (right-click it > ACTION SCRIPTS)", h))
    end
    local kind = kindOf(s, e)
    if (kind == "atst_slow" or kind == "atst_fast") and not (lander.box and lander.box(h)) then
        log(string.format("drop cargo: %x has no box (class %02X): it flies the drop with nothing", h, s.class))
    end
    local nodeD = sp.distanceAt(name, node)
    local yaw = sp.yawAt(name, nodeD) or 0  -- (the way it crosses the spot: the path's through the NODE)
    local gy = sp.groundAt(node.x, node.z, node.y - num(e.height, 80))
    local r = { h = h, path = name, node = k, nodeD = nodeD, kind = kind, height = math.max(20, node.y - gy), hang = num(e.hang, 50),
                walk = tostring(e.walk or ""), delay = num(e.delay, 0), waitCall = e.wait == true or zoneCalls(s.id), t = 0, yaw = yaw,
                spot = { x = node.x, y = gy, z = node.z, yaw = yaw } }
    runs[h] = r
    -- (asleep while it waits: a lander nobody flies is held where it hovers by shuttle.cpp, which put it straight back
    --  on the NODE when it was only pinned on IN, 2026-12-16 13:06 UTC: "fly straight up, teleport down")
    world.set_asleep(h, true)
    world.set_position(h, { x = inn.x, y = inn.y, z = inn.z })
    world.set_rotation(h, { yaw = sp.yawAt(name, 0) or yaw, pitch = 0, roll = 0 })
    if lander and lander.gear then lander.gear(h, 1, true) end
    if kind == "atat" then makeAtat(r) end
    say(r, string.format("%s on %s (spot %.0f %.0f, height %.0f)%s", kind, name, node.x, node.z, r.height,
        r.waitCall and ", waits for a call" or (r.delay > 0 and string.format(", sets off in %.0f s", r.delay) or "")))
end

local function step(r, dt)
    if r.broken then return end
    r.t = r.t + dt
    if not world.info(r.h) then
        -- (gone at END: an AT-AT still falling is let down by its own run)
        if r.kind == "atat" and r.stage == "fall" then atatStep(r, dt) end
        return
    end
    if not r.going or r.riding then
        if r.cargo then carry(r) end
        if r.riding then return end
        if cutscene and cutscene.holds and cutscene.holds(r.h) then return end  -- (its cutscene's MOVE calls it)
        if not r.waitCall and r.t >= r.delay and not r.making and (r.kind ~= "atat" or r.cargo) then go(r) end
        return
    end
    if r.kind == "atat" then atatStep(r, dt) end
end

local function scan()
    local seen = {}
    for _, s in ipairs(world.spawned()) do
        local e = os_.entry(s, "drop_cargo")
        if e then
            seen[s.handle] = true
            if not runs[s.handle] then adopt(s, e) end
            local r = runs[s.handle]
            if e.go and r then
                os_.change(s, "drop_cargo", { go = false })
                if not r.broken then r.waitCall = false r.delay = 0 end
            end
        end
    end
    for h, r in pairs(runs) do
        -- (a lander gone at END keeps its run while its AT-AT is still falling)
        if not seen[h] and not (r.kind == "atat" and r.stage == "fall") then
            if r.cargo and r.stage ~= "done" and r.stage ~= "fall" and world.info(r.cargo) then world.despawn(r.cargo) end
            runs[h] = nil
        end
    end
end

local function clear()
    for _, r in pairs(runs) do
        if r.cargo and world.info(r.cargo) then world.despawn(r.cargo) end
    end
    dw.clear()
    for c in pairs(made) do
        if world.info(c) then world.despawn(c) end
    end
    made = {}
    gen = gen + 1
    runs, wait = {}, 0
end

events.on("update", function(dt)
    local now = inPlay()
    if now ~= active then
        active = now
        clear()
    end
    if not active then return end
    dt = dt or 0
    for _, r in pairs(runs) do step(r, dt) end
    wait = wait - dt
    if wait > 0 then return end
    wait = SCAN
    scan()
    dw.tidy()
end)
-- a cutscene MOVE starts on a lander with a DROP: on its own drop path it is the drop's call (the cutscene lets go)
if cutscene and cutscene.release then
    events.on("cutscene_move", function(gh, pathName)
        for h, r in pairs(runs) do
            local i = world.info(h)
            if i and (h == gh or i.handle == gh) and not r.broken then
                if pathName ~= r.path then
                    return say(r, "a cutscene MOVE on " .. tostring(pathName) .. ", not its drop path " .. r.path .. ": the cutscene moves it")
                end
                local ok, why = cutscene.release(h)
                if not ok then return say(r, "cutscene MOVE: can't take it from the cutscene: " .. tostring(why)) end
                r.waitCall, r.delay = false, 0
                if not r.going then r.t = 0 end
                say(r, "its cutscene MOVE on " .. r.path .. ": sets off")
                return
            end
        end
    end)
end
events.on("level_play", clear)
events.on("level_end", function() clear() active = false end)

local M = {}
-- the run of a lander (nil: none): { kind, stage, going, ... }
function M.state(h) return runs[h] end
-- the same as core.object_scripts.wake(h, "drop") (RUN ACTION SCRIPT zones)
function M.go(h)
    local r = runs[h]
    if not r then return false, "no drop on it (or not in play)" end
    if r.broken then return false, "its drop is broken (see the log)" end
    r.waitCall, r.delay = false, 0
    return true
end
M.zoneCalls = zoneCalls
return M
