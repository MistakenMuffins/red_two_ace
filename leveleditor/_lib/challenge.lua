-- Challenge maps (2026-12-12, thread "Make a custom challenge map"): what the level editor and the runner
-- (leveleditor\scripts\challenge.lua) share. require("core.challenge").
--
-- A challenge map is a custom level with level.json "type": "challenge" (level.set_type; LEVEL > SETTINGS > MAP TYPE).
-- Its options are the level editor's (level.json "editor_data"."challenge", a short text, SAVE keeps it):
--   "mode=survival,lives=0,break=8,bonus=choose,voice=1,waves=0"
--   mode   "survival" (pre-set waves defending objectives); "race" and "endless" come later
--   lives  deaths allowed (0 = unlimited; a custom level's death costs no game life, so this counts them)
--   break  seconds between a wave's end (its bonus) and the next wave
--   bonus  "choose" (3 cones: HEALTH green, AMMO red, REPAIR blue: fly through one, the others go), "random" (one), "off"
--          (each cone ahead of the player, or where a pickup cone of its colour is placed: OBJECTS > PICKUPS, M.bonusSpots)
--   waves  how many waves the editor lists (its WAVES drop-down's ADD WAVE, MAX_WAVE at most; a wave with no zones and no
--          battle cards of its own is skipped: core.wave_battles)
--   voice  the announcer's voice lines with READY? / BEGIN! / WAVE (1 on, 0 off)
-- Objectives: placed objects carrying the object script "objective" (right-click > OBJECTIVE).
-- Waves: trigger zones with ACTION SURVIVAL WAVE; the zone's target text:
--   "wave=1,rows=35:3:2/156:2:1"   wave number, rows CRAFT:COUNT:GROUPS
--   a flight group craft (TIEs): GROUPS flight groups of COUNT fighters, made in the zone's box (in the sky)
--   a walker (AT-ST 0x9C = 156, AT-PT 0x9D = 157, AT-AT 0x9B = 155): COUNT walkers on the ground in the zone's box
--   (GROUPS unused)
--   a capital ship (in a sky zone): COUNT ships (GROUPS unused). Star Destroyer 0x28 = 40: high over the zone, its own
--   guns fight; down once its bridge is shot off. Imperial tanker 0x6A = 106: flies straight at the nearest objective
--   and blows up on it unless shot down first (2026-12-17)
--   Every zone with the same wave number goes at once.

local os_ = require("core.object_scripts")
local M = {}

M.KEY = "challenge"           -- level.get_editor_data / set_editor_data key
M.ACTION = "survival"         -- the trigger zone action
M.SCRIPT = "objective"        -- the object script that marks an objective
M.MAX_ROWS = 6
M.MAX_WAVE = 20  -- (the WAVES list is a ui.toolbar: 24 buttons at most, ALL and ADD WAVE among them)
M.GROUND_GAP = 150            -- a zone whose bottom is within this of the ground under its middle is a ground zone

M.WALKERS = { [0x9C] = true, [0x9D] = true, [0x9B] = true }
M.STAR_DESTROYER, M.TANKER = 0x28, 0x6A
M.CAPITALS = { [0x28] = true, [0x6A] = true }  -- sky rows of single ships (COUNT of them), not flight groups
M.MAX_SHIPS = 4               -- a capital ship row's COUNT at most (the editor's slider)
M.SKY_CRAFTS = { { 0x23, lang.get("CORE_CHALLENGE_CRAFT_TIE_FIGHTER") }, { 0x25, lang.get("CORE_CHALLENGE_CRAFT_TIE_INTERCEPTOR") },
                 { 0x26, lang.get("CORE_CHALLENGE_CRAFT_TIE_BOMBER") }, { 0x27, lang.get("CORE_CHALLENGE_CRAFT_TIE_ADVANCED") },
                 { 0x28, lang.get("CORE_CHALLENGE_CRAFT_STAR_DESTROYER") }, { 0x6A, lang.get("CORE_CHALLENGE_CRAFT_IMPERIAL_TANKER") } }
M.GROUND_CRAFTS = { { 0x9C, "AT-ST" }, { 0x9D, "AT-PT" }, { 0x9B, "AT-AT" } }

