-- LAND / TAKE OFF (2026-12-09; reworked 2026-12-16, thread "Overhaul the lander path drop"): an object script for the
-- shuttles (Lambda 0x75, Imperial lander 0xA1, AT-ST lander 0xA2) and any other flying ship. 2026-12-16: shuttles
-- are controlled only by their action scripts and set with paths (right-click > SET LAND / TAKE OFF POINT); a landed
-- one can be sent off by a RUN ACTION SCRIPT trigger zone the player flies into. No landing zones any more.
--
-- Set up in the level editor: right-click the craft > ACTION SCRIPTS > SET LAND / TAKE OFF POINT. Its line shows two
-- dots: the bottom one is the spot it sets down on, the top one (HEIGHT over it) its flight node, the NODE of its path
-- IN > NODE > END (core.shuttle_paths; move IN / END in PATHS). In play:
--   placed LANDED   it waits on the spot (held there) until a take off call: straight up HEIGHT (ai.takeoff) turning
--                   TAKEOFF_TURN degrees, gear up / wings open, then on along its path to END, where it is removed
--   placed flying   it starts on IN and (after DELAY s, or on a "land" call with WAIT FOR CALL) rides its path in to
--                   the NODE (every point added before it shapes the way in), slowing to a hover over the spot, and
--                   lands (the engine's ai.land: gear down / wings folded, the spin down LAND_TURN degrees), parked. A
--                   take off call later sends it out along the path's points after the NODE to END
--   no path         (older levels) it flies as any ship (default_ai.lua's loop) until a "land" call sets it down straight
--                   under it; after a take off it circles there again
-- Calls: require("core.object_scripts").wake(handle, "takeoff" / "land" / "toggle"), or a trigger zone with the action
-- RUN ACTION SCRIPT (scripts\triggers.lua) when the player flies in.
--
-- Edit the numbers below and press Ctrl+R.

local os_ = require("core.object_scripts")
local sp = require("core.shuttle_paths")
local ai_ = require("default_ai")
local engine = ai  -- (the engine's ai table: ai.land / ai.takeoff / ai.landing)

local LAND_TURN = 35      -- degrees it turns (to the right; - left) while it goes down from the flight node
local TAKEOFF_TURN = -35  -- degrees it turns while it climbs back up
local DOWN_TIME = 3       -- seconds from the flight node down onto the spot
local UP_TIME = 3         -- seconds up again
local LET_GO_AFTER = 0.5  -- seconds at the top of a take off before it flies on
local OUT_SPEED = 400     -- its speed on the way out to END (it speeds up to it over OUT_ACCEL s)
local OUT_ACCEL = 4
local IN_SPEED = 300      -- its speed riding its path in to the NODE
local SLOW_TO = 50        -- it slows to this over the NODE (eased over the last SLOW_OVER of the way)
local SLOW_OVER = 700
local SETTLE = 0.5        -- seconds before its landing / take-off state is read (the engine starts it next frame)
local SCAN = 0.1          -- seconds between looks for new crafts and wake up calls

-- handle -> { height, path, node, near, at = "waiting" | "riding" | "free" | "landing" | "ground" | "takingoff" | "out", t, letGo, delay, waitCall }
local crafts = {}
local active = false
local wait = 0

local function inPlay()
    if not level.current() then return false end
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

-- a craft with the script, seen for the first time in this play
local function adopt(s, e)
    local name = tostring(e.path or "")
    -- (a RUN ACTION SCRIPT zone naming it: it waits for that call, drop_cargo.lua zoneCalls)
    local c = { height = math.max(10, tonumber(e.height) or 80), path = sp.points(name) and name or nil, t = 0,
                delay = tonumber(e.delay) or 0, waitCall = e.wait == true or require("drop_cargo").zoneCalls(s.id) }
    crafts[s.handle] = c
    -- (its NODE: the path's inner point nearest its flight node, where it stands now: HEIGHT over it when LANDED)
    local i = world.info(s.handle)
    if c.path and i then
        c.near = { x = i.x, y = i.y + (s.landed and c.height or 0), z = i.z }
        c.node = sp.nodeIndex(c.path, c.near)
    end
    if s.landed then
        c.at = "ground"
        world.pin(s.handle, true)  -- (held on the ground, awake: its wings still move)
    elseif c.path then
        -- (on IN, facing along its path, until it sets off)
        local a = sp.points(c.path)
        local yaw = sp.yawAt(c.path, 0) or 0
        -- (asleep while it waits, not pinned: shuttle.cpp holds a lander nobody flies where it hovers, 2026-12-16)
        world.set_asleep(s.handle, true)
        world.set_position(s.handle, { x = a.x, y = a.y, z = a.z })
        world.set_rotation(s.handle, { yaw = yaw, pitch = 0, roll = 0 })
        if lander and lander.state and lander.state(s.handle) then lander.gear(s.handle, 1, true) end
        c.at = "waiting"
    else
        c.at = "free"
    end
    log(string.format("land/take off: %x (class %02X) %s (height %.0f%s)", s.handle, s.class,
        c.at == "ground" and "held on the ground" or c.at == "waiting" and ("on IN of " .. c.path) or "flies until a call lands it",
        c.height, c.path and (", path " .. c.path) or ", no path"))
end

-- the spot it lands on: under its path's NODE, else straight under it (nil surface: on whatever stands there).
-- 2026-12-22 (John: "it still goes all the way to the ground"): HEIGHT under the NODE, the editor's LANDS HERE dot
-- (obj_scripts.lua marks), never below the ground; was always the ground under the NODE
local function spotOf(h, c)
    local _, node = sp.points(c.path, c.near)
    if node then
        local g = sp.groundAt(node.x, node.z)
        local y = node.y - c.height
        return node.x, node.z, g and math.max(y, g) or y
    end
    local i = world.info(h)
    if i then return i.x, i.z, nil end
end

local function land(h, c)
    if not (engine and engine.land) then return false, "needs a rebuild (ai.land)" end
    local x, z, surface = spotOf(h, c)
    if not x then return false, "it is gone" end
    local i = world.info(h)
    -- (it comes in heading for the spot, then turns LAND_TURN more on the way down)
    local yaw = math.deg(math.atan(x - i.x, z - i.z))
    if (x - i.x) ^ 2 + (z - i.z) ^ 2 < 150 * 150 then yaw = (world.facing(h) or yaw) end
    ai_.release(h)
    path.stop(h)
    world.pin(h, false)
    world.set_asleep(h, false)
    local ok, why = engine.land(h, { x = x, z = z, yaw = yaw + LAND_TURN },
                                { hover = c.height, time = DOWN_TIME, surface = surface })
    if not ok then
        if not c.path then ai_.circle(h) end
        return false, why
    end
    c.at, c.t = "landing", 0
    log(string.format("land/take off: %x lands at %.0f %.0f (flight node %.0f over it)", h, x, z, c.height))
    return true
end

-- rides its path in from IN to the NODE, slowing to a hover there, then lands
local function rideIn(h, c)
    local _, node = sp.points(c.path, c.near)
    if not node then return land(h, c) end
    local to = sp.distanceAt(c.path, node)
    ai_.release(h)
    world.pin(h, false)
    local ok, why = sp.ride(h, c.path, { to = to, speed = IN_SPEED, slow_to = SLOW_TO, slow_over = SLOW_OVER,
        arrive = function()
            if crafts[h] ~= c or c.at ~= "riding" then return end
            local ok2, why2 = land(h, c)
            if not ok2 then
                c.at = "free"
                log(string.format("land/take off: %x can't land: %s", h, tostring(why2)))
            end
        end })
    if not ok then return false, why end
    c.at, c.t = "riding", 0
    log(string.format("land/take off: %x rides %s in to its NODE", h, c.path))
    return true
end

local function takeoff(h, c)
    if not (engine and engine.takeoff) then return false, "needs a rebuild (ai.takeoff)" end
    world.pin(h, false)
    local ok, why = engine.takeoff(h, { height = c.height, time = UP_TIME, forward = 0, turn = TAKEOFF_TURN })
    if not ok then return false, why end
    c.at, c.t = "takingoff", 0
    log(string.format("land/take off: %x takes off", h))
    return true
end

local function start(h, kind)
    local c = crafts[h]
    if not c then return false, "no Land / take off script on it" end
    if c.at == "landing" or c.at == "riding" or c.at == "takingoff" or c.at == "out" or c.letGo then return true end  -- (busy: dropped)
    if kind == "toggle" then kind = c.at == "ground" and "takeoff" or "land" end
    if kind == "land" then
        if c.at == "ground" then return true end
        if c.at == "waiting" then return rideIn(h, c) end
        return land(h, c)
    end
    if c.at ~= "ground" then return true end
    return takeoff(h, c)
end

local M = {}
-- wake up calls (scripts\triggers.lua's RUN ACTION SCRIPT zones; other mods use core.object_scripts.wake). true, or
-- false and why
function M.land(h) return start(h, "land") end
function M.takeoff(h) return start(h, "takeoff") end
function M.toggle(h) return start(h, "toggle") end
function M.state(h) local c = crafts[h] return c and c.at or nil end

local function step(dt)
    for h, c in pairs(crafts) do
        c.t = (c.t or 0) + dt
        local now = engine.landing and engine.landing(h)
        if c.at == "waiting" then
            if not c.waitCall and c.t >= c.delay then
                local ok, why = rideIn(h, c)
                if not ok then
                    log(string.format("land/take off: %x can't land: %s", h, tostring(why)))
                    c.at = "free"
                end
            end
        elseif c.at == "riding" then
            -- (core.shuttle_paths rides it; it lands when it gets to the NODE)
        elseif c.t < SETTLE then
            -- (just asked: the engine takes it on next frame)
        elseif c.at == "landing" and now ~= "landing" then
            if now == "parked" then
                c.at = "ground"
                log(string.format("land/take off: %x landed", h))
            else  -- (it never got there: flies on)
                c.at = "free"
                if not c.path then ai_.circle(h) end
                log(string.format("land/take off: %x: landing ended (%s), flies on", h, tostring(now)))
            end
        elseif c.at == "takingoff" and now ~= "taking_off" then
            c.at, c.letGo = "free", LET_GO_AFTER
            log(string.format("land/take off: %x up", h))
        elseif c.letGo then
            c.letGo = c.letGo - dt
            if c.letGo <= 0 then
                c.letGo = nil
                if c.path then  -- (on along its path to END, removed there)
                    c.at = "out"
                    local ok, why = sp.flyOut(h, c.path, { node = c.node, speed = OUT_SPEED, from = 60, accel = OUT_ACCEL })
                    if not ok then log(string.format("land/take off: %x: out: %s", h, tostring(why))) end
                else
                    world.pin(h, false)
                    local ok, why = ai_.circle(h)
                    log(string.format("land/take off: %x flies on%s", h, ok and "" or (" (" .. tostring(why) .. ")")))
                end
            end
        end
    end
end

local function scan()
    local seen = {}
    for _, s in ipairs(world.spawned()) do
        local e = os_.entry(s, "land_takeoff")
        if e then
            seen[s.handle] = true
            if not crafts[s.handle] then adopt(s, e) end
            if e.order and crafts[s.handle] then
                local order = e.order
                os_.change(s, "land_takeoff", { order = false })
                local ok, why = start(s.handle, order == "land" and "land" or order == "takeoff" and "takeoff" or "toggle")
                if not ok then log(string.format("land/take off: %x: %s: %s", s.handle, order, tostring(why))) end
            end
        end
    end
    for h in pairs(crafts) do
        if not seen[h] then crafts[h] = nil end
    end
end

events.on("update", function(dt)
    local now = inPlay()
    if now ~= active then
        active = now
        crafts, wait = {}, 0
    end
    if not active then return end
    step(dt or 0)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = SCAN
    scan()
end)
-- FLY from a playing scene: the engine lets every placed object go again (unpinned): held again from the start
events.on("level_play", function() crafts, wait = {}, 0 end)
events.on("level_end", function() crafts, active = {}, false end)

return M
