-- LOCKED cards on placed units (2026-12-24, core.waves "lock") in a play: the unit, or one kind of its parts, can't be damaged until what the
-- card's lines go to has happened (battle_events.lua says when; no line: never). Then it stays open. Its hard points are locked with it.
-- Two holds on each object: world.set_invulnerable, and a health floor at the health it has (world.set_min_health) for the classes the
-- first doesn't reach (turrets, the Hoth cannon). A floor somebody else has set (MUST SURVIVE) is given back.
-- What a script destroys (a DESTROY OBJECTS zone) is destroyed all the same.
--
--   local lock = require("unit_lock")
--   lock.look(c, happened)     ten times a second, also in cutscenes: card c (unit_when.lua's)
--   lock.reset()               a play begins or ends: every hold off

local orders = require("unit_orders")

local M = {}
local held = {}  -- handle -> { floor = the one set here, was = the one it had, on = made invulnerable here }

local function hold(h)
    local hp = world.get_health(h)
    if not hp or hp <= 0 then return false end
    local k = held[h] or {}
    held[h] = k
    local floor = world.get_min_health(h)
    if floor ~= k.floor then k.was = floor end
    if floor ~= hp then world.set_min_health(h, hp) end
    k.floor = hp
    if not world.is_invulnerable(h) then
        world.set_invulnerable(h, true)
        k.on = true
    end
    return true
end
local function free(h)
    local k = held[h]
    held[h] = nil
    if not k or not world.info(h) then return end
    world.set_min_health(h, k.was)
    if k.on then world.set_invulnerable(h, false) end
end

function M.look(c, happened)
    local l = c.w.lock
    if not l or not c.id or c.open then return end
    c.locked = c.locked or {}
    if happened.event(l) then
        c.open = true
        for h in pairs(c.locked) do free(h) end
        return log(string.format("unit cards: #%d can be damaged now", c.id))
    end
    for _, h in ipairs(orders.bodiesOf(c, l.part)) do
        if hold(h) then c.locked[h] = true end
    end
end

function M.reset()
    for h in pairs(held) do free(h) end
    held = {}
end

return M
