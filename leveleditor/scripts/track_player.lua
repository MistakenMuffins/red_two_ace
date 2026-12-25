-- TRACK PLAYER (2026-12-16, Ship Lights: a right-click > action script to have
-- it point at the player's craft within a distance): an Academy searchlight (class 0x5D) with this object script turns
-- its beam onto the player's craft while it is within RANGE, at SPEED degrees a second, and sweeps as before once the
-- player is out of range. Set in the level editor: right-click the searchlight > ACTION SCRIPTS > TRACK PLAYER.
-- Kept with the object (level.json "scripts": { name = "track_player", range = 800, speed = 60 }).
--
-- The engine side is light.set_game_aim (ship_lights.cpp): the searchlight first learns which way its head turns from a few
-- seconds of its own sweep (log "[shiplights] searchlight ... aim learned"), then follows. Only in play (custom levels),
-- (it switches the light on itself: light.set_game_on).

local STEP = 0.1  -- seconds between looks

local os_ = require("core.object_scripts")

local aimed = {}  -- handle -> true while it follows the player
local wait = 0

local function playerPos()
    local craft = player.position and player.position()  -- (nil in edit mode: no craft yet)
    if craft and craft.x then return craft end
end

events.on("update", function(dt)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if not (light and light.set_game_aim) then return end
    local seen = {}
    local playing = level.current() ~= nil and (not level.playing or level.playing())
    local p = playing and playerPos()
    if playing then
        for _, s in ipairs(world.spawned()) do
            local e = os_.entry(s, "track_player")
            if e then
                seen[s.handle] = true
                local i = world.info(s.handle)
                local range = tonumber(e.range) or 800
                local near = p and i and i.x and ((i.x - p.x) ^ 2 + (i.y - p.y) ^ 2 + (i.z - p.z) ^ 2) <= range * range
                if near then
                    if not aimed[s.handle] and light.set_game_on then light.set_game_on(s.handle, true) end  -- (lit, also without the Ship Lights mod)
                    light.set_game_aim(s.handle, "player", { speed = tonumber(e.speed) or 60 })
                    aimed[s.handle] = true
                elseif aimed[s.handle] then
                    light.set_game_aim(s.handle, false)
                    aimed[s.handle] = nil
                end
            end
        end
    end
    for h in pairs(aimed) do
        if not seen[h] then
            light.set_game_aim(h, false)
            aimed[h] = nil
        end
    end
end)
