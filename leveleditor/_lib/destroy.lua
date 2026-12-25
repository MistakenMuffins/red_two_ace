-- core.destroy: destroy placed objects, or parts of them, from a script event (2026-12-17, "Script Events to destroy
-- specific objects, like shield generators of the SD"). Pure Lua over the mod API: a trigger zone, a cutscene or
-- mission graph ACTION and the level editor's ADD EVENT all go through here.
--
--   local destroy = require("core.destroy")
--   destroy.run("12/15:shields", { delay = 2, effects = true })   -- object #12 whole, #15's two tower shield domes
--   destroy.run_object(handle, "bridge")                          -- one object (a cutscene row's), a part of it
--   destroy.encode({ {id = 12}, {id = 15, part = "shields"} }, 2, true)  -- "12/15:shields@2@1": a DESTROY zone's target
--   destroy.decode("12/15:shields@2@1")    -- { {id = 12}, {id = 15, part = "shields"} }, 2, true
--
-- TARGETS are placed-object ids (world.spawned's `id`: saved in level.json, the same after a load; a pasted copy is a
-- new object with its own id), each with an optional part after ":": a name from PARTS or a number (world.parts'
-- index, the numbers DAMAGED SHIP's parts_gone uses). "12/15:shields/15:3".
--
-- The game's own way: a whole object dies as the editor's Destroy (world.destroy: its explosion, wreck, debris, its
-- death script and ON DEATH); one no hit can kill (a Star Destroyer, hit points 999999) gets core.actions' blow_up. A
-- part is a game object of its own (a Star Destroyer's shield domes OBJsdShieldGen 0x2A, bridge OBJsdComDeck 0x2B, ion
-- cannons 0x2C, small guns 0x2E: OBJstarDestroyer::Init? 7FD96A14 makes them, AttachChildrenToNodes 7FCDD4F0 carries
-- them): it takes a hit too big to live through (world.damage), so its own Damage -> Killed runs: a shield dome
-- (OBJsdShieldGen::Killed? 7FD0A320) bangs, swaps to its burnt husk ("<model>dest") and burns inside. The ship
-- itself does nothing about it (its Update only marks lost ion cannons and guns, +0x1FC); a mission reacts with ON
-- DEATH / the mission graph. effects = false: removed quietly instead (no blast, no wreck, no death events).
-- While the level editor is editing (a cutscene previewed in edit mode) nothing is destroyed, only logged: SAVE would
-- otherwise lose the objects. TEST FLIGHT and REAL PLAY destroy them; their Stop makes every placed object again.

local M = {}

local SD = 0x28

-- the parts a target can name (by class, and for the shield domes where they sit: x < 0 left, y < 0 the belly)
M.PARTS = {
    { id = "whole", label = lang.get("CORE_DESTROY_WHOLE"), info = lang.get("CORE_DESTROY_WHOLE_TIP") },
    { id = "shields", label = lang.get("CORE_DESTROY_SHIELDS"), info = lang.get("CORE_DESTROY_SHIELDS_TIP"), class = 0x2A, top = true },
    { id = "shield_left", label = lang.get("CORE_DESTROY_SHIELD_LEFT"), info = lang.get("CORE_DESTROY_SHIELD_LEFT_TIP"), class = 0x2A, top = true, side = -1 },
    { id = "shield_right", label = lang.get("CORE_DESTROY_SHIELD_RIGHT"), info = lang.get("CORE_DESTROY_SHIELD_RIGHT_TIP"), class = 0x2A, top = true, side = 1 },
    { id = "belly", label = lang.get("CORE_DESTROY_BELLY"), info = lang.get("CORE_DESTROY_BELLY_TIP"), class = 0x2A, top = false },
    { id = "bridge", label = lang.get("CORE_DESTROY_BRIDGE"), info = lang.get("CORE_DESTROY_BRIDGE_TIP"), class = 0x2B },
    { id = "ions", label = lang.get("CORE_DESTROY_IONS"), info = lang.get("CORE_DESTROY_IONS_TIP"), class = 0x2C },
    { id = "guns", label = lang.get("CORE_DESTROY_GUNS"), info = lang.get("CORE_DESTROY_GUNS_TIP"), class = 0x2E },
    { id = "parts", label = lang.get("CORE_DESTROY_PARTS"), info = lang.get("CORE_DESTROY_PARTS_TIP") },
}
local byId = {}
for _, p in ipairs(M.PARTS) do byId[p.id] = p end
function M.part(id) return byId[id or "whole"] end

-- "WHOLE OBJECT", "SHIELD GENERATORS", "PART 3"
function M.part_label(part)
    if not part or part == "" or part == "whole" then return byId.whole.label end
    if byId[part] then return byId[part].label end
    if tonumber(part) then return lang.get("CORE_DESTROY_PART_N", math.tointeger(tonumber(part))) end
    return string.upper(tostring(part))
end

-- ---- targets text ----

-- "12/15:shields" -> { {id = 12}, {id = 15, part = "shields"} } (bad entries skipped)
function M.parse(text)
    local out = {}
    for e in string.gmatch(tostring(text or ""), "[^/%s]+") do
        local id, part = string.match(e, "^(%d+):?([%w_]*)$")
        id = tonumber(id)
        if id and id > 0 then out[#out + 1] = { id = math.tointeger(id), part = part ~= "" and part ~= "whole" and part or nil } end
    end
    return out
end
function M.format(list)
    local t = {}
    for _, e in ipairs(list or {}) do
        if e.id then t[#t + 1] = math.tointeger(e.id) .. ((e.part and e.part ~= "whole") and (":" .. e.part) or "") end
    end
    return table.concat(t, "/")
end

-- a DESTROY zone's target: "targets@delay@effects" ("12/15:shields@2@1"; effects 0: removed quietly)
function M.encode(list, delay, effects)
    delay = tonumber(delay) or 0
    return string.format("%s@%s@%d", M.format(list), tostring(math.tointeger(delay) or delay), effects == false and 0 or 1)
end
function M.decode(target)
    local t, d, f = string.match(tostring(target or ""), "^([^@]*)@?([%d%.]*)@?(%d*)$")
    return M.parse(t), tonumber(d) or 0, f ~= "0"
end

-- ---- finding them ----

-- the world.spawned entry of placed id `id` now (its handle changes at every Stop; the id doesn't), or nil
function M.placed(id)
    if not (world and world.spawned) then return nil end
    for _, s in ipairs(world.spawned()) do
        if s.id == id then return s end
    end
end

-- "STAR DESTROYER #12"
function M.name(id)
    local s = M.placed(id)
    if not s then return lang.get("CORE_DESTROY_GONE", math.tointeger(id) or 0) end
    local i = world.info(s.handle)
    local n = i and i.name ~= "" and i.name or s.class == SD and lang.get("CORE_DESTROY_STAR_DESTROYER")
              or lang.get("CORE_DESTROY_CLASS_N", string.format("%02X", s.class or 0))
    return string.upper(n) .. string.format(" #%d", math.tointeger(id) or 0)
end
function M.label(e) return M.name(e.id) .. ((e.part and e.part ~= "whole") and (": " .. M.part_label(e.part)) or "") end

-- the part handles of object h that `part` names (alive ones only)
function M.parts_of(h, part)
    local list = world.parts and world.parts(h)
    local out = {}
    if not list then return out end
    local n = tonumber(part)
    local def = byId[part]
    for _, p in ipairs(list) do
        if p.handle and not p.gone and world.info(p.handle) then
            local ok
            if n then ok = p.index == n
            elseif part == "parts" then ok = true
            elseif def and def.class == p.class then
                ok = true
                if def.top ~= nil then ok = ((p.y or 0) >= 0) == def.top end
                if ok and def.side then ok = (p.x or 0) * def.side > 0 end
            end
            if ok then out[#out + 1] = p.handle end
        end
    end
    return out
end

-- does object h have the part `part`? (for the editor's part buttons)
function M.has_part(h, part)
    if not part or part == "whole" then return true end
    local list = world.parts and world.parts(h)
    if not list or #list == 0 then return false end
    if part == "parts" or tonumber(part) then return true end
    local def = byId[part]
    for _, p in ipairs(list) do
        if def and def.class == p.class then
            local ok = true
            if def.top ~= nil then ok = ((p.y or 0) >= 0) == def.top end
            if ok and def.side then ok = (p.x or 0) * def.side > 0 end
            if ok then return true end
        end
    end
    return false
end

-- ---- destroying ----

local BIG_HIT = 10000000   -- (world.damage: far more than any part's health; a shield dome has 1000)

local function log_(msg) log("destroy: " .. msg) end

-- the level editor with nothing playing (a cutscene previewed while editing): nothing is destroyed, or SAVE would
-- lose the placed objects; TEST FLIGHT / REAL PLAY show it (their Stop makes every placed object again)
local function editing()
    if cutscene and cutscene.is_preview and cutscene.is_preview() then return false end  -- (PLAY: its STOP does too)
    return level and level.mode and level.mode() == "edit" and not (level.playing and level.playing())
end

-- one handle, the game's way (or quietly). n destroyed (0 / 1)
local function kill(h, effects, whole)
    if not world.info(h) then return 0 end
    if not effects then
        local ok = world.remove(h)
        return ok and 1 or 0
    end
    if whole then
        -- (a ship no hit can kill: the Star Destroyer's Damage only makes sparks, world.destroy would just remove it)
        local hp = world.get_health and world.get_health(h)
        if hp and hp >= 999999 then
            local ok, why = pcall(function() return require("core.actions").run("blow_up", h) end)
            if ok and why then return 1 end
        end
        local ok = world.destroy(h)
        if ok then return 1 end
    end
    local ok = world.damage(h, BIG_HIT)
    return ok and 1 or 0
end

-- one object (a handle) or a part of it. n destroyed, or nil and why
function M.run_object(h, part, effects)
    if not h or not world.info(h) then return nil, "no such object" end
    if editing() then
        log_("skipped while editing (TEST FLIGHT or REAL PLAY destroys it): " .. M.part_label(part))
        return 0
    end
    effects = effects ~= false
    if not part or part == "" or part == "whole" then return kill(h, effects, true) end
    local hs = M.parts_of(h, part)
    if #hs == 0 then return nil, "it has no " .. M.part_label(part) .. " left" end
    local n = 0
    for _, p in ipairs(hs) do n = n + kill(p, effects, false) end
    return n
end

local pending = {}   -- { at = seconds left, list, effects } (DELAY)

local function runNow(list, effects)
    local n, missing = 0, {}
    for _, e in ipairs(list) do
        local s = M.placed(e.id)
        if not s then missing[#missing + 1] = "#" .. e.id
        else
            local k, why = M.run_object(s.handle, e.part, effects)
            if k then n = n + k else missing[#missing + 1] = M.label(e) .. " (" .. tostring(why) .. ")" end
        end
    end
    log_(string.format("%s %d object(s)%s", effects and "destroyed" or "removed", n,
                       #missing > 0 and (", not found: " .. table.concat(missing, ", ")) or ""))
    return n
end

-- targets (text or a list), opts { delay = seconds, effects = true }. true, or false and why
function M.run(targets, opts)
    opts = opts or {}
    local list = type(targets) == "table" and targets or M.parse(targets)
    if #list == 0 then return false, "no targets" end
    if editing() then
        log_("skipped while editing (TEST FLIGHT or REAL PLAY destroys them): " .. M.format(list))
        return true
    end
    local effects = opts.effects ~= false
    local delay = tonumber(opts.delay) or 0
    if delay > 0 then
        pending[#pending + 1] = { at = delay, list = list, effects = effects }
        return true
    end
    runNow(list, effects)
    return true
end

if events and events.on then
    events.on("update", function(dt)
        if not dt or dt <= 0 or #pending == 0 then return end
        for i = #pending, 1, -1 do
            local p = pending[i]
            p.at = p.at - math.min(dt, 0.1)
            if p.at <= 0 then
                table.remove(pending, i)
                runNow(p.list, p.effects)
            end
        end
    end)
    local function clear() pending = {} end
    pcall(events.on, "mission_end", clear)
    pcall(events.on, "level_stop", clear)
    pcall(events.on, "mission_preview", function(what) if what == "stop" then clear() end end)
    pcall(events.on, "level_end", clear)
end

return M
