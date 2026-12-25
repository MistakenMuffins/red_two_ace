-- Objectives of a custom mission (2026-12-18, thread "Design the medal system", step M1): what the level editor's
-- OBJECTIVES & MEDALS window and the runner (leveleditor\scripts\objectives.lua) share. require("core.objectives").
--
-- Kept in level.json "editor_data" (level.get_editor_data / set_editor_data, SAVE keeps them, 4096 bytes each):
--   "objectives"  one objective a line, fields "key=value" joined by ";" (values escaped: % ; = and new lines as %XX)
--       id=1;type=destroy_all;side=rebel;what=craft;kind=primary;time=0;name=Kill all Rebels;fail=Failed to kill all Rebels
--     id     1, 2, ... (its number in the window, the pause screen order)
--     type   destroy_all  every living object of a side: side = rebel | imperial | enemy (the player's enemies),
--                         what = craft (flying crafts only) | all (anything of that side: walkers, turrets, buildings)
--                         (done once at least one was seen and none is left)
--            destroy      targets = placed ids with an optional part, core.destroy's text: "12/15:shields"
--                         (done when every one is down)
--                         a battle card's stack is "c:<its zone>": all its ships, once they came (2026-12-24; protect, count and
--                         must too)
--            protect      targets as above: FAILS when one is down; with a time, done at that time if they stand
--            reach        zone = a trigger zone's name: done when the player is in it. With targets (placed ids, 2026-12-24)
--                         those have to get there, n of their ships (1); it fails once too few of them are left
--            survive      secs = seconds of mission time (the mission graph's clock): done then
--            script       done / failed only by a script (require("objectives").done(id) / .fail(id, text)) or,
--                         later (M2), the mission graph
--     kind   primary (all of them done = won) | bonus (never fails the mission; counts for medals)
--     time   seconds of mission time to get it done (0 = none): past it a primary fails (protect: is done)
--     name   its words on the pause screen and the end screen
--     fail   what the end screen says when it makes the mission fail ("Failed to kill all Rebels")
--     hidden 1 = not on the pause screen until it is done (a surprise bonus)
--     seq    the sequence it belongs to (core.sequences; 2026-12-19): checked only while that one runs (default 1)
--   OBJECTIVE CARDS (2026-12-19, dark UI plan step 7; the level editor's card tray makes them):
--     count      DESTROY COUNT: n = how many, class = an objects id (0: any of side), side as destroy_all; with
--                targets (2026-12-19: the card dropped on objects) n of THOSE down (a flight group: its crafts)
--                (done when that many were destroyed after the card showed)
--     must       MUST SURVIVE (red): targets; one of them down = the mission fails at once, whatever card is on
--     inside     STAY INSIDE (red): zone; the player out of it for 5 s (after being in it) = the mission fails. With targets:
--                any of those units' ships
--     timelimit  TIME LIMIT (red): secs from the sequence's start (ALL SEQUENCES: the mission's) = the mission fails
--     keepout    KEEP OUT (red, 2026-12-23, Hoth replica G7): zone; one of its targets (placed ids, a flight group: each
--                craft), or with no targets any living object of side, inside the zone = the mission fails at once
--                (stock Hoth: the AT-ATs reaching the shield generator)
--     losses     PROTECT: how many targets may go down before it fails (0 = none). KEEP OUT (2026-12-24): how many ships may get
--                in before it fails; each counts once
--     when       (2026-12-24, red cards) core.waves "when" words (",when=enter+timer,area=..", M.readWhen): the card counts only from that
--                moment on; ends = 1: until then instead (scripts\goal_when.lua). It has a key then
--     at         TIME LIMIT: "x:y:z", where it stands in the level editor (and an ENTER on it without a place of its own)
--     on         REACH, STAY INSIDE, KEEP OUT (2026-12-24): a placed id: the area goes along with that unit, the zone only says how big it is
--     key        the card's own number (2026-12-23), once something points at it: the mission graph's ON OBJECTIVE LOST
--                timelines (PROTECT / MUST SURVIVE), a battle card's EVENT (core.waves "ongoal"). It stays when the cards are
--                put in another order (M.giveKey)
--     after      1 = shows (and counts) only once the goal card before it in its sequence is over (the originals'
--                one-after-another goals); its time counts from when it shows
--     allseq     1 = a red card watched in every sequence
--     scene      a red card's or a primary PROTECT's FAIL CUTSCENE (2026-12-21, PROTECT 2026-12-23): the cutscene (its number) that plays when it fails the
--                mission, before MISSION FAILED (0 = none)
--     alt        other FAIL CUTSCENES by who is there (2026-12-23, Ison: bombers or TIEs): "38:6/37:8" = class:cutscene, the
--                first whose craft class has one flying when the card fails plays; none of them: scene
--   Red cards are never goals: not counted for the win, not on the end screen (their FAIL TEXT is the reason).
--   "lose"   the mission's own lose rules: "lives=3;time=480;lives_text=You were shot down;time_text=You ran out of time"
--     lives  deaths allowed (0 = unlimited; a custom level's death costs no game life, so they are counted here)
--     time   mission time limit in seconds (0 = none)

local M = {}

M.KEY, M.LOSE_KEY = "objectives", "lose"
M.MAX = 24               -- objectives a level may have (cards included)
M.PAUSE_ROWS = 5         -- the pause screen shows 5 (level.set_objective)
M.TYPES = {  -- id, label, tip (texts: _lib\text CORE_OBJECTIVES_TYPE_*)
    { "destroy_all", lang.get("CORE_OBJECTIVES_TYPE_DESTROY_ALL"), lang.get("CORE_OBJECTIVES_TYPE_DESTROY_ALL_TIP") },
    { "destroy", lang.get("CORE_OBJECTIVES_TYPE_DESTROY"), lang.get("CORE_OBJECTIVES_TYPE_DESTROY_TIP") },
    { "protect", lang.get("CORE_OBJECTIVES_TYPE_PROTECT"), lang.get("CORE_OBJECTIVES_TYPE_PROTECT_TIP") },
    { "reach", lang.get("CORE_OBJECTIVES_TYPE_REACH"), lang.get("CORE_OBJECTIVES_TYPE_REACH_TIP") },
    { "survive", lang.get("CORE_OBJECTIVES_TYPE_SURVIVE"), lang.get("CORE_OBJECTIVES_TYPE_SURVIVE_TIP") },
    { "script", lang.get("CORE_OBJECTIVES_TYPE_SCRIPT"), lang.get("CORE_OBJECTIVES_TYPE_SCRIPT_TIP") },
    { "count", lang.get("CORE_OBJECTIVES_TYPE_COUNT"), lang.get("CORE_OBJECTIVES_TYPE_COUNT_TIP") },
    { "must", lang.get("CORE_OBJECTIVES_TYPE_MUST"), lang.get("CORE_OBJECTIVES_TYPE_MUST_TIP") },
    { "inside", lang.get("CORE_OBJECTIVES_TYPE_INSIDE"), lang.get("CORE_OBJECTIVES_TYPE_INSIDE_TIP") },
    { "timelimit", lang.get("CORE_OBJECTIVES_TYPE_TIMELIMIT"), lang.get("CORE_OBJECTIVES_TYPE_TIMELIMIT_TIP") },
    { "keepout", lang.get("CORE_OBJECTIVES_TYPE_KEEPOUT"), lang.get("CORE_OBJECTIVES_TYPE_KEEPOUT_TIP") },
}
M.RED = { must = true, inside = true, timelimit = true, keepout = true }
function M.isRed(o) return M.RED[o and o.type or ""] == true end
-- may it have a FAIL CUTSCENE? / may the mission graph count its losses (ON OBJECTIVE LOST)?
function M.hasFailScene(o) return M.isRed(o) or (o ~= nil and o.type == "protect" and o.kind ~= "bonus") end
-- its other FAIL CUTSCENES (field "alt"): { {class, scene}, ... } and back; at most MAX_ALTS
M.MAX_ALTS = 4
function M.alts(o)
    local out = {}
    for c, s in tostring(o and o.alt or ""):gmatch("(%d+):(%d+)") do
        if #out < M.MAX_ALTS then out[#out + 1] = { class = math.tointeger(tonumber(c)), scene = math.tointeger(tonumber(s)) } end
    end
    return out
end
function M.altText(list)
    local out = {}
    for _, a in ipairs(list or {}) do out[#out + 1] = string.format("%d:%d", a.class, a.scene) end
    return table.concat(out, "/")
end
-- the FAIL CUTSCENE that plays now (0 none). flying(class): is one of that craft class in the air?
function M.failScene(o, flying)
    if not M.hasFailScene(o) then return 0 end
    for _, a in ipairs(M.alts(o)) do
        if a.scene > 0 and flying(a.class) then return a.scene, a.class end
    end
    return o.scene or 0
end
function M.anyFailScene(o) return M.hasFailScene(o) and ((o.scene or 0) > 0 or #M.alts(o) > 0) end
function M.countsLosses(o) return o ~= nil and (o.type == "protect" or o.type == "must") end
M.SIDES = { rebel = lang.get("CORE_OBJECTIVES_SIDE_REBEL"), imperial = lang.get("CORE_OBJECTIVES_SIDE_IMPERIAL"), enemy = lang.get("CORE_OBJECTIVES_SIDE_ENEMY") }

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
local function join(t, order)
    local out, seen = {}, {}
    for _, k in ipairs(order) do
        if t[k] ~= nil and t[k] ~= "" then out[#out + 1] = k .. "=" .. esc(t[k]) end
        seen[k] = true
    end
    return table.concat(out, ";")
end

local function num(v, lo, hi, d)
    v = tonumber(v)
    if not v then return d end
    return math.max(lo, math.min(hi, v))
end

local VALID = {}
for _, t in ipairs(M.TYPES) do VALID[t[1]] = true end

function M.typeLabel(t)
    for _, x in ipairs(M.TYPES) do if x[1] == t then return x[2] end end
    return string.upper(tostring(t))
end

-- an objective's targets: "12/15:shields/c:battle_1" -> { { id = 12 }, { id = 15, part = "shields" }, { card = "battle_1" } }
-- (card: a battle card's zone), and back
function M.entries(text)
    local out = {}
    for e in tostring(text or ""):gmatch("[^/%s]+") do
        local card = e:match("^c:([%w_]+)$")
        local id, part = e:match("^(%d+):?([%w_]*)$")
        id = math.tointeger(tonumber(id))
        if card then out[#out + 1] = { card = card }
        elseif id and id > 0 then out[#out + 1] = { id = id, part = part ~= "" and part or nil } end
    end
    return out
end
function M.entriesText(list)
    local out = {}
    for _, e in ipairs(list) do out[#out + 1] = e.card and "c:" .. e.card or tostring(e.id) .. (e.part and ":" .. e.part or "") end
    return table.concat(out, "/")
end
-- does it watch units instead of the player?
function M.watches(o) return (o.type == "reach" or o.type == "inside") and o.targets ~= "" end

-- a red card's WHEN cards as core.waves settings (unit = true: no ships of its own), nil: none; and back
function M.readWhen(o)
    if not M.isRed(o) or (o.when or "") == "" then return nil end
    local w = require("core.waves").readWhen(o.when, { rows = {}, clips = {}, unit = true, fail = true })
    w.again, w.does = false, o.ends == 1 and "until" or "from"
    return w.when and w or nil
end
function M.writeWhen(o, w)
    o.when = w and require("core.waves").whenText(w) or ""
    o.ends = o.when ~= "" and w.does == "until" and 1 or 0
end
-- where a TIME LIMIT stands, nil: nowhere; and back
function M.place(o)
    local x, y, z = tostring(o.at or ""):match("^(%-?%d+):(%-?%d+):(%-?%d+)$")
    return x and { x = tonumber(x), y = tonumber(y), z = tonumber(z) } or nil
end
function M.placeText(p) return p and string.format("%.0f:%.0f:%.0f", p.x, p.y, p.z) or "" end
-- can its area go along with a unit?
M.AREAS = { reach = true, inside = true, keepout = true }

-- the words the end screen uses when the objective made the mission fail and the author wrote none
function M.defaultFail(o)
    if o.type == "destroy_all" then
        return lang.get(o.side == "rebel" and "CORE_OBJECTIVES_FAIL_ALL_REBELS" or o.side == "imperial" and "CORE_OBJECTIVES_FAIL_ALL_IMPERIALS"
                        or "CORE_OBJECTIVES_FAIL_ALL_ENEMIES")
    elseif o.type == "protect" then return lang.get("CORE_OBJECTIVES_FAIL_LOST", o.name ~= "" and o.name or lang.get("CORE_OBJECTIVES_AN_OBJECTIVE"))
    elseif o.type == "reach" then return lang.get((o.targets or "") ~= "" and "CORE_OBJECTIVES_FAIL_REACH_UNITS" or "CORE_OBJECTIVES_FAIL_REACH")
    elseif o.type == "must" then return lang.get("CORE_OBJECTIVES_FAIL_DESTROYED", o.name ~= "" and o.name or lang.get("CORE_OBJECTIVES_A_KEY_OBJECT"))
    elseif o.type == "inside" then return lang.get("CORE_OBJECTIVES_FAIL_LEFT_AREA")
    elseif o.type == "keepout" then return lang.get("CORE_OBJECTIVES_FAIL_GOT_IN")
    elseif o.type == "timelimit" then return lang.get("CORE_OBJECTIVES_FAIL_OUT_OF_TIME")
    elseif o.type == "count" then return lang.get("CORE_OBJECTIVES_FAIL_NAMED", o.name ~= "" and o.name or lang.get("CORE_OBJECTIVES_NOT_ENOUGH_DESTROYED"))
    end
    return lang.get("CORE_OBJECTIVES_FAIL_NAMED", o.name ~= "" and o.name or lang.get("CORE_OBJECTIVES_OBJECTIVE_N", o.id))
end

-- one objective, every field filled in
function M.clean(o, n)
    o = o or {}
    local c = {
        id = math.tointeger(num(o.id, 1, 99, n or 1)) or (n or 1),
        type = VALID[o.type] and o.type or "script",
        kind = o.kind == "bonus" and "bonus" or "primary",
        time = math.floor(num(o.time, 0, 36000, 0)),
        name = tostring(o.name or ""):sub(1, 60),
        fail = tostring(o.fail or ""):sub(1, 60),
        hidden = (o.hidden == true or o.hidden == "1" or o.hidden == 1) and 1 or 0,
        side = (o.side == "rebel" or o.side == "imperial") and o.side or "enemy",
        what = o.what == "all" and "all" or "craft",
        targets = tostring(o.targets or ""),
        zone = tostring(o.zone or ""),
        secs = math.floor(num(o.secs, 0, 36000, 60)),
        seq = math.floor(num(o.seq, 1, 9, 1)),
        n = math.floor(num(o.n, 1, 999, o.type == "reach" and 1 or 10)),
        class = math.floor(num(o.class, 0, 0xFFFF, 0)),
        losses = math.floor(num(o.losses, 0, 99, 0)),
        after = (o.after == true or o.after == "1" or o.after == 1) and 1 or 0,
        allseq = (o.allseq == true or o.allseq == "1" or o.allseq == 1) and 1 or 0,
        scene = math.floor(num(o.scene, 0, 999, 0)),
        alt = M.altText(M.alts(o)),
        key = math.floor(num(o.key, 0, 9999, 0)),
        when = M.RED[o.type] and tostring(o.when or "") or "",
        ends = (o.ends == true or o.ends == "1" or o.ends == 1) and 1 or 0,
        at = o.type == "timelimit" and M.placeText(M.place(o)) or "",
        on = M.AREAS[o.type] and math.floor(num(o.on, 0, 999999, 0)) or 0,
    }
    if c.name == "" then c.name = M.typeLabel(c.type):sub(1, 1) .. M.typeLabel(c.type):sub(2):lower() end
    return c
end

local ORDER = { "id", "seq", "type", "kind", "time", "hidden", "after", "allseq", "side", "what", "targets", "zone", "secs",
                "n", "class", "losses", "scene", "alt", "key", "when", "ends", "at", "on", "name", "fail" }

function M.decode(text)
    local list = {}
    for line in tostring(text or ""):gmatch("[^\n]+") do
        if #list < M.MAX then list[#list + 1] = M.clean(fields(line), #list + 1) end
    end
    table.sort(list, function(a, b) return a.id < b.id end)
    return list
end

function M.encode(list)
    local lines = {}
    for i, o in ipairs(list or {}) do
        local c = M.clean(o, i)
        local t = { id = c.id, type = c.type, kind = c.kind, time = c.time > 0 and c.time or nil,
                    hidden = c.hidden == 1 and 1 or nil, name = c.name, fail = c.fail, seq = c.seq > 1 and c.seq or nil,
                    after = c.after == 1 and 1 or nil, allseq = (c.allseq == 1 and M.isRed(c)) and 1 or nil }
        if c.type == "destroy_all" then t.side, t.what = c.side, c.what end
        if c.type == "destroy" or c.type == "protect" or c.type == "must" then t.targets = c.targets end
        if (c.type == "protect" or c.type == "keepout") and c.losses > 0 then t.losses = c.losses end
        if c.when ~= "" then t.when, t.ends = c.when, c.ends == 1 and 1 or nil end
        t.at, t.on = c.at, c.on > 0 and c.on or nil
        if c.type == "reach" or c.type == "inside" or c.type == "keepout" then t.zone = c.zone end
        if M.watches(c) then
            t.targets, t.n = c.targets, c.type == "reach" and c.n > 1 and c.n or nil
        end
        if c.type == "keepout" then  -- (targets: those objects; none: any of side)
            t.targets = c.targets ~= "" and c.targets or nil
            t.side = c.targets == "" and c.side or nil
        end
        if c.type == "survive" or c.type == "timelimit" then t.secs = c.secs end
        if M.hasFailScene(c) and c.scene > 0 then t.scene = c.scene end
        if M.hasFailScene(c) and c.alt ~= "" then t.alt = c.alt end
        if c.key > 0 then t.key = c.key end
        if c.type == "count" then  -- (targets: n of those objects; none: n kills of a class / side)
            t.n, t.side = c.n, c.side
            t.class = c.class > 0 and c.class or nil
            t.targets = c.targets ~= "" and c.targets or nil
        end
        lines[#lines + 1] = join(t, ORDER)
    end
    return table.concat(lines, "\n")
end

-- (the default words are in the player's language: they are not saved, so a level shows them in each player's own)
local function loseDefaults()
    return lang.get("CORE_OBJECTIVES_LOSE_LIVES_TEXT"), lang.get("CORE_OBJECTIVES_LOSE_TIME_TEXT")
end
function M.decodeLose(text)
    local t = fields(text)
    local livesD, timeD = loseDefaults()
    return {
        lives = math.floor(num(t.lives, 0, 99, 0)),
        time = math.floor(num(t.time, 0, 36000, 0)),
        lives_text = (t.lives_text and t.lives_text ~= "") and t.lives_text:sub(1, 60) or livesD,
        time_text = (t.time_text and t.time_text ~= "") and t.time_text:sub(1, 60) or timeD,
    }
end

function M.encodeLose(l)
    l = M.decodeLose(join({ lives = l.lives, time = l.time, lives_text = l.lives_text, time_text = l.time_text },
        { "lives", "time", "lives_text", "time_text" }))
    local livesD, timeD = loseDefaults()
    return join({ lives = l.lives, time = l.time, lives_text = l.lives_text ~= livesD and l.lives_text or nil,
                  time_text = l.time_text ~= timeD and l.time_text or nil },
        { "lives", "time", "lives_text", "time_text" })
end

local function get(key)
    return level and level.get_editor_data and level.get_editor_data(key) or nil
end

-- card o of `list` gets its own number if it has none: one that no card has, no timeline of a card that is gone, and none over
-- `least`. The list is to be saved then (true)
function M.giveKey(list, o, least)
    if (o.key or 0) > 0 then return false end
    local top = least or 0
    for _, x in ipairs(list) do top = math.max(top, x.key or 0) end
    for _, tl in ipairs(cutscene and cutscene.mission_timelines and cutscene.mission_timelines() or {}) do top = math.max(top, tl.card or 0) end
    o.key = math.tointeger(top + 1)
    return true
end

-- the running level's objectives and lose rules
function M.list() return M.decode(get(M.KEY)) end
function M.loseRules() return M.decodeLose(get(M.LOSE_KEY)) end

-- writes them (SAVE keeps them with the level). true, or false and why (too long: 4096 bytes)
function M.save(list)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local text = M.encode(list)
    if #text > 4096 then return false, lang.get("CORE_OBJECTIVES_TOO_MUCH_TEXT") end
    return level.set_editor_data(M.KEY, text ~= "" and text or nil)
end
function M.saveLose(l)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    return level.set_editor_data(M.LOSE_KEY, M.encodeLose(l))
end

-- "has this level any objectives or lose rules?"
function M.any()
    local l = M.loseRules()
    return #M.list() > 0 or l.lives > 0 or l.time > 0
end

-- ---- medals (step M3) --------------------------------------------------------------------------------------------
-- "medals" in editor_data: one stat a part, its four tiers' values (BRONZE, SILVER, GOLD, ACE; "-" = doesn't count):
--   time=600,450,330,255;kills=30,45,60,72;accuracy=20,30,40,55
-- A medal needs the mission won and every value of its tier met, and the tiers under it too (a tier with no values is
-- never given). ACE is hidden on the end screen (??? after a GOLD) until earned.
-- "medal_last": the stats of the last won test run (the MEDALS tab's AUTO-FILL), same "key=value;" form.
M.MEDALS_KEY, M.LAST_KEY = "medals", "medal_last"
M.TIERS = {
    { "bronze", lang.get("CORE_OBJECTIVES_TIER_BRONZE"), "#d08a4a" },
    { "silver", lang.get("CORE_OBJECTIVES_TIER_SILVER"), "#c8cdd4" },
    { "gold", lang.get("CORE_OBJECTIVES_TIER_GOLD"), "#ffd24a" },
    { "ace", lang.get("CORE_OBJECTIVES_TIER_ACE"), "#7fd4ff" },
}
-- id, label, rule ("max": at most, "min": at least), unit ("time" m:ss, "pct" %, "s" seconds, "" a count), tip
M.STATS = {
    { "time", lang.get("CORE_OBJECTIVES_STAT_TIME"), "max", "time", lang.get("CORE_OBJECTIVES_STAT_TIME_TIP") },
    { "kills", lang.get("CORE_OBJECTIVES_STAT_KILLS"), "min", "", lang.get("CORE_OBJECTIVES_STAT_KILLS_TIP") },
    { "accuracy", lang.get("CORE_OBJECTIVES_STAT_ACCURACY"), "min", "pct", lang.get("CORE_OBJECTIVES_STAT_ACCURACY_TIP") },
    { "friendlies", lang.get("CORE_OBJECTIVES_STAT_FRIENDLIES"), "max", "", lang.get("CORE_OBJECTIVES_STAT_FRIENDLIES_TIP") },
    { "deaths", lang.get("CORE_OBJECTIVES_STAT_DEATHS"), "max", "", lang.get("CORE_OBJECTIVES_STAT_DEATHS_TIP") },
    { "bonus", lang.get("CORE_OBJECTIVES_STAT_BONUS"), "min", "", lang.get("CORE_OBJECTIVES_STAT_BONUS_TIP") },
    -- (2026-12-23, Hoth replica G9: the game's own targeting score, at least, as the stock medal tables; it was the
    -- seconds the targeting computer was on, at most, saved as "targeting": those old values are no longer read)
    { "targeting_score", lang.get("CORE_OBJECTIVES_STAT_TARGETING"), "min", "pct", lang.get("CORE_OBJECTIVES_STAT_TARGETING_TIP") },
}
local STAT = {}
for _, st in ipairs(M.STATS) do STAT[st[1]] = st end
M.STAT = STAT

-- a value as the window and the end screen show it
function M.fmtStat(id, v)
    if v == nil then return "-" end
    local u = STAT[id] and STAT[id][4] or ""
    if u == "time" then v = math.floor(v + 0.5) return string.format("%d:%02d", v // 60, v % 60)
    elseif u == "pct" then return string.format("%d%%", math.floor(v + 0.5))
    elseif u == "s" then return string.format("%d S", math.floor(v + 0.5)) end
    return tostring(math.floor(v + 0.5))
end
-- typed text -> a value (nil: empty / doesn't count; false, why: not a number). Time takes "m:ss" or seconds
function M.parseStat(id, text)
    text = tostring(text or ""):gsub("^%s+", ""):gsub("%s+$", ""):gsub("[%%sS]$", "")
    if text == "" or text == "-" then return nil end
    local m, sec = text:match("^(%d+):(%d%d?)$")
    local v = m and (tonumber(m) * 60 + tonumber(sec)) or tonumber(text)
    if not v or v < 0 then return false, lang.get((STAT[id] and STAT[id][4] == "time") and "CORE_OBJECTIVES_TYPE_A_TIME" or "CORE_OBJECTIVES_TYPE_A_NUMBER") end
    return math.min(v, 99999)
end

function M.decodeMedals(text)
    local t = {}
    for _, st in ipairs(M.STATS) do t[st[1]] = {} end
    for k, v in tostring(text or ""):gmatch("([%w_]+)=([^;]*)") do
        if t[k] then
            local i = 0
            for x in (v .. ","):gmatch("([^,]*),") do
                i = i + 1
                if i <= 4 then t[k][i] = tonumber(x) end
            end
        end
    end
    return t
end
function M.encodeMedals(t)
    local parts = {}
    for _, st in ipairs(M.STATS) do
        local row, any = {}, false
        for i = 1, 4 do
            local v = t[st[1]] and t[st[1]][i]
            row[i] = v ~= nil and tostring(math.floor(v + 0.5)) or "-"
            any = any or v ~= nil
        end
        if any then parts[#parts + 1] = st[1] .. "=" .. table.concat(row, ",") end
    end
    return table.concat(parts, ";")
end
function M.medals() return M.decodeMedals(get(M.MEDALS_KEY)) end
function M.saveMedals(t)
    if not (level and level.set_editor_data) then return false, "needs the level editor" end
    local text = M.encodeMedals(t)
    return level.set_editor_data(M.MEDALS_KEY, text ~= "" and text or nil)
end
-- a tier has any values?
function M.tierSet(t, i)
    for _, st in ipairs(M.STATS) do if t[st[1]] and t[st[1]][i] ~= nil then return true end end
    return false
end
function M.anyMedals(t)
    for i = 1, 4 do if M.tierSet(t, i) then return true end end
    return false
end
-- one value met?
function M.meets(id, have, want)
    if want == nil then return true end
    if have == nil then return false end
    if STAT[id][3] == "max" then return have <= want end  -- (not "a and b or c": a missed "at most" fell through to >=)
    return have >= want
end
-- the medal stats earn: 0 none, 1 bronze .. 4 ace (won only), and per tier whether it was met
function M.earned(stats, t, won)
    local best, met = 0, {}
    for i = 1, 4 do
        local ok = M.tierSet(t, i)
        for _, st in ipairs(M.STATS) do
            if ok and not M.meets(st[1], stats[st[1]], t[st[1]][i]) then ok = false end
        end
        met[i] = ok
    end
    if won then
        for i = 1, 4 do
            if M.tierSet(t, i) then
                if met[i] then best = i else break end
            end
        end
    end
    return best, met
end
-- tiers that are easier than the one under them ("SILVER TIME IS EASIER THAN BRONZE")
function M.medalWarnings(t)
    local out = {}
    for _, st in ipairs(M.STATS) do
        local prev, prevI = nil, nil
        for i = 1, 4 do
            local v = t[st[1]][i]
            if v ~= nil then
                if prev ~= nil and not M.meets(st[1], v, prev) then
                    out[#out + 1] = string.upper(lang.get("CORE_OBJECTIVES_TIER_EASIER", M.TIERS[i][2], st[2], M.TIERS[prevI][2]))
                end
                prev, prevI = v, i
            end
        end
    end
    return out
end
-- the last won test run's stats (AUTO-FILL), and the runner's save of them
function M.lastRun()
    local text = get(M.LAST_KEY)
    if not text then return nil end
    local r = {}
    for k, v in tostring(text):gmatch("([%w_]+)=([^;]*)") do r[k] = tonumber(v) end
    return next(r) and r or nil
end
function M.saveLastRun(stats)
    if not (level and level.set_editor_data) then return false end
    local parts = {}
    for _, st in ipairs(M.STATS) do
        if stats[st[1]] ~= nil then parts[#parts + 1] = st[1] .. "=" .. tostring(math.floor(stats[st[1]] + 0.5)) end
    end
    return level.set_editor_data(M.LAST_KEY, table.concat(parts, ";"))
end
-- suggested values from a run: ACE = the run itself (the author's best), GOLD / SILVER / BRONZE easier steps.
-- Stats the run doesn't have stay empty; lives and friendlies get a little room at the lower tiers
local EASE = { 2.0, 1.5, 1.15, 1.0 }   -- (time: a slower time is easier)
local LESS = { 0.5, 0.7, 0.85, 1.0 }   -- (kills, accuracy, bonus: fewer is easier)
function M.autofill(run)
    local t = {}
    for _, st in ipairs(M.STATS) do
        local id, v = st[1], run[st[1]]
        t[id] = {}
        if v ~= nil then
            for i = 1, 4 do
                if id == "time" then t[id][i] = math.ceil(v * EASE[i] / 5) * 5
                elseif id == "deaths" or id == "friendlies" then t[id][i] = math.floor(v + ({ 3, 2, 1, 0 })[i] * (id == "friendlies" and 2 or 1))
                elseif id == "bonus" then t[id][i] = i >= 3 and math.floor(v) or nil
                else t[id][i] = math.floor(v * LESS[i]) end
            end
        end
    end
    return t
end

return M
