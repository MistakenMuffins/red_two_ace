-- Damaged ships (2026-12-10: "a half-alive Star Destroyer with most of its guns missing ... fire emitters and smoke
-- on the hull, the shield bubbles pre-destroyed"; other big ships get fire damage for map immersion). The object script
-- "damaged" (core.object_scripts) carries the settings; this works out what they mean, the same for a tool's panel
-- and in play (leveleditor\scripts\damaged.lua, the fires).
--
--   local dmg = require("core.ship_damage")
--   dmg.FITS[class]            the classes it is for (Star Destroyer, capital ships, the Imperial shuttle)
--   dmg.hasParts(handle)       it has guns / shield bubbles of its own to take off (a Star Destroyer)
--   dmg.partsGone(handle, e)   the part numbers settings e take off (world.parts order), sorted; nil: no parts list
--   dmg.fireSpots(handle, e)   up to e.fires spots on its hull ({x, y, z} in its own axes) and whether its hull was read
--   dmg.key(e)                 a text that changes when the fires must be lit again
--
-- The settings (e): damage (% of the guns and ion cannons taken off), shields_gone (the shield bubbles taken off),
-- seed (which ones: REROLL counts it up), fires (how many), size (% of the fires' size), smoke (smoke columns too),
-- health (% of its health, ships with no parts), parts_gone (worked out from the rest; the engine takes those parts off
-- as soon as the ship is made, world_spawn.cpp).

local M = {}

M.STAR_DESTROYER = 0x28
M.GUNS = { [0x2C] = true, [0x2E] = true }  -- (ion cannons, small guns)
M.SHIELD = 0x2A                            -- (the shield bubbles; the bridge 0x2B stays)
M.FITS = { [0x28] = true, [0x64] = true, [0x65] = true, [0x66] = true, [0x67] = true, [0x68] = true, [0x69] = true,
           [0x6A] = true, [0x75] = true }
M.DEFAULTS = { damage = 50, shields_gone = true, seed = 1, fires = 6, size = 100, smoke = true, health = 100 }

-- a small random of its own: the same seed picks the same guns and spots every time (a saved level looks the same)
local function rng(seed)
    local x = math.tointeger(math.floor(tonumber(seed) or 1)) % 2147483646 + 1
    return function()
        x = (x * 48271) % 2147483647
        return x / 2147483647
    end
end
local function shuffle(list, rnd)
    for i = #list, 2, -1 do
        local j = math.floor(rnd() * i) + 1
        list[i], list[j] = list[j], list[i]
    end
    return list
end
local function setting(e, k)
    local v = e and e[k]
    if v == nil then return M.DEFAULTS[k] end
    return v
end

function M.hasParts(handle)
    local p = world.parts and world.parts(handle)
    return p ~= nil and #p > 0
end

function M.partsGone(handle, e)
    local parts = world.parts and world.parts(handle)
    if not parts then return nil end
    local guns = {}
    for _, p in ipairs(parts) do
        if M.GUNS[p.class] then guns[#guns + 1] = p.index end
    end
    shuffle(guns, rng(setting(e, "seed")))
    local n = math.floor(#guns * math.max(0, math.min(100, tonumber(setting(e, "damage")) or 0)) / 100 + 0.5)
    local out = {}
    for i = 1, n do out[#out + 1] = guns[i] end
    if setting(e, "shields_gone") then
        for _, p in ipairs(parts) do
            if p.class == M.SHIELD then out[#out + 1] = p.index end
        end
    end
    table.sort(out)
    return out
end

-- where the fires go: about half where taken-off guns / bubbles were (the holes they left), the rest on hull points
-- (its model's own vertices), kept apart from each other
function M.fireSpots(handle, e)
    local want = math.max(0, math.min(24, math.floor(tonumber(setting(e, "fires")) or 0)))
    local spots = {}
    if want == 0 then return spots, true end
    local rnd = rng((tonumber(setting(e, "seed")) or 1) * 7 + 3)
    local gone = {}
    for _, i in ipairs(e.parts_gone or {}) do gone[math.tointeger(i) or i] = true end
    local holes = {}
    for _, p in ipairs(world.parts and world.parts(handle) or {}) do
        if gone[p.index] then holes[#holes + 1] = { x = p.x, y = p.y, z = p.z } end
    end
    shuffle(holes, rnd)
    local hull = world.hull_points and world.hull_points(handle, 512) or nil
    -- (how far apart: a share of the hull's size)
    local span = 0
    for _, q in ipairs(hull or holes) do
        span = math.max(span, math.abs(q.x), math.abs(q.y), math.abs(q.z))
    end
    local apart = span * 0.12
    local function far(q)
        for _, s in ipairs(spots) do
            local dx, dy, dz = s.x - q.x, s.y - q.y, s.z - q.z
            if dx * dx + dy * dy + dz * dz < apart * apart then return false end
        end
        return true
    end
    for i = 1, math.min(#holes, hull and math.ceil(want / 2) or want) do
        if far(holes[i]) then spots[#spots + 1] = holes[i] end
    end
    if hull then
        shuffle(hull, rnd)
        for _, q in ipairs(hull) do
            if #spots >= want then break end
            if far(q) then spots[#spots + 1] = q end
        end
    end
    for _, q in ipairs(holes) do  -- (too few kept apart: closer ones fill up)
        if #spots >= want then break end
        spots[#spots + 1] = q
    end
    return spots, hull ~= nil
end

function M.key(e)
    local g = {}
    for _, i in ipairs(e.parts_gone or {}) do g[#g + 1] = tostring(i) end
    return table.concat({ tostring(setting(e, "seed")), tostring(setting(e, "fires")), tostring(setting(e, "size")),
                          tostring(setting(e, "smoke")), table.concat(g, ",") }, "/")
end

M.setting = setting
return M
