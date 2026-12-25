-- Object scripts (2026-12-09): scripts a placed object carries, picked in the level editor (right-click > ADD
-- SCRIPTS) and run in play by leveleditor\scripts. Shared by both (require("core.object_scripts")).
--
-- An object's scripts are a list kept by the engine with the object (world.set_scripts / world.spawned().scripts),
-- through Play / Stop and in level.json "scripts": { { name = "land_takeoff", height = 80 }, ... }.
--
--   local os_ = require("core.object_scripts")
--   os_.LIST                  the scripts there are: { id, name, info, fits(class) -> bool, defaults }
--   os_.find(id)              one of them
--   os_.of(s)                 the scripts on world.spawned() entry s (a list, maybe empty)
--   os_.entry(s, id)          its entry for script id, or nil
--   os_.marker(s)             its script's def when s is an editor marker (RESPAWN POINT), or nil
--   os_.set(handle, list)     world.set_scripts
--   os_.add(s, id) / os_.remove(s, id) / os_.change(s, id, fields)
--   os_.wake(handle, order)   a wake up call from any mod or level script: "takeoff", "land" or "toggle" for a craft
--                             with Land / take off, "drop" for a lander with a DROP waiting for its call (the
--                             scripts mod picks it up within 0.1 s). true, or false and why
--   os_.FLYERS                class -> true: the flying ships (the editor's SHIPS lists)
--
-- The scripts: LAND / TAKE OFF (the shuttles and any flying ship: { height, path, delay, wait },
-- scripts\land_takeoff.lua), DEFEND (flight groups: { target = the placed
-- id it guards, radius }, scripts\defend.lua), DAMAGED SHIP / FIRE DAMAGE (big ships: guns and shield bubbles taken
-- off, fires on the hull; core.ship_damage, scripts\damaged.lua), ATTACK (flight
-- groups: { targets = "id,id,..." in order, after, hunt, wave }, scripts\attack.lua), HIDDEN FOR CUTSCENE (any placed
-- object: { call = "BOMBERS" }; the engine takes it away as a play starts and makes it again when a cutscene's or the
-- mission graph's SPAWN > HIDDEN (a CALL) names it, world_spawn.cpp), DROP (landers 0xA1 / 0xA2: { path, kind =
-- "atat" / "atst_slow" / "atst_fast", height, delay, wait, hang, walk (2026-12-18: the walker's WALK PATH, "" AUTO,
-- core.drop_walk) }, scripts\drop_cargo.lua). LAND / TAKE OFF and DROP
-- ride an IN > NODE > END path (core.shuttle_paths), set up with right-click > SCRIPTS (level_editor\obj_scripts.lua).
-- CRAFT SWAP (the pickup cone 0x0A: { ship = the placed id of the ship it swaps to: a PARKED ship 0x0B-0x17 (the game's
-- own swap: landing pose, swap, the old craft parked there) or any ship the player can fly (land, swap to its craft, take
-- off; core.ship_craft); 0: craft = a crafts.list id; wingmen = "keep" / "match", full = full health; once = one use;
-- old maps: `parked` }, scripts\craft_swap.lua). HARD POINT (any object: { parent = the placed id it rides, offset = {x, y, z}, rows = { 9 numbers } as
-- world.attached gives them }, right-click > ATTACH HARD POINT, scripts\hardpoints.lua)
--
-- Any script's entry may carry parts_gone = { part numbers } (world.parts order): the engine takes those parts off the
-- object as it is made, and at once when world.set_scripts changes them (world.set_scripts then says "remade" when
-- parts came back: the object was made again, a new handle, the same placed id)

local M = {}
local dmg = require("core.ship_damage")

-- the flying ships (the classes the level editor lists as SHIPS, catalog.json type SHIP)
M.FLYERS = {}
for _, c in ipairs({ 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x77, 0x78, 0x79, 0x7A, 0x7B,  -- rebels
                     0x23, 0x24, 0x25, 0x26, 0x27, 0x7C, 0x75, 0xA1, 0xA2,                         -- imperial
                     0x74, 0xA0 }) do                                                             -- other
    M.FLYERS[c] = true
