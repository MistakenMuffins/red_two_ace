-- The craft a placed ship is (2026-12-22, CRAFT SWAP's PICK SHIP): its crafts.list id (player.swap_craft takes it),
-- from its class: the AI fighters, the squadron's, the PARKED ships (CraftSelectClassToCraft 7FD8F850's table) and a
-- flight group's members (world.flock's craft). A custom-model ship is its host's class. nil: not a flyable craft.
local M = {}

M.OF_CLASS = {
    [0x23] = "tie", [0x24] = "tie", [0x25] = "tie_interceptor", [0x26] = "tie_bomber", [0x27] = "vader",
    [0x6C] = "awing", [0x6D] = "bwing", [0x6E] = "xwing", [0x6F] = "ywing", [0x70] = "speeder", [0x71] = "falcon",
    [0x72] = "falcon", [0x73] = "t16", [0x74] = "cloudcar", [0x75] = "shuttle",
    [0x77] = "xwing", [0x78] = "awing", [0x79] = "bwing", [0x7A] = "ywing", [0x7B] = "speeder", [0x7C] = "tie",
    -- PARKED (0x0B-0x17)
    [0x0B] = "cloudcar", [0x0C] = "awing", [0x0D] = "xwing", [0x0E] = "speeder", [0x0F] = "ywing", [0x10] = "tie",
    [0x11] = "shuttle", [0x12] = "bwing", [0x13] = "falcon", [0x14] = "nsf", [0x15] = "slave1", [0x16] = "vader",
    [0x17] = "rudi",
}
local FLOCK = 0x87

-- a CRAFT SWAP entry's ship: its placed id, 0 none (`parked`: maps saved before 2026-12-22)
function M.id_of(e)
    local id = math.tointeger(tonumber(e.ship) or 0) or 0
    if id <= 0 then id = math.tointeger(tonumber(e.parked) or 0) or 0 end
    return id
end

function M.is_parked(class) return class ~= nil and class >= 0x0B and class <= 0x17 end

-- s: a world.spawned entry (class, handle); a flight group: its members' craft
function M.of(s)
    if not s then return nil end
    if s.class == FLOCK and world.flock then
        local f = world.flock(math.tointeger(s.handle), { quiet = true })
        return f and M.OF_CLASS[math.tointeger(f.craft or 0) or 0] or nil
    end
    return M.OF_CLASS[s.class]
end

return M
