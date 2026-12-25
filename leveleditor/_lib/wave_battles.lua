-- Which battle cards come with which wave of a challenge map (2026-12-24): those with an EVENT line to WAVE n BEGINS (core.waves
-- "ons", wave = "nb"), and those that wait for the ships of such a card. The runner (scripts\challenge.lua, battle_when.lua) and the
-- level editor share it.
--
--   local battles = require("core.wave_battles")
--   battles.counts(w)          do these ships have to be shot down before their wave is over? Red ones that fight; not ENDLESS, FLY BY, JUST
--                              FLY (unless a THEN lets them fight) or green ones
--   battles.of(n, waves)       wave n's cards: { { name, w, counts, sure }, ... }. waves: { [number] = true } of the map's waves; sure: it comes while
--                              the wave runs, whatever the player does, so the wave waits for it too
--   battles.numbers(zones)     { [number] = true }: the waves with zones (a table by their numbers) and those that only battle cards make
--   battles.waves_of(w)        { [number] = true }: the waves these settings have a line to, also through other cards; nil: none
--   battles.any()              is there a battle card with ships on the map?

local waves = require("core.waves")
local cutZones = require("core.cut_zones")

local M = {}

function M.counts(w)
    if w.battle ~= "red" or w.endless or w.how == "flyby" or #w.rows == 0 then return false end
    if w.how ~= "fly" then return true end
    for _, n in ipairs(waves.thens(w)) do
        if n.how and n.how ~= "fly" or n.order == "target" and not n.how then return true end
    end
    return false
end

local function all()
    local list, by = {}, {}
    for _, z in ipairs(trigger and trigger.list() or {}) do
        local w = z.action == "wave" and not cutZones.of(z.name) and waves.decode(z.target) or nil
        if w and w.battle and w.battle ~= "cue" then list[#list + 1], by[z.name] = z.name, w end
    end
    return list, by
end
function M.any() return #(all()) > 0 end

-- does card w come with wave n, and is it sure to come by then? on: the cards looked at on the way here
local function comes(w, n, known, by, on)
    if not waves.has(w, "event") then return false, false end
    local isTied, one, every = false, false, true
    local function cause(tied, sure) isTied, one, every = isTied or tied, one or sure, every and sure end
    if waves.has(w, "timer") then cause(false, true) end
    if waves.has(w, "enter") then cause(false, false) end
    for _, l in ipairs(w.ons) do
        local k, moment = waves.waveOf(l.wave)
        local other = l.card and by[l.card]
        if k then cause(moment == "b" and k == n, known[k] == true and (k < n or k == n and moment == "b"))
        elseif other and not on[l.card] then
            on[l.card] = true
            local tied, sure = comes(other, n, known, by, on)
            on[l.card] = nil
            cause(tied, sure and M.counts(other))
        else cause(false, false) end
    end
    if #w.ons == 0 then every = false end
    if w.all then return isTied, every end
    return isTied, one
end

function M.of(n, known)
    local out = {}
    local list, by = all()
    for _, name in ipairs(list) do
        local w = by[name]
        local tied, sure = comes(w, n, known or {}, by, { [name] = true })
        if tied then out[#out + 1] = { name = name, w = w, counts = M.counts(w), sure = sure } end
    end
    return out
end

function M.numbers(zones)
    local known, seen, new = {}, {}, {}
    for n in pairs(zones) do known[n] = true end
    local _, by = all()
    for _, w in pairs(by) do
        for _, l in ipairs(M.counts(w) and w.ons or {}) do
            local n, moment = waves.waveOf(l.wave)
            if moment == "b" and not known[n] and not seen[n] then seen[n], new[#new + 1] = true, n end
        end
    end
    table.sort(new)
    for _, n in ipairs(new) do  -- (one that needs something else as well may never come: that makes no wave)
        known[n] = true
        local isOne = false
        for _, c in ipairs(M.of(n, known)) do isOne = isOne or c.counts and c.sure end
        known[n] = isOne or nil
    end
    return known
end

function M.waves_of(w)
    local out, by, seen = {}, nil, {}
    local function look(t)
        for _, l in ipairs(t.ons) do
            local n = waves.waveOf(l.wave)
            if n then out[n] = true
            elseif l.card and not seen[l.card] then
                seen[l.card] = true
                by = by or select(2, all())
                if by[l.card] then look(by[l.card]) end
            end
        end
    end
    look(w)
    return next(out) and out or nil
end

return M
