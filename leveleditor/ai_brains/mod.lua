-- The built-in AI brains and the brain runner. A built-in tool: leveleditor\ai_brains is loaded before the mods,
-- so every mod finds these in the `ai` table. Custom missions only (ai.control refuses elsewhere).
--
--   ai.define(name, brain)        a brain: { think = function(ctx), start = function(ctx) (optional),
--                                 stop = function(ctx) (optional), defaults = { ... } (optional) }
--   ai.use(h, name [, opts])      h (a handle or an object address) gets that brain: Lua drives it (ai.control) and the
--                                 brain thinks ten times a second; "game" / false: the game's own AI again
--   ai.brain(h)                   its brain's name and opts, or nil
--   ai.brains()                   the brains' names
--
-- Built in (brains\*.lua): hold, patrol, attack, defend, flee, evade, escort. Each brain's options are at the top of
-- its file. Edit them and press Ctrl+R.
--
-- ctx (the brain's view, the same table every think):
--   ctx.handle, ctx.name, ctx.opts, ctx.mem (the brain's own table for this craft), ctx.dt, ctx.time (s since ai.use)
--   ctx.self       ai.state(h) this think: x, y, z, speed, nose_x/y/z, ground, threat, threat_dist, ...
--   ctx.team       1 rebel, 2 imperial (world.info, else opts.team)
--   ctx.steer_to(x, y, z [, low])  fly at that point (kept min_alt over the ground unless low = true)
--   ctx.straight()                 straight and level
--   ctx.circle(cx, cy, cz, r)      fly round that point
--   ctx.speed(s), ctx.fire(on [, rate]), ctx.game_fire(on), ctx.evade(style [, o])   ai.* for this craft
--   ctx.where(spec)  x, y, z of "player", a handle, { x, y, z } or { target = ai.target id }; nil when gone
--   ctx.enemies(x, y, z, range)    enemies of its team within range of a point, nearest first: { spec, x, y, z, d }
--   ctx.attack(spec)               one think of the attack brain's runs at spec (true; false: it is gone)

local THINK = 0.1       -- seconds between thinks
local MIN_ALT = 60      -- steer_to keeps goals this far over the ground (opts.min_alt)

local brains = {}
local running = {}      -- key (its handle) -> { who, key, name, brain, opts, mem, ctx, started, t, waited }
local wait = 0
local enemyCache = nil  -- this think's object list (world.spawned + teams), shared by every craft

local function keyOf(h)
    local s = ai.state(h)
    return s and s.handle or h
end

function ai.define(name, brain)
    if type(name) ~= "string" or name == "" or name == "game" then return false, "a brain needs a name (not \"game\")" end
    if type(brain) ~= "table" or type(brain.think) ~= "function" then return false, "a brain is { think = function(ctx) }" end
    brains[name] = brain
    return true
end

function ai.brains()
    local o = {}
    for n in pairs(brains) do o[#o + 1] = n end
    table.sort(o)
    return o
end

function ai.brain(h)
    local r = running[keyOf(h)]
    if not r then return nil end
    return r.name, r.opts
end

local function stopEntry(r, why)
    if r.brain.stop and r.started then
        local ok, err = pcall(r.brain.stop, r.ctx)
        if not ok then log("ai brain " .. r.name .. ": stop: " .. tostring(err)) end
    end
    if r.gameOff then  -- (its own AI shoots again, as when ai.release gave its guns back)
        pcall(world.set_weapons_on, r.who, true, "laser")
        pcall(world.set_weapons_on, r.who, true, "ion")
    end
    running[r.key] = nil
    if why then log(string.format("ai brain %s on %x: %s", r.name, r.key, why)) end
end

-- ---- ctx -------------------------------------------------------------------------------------------------------
local function where(spec)
    if spec == nil then return nil end
    if spec == "player" then
        local p = player.position()
        if p then return p.x, p.y, p.z end
        return nil
    end
    if type(spec) == "number" then
        local i = world.info(spec)
        if i and (i.health == nil or i.health > 0) then return i.x, i.y, i.z end
        return nil
    end
    if type(spec) == "table" then
        if spec.target then
            for _, t in ipairs(ai.targets()) do
                if t.id == spec.target then return t.x, t.y, t.z end
            end
            return nil
        end
        if tonumber(spec.x) and tonumber(spec.y) and tonumber(spec.z) then return spec.x, spec.y, spec.z end
    end
    return nil
end

local SIDES = { rebel = 1, imperial = 2 }

-- every object that can be an enemy, once a think: the player, placed objects (world.spawned) and ai.targets
local function objectList()
    if enemyCache then return enemyCache end
    local list = {}
    local p = player.position()
    if p then list[#list + 1] = { spec = "player", team = 1, x = p.x, y = p.y, z = p.z } end
    for _, s in ipairs(world.spawned()) do
        local i = world.info(s.handle)
        if i and (i.team == 1 or i.team == 2) and (i.health == nil or i.health > 0) then
            list[#list + 1] = { spec = s.handle, team = i.team, x = i.x, y = i.y, z = i.z }
        end
    end
    for _, t in ipairs(ai.targets()) do
        if t.ready then list[#list + 1] = { spec = { target = t.id }, team = SIDES[t.side] or 1, x = t.x, y = t.y, z = t.z } end
    end
    enemyCache = list
    return list
end

local function makeCtx(r)
    local ctx = { handle = r.who, name = r.name, opts = r.opts, mem = r.mem, time = 0, dt = THINK }
    local who = r.who
    local function minAlt() return ctx.opts.min_alt or MIN_ALT end
    function ctx.steer_to(x, y, z, low)
        local s = ctx.self
        if not low and s and s.ground then y = math.max(y, s.ground + minAlt()) end
        ctx.mem._straight = nil
        return ai.steer_to(who, x, y, z)
    end
    function ctx.straight()  -- (no goal: straight and level at the height it has now; once until it is steered again)
        if ctx.mem._straight then return true end
        ctx.mem._straight = true
        return ai.control(who)
    end
    function ctx.circle(cx, cy, cz, rad)
        local s = ctx.self
        local a = math.atan(s.z - cz, s.x - cx) + 0.6
        return ctx.steer_to(cx + rad * math.cos(a), cy, cz + rad * math.sin(a))
    end
    function ctx.speed(v) return ai.speed(who, v) end
    function ctx.fire(on, rate) return weapon.auto(who, on, rate) end
    function ctx.game_fire(on)  -- (world.set_weapons_on for its guns; stopEntry turns them back on)
        r.gameOff = not on or nil
        local ok, why = world.set_weapons_on(who, on ~= false, "laser")
        if ok then world.set_weapons_on(who, on ~= false, "ion") end
        return ok, why
    end
    function ctx.evade(style, o) return ai.evade(who, style, o) end
    ctx.where = where
    function ctx.attack(spec)
        local a = brains.attack
        if not (a and a.run) then return false end
        return a.run(ctx, spec)
    end
    function ctx.enemies(x, y, z, range)
        local o = {}
        for _, e in ipairs(objectList()) do
            if e.team ~= ctx.team and e.spec ~= r.key then
                local dx, dy, dz = e.x - x, e.y - y, e.z - z
                local d = math.sqrt(dx * dx + dy * dy + dz * dz)
                if d <= range then o[#o + 1] = { spec = e.spec, x = e.x, y = e.y, z = e.z, d = d } end
            end
        end
        table.sort(o, function(a, b) return a.d < b.d end)
        return o
    end
    return ctx
end

function ai.use(h, name, opts)
    if name == nil or name == false or name == "game" then
        local r = running[keyOf(h)]
        if r then stopEntry(r) end
        ai.release(h)
        return true
    end
    local b = brains[name]
    if not b then return false, "no brain called " .. tostring(name) end
    opts = opts or {}
    for k, v in pairs(b.defaults or {}) do
        if opts[k] == nil then opts[k] = v end
    end
    local ok, why = ai.control(h, { speed = opts.speed or 0 })
    if not ok then return false, why end
    local key = keyOf(h)
    if running[key] then stopEntry(running[key]) end
    local r = { who = h, key = key, name = name, brain = b, opts = opts, mem = {}, started = false, t = 0, waited = 0 }
    r.ctx = makeCtx(r)
    running[key] = r
    log(string.format("ai brain %s on %x", name, key))
    return true
end

local function think(r)
    local s = ai.state(r.who)
    if not s or not s.driven then
        r.waited = r.waited + THINK  -- (a handle has no state until the engine's next frame finds its object)
        if r.waited > 1 then stopEntry(r, s and "let go" or "gone") end
        return
    end
    r.waited = 0
    local ctx = r.ctx
    ctx.self = s
    ctx.time = r.t
    if not ctx.team then
        local i = world.info(s.handle)
        ctx.team = SIDES[r.opts.team] or (i and (i.team == 1 or i.team == 2) and i.team) or 2
    end
    local fn = r.started and r.brain.think or (r.brain.start or r.brain.think)
    local ok, err = pcall(fn, ctx)
    if not r.started then
        r.started = true
        if r.brain.start and ok then ok, err = pcall(r.brain.think, ctx) end
    end
    if not ok then stopEntry(r, "error: " .. tostring(err)) ai.release(r.who) end
    r.t = r.t + THINK
end

events.on("update", function(dt)
    if next(running) == nil then return end
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = THINK
    enemyCache = nil
    local list = {}
    for _, r in pairs(running) do list[#list + 1] = r end  -- (a think may stop or start brains)
    for _, r in ipairs(list) do
        if running[r.key] == r then think(r) end
    end
end)
events.on("level_end", function() running = {} end)

for _, n in ipairs({ "hold", "patrol", "attack", "defend", "flee", "evade", "escort" }) do
    local ok, b = pcall(require, "brains." .. n)
    if ok and type(b) == "table" then
        local done, why = ai.define(n, b)
        if not done then log("ai brain " .. n .. ": " .. why) end
    else
        log("ai brain " .. n .. ": " .. tostring(b))
    end
end
