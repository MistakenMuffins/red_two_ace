-- CRAFT SWAP (2026-12-22, Hoth replica G2): an object script for the pickup cone (class 0x0A). The original missions'
-- ship-swap points (Hoth: the X-wings at Echo Base after the AT-ATs) as an editor object: the player flying through the
-- cone changes craft, the wingmen with them if the entry says so. The cone shows blue in play (the game's swap-point
-- colour).
--
-- Set up in the level editor: place a PICKUP (OBJECTS > PICKUPS AND TRIGGERS), right-click > SCRIPTS > CRAFT SWAP.
-- Its entry: { ship = the placed id of the ship it swaps to (PICK SHIP: any placed ship; maps saved before 2026-12-22
-- call it `parked`), craft = a crafts.list id (no ship), wingmen = "match" | "keep", full = true (full health) / false
-- (the old craft's share), once = true (gone after one swap) / false }.
-- - A PARKED ship (0x0B-0x17): the game's own swap (world.pickup craft): the landing pose at the cone, the player
--   switched into the parked ship where it stands, the old craft left parked there.
-- - Any other ship (an AI X-wing, a flight group, a custom-model ship): the craft it is (core.ship_craft). The player
--   lands at the cone (player.land), changes to that craft there (player.swap_craft) and takes off (player.take_off).
--   The ship itself stays as it is: it only says which craft.
-- - No ship: `craft`, the same landing, swap and take-off.
-- once = false: flying through again swaps back to the craft flown before. To have it appear later (Hoth's cone
-- switches on with the cutscene after the AT-ATs), add HIDDEN FOR CUTSCENE and call it from a cutscene or the mission
-- graph: it is made again then and picked up here.

local os_ = require("core.object_scripts")
local shipCraft = require("core.ship_craft")

local SCAN = 0.5  -- seconds between looks for cones (new ones: a HIDDEN one called in)
local LANDED, FLYING = 5, 0  -- player.get_state()
local wait = 0
local cones = {}  -- handle -> { link = the parked ship's handle it is linked to (0: none), back = the craft to swap back to }
local job     -- the swap under way: { id, to, wingmen, full, step = "land" | "swap" | "off", t }

local function logf(fmt, ...) log("craft swap: " .. string.format(fmt, ...)) end

local function inPlay() return level.current() ~= nil and level.playing() end

local function byId(id)
    for _, s in ipairs(world.spawned()) do
        if s.id == id then return s end
    end
end

local function find(h)
    for _, s in ipairs(world.spawned()) do
        if s.handle == h then return s, os_.entry(s, "craft_swap") end
    end
end

local function shipOf(e)
    local id = shipCraft.id_of(e)
    return id > 0 and byId(id) or nil, id
end

-- the landed swap, step by step: down at the cone, the craft changed (it stays landed), then up again
local function step(dt)
    if not job then return end
    job.t = job.t + dt
    local st = player.get_state()
    if job.step == "land" then
        if st == LANDED then
            local ok, why = true, nil
            if player.craft() ~= job.to then
                ok, why = player.swap_craft(job.to, { keep_health = not job.full, wingmen = job.wingmen })
            elseif job.wingmen == "match" then
                player.swap_wingmen(job.to)
            end
            logf("cone #%d: landed, %s -> %s: %s", job.id, tostring(player.craft()), job.to, ok and "swapping" or tostring(why))
            job.step, job.t = ok and "swap" or "off", 0
        elseif st ~= 3 and job.t > 1 then  -- (never started: died, a cutscene)
            logf("cone #%d: the landing didn't start (state %s)", job.id, tostring(st))
            job = nil
        end
    elseif job.step == "swap" then
        if not player.swapping() or job.t > 10 then job.step = "off" end
    elseif job.step == "off" then
        local ok, why = player.take_off()
        if not ok and st == LANDED then logf("cone #%d: take-off: %s", job.id, tostring(why)) end
        job = nil
    end
end

events.on("update", function(dt)
    if not inPlay() then
        if next(cones) then cones = {} end
        job = nil
        return
    end
    step(dt or 0)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = SCAN
    for _, s in ipairs(world.spawned()) do
        local e = s.class == 0x0A and os_.entry(s, "craft_swap")
        if e then
            -- (its ship by placed id: a ship made again, a HIDDEN one called in, has a new handle)
            local p, id = shipOf(e)
            local link = p and shipCraft.is_parked(p.class) and p.handle or 0
            local c = cones[s.handle]
            if not c or c.link ~= link then
                cones[s.handle] = { link = link, back = c and c.back }
                local ok, why = world.pickup(s.handle, { color = "blue", rearm = e.once == false, craft = link })
                if not c or not ok then
                    logf("cone #%d: %s%s", math.tointeger(s.id or 0) or 0,
                        link ~= 0 and ("swaps with the parked ship #" .. id) or ("swaps to " .. tostring(p and shipCraft.of(p) or e.craft)),
                        ok and "" or (": " .. tostring(why)))
                end
            end
        end
    end
end)

events.on("pickup", function(h)
    if not inPlay() then return end
    local s, e = find(h)
    if not e then return end
    local id = math.tointeger(s.id or 0) or 0
    local c = cones[h] or {}
    if (c.link or 0) ~= 0 then  -- (linked: the game's swap has begun)
        return logf("cone #%d: landing, swapping with the parked ship", id)
    end
    if job then return logf("cone #%d: a swap is under way", id) end
    local p = shipOf(e)
    local to = p and shipCraft.of(p) or tostring(e.craft or "xwing")
    local now = player.craft()
    -- (a reusable cone flown through in the craft it gives: back to the one flown before)
    if now == to and e.once == false and c.back then to = c.back end
    if now == to then
        if e.wingmen ~= "keep" then player.swap_wingmen(to) end
        return logf("cone #%d: already in %s", id, to)
    end
    if player.get_state() ~= FLYING then return logf("cone #%d: not flying (state %s)", id, tostring(player.get_state())) end
    local at = world.info(h)  -- (down on the ground under the cone's middle)
    local ok, why = player.land(at and { x = at.x, z = at.z } or nil)
    if not ok then return logf("cone #%d: can't land: %s", id, tostring(why)) end
    c.back = now
    cones[h] = c
    job = { id = id, to = to, wingmen = e.wingmen == "keep" and "keep" or "match", full = e.full ~= false, step = "land", t = 0 }
    logf("cone #%d: landing, %s -> %s", id, tostring(now), to)
end)
