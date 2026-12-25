-- Placed units that have to get to a place (2026-12-24): the REACH and STAY INSIDE cards (objectives.lua) and the ENTER cards
-- (battle_when.lua) that watch units instead of the player. A flight group counts by its fighters. Each ship arrives once and
-- stays counted, whatever becomes of it. One that hasn't come yet (unit_watch.lua) is neither there nor lost.
--
--   local arrivals = require("arrivals")
--   c = arrivals.look(c, ids, box)   a few times a second, not during a cutscene; c: what is kept of it, nil at first
--                                    ids: placed ids; box: { x, y, z, hx, hy, hz }, the middle and how far it reaches each way; or
--                                    { at = { middles }, hx, hy, hz }; nil: there is none now
--     c.n         ships that arrived so far       c.inside   ships in the box now      c.outside   ships that were in it and stand outside
--     c.left      ships that still can            c.all      ships in all (without the units that can't come)
--     c.isKnown   nobody is still to come, so left and all are right
--   arrivals.box(id, hx, hy, hz)     the box round a placed unit where it is now, of a flight group: round each fighter; nil: it isn't there
--   arrivals.is_in(p, box)
--   arrivals.need(c, n)              how many of n are needed: no more than there are; nil: there are none at all

local watch = require("unit_watch")

local M = {}

function M.is_in(p, box)
    for _, m in ipairs(box and (box.at or { box }) or {}) do
        if math.abs(p.x - m.x) <= box.hx and math.abs(p.y - m.y) <= box.hy and math.abs(p.z - m.z) <= box.hz then return true end
    end
    return false
end
function M.box(id, hx, hy, hz)
    local ships = watch.ships(id)
    return ships and #ships > 0 and { at = ships, hx = hx, hy = hy or hx, hz = hz or hx } or nil
end

function M.look(c, ids, box)
    c = c or { units = {} }
    c.n, c.inside, c.outside, c.left, c.all, c.isKnown = 0, 0, 0, 0, 0, true
    for _, id in ipairs(ids) do
        local u = c.units[id] or { before = 0, came = {}, n = 0 }
        c.units[id] = u
        local ships, handle = watch.ships(id)
        local state, _, all = watch.state(id), watch.count(id)
        if ships then
            if u.handle ~= handle then  -- (made again: its fighters are other objects now)
                u.handle, u.before, u.came, u.n = handle, math.max(u.before, u.n), {}, 0
            end
            local waits = 0
            for _, p in ipairs(ships) do
                local isIn = M.is_in(p, box)
                if isIn and not u.came[p.key] then u.came[p.key], u.n = true, u.n + 1 end
                if isIn then c.inside = c.inside + 1
                elseif u.came[p.key] then c.outside = c.outside + 1
                else waits = waits + 1 end
            end
            c.left = c.left + math.min(waits, math.max(0, all - math.max(u.before, u.n)))
        elseif state == "coming" or state == "up" then
            c.isKnown, c.left = false, math.huge
        end
        c.n, c.all = c.n + math.max(u.before, u.n), c.all + all
    end
    return c
end

function M.need(c, n)
    if not c.isKnown then return n end
    return c.all > 0 and math.min(n, c.all) or nil
end

return M
