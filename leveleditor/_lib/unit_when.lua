-- WHEN cards on placed units (2026-12-24): ENTER, TIMER and EVENT of the level editor's battle cards (core.waves "when"),
-- dropped on a unit, a flight group or a train. What a card does then:
--   appear   the unit isn't there before
--   move     it stands at the start of its path until then (a train: at its own)
-- And its THEN cards (2026-12-24, core.waves "then"), also without a WHEN card: what it does from then on (n.does, waves.DOES) and
-- what it attacks (n.order "target", n.tid). And its LOCKED card (core.waves "lock"; not a train's): it can't be damaged until then.
-- A unit keeps its card as an object script { name = "when", does, card = waves.whenText .. thensText .. lockText }, so copies, undo, SAVE and
-- DELETE take it along. A train is no placed object: its card is in level.json editor_data "train_when".
--
--   local uw = require("core.unit_when")
--   uw.idOf(name) / uw.pathOf(name)    a card's name is "#<placed id>" or "~<a train's path>"
--   uw.read(does, card, id)            its settings as waves.decode's (when, all, area, there, time, ons, delay, next, lock), and does,
--                                      unit = true; id: the unit's own, for the lines to its parts
--   uw.write(w)                        does, card
--   uw.train(path)                     a train's settings, nil: no card
--   uw.setTrain(path, w)               no WHEN and no THEN: takes it off
--   uw.renameTrain(from, to)           to nil: the train is gone
--   uw.all()                           every card of the level: { { name, id, x, y, z (as placed), path, w }, ... }

local waves = require("core.waves")

local M = {}
M.SCRIPT, M.KEY = "when", "train_when"

function M.idOf(name) return math.tointeger(tonumber(tostring(name):match("^#(%d+)$") or "")) end
function M.pathOf(name) return tostring(name):match("^~([%w_]+)$") end

function M.read(does, card, id)
    local w = waves.readWhen(tostring(card or ""), { rows = {}, clips = {}, unit = true })
    w.again, w.does = false, does == "move" and "move" or "appear"
    waves.readThens(tostring(card or ""), w)
    waves.readLock(tostring(card or ""), w)
    for _, l in ipairs(w.lock and w.lock.ons or {}) do
        if l.unit == 0 then l.unit, l.own = id, true end
    end
    return w
end
local function text(w) return waves.whenText(w) .. waves.thensText(w) .. waves.lockText(w) end
function M.write(w) return w.does == "move" and "move" or "appear", text(w) end

local function trains()
    local out = {}
    for name, card in tostring(level.get_editor_data and level.get_editor_data(M.KEY) or ""):gmatch("([%w_]+)(,[^;]*)") do
        out[#out + 1] = { path = name, card = card }
    end
    return out
end
local function saveTrains(list)
    local parts = {}
    for _, t in ipairs(list) do parts[#parts + 1] = t.path .. t.card end
    return level.set_editor_data(M.KEY, #parts > 0 and table.concat(parts, ";") or nil)
end
function M.train(name)
    for _, t in ipairs(trains()) do
        if t.path == name then return M.read("move", t.card) end
    end
end
function M.setTrain(name, w)
    local list = trains()
    for i = #list, 1, -1 do
        if list[i].path == name then table.remove(list, i) end
    end
    if w and (w.when or w.next) then list[#list + 1] = { path = name, card = text(w) } end
    return saveTrains(list)
end
function M.renameTrain(from, to)
    local w = M.train(from)
    if not w then return end
    M.setTrain(from, nil)
    if to then M.setTrain(to, w) end
end

function M.all()
    local out = {}
    for _, p in ipairs(world.get_placed and world.get_placed(M.SCRIPT) or {}) do
        local id = math.tointeger(p.id)
        out[#out + 1] = { name = "#" .. id, id = id, x = p.x, y = p.y, z = p.z, w = M.read(p.script.does, p.script.card, id) }
    end
    for _, t in ipairs(trains()) do out[#out + 1] = { name = "~" .. t.path, path = t.path, w = M.read("move", t.card) } end
    return out
end

return M
