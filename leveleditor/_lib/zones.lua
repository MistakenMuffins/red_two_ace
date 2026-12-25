-- Zones (2026-12-03; split 2026-12-05): zone 1 is the ground, zone 2 space, and the cloud layer between them is
-- two buffer zones: zone 4 its lower half (the ground side, over zone 1) and zone 3 its upper half (the space side,
-- under zone 2). The cloud layer is
-- the level's clouds (env.get_clouds base .. top), at one fixed height in every level (2026-12-10: 5000 - 6000,
-- weather.h kLayerBase / kLayerTop: zone 4 = 5000 - 5500, zone 3 = 5500 - 6000); the weather's cloud sheets and the
-- zones use the same heights. Every custom level watches the camera's height (editing) or the craft's (flying):
--   zone 1  under the base: the level's own look
--   zone 4  the layer's lower half: the sky hazes over toward the cloud colour (sky tint) up to the middle
--   zone 3  the layer's upper half: the sky swaps at the middle under the haze (ground sky <-> SPACE_SKY) and clears
--           again by the top; the shader planet's fade starts here (terrain look planet_swap 0.5)
--   zone 2  over the top: space look: the space sky, no fog, no horizon band, no tint, and SPACE_LIGHT on the ships
--           (2026-12-05: ships kept the ground's light in space; Endor's light suits space)
-- The space sky is SPACE_SKY ("none": black behind the real shader stars, space visuals thread 2026-12-04) until a sky
-- is picked in the SKY panel while in space (zone 2 or 3): that one is kept for this level from
-- then on (storage "spacesky_<level id>", a storage-safe name), "none" included, so the zone never swaps a removed skybox back .
-- Everything follows the height, so going back down undoes it the same way. The ground look is the one the level had
-- when the camera left zone 1. level.save from zone 2, 3 or 4 saves the ground look (M.saveGround).
-- Guarded: an engine without env.* (before the weather rebuild) only swaps the sky at LINE_DEFAULT.
--
-- require("core.zones")(tool): one instance a mod. leveleditor\scripts makes the one that drives every played custom
-- level (tool nil: nothing is kept); a tool that edits levels makes its own with its table (tool.zoneFrame(zone, height)
-- each frame; its settings are kept in level.json "editor_data"), and that one drives instead while the level is open
-- for editing (level.current().editor and mode "edit").

local SPACE_SKY = "none"       -- the default space sky: no skybox, the real stars show (was "stars_11")
local LINE_DEFAULT = 3000      -- no env.get_clouds: one line, no layer
local HAZE = "#b4bcc4"         -- the sky's colour in the middle of the layer (the cloud colour when it has one)
local FOG_FADE = 1.0           -- seconds for the fog going off / on at the layer's top
local DEFAULT_CEILING = 20000
-- the light in space (zone 2): a filter over the map's own light (env.set_light), a cool white sun and a dim blue fill
-- made for the Tatooine host (sun F7EBCE, ambient 705854) to look like Endor. Guessed until Endor's values are dumped.
-- Set per level in WORLD > SPACE (kept in storage "spacelight_<level id>"); match = the sun colour follows the space
-- sun's COLOR (env.get_space sun2_colour; default = the map's own sun).
local SPACE_LIGHT = { sun = "#d4dfff", sun_brightness = 1.2, ambient = "#6dadff", ambient_brightness = 0.67, match = false }

