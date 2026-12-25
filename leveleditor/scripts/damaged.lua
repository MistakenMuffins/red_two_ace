-- DAMAGED SHIP / FIRE DAMAGE, an object script for big ships (2026-12-10: "a half-alive Star Destroyer with most
-- of its guns missing ... fire emitters and smoke on the hull"; other ships get fire damage for map immersion). In the
-- level editor: right-click the ship > DAMAGED SHIP (a Star Destroyer) / FIRE DAMAGE (others). Kept with the object
-- (level.json "scripts": { name = "damaged", damage, shields_gone, seed, fires, size, smoke, health, parts_gone }).
--
-- The guns and shield bubbles are taken off by the engine as the ship is made (parts_gone, world_spawn.cpp). This
-- lights the fires: attached to the ship (fx.emitter attach + offset), where taken-off guns were and on its hull,
-- in level edit too, so you see them while placing. They go out with the ship and are lit again on its new handle
-- after STOP / a load. Edit the numbers below and press Ctrl+R.

local STEP = 0.25        -- seconds between looks
local TRIES = 20         -- looks while the hull's points are still being read from the disc (then holes only)
local FIRE = "fire"      -- the effect files (objects\effects\); the Star Destroyer gets Endor's own SD fire
local SD_FIRE = "sd_fire"
local SMOKE = "smoke_plume"

local os_ = require("core.object_scripts")
local dmg = require("core.ship_damage")

local lit = {}  -- handle -> { key, ids = {}, tries }
local wait = 0

local function out(st)
    for _, id in ipairs(st.ids or {}) do fx.emitter_stop(id, 0.5) end
    st.ids = {}
end

-- the fires' size for a ship this big (as rs_damage_fire: bound radius / 300, kept between 0.4 and 2.5), times SIZE
local function scaleOf(s, e)
    local i = world.info(s.handle)
    local r = i and i.radius or 300
    return math.max(0.4, math.min(2.5, r / 300)) * (tonumber(dmg.setting(e, "size")) or 100) / 100
end

local function light(s, e, st, spots)
    out(st)
    local scale = scaleOf(s, e)
    local smoke = dmg.setting(e, "smoke")
    local effect = s.class == dmg.STAR_DESTROYER and SD_FIRE or FIRE
    for k, q in ipairs(spots) do
        local id, why = fx.emitter(effect, { attach = s.handle, offset = { q.x, q.y, q.z }, scale = scale })
        if id then st.ids[#st.ids + 1] = id
        elseif k == 1 then log("damaged: " .. tostring(why)) end
        if smoke and k % 2 == 1 then  -- (a smoke column on every other fire)
            local sid = fx.emitter(SMOKE, { attach = s.handle, offset = { q.x, q.y, q.z }, scale = scale })
            if sid then st.ids[#st.ids + 1] = sid end
        end
    end
end

events.on("update", function(dt)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if not (fx.emitter and world.parts) then return end
    local seen = {}
    if level.current() then
        for _, s in ipairs(world.spawned()) do
            local e = os_.entry(s, "damaged")
            if e then
                seen[s.handle] = true
                local key = dmg.key(e)
                local st = lit[s.handle]
                if not st then
                    st = { ids = {}, tries = 0 }
                    lit[s.handle] = st
                end
                if st.key ~= key then
                    -- (lit once the hull's points are read from the disc; after TRIES looks without: where guns were)
                    local spots, hullRead = dmg.fireSpots(s.handle, e)
                    st.tries = st.tries + 1
                    if hullRead or st.tries >= TRIES then
                        light(s, e, st, spots)
                        st.key, st.tries = key, 0
                        log(string.format("damaged: %x (class %02X, #%d): %d fire emitter(s)", s.handle, s.class,
                            math.tointeger(s.id or 0) or 0, #st.ids))
                    end
                end
            end
        end
    end
    for h, st in pairs(lit) do
        if not seen[h] then
            out(st)
            lit[h] = nil
        end
    end
end)
