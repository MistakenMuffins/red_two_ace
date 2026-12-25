-- SHIELD (2026-12-17, thread "Add placeable Maw-style shields"): an object script that puts a see-through energy
-- shield on a placed object (a dome over it, or a flat wall standing on its spot), with an optional LINK: another placed
-- object that keeps it up. Set in the level editor: right-click the object > ACTION SCRIPTS > SET AS SHIELD (its panel:
-- level_editor\shield.lua). Kept with the object (level.json "scripts": { name = "shield", shape = "dome" / "plane",
-- radius, height, width, wall_height, turn, lift, color = "#rrggbb", opacity, glow, shimmer (percent), solid,
-- link = placed id or 0, style = "hex" / "rs1", cycle, smooth }).
--
-- Drawn and solid in level edit too (the engine: world.add_shield, shield_fx.cpp). In play (a test flight, REAL PLAY,
-- PLAY SCENE, a custom mission) it goes down, flickering out over DOWN_TIME seconds, when its link is destroyed, or
-- when its own object is destroyed. STOP puts everything back (the objects are made again). Edit the numbers below and
-- press Ctrl+R.

local STEP = 0.1         -- seconds between looks
local DOWN_TIME = 1.2    -- seconds the shield flickers out over when it goes down

local os_ = require("core.object_scripts")

local up = {}            -- object handle -> { id = engine shield id, key = settings last sent, down = true once gone down }
local wait = 0
local wasPlaying = false

local function playing()
    if not level.current() then return false end
    return level.playing() or (editor and editor.is_scene_playing ~= nil and editor.is_scene_playing()) or false
end

local function alive(h)
    local i = world.info(h)
    return i ~= nil and (i.health == nil or i.health > 0)
end

local function num(v, d) return tonumber(v) or d end

-- the engine's fields from the script's entry
local function fieldsOf(e, handle)
    local d = os_.find("shield").defaults
    local function get(k) local v = e[k] if v == nil then v = d[k] end return v end
    return {
        on = handle,
        shape = get("shape") == "plane" and "plane" or "dome",
        radius = num(get("radius"), 300), height = num(get("height"), 200),
        width = num(get("width"), 400), wall_height = num(get("wall_height"), 200), turn = num(get("turn"), 0),
        lift = num(get("lift"), 0),
        color = tostring(get("color") or "#5ab4ff"),
        opacity = num(get("opacity"), 35) / 100, glow = num(get("glow"), 60) / 100, shimmer = num(get("shimmer"), 100) / 100,
        solid = get("solid") ~= false,
        style = get("style") == "rs1" and "rs1" or "hex",  -- (RS1: Rogue Squadron 1's own faceted flashing dome)
        cycle = get("cycle") ~= false,
        smooth = get("smooth") ~= false,
    }
end
local function keyOf(f)
    return table.concat({ f.shape, f.radius, f.height, f.width, f.wall_height, f.turn, f.lift, f.color, f.opacity, f.glow,
                          f.shimmer, tostring(f.solid), f.style, tostring(f.cycle), tostring(f.smooth) }, "/")
end

local function byId(list, id)
    for _, s in ipairs(list) do
        if s.id == id then return s end
    end
end

local function goDown(st, why)
    if st.id then world.remove_shield(st.id, DOWN_TIME) end
    st.id, st.down = nil, true
    log("shield: down (" .. why .. ")")
end

events.on("update", function(dt)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if not world.add_shield then return end
    local play = playing()
    if play ~= wasPlaying then  -- (into play or back to editing: every shield up again)
        wasPlaying = play
        for _, st in pairs(up) do st.down = nil end
    end
    local seen = {}
    if level.current() then
        local list = world.spawned()
        for _, s in ipairs(list) do
            local e = os_.entry(s, "shield")
            if e then
                seen[s.handle] = true
                local st = up[s.handle]
                if not st then
                    st = {}
                    up[s.handle] = st
                end
                if st.id and not world.get_shield(st.id) then st.id = nil end  -- (faded by the engine: its object went)
                if not st.down then
                    -- in play: down when its own object or its link is destroyed
                    local why = nil
                    if play then
                        if not alive(s.handle) then why = "its object was destroyed" end
                        local link = math.tointeger(num(e.link, 0)) or 0
                        if not why and link > 0 then
                            local t = byId(list, link)
                            if not t or not alive(t.handle) then why = string.format("its link #%d was destroyed", link) end
                        end
                    end
                    if why then
                        goDown(st, why)
                    else
                        local f = fieldsOf(e, s.handle)
                        local key = keyOf(f)
                        if not st.id then
                            local id, err = world.add_shield(f)
                            if id then st.id, st.key = id, key
                            elseif not st.warned then st.warned = true log("shield: " .. tostring(err)) end
                        elseif st.key ~= key then
                            world.set_shield(st.id, f)
                            st.key = key
                        end
                    end
                end
            end
        end
    end
    for h, st in pairs(up) do
        if not seen[h] then
            if st.id then world.remove_shield(st.id) end
            up[h] = nil
        end
    end
end)
-- shots hitting an RS1-style shield flash it where they hit (RS1's Shield.c hit wave: red -> white, green from
-- Imperial shots). A solid shield is hit as the ground, so a bolt ending ("hit") on its shell is a shot on it.
local HIT_SLACK = 30     -- units off the shell a hit still counts
local rows, rowsAge = {}, 99
local function shieldAt(x, y, z)
    for _, r in ipairs(rows) do
        if r.style == "rs1" and not r.fading and not r.hidden then
            local bx, by, bz = r.x, r.y + (r.lift or 0), r.z
            local dx, dy, dz = x - bx, y - by, z - bz
            if r.shape == "dome" then
                if dy > -HIT_SLACK then
                    local k = math.sqrt((dx / r.radius) ^ 2 + (dy / r.height) ^ 2 + (dz / r.radius) ^ 2)
                    if math.abs(k - 1) <= HIT_SLACK / math.min(r.radius, r.height) + 0.03 then return r end
                end
            elseif dy > -HIT_SLACK and dy < r.wall_height + HIT_SLACK
                and dx * dx + dz * dz <= (r.width * 0.5 + HIT_SLACK) ^ 2 then
                return r
            end
        end
    end
end
events.on("update", function(dt)
    rowsAge = rowsAge + (dt or 0)
    if rowsAge >= 0.1 and world.shields then rows, rowsAge = world.shields(), 0 end
end)
events.on("bolt_end", function(e)
    if e.how ~= "hit" or not world.shield_hit or #rows == 0 then return end
    local r = shieldAt(e.x, e.y, e.z)
    if not r then return end
    local i = not e.player and e.owner and world.info(e.owner)
    world.shield_hit(r.id, e.x, e.y, e.z, (i and i.team == 2) and "green" or "red")
end)

events.on("level_end", function()
    for _, st in pairs(up) do
        if st.id then world.remove_shield(st.id) end
    end
    up = {}
    rows = {}
end)

return {}
