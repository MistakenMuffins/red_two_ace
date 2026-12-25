-- RESPAWN POINTS (2026-12-23): the level editor's OBJECTS > RESPAWN POINT. The player shot down comes back at the point
-- closest to where they died, flying level the way its arrow points. Only the running sequence's points count (a point moved
-- in a sequence is where it was put there); a sequence with none: its player start, else the level's, as before.
-- The points are placed objects with the object script "respawn_point" (core.object_scripts), editor markers that are
-- not in the world while the level plays: world.get_placed finds them.

local Seq = require("core.sequences")
local objectives = require("objectives")

local before = nil  -- the respawn point from before the first of ours this play (nil: ours not used yet)

local function points(n)
    local d, spots, list = Seq.load(), Seq.loadSpots(n), {}
    for _, p in ipairs(world.get_placed("respawn_point")) do
        local id = math.tointeger(p.id) or 0
        if Seq.isIn(d, id, n) then
            local spot = spots[id]
            if spot then  -- (its place in this sequence)
                p = { id = id, x = spot.x, y = spot.y, z = spot.z, yaw = math.deg(math.atan(spot.rows[7], spot.rows[9])) }
            end
            list[#list + 1] = p
        end
    end
    return list
end

local function nearest(list, at)
    local best, bestD = nil, math.huge
    for _, p in ipairs(list) do
        local d = (p.x - at.x) ^ 2 + (p.y - at.y) ^ 2 + (p.z - at.z) ^ 2
        if d < bestD then best, bestD = p, d end
    end
    return best, math.sqrt(bestD)
end

events.on("player_died", function()
    if not (level.current() and level.playing() and world.get_placed) then return end
    local at = player.position()
    if not at then return end
    local n = objectives.sequence()
    local p, dist = nearest(points(n), at)
    if p then
        before = before or player.get_respawn()
        player.set_respawn { x = p.x, y = p.y, z = p.z, yaw = p.yaw, pitch = 0 }  -- (always level)
        log(string.format("respawn points: sequence %d: back at #%d, %.0f away", n, math.tointeger(p.id) or 0, dist))
    elseif before then  -- (an earlier sequence had points, this one has none)
        local s = Seq.loadStart(n) or before
        player.set_respawn { x = s.x, y = s.y, z = s.z, yaw = s.yaw, pitch = s.pitch or 0 }
    end
end)

events.on("update", function()
    if before and not (level.current() and level.playing()) then before = nil end
end)
