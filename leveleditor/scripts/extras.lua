-- EXTRAS (2026-12-16, Ship Lights: a right-click setting to turn an object's own lights / fx on and off, when its model
-- has them; by default they are off): in a custom level an object's own extras stay off unless its right-click EXTRAS
-- has them on. Kept with the object (level.json
-- "scripts": { name = "extras", lights = true, fx = true }).
--   LIGHTS: its model lights (lamps, blinkers, the Academy searchlight's sweep and beam, and the light they cast):
--           light.set_model_lights (ship_lights.cpp, hle ModelLightsUpdate); the searchlights also need
--           light.set_game_on (their sweep waits for a mission flag)
--   FX:     the fires it keeps burning by itself, undamaged (the Bespin balloon engine's exhausts, the Maw refinery
--           top's flare): fx.set_object_fx (ship_lights.cpp, hle BalloonEngineFireUpdate / MawBaseFlareUpdate)
-- LEVEL LIGHTS (WORLD > LIGHTING, level.json editor_data "level_lights" = "on"): the whole level's lights on,
-- light.set_level_lights (every object's own lights, and the Ship Lights mod's lamps on ships and your craft). It is off
-- at every level load: this puts the level's own choice back. EXTRAS > LIGHTS still lights chosen objects with it off.

local STEP = 0.25  -- seconds between looks

local os_ = require("core.object_scripts")

local lit, burning = {}, {}  -- handle -> true while this script has its lights / FX on
local wait = 0

local LEVEL_KEY = "level_lights"
local levelSet  -- the editor_data text last applied ("" none), nil = not yet in this level
events.on("level_start", function() levelSet = nil end)
local function levelLights()
    if not light.set_level_lights then return end
    local text = level.get_editor_data and level.get_editor_data(LEVEL_KEY) or ""
    if text == levelSet then return end
    levelSet = text
    light.set_level_lights(text == "on")
end

local function setLights(h, on)
    light.set_model_lights(h, on)
    if light.set_game_on and light.is_game_on and light.is_game_on(h) ~= nil then light.set_game_on(h, on) end
end
local function setFx(h, on) if fx.set_object_fx then fx.set_object_fx(h, on) end end

local function turnOn(state, h, set)
    if not state[h] then
        set(h, true)
        state[h] = true
    end
end

events.on("update", function(dt)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if not (light and light.set_model_lights) then return end
    local seenL, seenF = {}, {}
    if level.current() then
        levelLights()
        for _, s in ipairs(world.spawned()) do
            local e = os_.entry(s, "extras")
            if e then
                if e.lights == true then seenL[s.handle] = true turnOn(lit, s.handle, setLights) end
                if e.fx == true then seenF[s.handle] = true turnOn(burning, s.handle, setFx) end
            end
        end
    end
    for h in pairs(lit) do
        if not seenL[h] then
            if world.info(h) then setLights(h, false) end
            lit[h] = nil
        end
    end
    for h in pairs(burning) do
        if not seenF[h] then
            if world.info(h) then setFx(h, false) end
            burning[h] = nil
        end
    end
end)
