-- A WAVE trigger zone's settings, kept in the zone's target text (2026-12-10; the level editor's TRIGGERS > WAVE
-- writes them, leveleditor\scripts\wave.lua sends the wave):
--   "rows=35:3:2/38:4:1,order=player,tid=0,to="
--   rows   CRAFT:FIGHTERS:GROUPS per row ("35:3:2" = 2 groups of 3 TIE fighters, class 0x23 = 35), up to MAX_ROWS
--   path   (only when set) a spline path every group rides first, from its first point; its orders come after it
--   ride   (only when set) how fast they ride it, world units a second (none: spawner.RIDE_SPEED)
--   at     (only when set) a cutscene's WAVE zone: seconds after its cutscene starts that it is sent (core.cut_zones)
--   gap    (only when set) world units between a group's fighters (none: 40)
--   kin    (only when 1) with order "target": when it is gone, the next object of its kind, nearest to where it was
--   counts (only when set) its groups all shot down (and those of every zone with this number): ON WAVE n DESTROYED
--   order  "player" (after the player), "target" (after placed object #tid), "goto" (to trigger zone `to`) or "hunt"
--          (2026-12-24: after the nearest enemy, one after the other; none: with the player, or after them when the player is one)
--          or "patrol" (to the point `spot`, circle there and fight what comes near). A battle card with "target" goes by the
--          sides: it attacks an enemy, a unit of its own side it stays with and defends
--   spot   (only when set, 2026-12-24) "x:y:z", whole units
--   enter  (only when 1, 2026-12-24) it goes off by itself when the player flies into the zone, once a play; its groups
--          appear side by side, never near the player (wave.lua)
--   battle (only when set, 2026-12-24) "red" or "green": a battle card of the level editor (battle_cards.lua). Red flies the
--          other side's crafts, green the player's: M.craftFor swaps each craft for its like when the level's side changes
--   A battle card's own words (2026-12-24; scripts\battle_when.lua and battle_groups.lua fly them):
--   when   (only when set) "enter": the player in the box that reaches `area` (AREA) to each side of the card, or of the place `there` "x:y:z"; "timer":
--          `time` (TIME) seconds on the mission clock, `again=1`: every so long (with an "enter" alone: each time the player comes
--          in again once all its ships are gone). "event": `delay` seconds (0) after placed object
--          `onunit` is destroyed (`hit=1`: is hit), the battle card in zone `oncard` is all destroyed, or the objective card with
--          the key `ongoal` is done; none of the three: never. None: there from the start of the play
--          Two or three of them on one card: "enter+timer+event" (in that order). The first that happens counts, with `all=1`
--          every one of them is needed (ENTER: the player is in the box then). `again` only with a "timer" or an "enter" alone
--   by     (only when set, with "enter") placed ids "12/13": these units have to come into the box, not the player; `byn` of their
--          ships (1), a flight group's fighters each one. Each counts once it was in the box, also with `all=1`
--   near   (only when set, with "enter"; 2026-12-24) a placed id: the box goes along with that unit; `there` counts again without it
--   gone   (only when 1, with "enter") it goes off when they were in the box and none of them is in it any more (left, or destroyed);
--          never `again`
--   ons    (instead of onunit / oncard / ongoal, when there are several or one has a number) what the EVENT waits for, MAX_LINES at
--          most: "u:<placed id>:<how>/c:<zone>:<how>/g:<key>:<how>/a::<how>/p:<path>:k<point><how>", how: nothing (all destroyed,
--          done), "h" (hit) or "n<k>" (k ships or units of it destroyed); "a": k ships of the player's enemies, anywhere, since its
--          sequence began; "p": a ship that rides the path gets to that point of it (path_watch.lua), with "n<k>" k ships did. The
--          first counts, with `all=1` all of them are needed. "w:<n>b:" / "w:<n>c:" (2026-12-24): wave n of a challenge map begins /
--          is cleared; ships that wait for "begins" belong to that wave (core.wave_battles)
--   battle "cue": a card on its own, no ships (rows empty): at its WHEN it plays its clips
--   clips  what the card sets off: "KIND:MOMENT:WHAT/...", MAX_CLIPS at most. KIND voice, sound (their number), music (its
--          music.* name), heal (the player, up to so many percent) or text (its words); MOMENT "a" when the first ships arrive, "g" when they are all destroyed, "n<k>" when
--          k of them are. WHAT is escaped (%XX)
--   node   with `path`: the card stands at this point of it, its ships begin there and ride on as HOW says (battle_groups.lua)
--   how    (only when picked) "fly" (never shoots), "range" (attacks what comes near) or "hunt" (the whole map). None: "range"
--          for ships there from the start, else "hunt" (M.howOf)
--          or "flyby" (they fly past the player, wherever that is, and leave: core.flyby, as an AMBIENT FLYBYS zone's)
--   reach  (only when set, with how "range") an enemy this near is attacked (REACH), and let go of past M.giveUp of it
--   most   (only when set, with how "hunt") so many groups of the stack go at once, the next when one is shot down (none: all)
--   shots  (only when 1, with "fly" or "flyby") they fire a short burst now and then, as an AMBIENT FLYBYS zone's
--   then   (only when set, a battle card's; 2026-12-24) its ships get other orders this many seconds after they came (wave.lua
--          advance). What they change to, each only when set, the rest stays: thenhow, thenshots=1, thenreach, thenmost as those without "then";
--          thentid=<placed id> or thenspot=x:y:z as order target / patrol, or thenpath=<path> with thennode=<point>: they fly that path
--          from that point on. With thendone=1 not the seconds count: it goes off when what they attack or defend until then (their
--          target, M.targetBefore) is destroyed. With thenevent=1 it waits for thenunit (thenhit=1), thencard or thengoal (or thenons,
--          as ons), as an EVENT, and thendelay seconds; with thentimed=1 the seconds after they came (or thendone) count too: the
--          first of them, with thenall=1 all
--          A second one is then2=, then2how= ..., up to MAX_THENS: one after the other, each one's seconds count from the one before
--          (thenons also: "u:<placed id>:x<part>": that part of the unit is gone, core.destroy's names)
--          A placed unit's (core.unit_when): thentid (what it attacks) and thendoes=<one of M.DOES>: what it does from then on; thenshare: heal, up to so
--          many percent (100)
--   lock   (only when 1, a placed unit's; 2026-12-24) it can't be damaged until what lockunit, lockcard, lockgoal or lockons (as ons) says has
--          happened: all of it, with lockany=1 one; none: never. lockpart=<part>: only those parts of it. A line to a part of
--          the unit itself has the id 0, so a copy's goes to the copy
--   endless (only when 1, a battle card's; 2026-12-24) one dies, one replaces it: wave.lua refill. With
--          "enter" only while the player is in its box. A TIMER never repeats with it
--   turn   (only when 1, 2026-12-24; M.canTurn) what is after the player and was left behind comes back from ahead (turn_around.lua)
--   A row's craft M.MIXED (0): fighters of several kinds, FIGHTERS in all
--
--   local waves = require("core.waves")
--   waves.decode(text) -> { rows = { {craft, count, groups}, ... }, order, tid, to, path (nil: none), ride, at, spacing, kin, counts, enter, battle, spot = {x, y, z},
--       when, all, area, there = {x, y, z}, near = placed id, gone, who = { placed ids } (empty: the player), whoN, time, again, shots, reach, most,
--       next = { time, done, how, shots, reach, most, order, tid, spot, path, node, does, event, timed, all, ons, delay, next } (THEN and the
--       THEN after it; nil: none), delay, how, node, endless, turn,
--       ons = { { unit = id | card = zone | goal = key | any = true | path = name with node | wave = "2b" / "2c", hit, n = how many (nil: all),
--                 part = of that unit, own = it is the unit the card is on }, ... },
--       clips = { { kind, gone (true: when destroyed), n = how many (nil: all), what = text }, ... } }
--   waves.encode(t) -> text        waves.DEFAULT        waves.MAX_ROWS
--   waves.sideOf(w, player_side) -> the side a battle card's ships fly for ("rebel" / "imperial"), nil: not a battle card
--   waves.craftFor(craft, side) -> the craft, or its like on that side (nil side: the craft)
--   waves.howOf(w) -> "fly", "flyby", "range" or "hunt": a battle card's        waves.groupsOf(w) -> how many groups it sends at once
--   waves.mostUp(w) -> how many of its groups can be up at once     waves.giveUp(reach) -> how far off they let go of an enemy
--   waves.thens(w) -> its THENs as a list, in their order     waves.setThens(w, list)     waves.changes(w) -> does one of them change anything?
--   waves.isChange(n) -> does THEN n change anything?     waves.readThens(text, w)  waves.thensText(w) -> the THENs in a text, into w and as text
--   waves.readLock(text, w)  waves.lockText(w) -> the LOCKED card, w.lock = { part, all, ons, delay = 0 }, nil: none
--   waves.events(w) -> all of it that has ons: w, its THENs, its lock
--   waves.targetBefore(w, i) -> the placed id its ships attack or defend until THEN i, nil: none     waves.howBefore(w, i) -> how they fly until then
--   waves.pathRefs(w) -> what of it goes to a point of a path: its lines and THENs with `path` and `node`, as a list
--   waves.dropRef(w, ref) -> takes one of those off
--   waves.has(w, kind) -> is an "enter", "timer" or "event" on it?     waves.with(w, kind, on) -> `when` with it, or without it
--   waves.kinds(w) -> { "enter", ... }: its WHEN cards, in their order
--   waves.staysInside(w) -> do its ships only come while the player is in its ENTER's box (ENDLESS, FLY BY)?
--   waves.size(w) -> how many ships its rows are
--   waves.ships(w) -> how many ships it holds, nil: no end (ENDLESS, a repeating TIMER or ENTER)
--   waves.isShip(class) -> is it a flying craft?
--   waves.waveOf(id) -> a line's wave ("2b"): its number and "b" (begins) or "c" (cleared); nil: none
--   waves.isSame(a, b) -> do two lines of an EVENT go to the same thing?
--   waves.isPassive(w) -> is it "fly" or "flyby": ships that never attack anybody?
--   waves.canTurn(w) -> do its ships go after the player (red, "range" or "hunt")?
--   waves.parts(row, side) -> { { craft, count }, ... }: a mixed row's groups, else the row's one

local MAX_ROWS = 6
local M = { MAX_ROWS = MAX_ROWS, MIXED = 0, AREA = 2000, TIME = 30, MAX_CLIPS = 4, MAX_LINES = 4, MAX_THENS = 4,
            REACH = 1500, REPEAT_MAX_GROUPS = 4 }  -- (a new ENTER card's area, a new TIMER card's seconds; IN RANGE; a repeating TIMER: groups of its stack alive at once, a bigger stack: one set)

-- what a THEN makes a placed unit do: stand still on its path, go on, hold fire, fire again, attack the player, leave the battle, be healed
M.DOES = { "stop", "go", "hold", "fire", "player", "leave", "heal" }
local DOES = {}
for _, d in ipairs(M.DOES) do DOES[d] = true end

-- the two sides' crafts, each beside its like (TIE fighter / X-wing, interceptor / A-wing, bomber / Y-wing, advanced /
-- B-wing), and the first ones a mixed row takes
local ALIKE = { { imperial = 0x23, rebel = 0x6E }, { imperial = 0x25, rebel = 0x6C }, { imperial = 0x26, rebel = 0x6F }, { imperial = 0x27, rebel = 0x6D } }
local SPEEDER = 0x70
M.TYPES = { imperial = { 0x23, 0x25, 0x26, 0x27, M.MIXED }, rebel = { 0x6E, 0x6F, 0x6C, 0x6D, M.MIXED } }
local MIX = { imperial = { 0x23, 0x25, 0x26 }, rebel = { 0x6E, 0x6F, 0x6C } }

function M.sideOf(w, player_side)
    if not w.battle then return nil end
    local imperial = player_side == "imperial"
    if w.battle == "red" then imperial = not imperial end
    return imperial and "imperial" or "rebel"
end

function M.craftFor(craft, side)
    if side == nil or craft == M.MIXED then return craft end
    if craft == SPEEDER then return side == "rebel" and craft or ALIKE[1].imperial end
    for _, p in ipairs(ALIKE) do
        if craft == p.imperial or craft == p.rebel then return p[side] end
    end
    return craft
end

-- the side a placed object (a world.spawned entry) is on: "rebel", "imperial" or nil (none)
function M.unitSide(s)
    local i
    if s.class == 0x87 then  -- (a flight group: its fighters')
        local f = world.flock(math.tointeger(s.handle), { quiet = true })
        local m = f and f.members and f.members[1]
        i = m and world.info(m.object)
        if not i and f then
            for _, p in ipairs(ALIKE) do
                if f.craft == p.imperial then return "imperial" elseif f.craft == p.rebel then return "rebel" end
            end
        end
    else
        i = world.info(math.tointeger(s.handle))
    end
    return i and (i.team == 1 and "rebel" or i.team == 2 and "imperial") or nil
end

function M.parts(row, side)
    if row.craft ~= M.MIXED then return { { craft = M.craftFor(row.craft, side), count = row.count } } end
    local kinds, out = MIX[side or "imperial"], {}
    for i, c in ipairs(kinds) do
        local n = row.count // #kinds + (i <= row.count % #kinds and 1 or 0)
        if n > 0 then out[#out + 1] = { craft = c, count = n } end
    end
    return out
end

local KINDS = { "enter", "timer", "event" }
function M.has(w, kind) return w.when ~= nil and ("+" .. w.when .. "+"):find("+" .. kind .. "+", 1, true) ~= nil end
function M.kinds(w)
    local out = {}
    for _, k in ipairs(KINDS) do if M.has(w, k) then out[#out + 1] = k end end
    return out
end
function M.with(w, kind, on)
    local out = {}
    for _, k in ipairs(KINDS) do
        if k ~= kind and M.has(w, k) or k == kind and on then out[#out + 1] = k end
    end
    return #out > 0 and table.concat(out, "+") or nil
end
function M.staysInside(w) return not w.gone and (w.when == "enter" or w.all and M.has(w, "enter")) or false end
function M.isSame(a, b) return a.unit == b.unit and a.card == b.card and a.goal == b.goal and a.any == b.any and a.path == b.path and a.node == b.node and a.part == b.part and a.wave == b.wave end
function M.waveOf(id)
    local n, moment = tostring(id or ""):match("^(%d+)([bc])$")
    if n then return math.tointeger(tonumber(n)), moment end
end
-- (objects.cpp's starships)
function M.isShip(class) return class >= 35 and class <= 39 or class >= 108 and class <= 124 or class == 161 or class == 162 end
function M.size(w)
    local n = 0
    for _, row in ipairs(w.rows) do n = n + row.count * row.groups end
    return n
end
function M.ships(w)
    if w.endless or w.again then return nil end
    return M.size(w)
end

function M.howOf(w) return w.how or (w.when and "hunt" or "range") end
function M.isPassive(w) return w.how == "fly" or w.how == "flyby" end
function M.canTurn(w) return w.battle == "red" and not M.isPassive(w) end
function M.thens(w)
    local out, n = {}, w.next
    while n do out[#out + 1], n = n, n.next end
    return out
end
function M.setThens(w, list)
    w.next = list[1]
    for i, n in ipairs(list) do n.next = list[i + 1] end
end
function M.isChange(n) return n.how ~= nil or n.shots or n.order ~= nil or n.does ~= nil end
function M.changes(w)
    for _, n in ipairs(M.thens(w)) do if M.isChange(n) then return true end end
    return false
end
function M.events(w)
    local out = { w, table.unpack(M.thens(w)) }
    out[#out + 1] = w.lock
    return out
end
function M.targetBefore(w, i)
    local list = M.thens(w)
    for k = i - 1, 1, -1 do
        if list[k].order then return list[k].order == "target" and list[k].tid or nil end
    end
    return w.order == "target" and w.tid > 0 and w.tid or nil
end
function M.howBefore(w, i)
    local list = M.thens(w)
    for k = i - 1, 1, -1 do if list[k].how then return list[k].how end end
    return M.howOf(w)
end
function M.pathRefs(w)
    local out = {}
    local function lines(e) for _, l in ipairs(e.ons or {}) do if l.path then out[#out + 1] = l end end end
    lines(w)
    for _, n in ipairs(M.thens(w)) do
        if n.order == "path" then out[#out + 1] = n end
        lines(n)
    end
    lines(w.lock or {})
    return out
end
function M.dropRef(w, ref)
    local function lines(e)
        for i = #(e.ons or {}), 1, -1 do if e.ons[i] == ref then table.remove(e.ons, i) end end
    end
    lines(w)
    for _, n in ipairs(M.thens(w)) do
        if n == ref then n.order, n.path, n.node = nil, nil, nil end
        lines(n)
    end
    lines(w.lock or {})
end
function M.groupsOf(w)
    local n = 0
    for _, row in ipairs(w.rows) do n = n + row.groups * (w.how == "flyby" and 1 or #M.parts(row)) end
    return n
end

function M.mostUp(w) return math.max(M.groupsOf(w), w.again and w.when == "timer" and M.REPEAT_MAX_GROUPS or 0) end
function M.giveUp(reach) return reach * 5 / 3 end

local function spotIn(text, key)
    local x, y, z = text:match("," .. key .. "=(%-?%d+):(%-?%d+):(%-?%d+)")
    return x and { x = tonumber(x), y = tonumber(y), z = tonumber(z) } or nil
end
local function whole(s) return math.tointeger(tonumber(s)) end
-- what an EVENT waits for, in a text and as text; pre: "on" (its words: onunit, oncard, ongoal, hit, ons), "then" (thenunit, ...), "then2" ..., "lock"
local function linesIn(text, pre)
    local hit = pre == "on" and "hit" or pre .. "hit"
    local out = {}
    for kind, what, how in (text:match("," .. (pre == "on" and "ons" or pre .. "ons") .. "=([^,]*)") or ""):gmatch("(%a):([%w_]*):([%w_]*)") do
        local n = whole(how:match("n(%d+)$"))
        local l = { hit = how == "h", n = n and math.max(1, n) or nil }
        if kind == "u" then l.unit, l.part = whole(what), how:match("^x([%a_]+)$") elseif kind == "g" then l.goal = whole(what)
        elseif kind == "c" and what ~= "" then l.card = what elseif kind == "a" and n then l.any = true
        elseif kind == "p" and what ~= "" then l.path, l.node = what, math.max(1, whole(how:match("^k(%d+)")) or 1)
        elseif kind == "w" and M.waveOf(what) then l.wave = what end
        if (l.unit or l.card or l.goal or l.any or l.path or l.wave) and #out < M.MAX_LINES then out[#out + 1] = l end
    end
    if #out > 0 then return out end
    local u, c, g = text:match("," .. pre .. "unit=(%d+)"), text:match("," .. pre .. "card=([%w_]+)"), text:match("," .. pre .. "goal=(%d+)")
    if u then return { { unit = whole(u), hit = text:match("," .. hit .. "=1") ~= nil } } end
    return c and { { card = c, hit = false } } or g and { { goal = whole(g), hit = false } } or {}
end
local function linesText(lines, pre)
    local l = lines[1]
    if not l then return "" end
    if #lines == 1 and not l.n and not l.path and not l.part and not l.wave then
        return l.unit and string.format(",%sunit=%d", pre, l.unit) .. (l.hit and (pre == "on" and ",hit=1" or "," .. pre .. "hit=1") or "")
            or l.card and "," .. pre .. "card=" .. l.card or string.format(",%sgoal=%d", pre, l.goal)
    end
    local out = {}
    for _, x in ipairs(lines) do
        local how = (x.path and string.format("k%d", x.node) or "") .. (x.n and string.format("n%d", x.n) or x.part and "x" .. x.part or x.hit and "h" or "")
        out[#out + 1] = (x.unit and string.format("u:%d:", x.own and 0 or x.unit) or x.card and "c:" .. x.card .. ":" or x.goal and string.format("g:%d:", x.goal)
                        or x.path and "p:" .. x.path .. ":" or x.wave and "w:" .. x.wave .. ":" or "a::") .. how
    end
    return "," .. (pre == "on" and "ons" or pre .. "ons") .. "=" .. table.concat(out, "/")
end
local function spotText(key, p) return string.format(",%s=%.0f:%.0f:%.0f", key, p.x, p.y, p.z) end

local CLIP_KINDS = { voice = true, sound = true, music = true, text = true, heal = true }
local function clipsIn(text)
    local out = {}
    for kind, moment, what in (text:match(",clips=([^,]*)") or ""):gmatch("(%a+):([agn]%d*):([%w_%%]*)") do
        if CLIP_KINDS[kind] and #out < M.MAX_CLIPS then
            out[#out + 1] = { kind = kind, gone = moment ~= "a", n = whole(moment:match("^n(%d+)$")), what = (what:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end)) }
        end
    end
    return out
end
local function clipsText(clips)
    local out = {}
    for _, c in ipairs(clips) do
        out[#out + 1] = c.kind .. (c.n and string.format(":n%d:", c.n) or c.gone and ":g:" or ":a:") .. (tostring(c.what):gsub("[^%w_]", function(b) return string.format("%%%02X", b:byte()) end))
    end
    return ",clips=" .. table.concat(out, "/")
end

-- the numbers of IN RANGE and HUNT, in a text into e and as text; pre: "" or "then"
local function numbersIn(text, e, how, pre)
    local reach, most = whole(text:match("," .. pre .. "reach=(%d+)")), whole(text:match("," .. pre .. "most=(%d+)"))
    e.reach, e.most = how == "range" and reach and math.max(1, reach) or nil, how == "hunt" and most and math.max(1, most) or nil
end
local function numbersText(e, pre)
    return e.how == "range" and e.reach and string.format(",%sreach=%d", pre, e.reach) or e.how == "hunt" and e.most and string.format(",%smost=%d", pre, e.most) or ""
end

-- the THEN cards, in a text and as text: the first one's words begin with "then", the next ones' with "then2" ...
function M.readThens(text, w)
    local list = {}
    for i = 1, M.MAX_THENS do
        local pre = i == 1 and "then" or "then" .. i
        local function word(key, what) return text:match("," .. pre .. key .. "=(" .. what .. ")") end
        local at = tonumber(word("", "%d+"))
        if not at then break end
        local h, tid, on = word("how", "%a+"), whole(word("tid", "%d+")), word("path", "[%w_]+")
        local n = { time = math.max(1, at), how = (h == "fly" or h == "range" or h == "hunt") and h or nil, spot = spotIn(text, pre .. "spot"), tid = tid,
                    done = word("done", "1") ~= nil, event = word("event", "1") ~= nil, timed = word("timed", "1") ~= nil, all = word("all", "1") ~= nil,
                    delay = tonumber(word("delay", "%d+")) or 0 }
        numbersIn(text, n, n.how, pre)
        n.order = tid and "target" or n.spot and "patrol" or on and "path" or nil
        if n.order == "path" then n.path, n.node = on, math.max(1, whole(word("node", "%d+")) or 1) end
        n.does = DOES[word("does", "%a+")] and word("does", "%a+") or nil
        n.share = n.does == "heal" and math.max(1, math.min(100, whole(word("share", "%d+")) or 100)) or nil
        n.ons = n.event and linesIn(text, pre) or {}
        list[i] = n
        M.setThens(w, list)
        n.shots = (n.how or M.howBefore(w, i)) == "fly" and word("shots", "1") ~= nil
    end
end
function M.thensText(w)
    local s = ""
    for i, n in ipairs(M.thens(w)) do
        if i > M.MAX_THENS then break end
        local pre = i == 1 and "then" or "then" .. i
        local function add(key, v) s = s .. "," .. pre .. key .. "=" .. v end
        add("", string.format("%d", math.floor(n.time)))
        if n.how then add("how", n.how) end
        if n.does then add("does", n.does) end
        if n.does == "heal" and (n.share or 100) < 100 then add("share", string.format("%d", n.share)) end
        s = s .. numbersText(n, pre)
        if n.shots and (n.how or M.howBefore(w, i)) == "fly" then add("shots", "1") end
        if n.order == "target" then add("tid", string.format("%d", n.tid)) elseif n.order == "patrol" then s = s .. spotText(pre .. "spot", n.spot)
        elseif n.order == "path" then
            add("path", n.path)
            add("node", string.format("%d", n.node))
        end
        if n.done then add("done", "1") end
        if n.event then
            add("event", "1")
            s = s .. linesText(n.ons or {}, pre)
            if (n.delay or 0) > 0 then add("delay", string.format("%d", math.floor(n.delay))) end
            if n.timed then add("timed", "1") end
            if n.all then add("all", "1") end
        end
    end
    return s
end

-- the LOCKED card, in a text and as text
function M.readLock(text, w)
    w.lock = text:match(",lock=1") and { part = text:match(",lockpart=([%a_]+)"), all = not text:match(",lockany=1"), ons = linesIn(text, "lock"), delay = 0 } or nil
end
function M.lockText(w)
    local l = w.lock
    if not l then return "" end
    return ",lock=1" .. (l.part and ",lockpart=" .. l.part or "") .. (l.all and "" or ",lockany=1") .. linesText(l.ons, "lock")
end

-- the WHEN cards in a text, into w (when, all, area, there, time, again, ons, delay), and as text
function M.readWhen(text, w)
    w.when = text:match(",when=([%a+]+)")
    w.when = M.with(w)  -- (only what it knows, in its order)
    w.all = text:match(",all=1") ~= nil
    w.area = tonumber(text:match(",area=(%d+)")) or M.AREA
    w.time = math.max(1, tonumber(text:match(",time=(%d+)")) or M.TIME)
    w.gone = M.has(w, "enter") and text:match(",gone=1") ~= nil
    w.near = M.has(w, "enter") and whole(text:match(",near=(%d+)")) or nil
    w.again = (w.when == "timer" or w.when == "enter" and not w.gone) and text:match(",again=1") ~= nil
    w.there = M.has(w, "enter") and spotIn(text, "there") or nil
    w.who, w.whoN = {}, 1
    if M.has(w, "enter") then
        for id in (text:match(",by=([%d/]+)") or ""):gmatch("%d+") do
            if #w.who < M.MAX_LINES then w.who[#w.who + 1] = whole(id) end
        end
        if #w.who > 0 then w.whoN = math.max(1, whole(text:match(",byn=(%d+)")) or 1) end
    end
    w.ons = M.has(w, "event") and linesIn(text, "on") or {}
    w.delay = M.has(w, "event") and tonumber(text:match(",delay=(%d+)")) or 0
    return w
end
function M.whenText(w)
    if not w.when then return "" end
    local s = ",when=" .. w.when .. (w.all and ",all=1" or "")
    if M.has(w, "enter") then s = s .. string.format(",area=%d", math.floor(w.area or M.AREA)) .. (w.there and spotText("there", w.there) or "")
        if w.who and #w.who > 0 then s = s .. ",by=" .. table.concat(w.who, "/") .. ((w.whoN or 1) > 1 and string.format(",byn=%d", w.whoN) or "") end
        if w.near then s = s .. string.format(",near=%d", w.near) end
        if w.gone then s = s .. ",gone=1" elseif w.again and w.when == "enter" then s = s .. ",again=1" end
    end
    if M.has(w, "timer") then s = s .. string.format(",time=%d", math.floor(w.time or M.TIME)) .. (w.again and w.when == "timer" and ",again=1" or "") end
    if M.has(w, "event") then
        s = s .. linesText(w.ons or {}, "on") .. ((w.delay or 0) > 0 and string.format(",delay=%d", math.floor(w.delay)) or "")
    end
    return s
end

function M.decode(text)
    text = tostring(text or "")
    local w = { rows = {}, order = "player", tid = 0, to = "" }
    local rows = text:match("rows=([%d:/]*)")
    for c, n, g in (rows or ""):gmatch("(%d+):(%d+):(%d+)") do
        if #w.rows < MAX_ROWS then
            w.rows[#w.rows + 1] = { craft = tonumber(c), count = math.max(1, math.min(12, tonumber(n))), groups = math.max(1, math.min(20, tonumber(g))) }
        end
    end
    local o = text:match("order=(%a+)")
    if o == "target" or o == "goto" or o == "hunt" or o == "patrol" then w.order = o end
    w.tid = tonumber(text:match("tid=(%d+)")) or 0
    w.to = text:match("to=([%w_]*)") or ""
    w.path = text:match(",path=([%w_]+)")
    w.ride = tonumber(text:match(",ride=([%d%.]+)")) or 0
    w.at = tonumber(text:match(",at=([%d%.]+)")) or 0
    w.spacing = tonumber(text:match(",gap=(%d+)")) or 40
    w.kin = text:match(",kin=1") ~= nil
    w.counts = math.tointeger(tonumber(text:match(",counts=(%d+)")) or 0) or 0
    w.spot = spotIn(text, "spot")
    if w.order == "patrol" and not w.spot then w.order = "player" end
    local b = text:match(",battle=(%a+)")
    w.battle = (b == "red" or b == "green" or b == "cue") and b or nil
    w.enter = not w.battle and text:match(",enter=1") ~= nil
    if w.battle then
        M.readWhen(text, w)
        local how = text:match(",how=(%a+)")
        w.how = (how == "fly" or how == "flyby" or how == "range" or how == "hunt") and how or nil
        numbersIn(text, w, w.how, "")
        w.shots = M.isPassive(w) and text:match(",shots=1") ~= nil
        w.node = w.path and math.max(1, math.tointeger(tonumber(text:match(",node=(%d+)")) or 1)) or nil
        w.clips = clipsIn(text)
        if w.how ~= "flyby" then M.readThens(text, w) end
        w.endless = text:match(",endless=1") ~= nil
        if w.endless then w.again = false end
        w.turn = M.canTurn(w) and text:match(",turn=1") ~= nil
    end
    return w
end

function M.encode(w)
    local r = {}
    for _, row in ipairs(w.rows or {}) do
        r[#r + 1] = string.format("%d:%d:%d", math.tointeger(row.craft) or 0x23, math.tointeger(row.count) or 3, math.tointeger(row.groups) or 1)
    end
    local s = string.format("rows=%s,order=%s,tid=%d,to=%s", table.concat(r, "/"), w.order or "player", math.tointeger(w.tid) or 0, w.to or "")
    if w.path and w.path ~= "" then s = s .. ",path=" .. w.path end
    if (w.ride or 0) > 0 then s = s .. string.format(",ride=%g", w.ride) end
    if (w.at or 0) > 0 then s = s .. string.format(",at=%g", w.at) end
    if (w.spacing or 40) ~= 40 then s = s .. string.format(",gap=%d", math.floor(w.spacing)) end
    if w.kin then s = s .. ",kin=1" end
    if (w.counts or 0) > 0 then s = s .. string.format(",counts=%d", math.floor(w.counts)) end
    if w.spot and w.order == "patrol" then s = s .. spotText("spot", w.spot) end
    if w.enter then s = s .. ",enter=1" end
    if w.battle then
        s = s .. ",battle=" .. w.battle .. M.whenText(w)
        if w.how then s = s .. ",how=" .. w.how .. numbersText(w, "") end
        if w.shots and M.isPassive(w) then s = s .. ",shots=1" end
        if w.endless then s = s .. ",endless=1" end
        if w.turn and M.canTurn(w) then s = s .. ",turn=1" end
        if w.how ~= "flyby" then s = s .. M.thensText(w) end
        if w.path and w.path ~= "" then s = s .. string.format(",node=%d", w.node or 1) end
        if w.clips and #w.clips > 0 then s = s .. clipsText(w.clips) end
    end
    return s
end

M.DEFAULT = "rows=35:3:2,order=player,tid=0,to="

return M
