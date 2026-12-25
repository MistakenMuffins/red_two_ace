-- WHEN cards on red objective cards (2026-12-24, core.objectives "when"; the level editor clips ENTER, TIMER and EVENT onto TIME LIMIT, MUST
-- SURVIVE, STAY INSIDE and KEEP OUT): since when does such a card count, or (ends) until when. battle_when.lua says when a card's moment
-- is, as for the battle cards; objectives.lua asks is_due.
--
--   whens.start(playing)          a play begins or ends
--   whens.look(due, isIn)         ten times a second: due(c, w, at) = is its moment here; isIn(seq): does that sequence run now
--   whens.is_due(key)             did the moment of the card with that key come in this play? It stays so
--   whens.list                    this play's cards: { { name, key, o, w, done, from, since, ... }, ... }

local O = require("core.objectives")
local arrivals = require("arrivals")

local M = { list = {} }
local byKey = {}

function M.start(playing)
    M.list, byKey = {}, {}
    for _, o in ipairs(playing and O.list() or {}) do
        local w = O.readWhen(o)
        if w and o.key > 0 then
            local c = { name = "!" .. o.key, key = o.key, o = o, w = w }
            M.list[#M.list + 1], byKey[o.key] = c, c
        end
    end
end

-- where the card stands, the middle of an ENTER's box without a place of its own; nil: nowhere now
local function placeOf(o)
    if o.on > 0 then
        local b = arrivals.box(o.on, 0)
        return b and b.at[1]
    end
    if o.zone ~= "" then return trigger.get(o.zone) end
    if o.type == "timelimit" then return O.place(o) end
    local e = O.entries(o.targets)[1]
    if not e then return nil end
    if e.card then return trigger.get(e.card) end
    local b = arrivals.box(e.id, 0)
    return b and b.at[1]
end

function M.look(due, isIn)
    for _, c in ipairs(M.list) do
        if not c.done and (c.o.allseq == 1 or isIn(c.o.seq)) then
            c.at = placeOf(c.o) or c.at or { x = math.huge, y = 0, z = 0 }  -- (nowhere yet: nobody is near)
            if due(c, c.w, c.at) then
                c.done = true
                log(string.format("objectives: \"%s\" %s now", c.o.name, c.o.ends == 1 and "stops counting" or "counts from"))
            end
        end
    end
end

function M.is_due(key) return byKey[key] ~= nil and byKey[key].done == true end

return M