M.MODES = {
    { "survival", lang.get("CORE_CHALLENGE_MODE_SURVIVAL"), lang.get("CORE_CHALLENGE_MODE_SURVIVAL_TIP") },
    { "race", lang.get("CORE_CHALLENGE_MODE_RACE"), lang.get("CORE_CHALLENGE_MODE_RACE_TIP") },
    { "endless", lang.get("CORE_CHALLENGE_MODE_ENDLESS"), lang.get("CORE_CHALLENGE_MODE_ENDLESS_TIP") },
}
M.BONUS = {
    { "choose", lang.get("CORE_CHALLENGE_BONUS_CHOOSE"), lang.get("CORE_CHALLENGE_BONUS_CHOOSE_TIP") },
    { "random", lang.get("CORE_CHALLENGE_BONUS_RANDOM"), lang.get("CORE_CHALLENGE_BONUS_RANDOM_TIP") },
    { "off", lang.get("CORE_CHALLENGE_BONUS_OFF"), lang.get("CORE_CHALLENGE_BONUS_OFF_TIP") },
}

M.DEFAULTS = { mode = "survival", lives = 0, ["break"] = 8, bonus = "choose", voice = 1, waves = 0 }

-- the bonus kinds and the pickup colour each one is: a cone of that colour placed from OBJECTS > PICKUPS is its spot
M.BONUS_KINDS = { { "health", "green", lang.get("CORE_CHALLENGE_KIND_HEALTH") }, { "ammo", "red", lang.get("CORE_CHALLENGE_KIND_AMMO") },
                  { "repair", "blue", lang.get("CORE_CHALLENGE_KIND_REPAIR") } }

