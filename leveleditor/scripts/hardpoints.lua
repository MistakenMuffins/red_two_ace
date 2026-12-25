-- HARD POINT (2026-12-16): placed objects riding other placed objects (guns on a walking AT-AT), world.attach.
-- An object's "hardpoint" script ({ parent = <placed id>, node, offset = {x, y, z}, rows = { 9 numbers } }, set with the
-- level editor's right-click > ATTACH HARD POINT) keeps it on its parent: in edit mode (moving the parent carries it)
-- and in play. Objects are made again on Play / Stop, a reset, a reload: every SCAN seconds each pair that isn't
-- attached (new handles) is attached again with its saved spot. In edit mode a hard point moved by hand (G / R: the
-- engine takes its new spot) has its saved spot brought up to date. A script taken off (REMOVE, DETACH) lets it go.
-- It dies with its parent (world.attach dies_with "destroy").
-- A train's car (train.lua makes them again on Play and when the path changes, with new ids) is kept as { train = its
-- path, car = n } (1: the engine) in place of the parent's id (2026-12-22).

local os_ = require("core.object_scripts")
local train = require("train")

local SCAN = 0.1
local wait = 0
local mine = {}  -- child handle -> parent handle, the pairs this script attached

local function inPlay()
    return level.playing() or (editor.is_scene_playing ~= nil and editor.is_scene_playing())
end

local function differs(a, b, n)
    if type(a) ~= "table" or type(b) ~= "table" then return true end
    for i = 1, n do
        if math.abs((tonumber(a[i]) or 0) - (tonumber(b[i]) or 0)) > 1e-3 then return true end
    end
    return false
end

local function step()
    if not level.current() then
        mine = {}
        return
    end
    local list = world.spawned()
    local byId = {}
    for _, s in ipairs(list) do
        if s.id then byId[s.id] = s end
    end
    local seen = {}
    for _, s in ipairs(list) do
        local e = os_.entry(s, "hardpoint")
        local p
        if e and e.train then
            local h = train.car(e.train, math.tointeger(tonumber(e.car) or 0))
            p = h and { handle = h, id = 0 }
        elseif e then
            p = byId[math.tointeger(tonumber(e.parent) or 0) or 0]
            local tname, n = train.carOf(p and p.handle)
            if tname then os_.change(s, "hardpoint", { parent = 0, train = tname, car = n }) end
        end
        if p and p.handle ~= s.handle then
            seen[s.handle] = true
            local a = world.attached(s.handle)
            if not a or a.parent ~= p.handle then
                local o = { dies_with = "destroy" }
                if e.node ~= nil and type(e.offset) == "table" and type(e.rows) == "table" and #e.rows == 9 then  -- (saved before nodes: fresh)
                    o.offset, o.rows = e.offset, e.rows
                    o.node = tonumber(e.node) and math.tointeger(tonumber(e.node)) or nil
                else
                    -- (just attached: where it stands now, on the parent's nearest model node: an AT-AT's body sways
                    --  as it walks, and a gun on its origin slid over it)
                    o.here, o.node = true, "nearest"
                end
                local ok, why = world.attach(s.handle, p.handle, o)
                if ok then mine[s.handle] = p.handle
                else log(string.format("hardpoints: #%d on #%d: %s", math.tointeger(s.id) or 0, math.tointeger(p.id) or 0, tostring(why))) end
            elseif not inPlay() and a.rows then
                local off = { a.offset[1], a.offset[2], a.offset[3] }
                if differs(off, e.offset, 3) or differs(a.rows, e.rows, 9) or (a.node or -1) ~= (tonumber(e.node) or -1) then
                    os_.change(s, "hardpoint", { offset = off, rows = a.rows, node = a.node or -1 })
                end
            end
        end
    end
    for h in pairs(mine) do
        if not seen[h] then
            if world.attached(h) then world.detach(h) end
            mine[h] = nil
        end
    end
end

events.on("update", function(dt)
    if not world.attach then return end  -- (an older engine)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = SCAN
    step()
end)