return function(ed)
    local M = {}
    -- this instance drives the zones in the running level (the other one stands aside)
    local function driving()
        local cur = level.current()
        local editing = cur ~= nil and cur.editor == true and cur.mode == "edit"
        return (ed ~= nil) == editing
    end
    local zone = 1
    local ground = nil         -- the ground look, saved leaving zone 1: { sky, fog, envActive, tint, horizon, light }
    local skySpace, fogOff, tintDriven, lightSpace = false, false, false, false  -- what is applied now
    local lastTint = nil
    local spaceSky, spaceSet = nil, nil  -- this level's space sky; the name setSky last asked for in space
    local spaceLight = nil               -- this level's space light (SPACE_LIGHT's keys)

    -- storage keys take only letters, digits, _ - . (1-64): "spacesky_" + the level id with the rest as _
    -- (2026-12-04: "my_missions/x" in the key threw and turned the editor off; pcall keeps it on)
    local function skyKey()
        local cur = level.current()
        if not cur or not storage then return nil end
        return ("spacesky_" .. cur.id:gsub("[^%w_%.%-]", "_")):sub(1, 64)
    end
    -- (2026-12-09 "every setting saved": these lived only in this PC's mod storage, so they were lost with Save As,
    -- the first save of the creator's template and a shared level. Now level.json "editor_data" (level.get_editor_data),
    -- which level.save writes; the old storage is still read for levels saved before, never for the template)
    local function dataGet(name, key)
        if level.get_editor_data then
            local v = level.get_editor_data(name)
            if v ~= nil then return v end
        end
        local cur = level.current()
        if not key or (cur and cur.id == "custom_levels/creator") then return nil end
        local ok, v = pcall(data.get, key)
        return ok and type(v) == "string" and v or nil
    end
    local function dataSet(name, key, text)
        if not ed then return end  -- (a played level keeps nothing)
        if level.set_editor_data then
            local ok, why = level.set_editor_data(name, text)
            if not ok then log("zones: " .. name .. " not kept: " .. tostring(why)) end
            return
        end
        if not key then return end
        local ok, why = pcall(data.set, key, text)
        if not ok then log("zones: " .. name .. " not kept: " .. tostring(why)) end
    end
    local function loadSky() return dataGet("space_sky", skyKey()) end
    local function saveSky(name) dataSet("space_sky", skyKey(), name) end

    -- the space light in storage: "sun=#d4dfff;sun_brightness=1.2;ambient=#6dadff;ambient_brightness=0.67;match=0"
    local function lightKey() local k = skyKey() return k and ("spacelight_" .. k:sub(10)):sub(1, 64) or nil end
    local function spaceLightNow()
        if spaceLight then return spaceLight end
        spaceLight = {}
        for k, v in pairs(SPACE_LIGHT) do spaceLight[k] = v end
        local v = dataGet("space_light", lightKey())
        if type(v) == "string" then
            for k, x in v:gmatch("([%w_]+)=([^;]*)") do
                if k == "match" then spaceLight.match = x == "1"
                elseif k == "sun" or k == "ambient" then spaceLight[k] = x
                elseif tonumber(x) then spaceLight[k] = tonumber(x) end
            end
        end
        return spaceLight
    end
    local function saveLight()
        local l = spaceLight
        if not l then return end
        local text = string.format("sun=%s;sun_brightness=%.2f;ambient=%s;ambient_brightness=%.2f;match=%s",
                                   l.sun, l.sun_brightness, l.ambient, l.ambient_brightness, l.match and "1" or "0")
        dataSet("space_light", lightKey(), text)
    end
    -- what env.set_light gets in space
    local function spaceFilter()
        local l = spaceLightNow()
        local sun = l.sun
        if l.match then
            local sp = env.get_space and env.get_space() or nil
            local c = sp and sp.sun2_colour
            sun = (c and c ~= "default") and c or "#ffffff"
        end
        return { sun = sun, sun_brightness = l.sun_brightness, ambient = l.ambient, ambient_brightness = l.ambient_brightness }
    end

    -- fog in space (2026-12-10): zone 2 had no fog at all; now this level's space fog when it is on. Kept in
    -- level.json editor_data "space_fog": "on=1;colour=#533331;type=linear;start=0;finish=10540". The default look
    -- is Bespin's (the game's render table 0x7FDBB57C, mission 8: linear #533331 0 - 10540)
    local SPACE_FOG = { on = false, colour = "#533331", type = "linear", start = 0, finish = 10540 }
    local spaceFog = nil
    local function spaceFogNow()
        if spaceFog then return spaceFog end
        spaceFog = {}
        for k, v in pairs(SPACE_FOG) do spaceFog[k] = v end
        local v = dataGet("space_fog", nil)
        if type(v) == "string" then
            for k, x in v:gmatch("([%w_]+)=([^;]*)") do
                if k == "on" then spaceFog.on = x == "1"
                elseif k == "colour" or k == "type" then spaceFog[k] = x
                elseif tonumber(x) then spaceFog[k] = tonumber(x) end
            end
        end
        return spaceFog
    end
    local function saveSpaceFog()
        local f = spaceFog
        if not f then return end
        dataSet("space_fog", nil, string.format("on=%s;colour=%s;type=%s;start=%d;finish=%d",
                                                f.on and "1" or "0", f.colour, f.type, math.floor(f.start), math.floor(f.finish)))
    end
    local function spaceFogTable(f)
        return { on = true, type = f.type, colour = f.colour, start = f.start, finish = f.finish }
    end

    local function spaceSkyNow()
        if spaceSky then return spaceSky end
        spaceSky = loadSky() or SPACE_SKY
        return spaceSky
    end
    -- a sky picked while in space becomes this level's space sky
    local function watchSpaceSky()
        if not skySpace or not spaceSet then return end
        local now = sky.get()
        if now == spaceSet then return end
        spaceSky, spaceSet = now, now
        saveSky(now)
        log("zones: space sky for this level is now " .. tostring(now))
    end

    function M.ceiling() return (level.ceiling and level.ceiling()) or DEFAULT_CEILING end

    -- the cloud layer: base, top (world heights)
    function M.layer()
        if env and env.get_clouds then
            local c = env.get_clouds()
            if c and c.base and c.top and c.top > c.base then return c.base, c.top end
        end
        return LINE_DEFAULT, LINE_DEFAULT
    end
    function M.line() local _, top = M.layer() return top end

    -- the height that counts: the craft's while flying, else the camera's (nil off a mission)
    function M.height()
        if level.playing and level.playing() then
            local p = player.position()
            if p then return p.y end
        end
        local v = camera.get()
        return v and v.y or nil
    end

    function M.zone() return zone end
    function M.spaceSky() return spaceSkyNow() end
    function M.setSpaceSky(name)
        spaceSky = name
        saveSky(name)
        if skySpace then
            if name ~= "default" then sky.set(name) else sky.reset() end
            spaceSet = sky.get()
        end
    end
    -- the space light settings (WORLD > SPACE): a copy, and changes (any of SPACE_LIGHT's keys; "normal" = defaults)
    function M.spaceLight()
        local t = {}
        for k, v in pairs(spaceLightNow()) do t[k] = v end
        return t
    end
    function M.setSpaceLight(t)
        local l = spaceLightNow()
        if t == "normal" then t = SPACE_LIGHT end
        for k, v in pairs(t) do if SPACE_LIGHT[k] ~= nil then l[k] = v end end
        saveLight()
        if lightSpace then env.set_light(spaceFilter(), 0.3) end
        return true
    end
    -- the space sun's colour changed: follow it when matching
    function M.spaceSunChanged() if lightSpace and spaceLightNow().match then env.set_light(spaceFilter(), 0.3) end end
    -- fog in space (FOG panel > FOG IN SPACE): a copy, and changes (any of SPACE_FOG's keys). Shown at once while in
    -- zone 2. WORLD: SPACE levels have no zones: there the level's own fog is the space fog (the FOG panel's rows)
    function M.spaceFog()
        local t = {}
        for k, v in pairs(spaceFogNow()) do t[k] = v end
        return t
    end
    function M.setSpaceFog(t)
        local f = spaceFogNow()
        for k, v in pairs(t) do if SPACE_FOG[k] ~= nil then f[k] = v end end
        if f.finish <= f.start then f.finish = f.start + 100 end
        saveSpaceFog()
        if fogOff and env and env.set_fog then env.set_fog(f.on and spaceFogTable(f) or { on = false }, 0.3) end
        return true
    end
    local NAMES = { "CORE_ZONES_GROUND", "CORE_ZONES_SPACE", "CORE_ZONES_UPPER_CLOUDS", "CORE_ZONES_LOWER_CLOUDS" }
    function M.name(z) local k = NAMES[z or zone] return k and lang.get(k) or nil end
    -- in the cloud layer (either half)
    function M.inClouds(z) z = z or zone return z == 3 or z == 4 end

    local function haze()
        if env and env.get_clouds then
            local c = env.get_clouds()
            if c and c.colour and c.colour ~= "default" then return c.colour end
        end
        return HAZE
    end

    local function snapshot()
        ground = { sky = sky.get() }
        if env and env.get_fog then
            ground.envActive = env.active()
            ground.fog = env.get_fog()
            ground.tint = env.get_sky_tint and env.get_sky_tint() or nil
            ground.horizon = env.get_horizon and env.get_horizon() or nil
        end
        if env and env.get_light then ground.light = env.get_light() end
    end

    local function setSky(space)
        if space == skySpace then return end
        skySpace = space
        local name = space and spaceSkyNow() or (ground and ground.sky)
        if name and name ~= "default" then sky.set(name) else sky.reset() end
        spaceSet = space and sky.get() or nil
    end

    local function setFogOff(off, seconds)
        if off == fogOff or not (env and env.get_fog) then return end
        fogOff = off
        local g = ground or {}
        if off then
            local sf = spaceFogNow()
            env.set_fog(sf.on and spaceFogTable(sf) or { on = false }, seconds)
            if g.horizon then env.set_horizon({ amount = 0 }, seconds) end
        else
            if g.envActive == false then env.reset(seconds)
            elseif g.fog then env.set_fog(g.fog, seconds) end
            if g.horizon then env.set_horizon(g.horizon, seconds) end
        end
    end

    -- the ships' light: SPACE_LIGHT in zone 2, else the ground's again
    local function setLight(space, seconds)
        if space == lightSpace or not (env and env.set_light) then return end
        lightSpace = space
        local g = ground and ground.light
        if space then env.set_light(spaceFilter(), seconds)
        elseif g then env.set_light(g, seconds)
        else env.reset_light(seconds) end
    end

    -- the sky tint: driven inside the layer (amount), else the ground's (zone 1) or none (zone 2)
    local function setTint(t)
        if not (env and env.set_sky_tint) then return end
        if t then
            tintDriven = true
            if lastTint and math.abs(lastTint - t) < 0.01 then return end
            lastTint = t
            env.set_sky_tint({ amount = t, colour = haze() }, 0)
        elseif tintDriven then
            tintDriven, lastTint = false, nil
            env.set_sky_tint(zone == 1 and ground and ground.tint or { amount = 0 }, 0.3)
        end
    end

    -- WORLD: SPACE (level.space_world, Ison remake 2026-12-09): no ground and no cloud layer, the map's own sky, fog
    -- and light are its space look: zone 2 at every height, nothing swapped
    function M.space() return level.space_world ~= nil and level.space_world() end

    local function apply(h, fogSeconds)
        if M.space() then zone = 2 return end
        local base, top = M.layer()
        local t = top > base and (h - base) / (top - base) or 0.5  -- 0 at the base, 1 at the top
        zone = h < base and 1 or h > top and 2 or (t >= 0.5 and 3 or 4)
        if zone ~= 1 and not ground then snapshot() end
        if zone == 3 or zone == 4 then
            local g = ground and ground.tint and ground.tint.amount or 0
            setTint(t < 0.5 and g + (1 - g) * (t * 2) or (1 - (t - 0.5) * 2))
            setSky(t >= 0.5)
            setFogOff(false, fogSeconds)
            setLight(false, fogSeconds)
        else
            setSky(zone == 2)
            setFogOff(zone == 2, fogSeconds)
            setLight(zone == 2, fogSeconds)
            setTint(nil)
            if zone == 1 then ground = nil end
        end
    end

    -- level.save from zone 2, 3 or 4: the ground look goes in level.json, then this zone's look again
    function M.saveGround(fn)
        if zone == 1 or not ground then return fn() end
        local h = M.height()
        local z = zone
        zone = 1
        setSky(false)
        setFogOff(false, 0)
        setLight(false, 0)
        setTint(nil)
        local a, b = fn()
        if h then
            zone = z
            apply(h, 0)
        end
        return a, b
    end

    events.on("level_start", function()
        zone, ground, skySpace, fogOff, tintDriven, lastTint, lightSpace = 1, nil, false, false, false, nil, false
        spaceSky, spaceSet, spaceLight, spaceFog = nil, nil, nil, nil
    end)
    events.on("update", function()
        if not level.current() or not driving() then return end
        local h = M.height()
        if not h then return end
        local before = zone
        watchSpaceSky()
        apply(h, FOG_FADE)
        if zone ~= before then log(string.format("zones: zone %d (%s) at height %.0f", zone, M.name(), h)) end
        if ed and ed.zoneFrame then ed.zoneFrame(zone, h) end
    end)
    return M
end
