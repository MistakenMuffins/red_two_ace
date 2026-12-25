-- Power-ups for challenge maps (2026-12-23): what the purple cone (object script "power_up") gives, for one wave.
-- scripts\challenge.lua picks one (random), starts it with the wave and stops it at the wave's end or any other way out.
--
-- An entry: id; name (on screen); voice (the announcer's line at the pickup); and what it does:
--   cheats    the engine's cheats (cheats.set) times this
--   enemies   every enemy moves this many times as fast (walkers driven by challenge.lua: enemy_speed())
--   objective true: a Rogue Squadron 1 shield over one objective (challenge.lua picks it), which takes no damage
-- Everything is put back by stop(). A Lua reload (Ctrl+R) in a wave: the cheats changed are noted in this mod's data and
-- put back when the script loads again (world.set_speed_scale ends with a reload by itself).

local M = {}

M.LIST = {
    { id = "damage", name = lang.get("POWER_UP_DAMAGE"), voice = 1870, cheats = { player_damage = 2 } },
    { id = "fire_rate", name = lang.get("POWER_UP_FIRE_RATE"), voice = 1869, cheats = { rapid_fire = 2 } },
    { id = "speed", name = lang.get("POWER_UP_SPEED"), voice = 1876, cheats = { ship_speed = 2 } },
    { id = "slow_enemies", name = lang.get("POWER_UP_SLOW_ENEMIES"), voice = 1884, enemies = 0.5 },
    { id = "objective_shield", name = lang.get("POWER_UP_SHIELD"), voice = 1871, objective = true },
}
M.VOICE = 1858      -- (an entry with none)
local NOTE = "challenge_power_up"  -- data key: "name=before>during;..." while one is on

local on = nil      -- the one running
local cheat = {}    -- cheat -> { before, during }
local slowed = {}   -- handle -> { base, set }: the enemies' speed scales
local dome = nil    -- the objective's shield: { id, handle, x, y, z, radius, height, was = invulnerable before }

local function text(v) return string.format("%g", v) end

-- a cheat back to what it was, unless the player changed it meanwhile
local function putBack(name, before, during)
    if text(cheats.get(name)) == text(during) then cheats.set(name, before) end
end

local function note()
    if not (data and data.set) then return end
    local t = {}
    for name, c in pairs(cheat) do t[#t + 1] = name .. "=" .. text(c.before) .. ">" .. text(c.during) end
    pcall(data.set, NOTE, #t > 0 and table.concat(t, ";") or nil)
end

-- objective: false = none is left, so not that one
function M.random(objective)
    local list = {}
    for _, p in ipairs(M.LIST) do
        if objective or not p.objective then list[#list + 1] = p end
    end
    return list[math.random(#list)]
end
function M.current() return on end
function M.enemy_speed() return on and on.enemies or 1 end

-- slowed enemies: each step, so the ones that come later in the wave too. A scale changed by something else (a spawner's
-- way in) is taken as the new base.
local function slow(h, k)
    local now = world.get_speed_scale(h)
    if not now then return end
    local s = slowed[h]
    if s and math.abs(now - s.set) < 0.001 then return end
    local set = math.max(0.1, now * k)
    if world.set_speed_scale(h, set) then slowed[h] = { base = now, set = set } end
end

-- ---- the objective's shield ----
-- a dome on the ground round the object, a little over its bound sphere
local function raise(h)
    local i = world.info(h)
    if not i then return end
    local x, y, z, size = i.cx or i.x, i.cy or i.y, i.cz or i.z, math.max(i.radius or 0, 60)
    local radius = size * 1.15
    local ground = i.y
    for k = 0, 7 do  -- (its foot at the lowest ground round it: no gap on a slope)
        local a = k * math.pi / 4
        local g = terrain.get_height and terrain.get_height(x + math.sin(a) * radius, z + math.cos(a) * radius)
        if g and g < ground and g > i.y - size then ground = g end
    end
    local height = (y + size - ground) * 1.1
    local id, why = world.add_shield { shape = "dome", x = x, y = ground, z = z, radius = radius, height = height,
                                       style = "rs1", smooth = true, cycle = true, opacity = 0.5, solid = true }
    if not id then return log("power-up: no shield: " .. tostring(why)) end
    dome = { id = id, handle = h, x = x, y = ground, z = z, radius = radius, height = height, was = world.is_invulnerable(h) }
    world.set_invulnerable(h, true)
    log(string.format("power-up: shield over %s, radius %.0f, height %.0f", tostring(h), radius, height))
end

-- now: away at once (the play ended), else RS1's own fall
local function lower(now)
    if not dome then return end
    world.remove_shield(dome.id, not now and 1 or nil)
    if not dome.was then world.set_invulnerable(dome.handle, false) end
    dome = nil
end

-- a point on the shell of the shield over h (a line test ends there: the objective is behind it, not a hill)
function M.on_shield(h, x, y, z)
    if not dome or dome.handle ~= h then return false end
    local k = math.sqrt(((x - dome.x) / dome.radius) ^ 2 + ((y - dome.y) / dome.height) ^ 2 + ((z - dome.z) / dome.radius) ^ 2)
    return math.abs(k - 1) < 0.1
end

-- groups: the wave's flight groups (their handles; world.objects lists the crafts)
function M.step(groups)
    if dome then
        local i = world.info(dome.handle)
        if not i or (i.health and i.health <= 0) then lower() end
    end
    if not (on and on.enemies) then return end
    local mine = player.get_team and player.get_team()
    for _, h in ipairs(groups or {}) do slow(h, on.enemies) end
    for _, h in ipairs(world.objects { crafts = false, max = 512 }) do
        local team = world.get_team(h)
        if (team == "imperial" or team == "rebel") and team ~= mine then slow(h, on.enemies) end
    end
end

function M.stop(now)
    if not on then return end
    lower(now)
    for name, c in pairs(cheat) do putBack(name, c.before, c.during) end
    for h, s in pairs(slowed) do
        local now = world.get_speed_scale(h)
        if now and math.abs(now - s.set) < 0.001 then world.set_speed_scale(h, s.base) end
    end
    log("power-up: " .. on.id .. " off")
    on, cheat, slowed = nil, {}, {}
    note()
end

-- objective: the handle of the one an `objective` power-up is for
function M.start(p, objective)
    M.stop()
    on = p
    for name, by in pairs(p.cheats or {}) do
        local before = cheats.get(name)
        local i = cheats.info(name)
        local during = math.min(i and i.max or by, before * by)
        if text(before) ~= text(during) then
            cheats.set(name, during)
            cheat[name] = { before = before, during = cheats.get(name) }
        end
    end
    if p.objective and objective then raise(objective) end
    note()
    log("power-up: " .. p.id .. " on")
end

-- left on by a Lua reload in the middle of a wave
if data and data.get then
    local ok, t = pcall(data.get, NOTE)
    if ok and type(t) == "string" then
        for name, a, b in t:gmatch("([%w_]+)=([%w%.]+)>([%w%.]+)") do
            pcall(putBack, name, tonumber(a), tonumber(b))
            log("power-up: " .. name .. " put back after a reload")
        end
        pcall(data.set, NOTE, nil)
    end
end

return M