end
M.SEARCHLIGHT = 0x5D  -- the Academy searchlight (OBJacademySearchLight): TRACK PLAYER

M.LIST = {
    -- (2026-12-16: path based, no landing zones: right-click > SCRIPTS > SET LAND / TAKE OFF POINT makes its
    --  IN > NODE > END path, core.shuttle_paths; scripts\land_takeoff.lua)
    { id = "land_takeoff", name = lang.get("CORE_OBJECT_SCRIPTS_LAND_TAKEOFF"),
      info = lang.get("CORE_OBJECT_SCRIPTS_LAND_TAKEOFF_TIP"),
      fits = function(cls) return M.FLYERS[cls] == true end,
      defaults = { height = 80, path = "", delay = 0, wait = false } },
    -- (2026-12-10: "on flight groups, defend. Circle and stay within x distance of selected target")
    { id = "defend", name = lang.get("CORE_OBJECT_SCRIPTS_DEFEND"),
      info = lang.get("CORE_OBJECT_SCRIPTS_DEFEND_TIP"),
      fits = function(cls) return cls == 0x87 end,
      defaults = { radius = 600, target = 0 } },
    -- (2026-12-10: "a half-alive Star Destroyer with most of its guns missing"; fire damage on other big ships)
    { id = "damaged", name = lang.get("CORE_OBJECT_SCRIPTS_DAMAGED"),
      info = lang.get("CORE_OBJECT_SCRIPTS_DAMAGED_TIP"),
      fits = function(cls) return dmg.FITS[cls] == true end,
      defaults = dmg.DEFAULTS },
    -- (2026-12-10: Ison Corridor's first TIE wave "as close to how the real game does it", l02 part 1's scripts)
    { id = "attack", name = lang.get("CORE_OBJECT_SCRIPTS_ATTACK"),
      info = lang.get("CORE_OBJECT_SCRIPTS_ATTACK_TIP"),
      fits = function(cls) return cls == 0x87 end,
      defaults = { targets = "", after = 45, hunt = true, wave = 1 } },
    -- (2026-12-10: "I spawn in the objects (flock group -> tie bombers), add a name to it, a button 'hidden for
    --  cutscene'; in the graph spawn -> flock group and then the group is activated")
    { id = "hidden", name = lang.get("CORE_OBJECT_SCRIPTS_HIDDEN"),
      info = lang.get("CORE_OBJECT_SCRIPTS_HIDDEN_TIP"),
      fits = function() return true end,
      defaults = { call = "" } },
    -- (2026-12-12: a challenge map's objectives, what the player defends; leveleditor\scripts\challenge.lua)
    { id = "objective", name = lang.get("CORE_OBJECT_SCRIPTS_OBJECTIVE"),
      info = lang.get("CORE_OBJECT_SCRIPTS_OBJECTIVE_TIP"),
      fits = function() return true end,
      defaults = {} },
    -- (2026-12-16, reworked in thread "Overhaul the lander path drop": one per lander kind, set from the right-click
    --  menu SCRIPTS: the lander 0xA1 DROP AT-AT, the AT-ST lander 0xA2 DROP AT-ST SLOW (the original game's) /
    --  DROP AT-ST FAST (Rebel Strike's fly-by); each makes its IN > NODE > END path; scripts\drop_cargo.lua)
    { id = "drop_cargo", name = lang.get("CORE_OBJECT_SCRIPTS_DROP_CARGO"),
      info = lang.get("CORE_OBJECT_SCRIPTS_DROP_CARGO_TIP"),
      fits = function(cls) return cls == 0xA1 or cls == 0xA2 end,
      defaults = { path = "", kind = "", height = 80, delay = 0, wait = false, hang = 50, walk = "" } },
    -- (2026-12-16: guns on a walking AT-AT; world.attach) set with right-click > ATTACH HARD POINT, not ADD SCRIPTS
    { id = "hardpoint", name = lang.get("CORE_OBJECT_SCRIPTS_HARDPOINT"),
      info = lang.get("CORE_OBJECT_SCRIPTS_HARDPOINT_TIP"),
      fits = function() return false end,
      defaults = { parent = 0 } },
    -- (2026-12-16, Ship Lights: the Academy searchlight points at the player's craft within a distance;
    --  scripts\track_player.lua, engine light.set_game_aim)
    { id = "track_player", name = lang.get("CORE_OBJECT_SCRIPTS_TRACK_PLAYER"),
      info = lang.get("CORE_OBJECT_SCRIPTS_TRACK_PLAYER_TIP"),
      fits = function(cls) return cls == M.SEARCHLIGHT end,
      defaults = { range = 800, speed = 60 } },
    -- (2026-12-17, thread "Add placeable Maw-style shields": "right click -> action scripts -> set as shield ... flat
    --  plane, or dome ... optional linker"; panel level_editor\shield.lua, play scripts\shield.lua, engine world.add_shield)
    { id = "shield", name = lang.get("CORE_OBJECT_SCRIPTS_SHIELD"),
      info = lang.get("CORE_OBJECT_SCRIPTS_SHIELD_TIP"),
      fits = function() return false end,  -- (SCRIPTS offers it as SET AS SHIELD, not as a plain ADD)
      defaults = { shape = "dome", radius = 300, height = 200, width = 400, wall_height = 200, turn = 0, lift = 0,
                   color = "#5ab4ff", opacity = 35, glow = 60, shimmer = 100, solid = true, link = 0,
                   style = "hex", cycle = true, smooth = true } },
    -- (2026-12-16, Ship Lights: an object's own lights / fires, off in custom levels until switched on; set from
    --  right-click > EXTRAS only, scripts\extras.lua)
    { id = "extras", name = lang.get("CORE_OBJECT_SCRIPTS_EXTRAS"),
      info = lang.get("CORE_OBJECT_SCRIPTS_EXTRAS_TIP"),
      fits = function() return false end,
      defaults = { lights = false, fx = false } },
    -- (2026-12-22, Hoth replica G2: the original missions' ship-swap points, Hoth's X-wings at Echo Base; a pickup
    --  cone the player flies through changes their craft (player.swap_craft); scripts\craft_swap.lua)
    { id = "craft_swap", name = lang.get("CORE_OBJECT_SCRIPTS_CRAFT_SWAP"),
      info = lang.get("CORE_OBJECT_SCRIPTS_CRAFT_SWAP_TIP"),
      fits = function(cls) return cls == 0x0A end,
      defaults = { craft = "xwing", wingmen = "match", full = true, once = true, ship = 0 } },
    -- (2026-12-23: POWER-UP, the purple pickup cone of a challenge map: shows between waves by chance (percent) and gives
    --  one of scripts\power_ups.lua for the next wave; scripts\challenge.lua)
    { id = "power_up", name = lang.get("CORE_OBJECT_SCRIPTS_POWER_UP"),
      info = lang.get("CORE_OBJECT_SCRIPTS_POWER_UP_TIP"),
      fits = function() return false end,  -- (OBJECTS > PICKUPS makes it)
      defaults = { chance = 50 } },
    -- (2026-12-23: RESPAWN POINT, placed from OBJECTS: an editor marker, a see-through sphere and an arrow, not there in
    --  play (world_spawn.h markerOf); the player comes back at the nearest one of the running sequence;
    --  scripts\respawn_points.lua)
    { id = "respawn_point", name = lang.get("CORE_OBJECT_SCRIPTS_RESPAWN_POINT"),
      info = lang.get("CORE_OBJECT_SCRIPTS_RESPAWN_POINT_TIP"),
      fits = function() return false end,  -- (OBJECTS > RESPAWN POINT makes it)
      defaults = { marker = "respawn_point" } },
    -- (2026-12-24: a WHEN card on a unit, core.unit_when: it appears or sets off later; dropped on it from the card tray)
    { id = "when", name = lang.get("CORE_OBJECT_SCRIPTS_WHEN"),
      info = lang.get("CORE_OBJECT_SCRIPTS_WHEN_TIP"),
      fits = function() return false end,
      defaults = { does = "appear", card = "", passive = true } },
    -- (2026-12-18: parts the editor's DELETE took off a placed object, a Star Destroyer's guns etc.: kept by the
    --  engine (world_spawn.cpp kPartsDeleted) so they stay gone after Play / Stop and in the saved map)
    { id = "parts_deleted", name = lang.get("CORE_OBJECT_SCRIPTS_PARTS_DELETED"),
      info = lang.get("CORE_OBJECT_SCRIPTS_PARTS_DELETED_TIP"),
      fits = function() return false end,  -- (set by DELETE on one of its parts only)
      defaults = { parts_gone = {} } },
}

-- HIDDEN FOR CUTSCENE's NAME: letters, digits and _, upper case ("" when nothing is left)
function M.callName(text)
    return (string.upper(tostring(text or "")):gsub("[^%w_]", "_"):gsub("^_+", ""):gsub("_+$", ""):sub(1, 24))
end

function M.find(id)
    for _, d in ipairs(M.LIST) do
        if d.id == id then return d end
    end
end

function M.of(s)
    return (s and type(s.scripts) == "table") and s.scripts or {}
end

function M.entry(s, id)
    for _, e in ipairs(M.of(s)) do
        if e.name == id then return e end
    end
end

function M.marker(s)
    for _, e in ipairs(M.of(s)) do
        if e.marker then return M.find(e.name) end
    end
end

function M.set(handle, list)
    if not world.set_scripts then return false, "needs a rebuild" end
    return world.set_scripts(handle, (list and #list > 0) and list or nil)
end

function M.add(s, id)
    local d = M.find(id)
    if not d then return false, "no script " .. tostring(id) end
    if M.entry(s, id) then return true end
    local list = {}
    for _, e in ipairs(M.of(s)) do list[#list + 1] = e end
    local e = { name = id }
    for k, v in pairs(d.defaults or {}) do e[k] = v end
    list[#list + 1] = e
    return M.set(s.handle, list)
end

function M.remove(s, id)
    local list = {}
    for _, e in ipairs(M.of(s)) do
        if e.name ~= id then list[#list + 1] = e end
    end
    return M.set(s.handle, list)
end

function M.change(s, id, fields)
    local list, found = {}, false
    for _, e in ipairs(M.of(s)) do
        local c = {}
        for k, v in pairs(e) do c[k] = v end
        if e.name == id then
            found = true
            for k, v in pairs(fields) do c[k] = v end
        end
        list[#list + 1] = c
    end
    if not found then return false, "it has no " .. tostring(id) .. " script" end
    return M.set(s.handle, list)
end

local ORDERS = { takeoff = true, land = true, toggle = true, drop = true }
function M.wake(handle, order)
    order = order or "toggle"
    if not ORDERS[order] then return false, "order is takeoff, land, toggle or drop" end
    for _, s in ipairs(world.spawned()) do
        if s.handle == handle then
            -- (DROP CARGO with WAIT FOR CALL: it sets off from START, scripts\drop_cargo.lua)
            if order == "drop" then
                if not M.entry(s, "drop_cargo") then return false, "it has no Drop script" end
                return M.change(s, "drop_cargo", { go = true })
            end
            if not M.entry(s, "land_takeoff") then return false, "it has no Land / take off script" end
            return M.change(s, "land_takeoff", { order = order })
        end
    end
    return false, "not a placed object"
end

return M
