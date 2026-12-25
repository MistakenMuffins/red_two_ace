-- Sequences of a custom mission (2026-12-19, dark UI plan step 6): a level in parts, like the real missions' l01_01,
-- l01_02 ... Each sequence has its own objectives (core.objectives "seq"), its own placed objects and an optional
-- cutscene at its start and its end. What the level editor's sequence switcher (level_editor\sequences.lua) and the
-- runner (leveleditor\scripts\objectives.lua) share. require("core.sequences").
--
-- Kept in level.json "editor_data" "sequences" (level.set_editor_data, SAVE keeps it, 4096 bytes), one line each,
-- fields "key=value" joined by ";" (values escaped as in core.objectives):
--   seq=1;name=CLEAR THE Y-WINGS;start=0;finish=2    a sequence: its name, the cutscenes played when it starts
--                                                     (start; sequence 1 uses the level's own start cutscenes) and
--                                                     when its primaries are done (finish); 0 = none; any=1: one of
--                                                     its primaries done is enough
--   obj=12;in=1,2;keep=1                              a placed object (its placed id): the sequences it is in (no line =
--                                                     every sequence); keep = 1: it keeps its state from one of them to
--                                                     the next (a damaged Star Destroyer stays damaged), else it is made
--                                                     again as placed when the next one starts
-- A level with no "sequences" is one sequence: nothing changes for it.
--   "seq_view": the sequence the editor shows (every editor play starts there)
-- The mission graph's timelines belong to sequences too, kept in cutscenes\mission.json (cutscene.set_sequence):
-- MISSION START's events go off in sequence 1 only, sequence n has a SEQ n START timeline of its own
-- (2026-12-21, John: "what zones I put in, only work for the seq I placed. Going into seq 2 only shows seq 2 zones")
--   "seq_zones": trigger zones per sequence, "zone=<name>;in=1,2" a line; a zone with no line is in every sequence.
--               The editor shows only the shown sequence's zones (zone_filter.lua), the runner fires only the running
--               one's (scripts\triggers.lua). A zone made while sequence n shows is in n only.
--   "seq_paths": the level's spline paths per sequence, "path=<name>;in=1,2" a line, as the zones: the editor
--               shows and lists only the shown sequence's, and in play an object rides its path only while a sequence
--               the path is in runs (scripts\objectives.lua); in the others it waits on its spot
--   "seq_start_<n>": where the player starts sequence n (2 and up), "x,y,z,yaw" (PLAYER START pressed while it shows);
--               none: the player flies on from where they were. Sequence 1 starts at the level's own player start
--   "seq_run": the sequence an editor test runs now (the runner sets it, gone when the test ends)
--   "seq_spots_<n>" (more: "seq_spots_<n>_2" .. _4): where objects with a spot of their own stand in sequence n (one
--               in 2 or more sequences that was moved while one of them showed, or carried: right-click > SEQUENCES >
--               CARRY TO SEQUENCE n: the same object in both, KEEPS ITS STATE),
--               "id=x,y,z,r1..r9" a line (r: its nine rows, world.spawned's rows). The editor puts them there when the
--               sequence shows (camera.set_transform) and keeps what is moved there; the runner moves the survivors
--               there when the sequence starts (a dead one stays dead: it is kept, not made again)

local M = {}

M.KEY, M.VIEW_KEY = "sequences", "seq_view"
M.MAX = 9

local function esc(v)
    return (tostring(v == nil and "" or v):gsub("[%%;=\r\n]", function(c) return string.format("%%%02X", c:byte()) end))
end
local function unesc(v)
    return (tostring(v or ""):gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end))
end
local function fields(line)
    local t = {}
    for k, v in tostring(line or ""):gmatch("([%w_]+)=([^;]*)") do t[k] = unesc(v) end
    return t
end
local function int(v, lo, hi, d)
    v = math.tointeger(tonumber(v) or d) or d
    return math.max(lo, math.min(hi, v))
end

-- the data: { seqs = { {name, start, finish}, ... } (at least one), objs = { [id] = { in = {[n] = true}, keep } } }
function M.decode(text)
    local d = { seqs = {}, objs = {} }
    local byNum = {}
    for line in tostring(text or ""):gmatch("[^\n]+") do
        local t = fields(line)
        if t.seq then
            local n = int(t.seq, 1, M.MAX, 1)
            byNum[n] = { name = tostring(t.name or ""):sub(1, 30), start = int(t.start, 0, 99, 0), finish = int(t.finish, 0, 99, 0), any = t.any == "1" }
        elseif t.obj then
            local id = int(t.obj, 0, 999999, 0)
            if id > 0 then
                local set = {}
                for n in tostring(t["in"] or ""):gmatch("%d+") do set[int(n, 1, M.MAX, 1)] = true end
                d.objs[id] = { ["in"] = set, keep = t.keep == "1" }
            end
        end
    end
    local last = 0
    for n in pairs(byNum) do last = math.max(last, n) end
    for n = 1, math.max(1, last) do d.seqs[n] = byNum[n] or { name = "", start = 0, finish = 0 } end
    return d
end

-- is one of sequence n's primaries done enough to win it?
function M.isAny(d, n) return d ~= nil and d.seqs[n] ~= nil and d.seqs[n].any == true end
-- saves that for sequence n: true, or false and why
function M.setAny(n, on)
    local d = M.load()
    if not d.seqs[n] then return false, "no such sequence" end
    d.seqs[n].any = on == true
    return M.save(d)
end

function M.encode(d)
    local lines = {}
    if #d.seqs > 1 then
        for n, s in ipairs(d.seqs) do
            local t = { "seq=" .. n }
            if s.name ~= "" then t[#t + 1] = "name=" .. esc(s.name) end
            if (s.start or 0) > 0 then t[#t + 1] = "start=" .. s.start end
            if (s.finish or 0) > 0 then t[#t + 1] = "finish=" .. s.finish end
            if s.any then t[#t + 1] = "any=1" end
            lines[#lines + 1] = table.concat(t, ";")
        end
    else
        local s = d.seqs[1]
        if s and ((s.finish or 0) > 0 or s.name ~= "" or s.any) then
            lines[#lines + 1] = "seq=1" .. (s.name ~= "" and (";name=" .. esc(s.name)) or "") .. ((s.finish or 0) > 0 and (";finish=" .. s.finish) or "") .. (s.any and ";any=1" or "")
        end
    end
    local ids = {}
    for id in pairs(d.objs) do ids[#ids + 1] = id end
    table.sort(ids)
    for _, id in ipairs(ids) do
        local o, ns = d.objs[id], {}
        for n = 1, #d.seqs do if o["in"][n] then ns[#ns + 1] = n end end
        -- (in every sequence and not kept: no line needed)
        if #ns < #d.seqs or o.keep then
            lines[#lines + 1] = "obj=" .. id .. ";in=" .. table.concat(ns, ",") .. (o.keep and ";keep=1" or "")
        end
    end
    return table.concat(lines, "\n")
end

local function get(key) return level and level.get_editor_data and level.get_editor_data(key) or nil end

function M.load() return M.decode(get(M.KEY)) end
function M.save(d)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local text = M.encode(d)
    if #text > 4096 then return false, lang.get("CORE_SEQUENCES_TOO_MANY") end
    return level.set_editor_data(M.KEY, text ~= "" and text or nil)
end
function M.count(d) return #(d or M.load()).seqs end
function M.name(d, n)
    local s = d.seqs[n]
    return (s and s.name ~= "" and s.name) or lang.get("CORE_SEQUENCES_DEFAULT_NAME", n)
end

-- is placed object id in sequence n? (no line: in all of them)
function M.isIn(d, id, n)
    local o = d.objs[id]
    if not o then return true end
    return o["in"][n] == true
end
function M.keeps(d, id)
    local o = d.objs[id]
    return o ~= nil and o.keep == true
end

-- every placed object's id the level has: the ones in the world (the level editor's), the ones put away and (still
-- being made at a level's start) the ones d names
function M.allIds(d)
    local ids, seen = {}, {}
    for id in pairs(d and d.objs or {}) do
        seen[id] = true
        ids[#ids + 1] = id
    end
    for _, s in ipairs(world.spawned and world.spawned() or {}) do
        if s.mod == "level_editor" and s.id and s.id > 0 and not seen[s.id] then
            seen[s.id] = true
            ids[#ids + 1] = math.tointeger(s.id)
        end
    end
    for _, id in ipairs(world.stashed and world.stashed() or {}) do
        id = math.tointeger(id)
        if id and not seen[id] then
            seen[id] = true
            ids[#ids + 1] = id
        end
    end
    return ids, seen
end

-- the world from sequence `from` (nil: whatever it shows) to `to`: the objects not in `to` put away, the ones in it
-- brought back; with reset (a played level going on to the next sequence) the ones in both are made again as placed,
-- unless they keep their state. Returns how many went away, came back, were reset
M.held = {}  -- placed ids a WHEN card still holds away in this play (scripts\unit_when.lua): not brought in
function M.show(d, from, to, reset)
    if not (world.stash and world.unstash) then return 0, 0, 0 end
    local away = {}
    for _, id in ipairs(world.stashed()) do away[math.tointeger(id)] = true end
    local ids = M.allIds(d)
    local gone, back, again = 0, 0, 0
    for _, id in ipairs(ids) do
        local want = M.isIn(d, id, to) and not M.held[id]
        if not want then
            if not away[id] and world.stash(id) then gone = gone + 1 end
        elseif away[id] then
            if world.unstash(id) then back = back + 1 end
        elseif reset and from and M.isIn(d, id, from) and not M.keeps(d, id) then
            if world.stash(id) and world.unstash(id) then again = again + 1 end
        end
    end
    return gone, back, again
end

-- ---- trigger zones and paths per sequence ---------------------------------------------------------------------
M.ZONES_KEY, M.PATHS_KEY, M.RUN_KEY = "seq_zones", "seq_paths", "seq_run"

-- { [name] = { [n] = true } } (one not named: every sequence); word: "zone" / "path", the lines' first field
local function loadSets(key, word)
    local z = {}
    for line in tostring(get(key) or ""):gmatch("[^\n]+") do
        local t = fields(line)
        if t[word] and t[word] ~= "" then
            local set = {}
            for n in tostring(t["in"] or ""):gmatch("%d+") do set[int(n, 1, M.MAX, 1)] = true end
            if next(set) then z[t[word]] = set end
        end
    end
    return z
end
local function saveSets(key, word, z)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local names, lines = {}, {}
    for name in pairs(z) do names[#names + 1] = name end
    table.sort(names)
    for _, name in ipairs(names) do
        local ns = {}
        for n = 1, M.MAX do if z[name][n] then ns[#ns + 1] = n end end
        if #ns > 0 then lines[#lines + 1] = word .. "=" .. esc(name) .. ";in=" .. table.concat(ns, ",") end
    end
    local text = table.concat(lines, "\n")
    if #text > 4096 then return false, lang.get("CORE_SEQUENCES_TOO_MANY") end
    return level.set_editor_data(key, text ~= "" and text or nil)
end
function M.loadZones() return loadSets(M.ZONES_KEY, "zone") end
function M.saveZones(z) return saveSets(M.ZONES_KEY, "zone", z) end
function M.loadPaths() return loadSets(M.PATHS_KEY, "path") end
function M.savePaths(z) return saveSets(M.PATHS_KEY, "path", z) end
-- is zone / path `name` of the loaded sets z in sequence n?
function M.zoneIn(z, name, n)
    local set = z[name]
    return set == nil or set[n] == true
end
M.pathIn = M.zoneIn

-- ---- carried objects' spots ----------------------------------------------------------------------------------
M.SPOTS_KEY = "seq_spots_"
local PAGES, PAGE_BYTES = 4, 4000
local function spotKey(n, p) return M.SPOTS_KEY .. n .. (p > 1 and ("_" .. p) or "") end
local function num(v) return (string.format("%.4f", v or 0):gsub("%.?0+$", "")) end

-- { [id] = { x, y, z, rows = {9} } }
function M.loadSpots(n)
    local t = {}
    for p = 1, PAGES do
        for line in tostring(get(spotKey(n, p)) or ""):gmatch("[^\n]+") do
            local id, rest = line:match("^(%d+)=(.+)$")
            local v = {}
            for x in tostring(rest or ""):gmatch("[^,]+") do v[#v + 1] = tonumber(x) end
            id = math.tointeger(tonumber(id or ""))
            if id and #v == 12 then
                t[id] = { x = v[1], y = v[2], z = v[3], rows = { v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12] } }
            end
        end
    end
    return t
end
function M.saveSpots(n, t)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local ids = {}
    for id in pairs(t) do ids[#ids + 1] = id end
    table.sort(ids)
    local pages, page = {}, {}
    local size = 0
    for _, id in ipairs(ids) do
        local s = t[id]
        local r = {}
        for i = 1, 9 do r[i] = num(s.rows[i]) end
        local line = string.format("%d=%s,%s,%s,%s", id, num(s.x), num(s.y), num(s.z), table.concat(r, ","))
        if size + #line + 1 > PAGE_BYTES then
            pages[#pages + 1] = table.concat(page, "\n")
            page, size = {}, 0
        end
        page[#page + 1] = line
        size = size + #line + 1
    end
    if #page > 0 then pages[#pages + 1] = table.concat(page, "\n") end
    if #pages > PAGES then return false, lang.get("CORE_SEQUENCES_TOO_MANY_SPOTS") end
    for p = 1, PAGES do
        local want = pages[p]
        if get(spotKey(n, p)) ~= want then level.set_editor_data(spotKey(n, p), want) end
    end
    return true
end

-- a world.spawned entry's pose as a spot (nil: gone)
function M.poseOf(s)
    local i = s and s.handle and world.info(s.handle)
    if not (i and s.rows and #s.rows == 9) then return nil end
    local r = {}
    for k = 1, 9 do r[k] = s.rows[k] end
    return { x = i.x, y = i.y, z = i.z, rows = r }
end
function M.samePose(a, b)
    if not (a and b) then return false end
    if math.abs(a.x - b.x) > 0.05 or math.abs(a.y - b.y) > 0.05 or math.abs(a.z - b.z) > 0.05 then return false end
    for k = 1, 9 do if math.abs((a.rows[k] or 0) - (b.rows[k] or 0)) > 0.0005 then return false end end
    return true
end

-- the placed objects of the world by id (world.spawned entries)
function M.placedById()
    local by = {}
    for _, s in ipairs(world.spawned and world.spawned() or {}) do
        if s.mod == "level_editor" and s.id and s.id > 0 then by[math.tointeger(s.id)] = s end
    end
    return by
end

local function unit(a, b, c)
    local l = math.sqrt(a * a + b * b + c * c)
    if l < 1e-6 then return nil end
    a, b, c = a / l, b / l, c / l
    return { x = a, y = b, z = c, a, b, c }
end

-- was the object moved from pose a to b? (a save rounds a pose: more than that)
function M.moved(a, b)
    if math.abs(a.x - b.x) > 0.5 or math.abs(a.y - b.y) > 0.5 or math.abs(a.z - b.z) > 0.5 then return true end
    for k = 1, 9 do if math.abs((a.rows[k] or 0) - (b.rows[k] or 0)) > 0.005 then return true end end
    return false
end

-- object id was moved from pose `was` to `now` while sequence n shows: its spot in n is `now`, and the other sequences
-- it is in keep `was` unless they have one. spots: loaded spots by sequence ([n] = M.loadSpots(n)), filled as needed.
-- Returns true when it is in more than one sequence (else it needs no spots)
function M.giveSpots(d, id, n, was, now, spots)
    local others = false
    for k = 1, #d.seqs do
        if k ~= n and M.isIn(d, id, k) then
            others = true
            spots[k] = spots[k] or M.loadSpots(k)
            spots[k][id] = spots[k][id] or was
        end
    end
    if not others then return false end
    spots[n] = spots[n] or M.loadSpots(n)
    spots[n][id] = now
    return true
end

-- a played object (a world.spawned entry) to pose p (M.poseOf); a flight group (OBJflock) takes its fighters along, each in its place in the group.
-- false: a flight group whose fighters aren't there yet
function M.putPlayed(s, p)
    local r = p.rows
    local face = { unit(r[1], r[2], r[3]), unit(r[4], r[5], r[6]), unit(r[7], r[8], r[9]) }
    local turn = face[2] and face[3] and { nose = face[3], up = face[2] }
    if s.class == 0x87 then
        local f = world.flock and world.flock(s.handle, { quiet = true })
        if not f or #(f.members or {}) == 0 then return false end
        local was = {}
        for i = 1, 3 do was[i] = unit(s.rows[3 * i - 2], s.rows[3 * i - 1], s.rows[3 * i]) end
        for _, m in ipairs(f.members) do
            local v = { m.x - f.x, m.y - f.y, m.z - f.z }
            local to = { p.x, p.y, p.z }
            for i = 1, 3 do
                local a, b = was[i], face[i]
                if not (a and b) then a, b = { 0, 0, 0 }, { 0, 0, 0 } end
                local along = v[1] * a[1] + v[2] * a[2] + v[3] * a[3]
                for k = 1, 3 do to[k] = to[k] + along * b[k] end
            end
            world.set_position(m.object, { x = to[1], y = to[2], z = to[3] })
            if turn then world.set_rotation(m.object, turn) end
        end
    end
    world.set_position(s.handle, { x = p.x, y = p.y, z = p.z })
    if turn then world.set_rotation(s.handle, turn) end
    return true
end

-- sequence n's objects put on their spots: editing = the level editor's move (camera.set_transform, what a save
-- keeps), else (a played mission) world.set_position / set_rotation, once each. run: { done = { [handle] = true } (the
-- ones looked at), home = { [id] = pose } (where each stood when first seen, as saved), first = true: the sequence just
-- started, every one goes; else only one made again where it is saved (a cutscene's START RESET), not one a script made
-- again where it was flying, put = function(s) (called for each one put) }. Returns how many were put, how many
-- weren't there (still coming in, or dead)
function M.applySpots(d, n, editing, run)
    local spots = M.loadSpots(n)
    if next(spots) == nil then return 0, 0 end
    local by = M.placedById()
    local put, missing = 0, 0
    for id, p in pairs(spots) do
        local s = by[id]
        if M.isIn(d, id, n) and not (run and s and run.done[s.handle]) then
            local now = run and s and M.poseOf(s)
            local home = now and run.home[id]
            if now and not home then run.home[id] = now end
            if not s then
                missing = missing + 1
            elseif home and not run.first and (now.x - home.x) ^ 2 + (now.y - home.y) ^ 2 + (now.z - home.z) ^ 2 > 300 ^ 2 then
                run.done[s.handle] = true
            elseif editing and camera.set_transform then
                if camera.set_transform(id, { x = p.x, y = p.y, z = p.z, m = p.rows }) then put = put + 1 end
            elseif M.putPlayed(s, p) then
                put = put + 1
                if run then
                    run.done[s.handle] = true
                    if run.put then run.put(s) end
                end
            else
                missing = missing + 1
            end
        end
    end
    return put, missing
end

-- ---- where the player starts a sequence (2026-12-22) -----------------------------------------------------------
M.START_KEY = "seq_start_"
-- { x, y, z, yaw } or nil (sequence 1: always nil, level.json's player start is its own)
function M.loadStart(n)
    if (n or 1) < 2 then return nil end
    local v = {}
    for x in tostring(get(M.START_KEY .. n) or ""):gmatch("[^,]+") do v[#v + 1] = tonumber(x) end
    return #v == 4 and { x = v[1], y = v[2], z = v[3], yaw = v[4] } or nil
end
function M.saveStart(n, s)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    return level.set_editor_data(M.START_KEY .. n, s and table.concat({ num(s.x), num(s.y), num(s.z), num(s.yaw) }, ",") or nil)
end

-- the mission graph shows (editing) / runs (playing) sequence n of d: its timelines only; a REAL PLAY that starts there
-- begins with its START CUTSCENE
function M.graph(d, n)
    local s = d.seqs[n]
    if s and cutscene and cutscene.set_sequence then cutscene.set_sequence(n, #d.seqs, n > 1 and s.start or 0) end
end

-- sequence n deleted (count sequences before): the zones, paths and spots of the ones after it move down one
local function dropFrom(z, n)
    for name, set in pairs(z) do
        local now = {}
        for k in pairs(set) do
            if k < n then now[k] = true elseif k > n then now[k - 1] = true end
        end
        if set[n] then now[math.max(1, n - 1)] = true end
        z[name] = now
    end
    return z
end
function M.dropSequence(n, count)
    M.saveZones(dropFrom(M.loadZones(), n))
    M.savePaths(dropFrom(M.loadPaths(), n))
    if cutscene and cutscene.drop_sequence then cutscene.drop_sequence(n) end
    for k = n, count do M.saveSpots(k, k < count and M.loadSpots(k + 1) or {}) end
    -- (sequence 1 deleted: the next one's player start becomes the level's)
    local s = n == 1 and M.loadStart(2)
    if s and level.set_start then level.set_start { x = s.x, y = s.y, z = s.z, yaw = s.yaw, pitch = 0 } end
    for k = math.max(2, n), count do M.saveStart(k, k < count and M.loadStart(k + 1) or nil) end
end

return M
