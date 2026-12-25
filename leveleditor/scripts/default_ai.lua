-- The default AI controller (2026-12-05: "all objects get set the default ai, for flight controllers, its circle
-- in 1 spot"). In a custom level's play test (PLAY SCENE or FLY) every placed object gets it:
--
--   flight group (class 0x87) with no path of its own   circles round its spot: it rides a hidden loop (a spline path,
--                                                       group "ai", not drawn or listed) at its cruise speed; its
--                                                       fighters follow and break off to fight enemies that come near
--   walker (AT-AT 0x9B, AT-ST 0x9C, AT-PT 0x9D)         stands still (2026-12-05): pinned on its spot, awake
--                                                       and animating, free to turn; its guns fire at enemies
--                                                       (2026-12-06). DRIVE moves it (the pin follows it)
--                                                       A flight group of walkers (ground flock) stands still too
--   a lone craft with no flight AI of its own           rides the same kind of loop itself, round its own spot
--   (LOOPERS: the Imperial shuttle 0x75)
--   anything that follows an editor path                keeps its path (spline_path.cpp starts it)
--   anything tagged to a flight group controller        nothing: the group flies it (group_ctrl.cpp)
--   a craft with the LAND / TAKE OFF script             with its path (SET LAND / TAKE OFF POINT): nothing,
--                                                       land_takeoff.lua flies it. Without (older levels): flies as a
--                                                       normal ship, the same loop round its spot (placed LANDED:
--                                                       nothing, land_takeoff.lua holds it on the ground; it circles
--                                                       round where it took off to: M.circle)
--   a lander with a DROP action script                  nothing: drop_cargo.lua flies it along its path
--   anything else                                       the game's own AI, as in a mission
--
-- A lone fighter placed on its own becomes a flight group of one for the test (world_spawn.cpp letGoPlaced), so it
-- circles too. The shuttle can't (its flight group of one crashed STOP, 2026-12-05) and has no mover by itself, so
-- it hung in the air: it rides its own loop instead (2026-12-05: "isn't that supposed to be the default ai
-- script"). STOP SCENE / Stop put everything back and the loops go. Edit the numbers below and press Ctrl+R.
-- (Replaces the engine's own circle, world_spawn.cpp flyCircles: 1500 wide, a lap took ~2.5 minutes, so it looked
--  straight in the test.)

local RADIUS = 200       -- the loop's radius (world units): a lap at 105 takes about 12 s (2026-12-05: 600 turned
                         -- "very very slowly", they should stay close to their spawn point; 250 looked good, 200 chosen)
local POINTS = 12        -- points on the loop (the curve runs smoothly through them)
local SPEED = 105        -- when the group has no speed of its own (FLIGHT GROUP panel SPEED)
local SCAN = 0.5         -- seconds between looks for objects that have no controller yet
local PREFIX = "_ai_"    -- the hidden loops' names: _ai_<handle>

local objectScripts = require("core.object_scripts")

local WALKERS = { [0x9B] = true, [0x9C] = true, [0x9D] = true }
-- lone craft that would hang in the air in a test (no mover, and not swapped for a flight group of one)
local LOOPERS = { [0x75] = true }

local active = false     -- a play test is on
local given = {}         -- handle -> the loop's name, "stand" (pinned), false (none / tried); nil: not looked at yet
local wait = 0

local function inPlayTest()
    if not level.current() then return false end
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

-- which controller an object from world.spawned() gets: "circle", "stand", or nil (the game's own AI)
local function controllerOf(s)
    if s.landed then return nil end  -- (LANDED: it stays parked where it was placed, see landingPoses)
    if s.follow_path and s.follow_path ~= "" then return nil end
    -- (tagged to a flight group controller: the group flies it; a loop of its own fought it, 2026-12-08)
    if group and group.of and group.of(s.handle) then return nil end
    -- (made by a spawner, require("core.spawner"): it was given its attack order there, 2026-12-09)
    if objectScripts.entry(s, "spawner") then return nil end
    if objectScripts.entry(s, "flyby") then return nil end  -- (an AMBIENT FLYBYS zone's group: core.flyby flies it)
    -- (DEFEND: scripts\defend.lua moves its leader round what it guards, 2026-12-10)
    if objectScripts.entry(s, "defend") then
        local e = objectScripts.entry(s, "defend")
        if (tonumber(e.target) or 0) > 0 then return nil end
    end
    -- (ATTACK: scripts\attack.lua gives its orders, 2026-12-10)
    if objectScripts.entry(s, "attack") then return nil end
    -- (DROP CARGO: scripts\drop_cargo.lua flies it along its drop path, 2026-12-16)
    if objectScripts.entry(s, "drop_cargo") then return nil end
    -- (LAND / TAKE OFF: a normal flying ship, 2026-12-09: never swapped for a flight group of one, so it rides the loop.
    --  With its IN > NODE > END path (2026-12-16, SET LAND / TAKE OFF POINT) land_takeoff.lua flies it: nothing here)
    local lt = objectScripts.entry(s, "land_takeoff")
    if lt then return tostring(lt.path or "") ~= "" and nil or "circle" end
    if WALKERS[s.class] then return "stand" end
    if s.class == 0x87 or LOOPERS[s.class] then return "circle" end
    return nil
end

-- a walker stands on its spot (on the ground, turning allowed)
local function stand(s)
    local ok, why = world.pin(s.handle, true, { y = false, rotation = false, fire = true })
    if not ok then
        log(string.format("default ai: walker %x: can't stand still (%s)", s.handle, tostring(why)))
        return false
    end
    given[s.handle] = "stand"
    log(string.format("default ai: walker %x (class %02X) stands still", s.handle, s.class))
    return true
end

-- a flight group (or a LOOPERS craft) rides a closed loop round its spot (its spawn point is the centre, so it never
-- strays more than RADIUS from it), starting on its left and going the way it faces. throughHere: the loop passes
-- through where it is now instead (its centre RADIUS to its right), so it flies straight on into it with no jump
-- (land_takeoff.lua after a take off; 2026-12-09: it "teleports to its circling path")
local function startCircle(s, throughHere)
    local f = s.class == 0x87 and world.flock(s.handle, { quiet = true }) or world.info(s.handle)
    if not f then return false end
    if s.class == 0x87 and WALKERS[f.craft] then  -- (a ground flock of walkers stands still)
        given[s.handle] = false
        log(string.format("default ai: flight group %x of walkers (class %02X) stands still", s.handle, f.craft))
        return true
    end
    local yaw = math.rad(world.facing(s.handle) or 0)  -- (yaw 0 = +z, 90 = +x)
    local fx, fz = math.sin(yaw), math.cos(yaw)
    local rx, rz = fz, -fx                              -- (the loop starts RADIUS to the other side)
    local cx, cz = f.x, f.z
    if throughHere then cx, cz = f.x + RADIUS * rx, f.z + RADIUS * rz end
    local pts = {}
    for k = 0, POINTS - 1 do
        local t = 2 * math.pi * k / POINTS
        local c, sn = math.cos(t), math.sin(t)
        pts[#pts + 1] = { x = cx + RADIUS * (-rx * c + fx * sn), y = f.y, z = cz + RADIUS * (-rz * c + fz * sn) }
    end
    local name = string.format("%s%x", PREFIX, s.handle)
    local ok, why = path.new(name, pts)
    if not ok then
        log(string.format("default ai: flight group %x: no loop (%s)", s.handle, tostring(why)))
        return false
    end
    path.closed(name, true)
    path.group(name, "ai")
    path.show(name, false)
    local speed = (s.class == 0x87 and f.speed and f.speed > 0) and f.speed or SPEED
    ok, why = path.follow(s.handle, name, { speed = speed })
    if not ok then
        path.delete(name)
        log(string.format("default ai: flight group %x: can't ride its loop (%s)", s.handle, tostring(why)))
        return false
    end
    given[s.handle] = name
    log(string.format("default ai: %s %x circles on its spot (radius %.0f, speed %.0f)",
                      s.class == 0x87 and "flight group" or string.format("class %02X", s.class), s.handle, RADIUS, speed))
    return true
end

local function give()
    for _, s in ipairs(world.spawned()) do
        if given[s.handle] == nil then
            local c = controllerOf(s)
            local ok = (c == "circle" and startCircle(s)) or (c == "stand" and stand(s))
            if not ok then given[s.handle] = false end  -- (none, or tried: not again this test)
        end
    end
end

local function clear()
    for h, name in pairs(given) do
        if name == "stand" then
            world.pin(h, false)  -- (still there only after FLY from a scene; Stop makes them again anyway)
        elseif name then
            path.delete(name)
        end
    end
    given = {}
end

-- LANDED (2026-12-08: "I want to place it with its wings up, not down, at a platform"): a placed unit with its
-- landing pose turned on (the level editor's LANDED button, world.set_landed, saved in level.json "landed") shows its
-- landing pose right away: the Lambda shuttle's wings folded up, the landers' gear down. In edit mode and in play
-- (each new object gets it again: Play / Stop make them again). In play it gets no controller above, so it stays on
-- its spot until a script or a cutscene TAKE OFF moves it. Turned off again: back to its flight pose.
local posed = {}   -- handle -> the pose set last (true landed, false flight); nil: never touched
local poseWait = 0
local function landingPose(h, landed)
    if lander and lander.state and lander.state(h) then return lander.gear(h, landed and 0 or 1, true) end
    if ai and ai.wings and ai.wings(h) then return ai.wings(h, not landed, true) end
    return false, "it has no wings or gear to move"
end
local function landingPoses(dt)
    poseWait = poseWait - (dt or 0)
    if poseWait > 0 then return end
    poseWait = 0.25
    if not level.current() then
        posed = {}
        return
    end
    for _, s in ipairs(world.spawned()) do
        local want = s.landed == true
        if (posed[s.handle] or false) ~= want then
            local ok, why = landingPose(s.handle, want)
            if not ok and want then
                log(string.format("default ai: %x (class %02X): no landing pose (%s)", s.handle, s.class, tostring(why)))
            end
            posed[s.handle] = want
        end
    end
end
events.on("update", landingPoses)

events.on("update", function(dt)
    local now = inPlayTest()
    if now ~= active then
        active = now
        clear()
        wait = 0
    end
    if not active then return end
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = SCAN
    give()
end)
-- FLY (also from a playing scene): the engine lets every placed object go again, which unpins the walkers and swaps
-- lone fighters for flight groups, so every object gets its controller again
events.on("level_play", function()
    clear()
    wait = 0
end)
events.on("level_end", function()
    active = false
    clear()
end)

local M = {}
-- a craft circles round where it is now on its own hidden loop, as a flight group does (land_takeoff.lua: a craft that
-- has taken off flies on). true, or false and why
function M.circle(handle)
    if not active then return false, "not in a play test" end
    if given[handle] then M.release(handle) end
    for _, s in ipairs(world.spawned()) do
        if s.handle == handle then
            if startCircle(s, true) then return true end
            given[handle] = false
            return false, "no loop (see the log)"
        end
    end
    return false, "not a placed object"
end
-- its controller ends (its loop goes); it keeps flying as the game flies it
function M.release(handle)
    local name = given[handle]
    if name == "stand" then
        world.pin(handle, false)
    elseif name then
        path.stop(handle)
        path.delete(name)
    end
    given[handle] = false  -- (handed over: not given a loop again this test; M.circle can still give one)
    return true
end
-- a placed object was put somewhere else (objectives.lua: its spot in the running sequence): its loop or its stand is
-- made again there
function M.moved(handle)
    if given[handle] then M.release(handle) end
    given[handle] = nil
    wait = 0
end
return M