-- the placed pickup cones (OBJECTS > PICKUPS, saved with the level), by bonus kind:
-- { health = { {handle, x, y, z}, ... }, ammo = ..., repair = ... } (a kind with none: an empty list)
function M.bonusSpots()
    local kindOf, spots = {}, {}
    for _, k in ipairs(M.BONUS_KINDS) do kindOf[k[2]] = k[1]; spots[k[1]] = {} end
    if not world.pickups then return spots end
    local placed = {}
    for _, s in ipairs(world.spawned()) do
        -- (placed in the editor, saved with the level; not a RESPAWN POINT, a marker of the same class)
        if s.mod == "level_editor" and not os_.marker(s) and not os_.entry(s, M.POWER_UP) then placed[s.handle] = s.id or 0 end
    end
    for _, p in ipairs(world.pickups()) do
        local kind = kindOf[p.color or "red"]
        local i = placed[p.handle] and world.info(p.handle)
        if kind and i then
            local list = spots[kind]
            list[#list + 1] = { handle = p.handle, id = placed[p.handle], x = i.x, y = i.y, z = i.z }
        end
    end
    for _, list in pairs(spots) do table.sort(list, function(a, b) return a.id < b.id end) end
    return spots
end

-- the placed POWER-UP cones: { {handle, id, x, y, z, chance}, ... }, by placed id
M.POWER_UP = "power_up"  -- (the object script that marks one)
function M.powerSpots()
    local list = {}
    for _, s in ipairs(world.spawned()) do
        local e = s.mod == "level_editor" and os_.entry(s, M.POWER_UP)
        local i = e and world.info(s.handle)
        if i then
            list[#list + 1] = { handle = s.handle, id = s.id or 0, x = i.x, y = i.y, z = i.z,
                                chance = math.max(0, math.min(100, tonumber(e.chance) or 50)) }
        end
    end
    table.sort(list, function(a, b) return a.id < b.id end)
    return list
end

-- a POWER-UP cone's colour: purple, or blue on an exe whose world.pickup has no purple
function M.paintPower(h)
    if not world.pickup(h, { color = "purple" }) then world.pickup(h, { color = "blue" }) end
end

local function clamp(v, lo, hi, d)
    v = tonumber(v)
    if not v then return d end
    return math.max(lo, math.min(hi, math.floor(v + 0.5)))
end

-- options text -> table (every field filled in)
function M.decode(text)
    local o = {}
    for k, v in pairs(M.DEFAULTS) do o[k] = v end
    for k, v in tostring(text or ""):gmatch("(%a+)=([%w_]*)") do o[k] = v end
    o.mode = (o.mode == "race" or o.mode == "endless") and o.mode or "survival"
    o.lives = clamp(o.lives, 0, 9, 0)
    o["break"] = clamp(o["break"], 3, 60, 8)
    o.bonus = (o.bonus == "random" or o.bonus == "off") and o.bonus or "choose"
    o.voice = clamp(o.voice, 0, 1, 1)
    o.waves = clamp(o.waves, 0, M.MAX_WAVE, 0)
    return o
end

function M.encode(o)
    o = M.decode(string.format("mode=%s,lives=%s,break=%s,bonus=%s,voice=%s,waves=%s", tostring(o.mode),
        tostring(o.lives), tostring(o["break"]), tostring(o.bonus), tostring(o.voice), tostring(o.waves)))
    return string.format("mode=%s,lives=%d,break=%d,bonus=%s,voice=%d,waves=%d", o.mode, o.lives, o["break"], o.bonus, o.voice, o.waves)
end

-- the running level's options (defaults when it has none)
function M.options()
    local t = level.get_editor_data and level.get_editor_data(M.KEY) or nil
    return M.decode(t)
end

function M.save(o)
    if not level.set_editor_data then return false, "needs a rebuild" end
    return level.set_editor_data(M.KEY, M.encode(o))
end

function M.isChallenge(cur)
    cur = cur or level.current()
    return cur ~= nil and cur.type == "challenge"
end

-- a SURVIVAL WAVE zone's target text
function M.decodeWave(text)
    text = tostring(text or "")
    local w = { wave = clamp(text:match("wave=(%d+)"), 1, M.MAX_WAVE, 1), rows = {} }
    for c, n, g in (text:match("rows=([%d:/]*)") or ""):gmatch("(%d+):(%d+):(%d+)") do
        if #w.rows < M.MAX_ROWS then
            w.rows[#w.rows + 1] = { craft = tonumber(c), count = clamp(n, 1, 12, 1), groups = clamp(g, 1, 20, 1) }
        end
    end
    return w
end

function M.encodeWave(w)
    local r = {}
    for _, row in ipairs(w.rows or {}) do
        r[#r + 1] = string.format("%d:%d:%d", math.tointeger(row.craft) or 0x23, math.tointeger(row.count) or 1, math.tointeger(row.groups) or 1)
    end
    return string.format("wave=%d,rows=%s", math.tointeger(w.wave) or 1, table.concat(r, "/"))
end

-- is the zone on the ground (walkers) or in the sky (TIEs)?
function M.isGround(z)
    local g = terrain and terrain.get_height and terrain.get_height(z.x, z.z) or nil
    if not g then return false end
    return (z.y - (z.sy or 0) / 2) <= g + M.GROUND_GAP
end

function M.defaultWave(wave, ground)
    return M.encodeWave { wave = wave, rows = { ground and { craft = 0x9C, count = 2, groups = 1 } or { craft = 0x23, count = 3, groups = 2 } } }
end

function M.craftName(c)
    for _, k in ipairs(M.SKY_CRAFTS) do if k[1] == c then return k[2] end end
    for _, k in ipairs(M.GROUND_CRAFTS) do if k[1] == c then return k[2] end end
    return lang.get("CORE_CHALLENGE_CLASS_N", string.format("%02X", c or 0))
end

-- every SURVIVAL WAVE zone, by wave number: { [n] = { zone, ... } }, and the highest wave number
function M.waves()
    local by, last = {}, 0
    for _, z in ipairs(trigger and trigger.list() or {}) do
        if z.action == M.ACTION then
            local w = M.decodeWave(z.target)
            by[w.wave] = by[w.wave] or {}
            by[w.wave][#by[w.wave] + 1] = z
            if w.wave > last then last = w.wave end
        end
    end
    return by, last
end

-- the enemies a zone sends: fighters (flight group members), walkers and capital ships
function M.count(z)
    local w = M.decodeWave(z.target)
    local fighters, walkers, ships = 0, 0, 0
    for _, row in ipairs(w.rows) do
        if M.WALKERS[row.craft] then walkers = walkers + row.count
        elseif M.CAPITALS[row.craft] then ships = ships + math.min(row.count, M.MAX_SHIPS)
        else fighters = fighters + row.count * row.groups end
    end
    return fighters, walkers, ships
end

return M
