-- DEFEND, an object script for flight groups (2026-12-10: "on flight groups, defend. Circle and stay within x
-- distance of selected target"). In the level editor: right-click a flight group > ADD SCRIPTS > ADD DEFEND, then with
-- the flight group selected Shift + click the object it guards (or PICK in its SCRIPTS panel); RADIUS sets how far out
-- it circles. Kept with the object (level.json "scripts": { name = "defend", target = <placed id>, radius = 600 }).
--
-- In play (a test flight, REAL PLAY, PLAY SCENE, a custom mission) the flight group's invisible leader goes round the
-- target at RADIUS, at the target's height, every STEP seconds, following it wherever it moves; its fighters follow the
-- leader and break off to fight enemies that come near, as a flight group does, then fall back in. The target gone
-- (destroyed, removed): the group keeps circling where it last was. It starts when no cutscene plays: then it
-- is woken and let go of any flight group controller it is tagged to (group.release), which would hold it on its spot. default_ai.lua gives a defending group no loop of
-- its own. Edit the numbers below and press Ctrl+R.

local STEP = 0.1          -- seconds between moves of the leader
local SPEED = 105         -- world units a second round the circle when the group has no speed of its own
local RADIUS = 600        -- when the script has none

local os_ = require("core.object_scripts")

local active = false
local state = {}          -- handle -> { angle, last = {x, y, z} }
local wait = 0

local function inPlayTest()
    if not level.current() then return false end
    -- (not while a cutscene plays: its MOVE / HYPERSPACE IN has the group; it starts defending when the cutscene ends)
    if cutscene and cutscene.playing and cutscene.playing() then return false end
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

local function byId(list, id)
    for _, s in ipairs(list) do
        if s.id == id then return s end
    end
end

local function step(dt)
    local list = world.spawned()
    for _, s in ipairs(list) do
        local e = os_.entry(s, "defend")
        local id = e and math.tointeger(tonumber(e.target) or 0) or 0
        if e and id > 0 and id ~= s.id then
            local st = state[s.handle]
            local t = byId(list, id)
            local ti = t and world.info(t.handle)
            local f = world.flock(s.handle, { quiet = true }) or world.info(s.handle)
            if f then
                local r = math.max(50, tonumber(e.radius) or RADIUS)
                -- its own from now: out of any flight group controller that holds it on its spot (a cutscene ending
                -- puts members back, so every step), and awake (placed asleep)
                if group and group.release then group.release(s.handle) end
                if not st then  -- (it starts on the circle where it is now, seen from the target)
                    local a = ti and math.atan(f.x - ti.x, f.z - ti.z) or 0
                    st = { angle = a }
                    state[s.handle] = st
                    if world.set_asleep then world.set_asleep(s.handle, false) end
                    log(string.format("defend: flight group %x guards #%d at radius %.0f%s", s.handle, id, r,
                        (group and group.of and group.of(s.handle)) and (" (let go of " .. group.of(s.handle) .. ")") or ""))
                end
                if ti then st.last = { x = ti.x, y = ti.y, z = ti.z } end
                local c = st.last
                if c then
                    local speed = (f.speed and f.speed > 0) and f.speed or SPEED
                    st.angle = st.angle + speed / r * dt
                    world.set_position(s.handle, { x = c.x + math.sin(st.angle) * r, y = c.y, z = c.z + math.cos(st.angle) * r })
                end
            end
        end
    end
end

events.on("update", function(dt)
    local now = inPlayTest()
    if now ~= active then
        active = now
        state = {}
        wait = 0
    end
    if not active then return end
    wait = wait - (dt or 0)
    if wait > 0 then return end
    local d = STEP - wait
    wait = STEP
    step(d)
end)
events.on("level_play", function() state = {} end)
events.on("level_end", function()
    active = false
    state = {}
end)

return {}
