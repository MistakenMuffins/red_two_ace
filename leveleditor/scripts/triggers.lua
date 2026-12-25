-- The trigger zones' actions (2026-12-05): what the level editor's TRIGGERS zones do when the player flies into
-- them in a custom level (the engine raises events.on("trigger", fn(name, "enter" / "leave")); trigger_zones.cpp):
--
--   out_of_bounds   "OUT OF BOUNDS: TURN BACK" with a countdown; still inside after WARN_SECONDS: the craft blows up
--   kill            the craft blows up on the spot (Death Star fire)
--   respawn         (2026-12-14) RESPAWN POINT: the player comes back here after being shot down (player.set_respawn: the
--                   zone's middle, facing the way they flew in), as an official mission's checkpoints; the last one counts
--   attack          the zone's flight group ("GROUP n", the FLOCK list's order) leaves its loop and goes after the
--                   player (the game's own attack order, ai.attack, once default_ai.lua lets go of it)
--   script          nothing here: the level's own script listens to the "trigger" event, or the zone names a
--                   trigger.script function (called with the zone, who went in: a handle or "player", "enter" / "leave")
--   craft_action    (RUN ACTION SCRIPT, 2026-12-16) the player flying in runs a placed craft's action script: its
--                   target "id:<placed id>@takeoff" (or land / toggle / drop). See below
--   flak            (2026-12-07, Hoth l03's flak) while the player is inside, flak bursts go off in the air
--                   around and ahead of them, kept inside the box: the effect file objects\effects\flak_smoke.json
--                   (the game's own black flak puff + its bang, SmokePuffAdd 7FC82D9C as OBJflakSmokeHarvey::Update
--                   7FC83A28 does). The zone's target = bursts a second ("" = FLAK_RATE).
--                   "rate@space" (STYLE SPACE, 2026-12-15, research space-flak): the space battles' quiet flak
--                   (objects\effects\space_flak.json: ExplosionSmallSound as FXHarveyEndor::Update 7FC7E388) all
--                   through the box, denser in the middle, while the player (or a cutscene's camera) is within
--                   SPACE_REACH of it: placed round a Star Destroyer it is Razor Rendezvous' flak near the ship
--   spawner         (ENDLESS TIES, 2026-12-09, thread "RS TIE spawns") while the player is inside, groups of TIEs keep
--                   coming from behind / beside them and go after them (require("core.spawner"), Rebel Strike's cloaking
--                   device mission); groups past DESPAWN are removed. The zone's target holds the settings
--                   ("craft=35,group=3,every=2,max=4,despawn=6000,dist=3000[,total=n][,chase=transport|blockade|frigate|any][,px=,py=,pz=]",
--                   spawner.decode: TOTAL GROUPS, CHASE the nearest ship of a kind (Bakura's transport), SPAWN AT a point)
--   sound           (2026-12-07) while the player is inside, a sound from SOUNDS below plays over and over. The
--                   zone's target = "NAME" or "NAME@volume%" (e.g. "HOTH_BATTLE@80")
--                   FLAK and SOUND also play while a cutscene's camera is inside the zone (centred on the camera)
--   music           (2026-12-10) the first time the player flies in, the music changes to the zone's song: the song
--                   playing (an intro cutscene's) fades out while it fades in (music.set), as Ison Corridor's script goes
--                   to the battle music after its intro. Once per mission (a death or leaving and coming back doesn't
--                   play it again; a new play test does). The zone's target = "NAME@fade seconds" (music.name names,
--                   e.g. "DOGFIGHT_ACTION@0.5")
--                   With a PATH (right-click the zone > SPAWN PATH) the groups appear at its start and ride it first
--   wave            (2026-12-10) nothing when flown into: the box is where a WAVE's flight groups appear when it is
--                   sent (wave.lua; the target holds its rows and orders). With GOES OFF WHEN FLOWN INTO (2026-12-24,
--                   "enter=1"; the battle cards) it is sent as a SEND WAVE zone sends one
--   send_wave       the first time the player flies in (once a play; after MUSIC_SETTLE s inside with no cutscene
--                   playing, as music), the WAVE zone named in the target is sent
--   stay_low        (2026-12-15) while the player is inside, a hidden gun 50 behind them fires a bolt at where they are
--                   going every EVERY s (target "damage@seconds"), as the Death Star trench's "Stay low" (research
--                   trench-run: ScriptSnipePlayer? 7FC93C84): nobody's bolt (weapon.shoot shooter 0) in the player's own
--                   side's colour (2026-12-15): green for a Rebel player, red for an Imperial one
--   train           (2026-12-15) the first time the player flies in (once a play), the train in the target ("path@speed",
--                   train.lua) sets off at that speed, or stops at 0
--   flyby           (AMBIENT FLYBYS, 2026-12-17) while the player is inside, flight groups fly past them and leave
--                   (require("core.flyby"); the target holds its settings, flyby.decode)
--   ceiling         (FLIGHT CEILING, 2026-12-17) while the player's craft is over the zone's box (any height), its top is
--                   a flight ceiling (player.set_ceiling: the game's own ceiling pull); the lowest of those it is over
--   weather         (WEATHER, 2026-12-17) each time the player flies in, the weather changes (core.weather's presets;
--                   target "type@amount@fade", e.g. "rain@heavy@3", "snow@none@5"); it stays after they leave
--   destroy         (DESTROY OBJECTS, 2026-12-17) the first time the player flies in (once a play), placed objects or
--                   parts of them are destroyed the game's own way (core.destroy; target "targets@delay@explosion",
--                   e.g. "12/15:shields@2@1": #12 whole and #15's shield domes after 2 s; explosion 0: removed quietly)
-- The editor puts the kinds in five groups (level_editor\zone_groups.lua); what is saved is the kind, as before.
--
-- Edit the numbers below and press Ctrl+R.

local engine_ai = ai  -- (the engine's ai table: the local below hides it)
local ai = require("default_ai")
local spawner = require("core.spawner")
local flyby = require("core.flyby")
local wave = require("wave")
local train = require("train")
local weather = require("core.weather")
local destroy = require("core.destroy")

-- (sequences, 2026-12-21) a zone works only while a sequence it is in runs (core.sequences "seq_zones"; a zone not
-- named there: every sequence). Every trigger.get / trigger.list below sees only those, so a zone of another
-- sequence fires nothing, and what it had going (flak, a sound, OUT OF BOUNDS) stops when its sequence ends.
local rawTrigger = trigger
local cutZones = require("core.cut_zones")
local okSeq, Seq = pcall(require, "core.sequences")
local zoneMap, zoneMapAt = nil, -1
local function liveZone(name)
    local cut = cutZones.of(name)
    if cut then return cutZones.running() == cut end  -- (a cutscene's zone: only while it plays)
    if not (okSeq and Seq.loadZones) then return true end
    local okObj, obj = pcall(require, "objectives")
    if not (okObj and type(obj) == "table" and obj.sequence) then return true end
    local okS, s, count = pcall(obj.sequence)
    if not okS or not s or (count or 1) <= 1 then return true end
    local now = os.clock()
    if not zoneMap or now - zoneMapAt > 1 then zoneMap, zoneMapAt = Seq.loadZones(), now end
    return Seq.zoneIn(zoneMap, name, s)
end
local trigger = setmetatable({
    get = function(name)
        local z = rawTrigger.get(name)
        if z and not liveZone(z.name) then return nil end
        return z
    end,
    list = function()
        local out = {}
        for _, z in ipairs(rawTrigger.list()) do if liveZone(z.name) then out[#out + 1] = z end end
        return out
    end,
}, { __index = rawTrigger })

local WARN_SECONDS = 5   -- out of bounds: time to fly back out
local PANEL = "out_of_bounds"

local warn = {}          -- zone name -> seconds left (out of bounds zones the player is in)

-- ---- flak and sound zones (2026-12-07) ----
local FLAK_RATE = 3            -- bursts a second when the zone doesn't say
local FLAK_AHEAD = { 250, 1100 }  -- how far ahead of the craft a burst goes off (random in between)
local FLAK_SIDE = 650          -- up to this far left / right
local FLAK_UP = { -150, 400 }  -- below / above the craft
-- the sounds a SOUND zone can play (game sounds through sfx.play, 0-127 volume; only sounds every custom level has
-- loaded: the flak bang 0x177 from the l00-l03 pack, the explosions 0x92 / 0x91). Each beat: one of `ids`, a volume
-- in `vol`, the next one after `every` seconds. Tools list them by these names.
-- HOTH_BATTLE is built from those sounds: the real l03 background isn't decoded yet.
local SOUNDS = {
    HOTH_BATTLE = { ids = { 0x177, 0x177, 0x92, 0x91 }, vol = { 18, 50 }, every = { 0.5, 1.8 } },  -- far-off battle
    FLAK_BURSTS = { ids = { 0x177 }, vol = { 40, 80 }, every = { 0.3, 1.0 } },
    EXPLOSIONS = { ids = { 0x92, 0x91 }, vol = { 35, 75 }, every = { 1.0, 3.0 } },
}
local flak = {}   -- zone name -> time to the next burst (flak zones the player is in)
local sounds = {} -- zone name -> time to the next beat (sound zones the player is in)

local function rand(a, b) return a + math.random() * (b - a) end
local function clampTo(v, c, size) return math.max(c - size / 2, math.min(c + size / 2, v)) end

-- p: where the bursts centre (the craft, or a cutscene's camera): ahead of it, beside, above / below, kept in the box
local function isSpace(z) return z.action == "flak" and tostring(z.target):match("@space$") ~= nil end

-- ---- space flak (2026-12-15) ----
local SPACE_RATE, SPACE_REACH = 40, 5000  -- (default bursts a second; how near the box it plays, as Endor's 5000 sphere)
local spaceFlak = {}                      -- zone name -> time to the next burst (space flak zones near the player)
local spaceCheck = 0
local function nearBox(z, p)
    local dx = math.max(0, math.abs(p.x - z.x) - z.sx / 2)
    local dy = math.max(0, math.abs(p.y - z.y) - z.sy / 2)
    local dz = math.max(0, math.abs(p.z - z.z) - z.sz / 2)
    return dx * dx + dy * dy + dz * dz <= SPACE_REACH * SPACE_REACH
end
-- one burst somewhere in the box: a random way out from the middle, a random part of the way (so denser in the
-- middle, as Endor's cloud: random direction x 200 .. 4400)
local function spaceBurst(z)
    local x, y, w
    repeat x, y, w = rand(-1, 1), rand(-1, 1), rand(-1, 1) until x * x + y * y + w * w > 1e-4
    local l = math.sqrt(x * x + y * y + w * w)
    local r = math.random()
    fx.effect("space_flak", z.x + x / l * r * z.sx / 2, z.y + y / l * r * z.sy / 2, z.z + w / l * r * z.sz / 2)
end
local function spaceTick(p, dt)
    spaceCheck = spaceCheck - dt
    if spaceCheck <= 0 then  -- (which zones are near: 4 times a second)
        spaceCheck = 0.25
        local near = {}
        if p then
            for _, z in ipairs(trigger.list()) do
                if isSpace(z) and nearBox(z, p) then near[z.name] = spaceFlak[z.name] or 0 end
            end
        end
        spaceFlak = near
    end
    for name, t in pairs(spaceFlak) do
        local z = trigger.get(name)
        if not (z and isSpace(z)) then spaceFlak[name] = nil
        else
            t = t - dt
            local rate = math.max(1, math.min(150, tonumber(tostring(z.target):match("^([%d%.]+)")) or SPACE_RATE))
            local n = 0
            while t <= 0 and n < 20 do
                spaceBurst(z)
                n = n + 1
                t = t + rand(0.5, 1.5) / rate
            end
            spaceFlak[name] = math.max(t, -0.1)
        end
    end
end

local function flakBurst(z, p)
    local yaw = math.rad(p.yaw or 0)  -- (yaw 0 = +z: forward (sin, cos), right (cos, -sin))
    local ax, az, rx, rz = math.sin(yaw), math.cos(yaw), math.cos(yaw), -math.sin(yaw)  -- (not `fx`: that hides the fx library)
    local f, r = rand(FLAK_AHEAD[1], FLAK_AHEAD[2]), rand(-FLAK_SIDE, FLAK_SIDE)
    local x = clampTo(p.x + ax * f + rx * r, z.x, z.sx)
    local y = clampTo(p.y + rand(FLAK_UP[1], FLAK_UP[2]), z.y, z.sy)
    local zz = clampTo(p.z + az * f + rz * r, z.z, z.sz)
    fx.effect("flak_smoke", x, y, zz)
end

-- "NAME" or "NAME@80" -> the SOUNDS entry, volume 0-2
local function soundOf(z)
    local name, pct = tostring(z.target or ""):match("^([%w_]+)@?(%d*)$")
    local s = name and SOUNDS[name]
    if not s then return nil end
    return s, (tonumber(pct) or 100) / 100
end

-- flying for real: a test flight or a played mission, not level edit (2026-12-07: the SOUND zone kept playing in
-- edit mode: after STOP the parked craft can still sit inside a zone, and the editor camera is on)
local function active()
    return player.exists() and not (camera.editor and camera.editor())
end

local function inBox(z, p)
    return math.abs(p.x - z.x) <= z.sx / 2 and math.abs(p.y - z.y) <= z.sy / 2 and math.abs(p.z - z.z) <= z.sz / 2
end

-- a zone's sounds still playing stop when it is left (2026-12-07: they ran on after leaving; sfx.play's group)
local function soundGroup(name) return "trigger:" .. name end
local function stopSounds(tbl)
    if not sfx.stop then return end
    for name in pairs(tbl) do sfx.stop(soundGroup(name)) end
end

-- one frame of the zones in `fl` / `snd` (zone name -> time to the next burst / beat), centred on p
local function tick(fl, snd, p, dt)
    for name, t in pairs(fl) do
        local z = trigger.get(name)
        if not z or z.action ~= "flak" then fl[name] = nil
        else
            t = t - dt
            local rate = math.max(0.2, math.min(20, tonumber(z.target) or FLAK_RATE))
            while t <= 0 do
                if p then flakBurst(z, p) end
                t = t + rand(0.4, 1.6) / rate
            end
            fl[name] = t
        end
    end
    for name, t in pairs(snd) do
        local z = trigger.get(name)
        local s, vol = nil, 1
        if z and z.action == "sound" then s, vol = soundOf(z) end
        if not s then snd[name] = nil
        else
            t = t - dt
            if t <= 0 then
                sfx.play(s.ids[math.random(#s.ids)], math.floor(math.min(127, rand(s.vol[1], s.vol[2]) * vol)), soundGroup(name))
                t = rand(s.every[1], s.every[2])
            end
            snd[name] = t
        end
    end
end

-- a cutscene's camera inside a FLAK / SOUND zone plays it too (2026-12-07), in the editor's previews as well
local camFlak, camSounds = {}, {}
local function cameraZones()
    if not (cutscene and cutscene.playing and cutscene.playing()) then
        stopSounds(camSounds)
        camFlak, camSounds = {}, {}
        return nil
    end
    local c = camera.get()
    if not c then return nil end
    for _, z in ipairs(trigger.list()) do
        local tbl = z.action == "flak" and not isSpace(z) and camFlak or z.action == "sound" and camSounds or nil
        if tbl then
            local inside = inBox(z, c) and not flak[z.name] and not sounds[z.name]  -- (not twice with the craft's)
            if inside and not tbl[z.name] then tbl[z.name] = 0
            elseif not inside and tbl[z.name] then
                if tbl == camSounds then stopSounds({ [z.name] = true }) end
                tbl[z.name] = nil
            end
        end
    end
    return c
end

events.on("update", function(dt)
    dt = dt or 0
    if next(flak) ~= nil or next(sounds) ~= nil then
        if active() then tick(flak, sounds, player.position(), dt)
        else
            stopSounds(sounds)
            flak, sounds = {}, {}
        end
    end
    local c = cameraZones()
    if c then tick(camFlak, camSounds, c, dt) end
    spaceTick(c or (active() and player.position()) or nil, dt)
end)


local function inCustomLevel() return level.current() ~= nil end
-- MUSIC zones already played in this mission / play test (zone name -> true), and the ones the player went into, waiting
-- (zone name -> seconds inside with no cutscene playing). The song changes only once the player has really flown in:
-- MUSIC_SETTLE seconds inside, no cutscene on (2026-12-10: a play test's start put the craft in the zone for a frame
-- while the entrance cutscene began; that cutscene's song took the music, and the zone counted as played)
local MUSIC_SETTLE = 0.25
local musicPlayed, musicWait = {}, {}
local wavesSent = {}  -- SEND WAVE zones already flown into this play (zone name -> true)
local trainsSent = {}  -- TRAIN zones already flown into this play (zone name -> true)
local destroySent = {}  -- DESTROY OBJECTS zones already flown into this play (zone name -> true)
local lowZones = {}    -- STAY LOW zones the player is in now (zone name -> seconds to the next shot)
-- SEND WAVE zones the player is in, waiting as MUSIC zones do (MUSIC_SETTLE s inside with no cutscene playing): the
-- player start inside one sent its wave as the intro began (2026-12-10: TIEs fought the convoy in the intro)
local waveWait = {}
events.on("level_end", function() musicPlayed, musicWait, wavesSent, waveWait, trainsSent, lowZones, destroySent = {}, {}, {}, {}, {}, {}, {} end)
events.on("level_play", function() musicPlayed, musicWait, wavesSent, waveWait, trainsSent, lowZones, destroySent = {}, {}, {}, {}, {}, {}, {} end)

-- STAY LOW: one shot at the player from the trench gun's spot: 50 behind them along their nose turned 5-15 degrees
-- to one side and 10 down (so the bolt comes from behind, a little above and off the tail), aimed where they will be
-- when it arrives (speed 1500, as ScriptSnipePlayer?: LeadPoint? at 600, AiIonBoltFire? 1500 / 0.65 / 100)
local SNIPE_BACK, SNIPE_SPEED = 50, 1500
local function snipe(damage)
    local h = player.get_handle and player.get_handle()
    local p = player.position()
    local r = h and world.get_rotation(h)
    if not (p and r and r.nose) then return end
    local function v3(t) return { x = t.x or t[1], y = t.y or t[2], z = t.z or t[3] } end  -- (rows come as {1, 2, 3})
    local n, rt, up = v3(r.nose), v3(r.right), v3(r.up)
    local side = (math.random() < 0.5 and -1 or 1) * math.rad(5 + math.random() * 10)
    local dx = n.x + rt.x * math.tan(side) - up.x * math.tan(math.rad(10))
    local dy = n.y + rt.y * math.tan(side) - up.y * math.tan(math.rad(10))
    local dz = n.z + rt.z * math.tan(side) - up.z * math.tan(math.rad(10))
    local l = math.sqrt(dx * dx + dy * dy + dz * dz)
    local from = { x = p.x - dx / l * SNIPE_BACK, y = p.y - dy / l * SNIPE_BACK, z = p.z - dz / l * SNIPE_BACK }
    local lead = (player.get_speed() or 0) * SNIPE_BACK / SNIPE_SPEED
    local to = { x = p.x + n.x * lead, y = p.y + n.y * lead, z = p.z + n.z * lead }
    local imperial = player.get_team and player.get_team() == "imperial"
    weapon.shoot(0, { from = from, to = to, look = imperial and "red" or "green", damage = damage, speed = SNIPE_SPEED,
                      width = 0.65, length = 100 })
end
events.on("update", function(dt)
    if next(lowZones) == nil then return end
    if not active() then lowZones = {} return end
    for name, wait in pairs(lowZones) do
        local z = trigger.get(name)
        if not z or z.action ~= "stay_low" then
            lowZones[name] = nil
        else
            local dmg, every = z.target:match("^(%d+)@([%d%.]+)$")
            wait = wait - (dt or 0)
            if wait <= 0 then
                snipe(tonumber(dmg) or 50)
                wait = wait + math.max(0.05, tonumber(every) or 0.25)
            end
            lowZones[name] = wait
        end
    end
end)
local function musicFire(name, z)
    local song, fade = tostring(z.target or ""):match("^([%w_]+)@?([%d%.]*)$")
    if not (song and music[song]) then return log("triggers: " .. name .. ": no song " .. tostring(z.target)) end
    musicPlayed[name] = true
    music.set(music[song], { fade = tonumber(fade) or 0.5 })
    log("triggers: " .. name .. ": music " .. song)
end
-- the WAVE zone that flying into z sends: a SEND WAVE's, or z itself when it goes off so (nil: none)
local function waveOf(z)
    if z.action == "send_wave" then return z.target end
    return z.action == "wave" and wave.decode(z.target).enter and z.name or nil
end
local function waveFire(name, z)
    wavesSent[name] = true
    local to = waveOf(z)
    local ok, why = wave.send(to)
    log(string.format("triggers: %s: send wave %s%s", name, tostring(to), ok and "" or (": " .. tostring(why))))
end
events.on("update", function(dt)
    if next(waveWait) == nil then return end
    local scene = cutscene and cutscene.playing and cutscene.playing()
    local p = player.exists() and player.position()
    for name, t in pairs(waveWait) do
        local z = trigger.get(name)
        if not z or not waveOf(z) or wavesSent[name] or not active() or not p or not inBox(z, p) then
            waveWait[name] = nil
        elseif not scene then
            t = t + (dt or 0)
            if t >= MUSIC_SETTLE then
                waveWait[name] = nil
                waveFire(name, z)
            else
                waveWait[name] = t
            end
        end
    end
end)
events.on("update", function(dt)
    if next(musicWait) == nil then return end
    local scene = cutscene and cutscene.playing and cutscene.playing()
    local p = player.exists() and player.position()
    for name, t in pairs(musicWait) do
        local z = trigger.get(name)
        if not z or z.action ~= "music" or musicPlayed[name] or not active() or not p or not inBox(z, p) then
            musicWait[name] = nil
        elseif not scene then
            t = t + (dt or 0)
            if t >= MUSIC_SETTLE then
                musicWait[name] = nil
                musicFire(name, z)
            else
                musicWait[name] = t
            end
        end
    end
end)

-- the n-th flight group in world.spawned() order ("GROUP n"), its handle
local function flockHandle(target)
    local n = tonumber(tostring(target or ""):match("(%d+)"))
    if not n then return nil end
    local k = 0
    for _, s in ipairs(world.spawned()) do
        if s.class == 0x87 then
            k = k + 1
            if k == n then return math.tointeger(s.handle) end
        end
    end
end

local shown = nil  -- the whole seconds on the warning now (it is redrawn only when they change)
local function showWarning()
    local left = nil
    for _, t in pairs(warn) do left = left and math.min(left, t) or t end
    if not left then
        if shown then hud.close_panel(PANEL) end
        shown = nil
        return
    end
    if shown == math.ceil(left) then return end
    shown = math.ceil(left)
    hud.panel(PANEL, { anchor = "top", y = 60, box = false, align = "center", rows = {
        { { text = lang.get("TRIGGERS_OUT_OF_BOUNDS"), color = "red", size = 1.6, pulse = true } },
        { { text = string.format("%d", math.ceil(left)), color = "red", size = 1.4 } } } })
end

events.on("trigger", function(name, what, who)
    if who ~= nil then return end  -- (an object a zone watches went in / out: the zone's script handles it, not these actions)
    if not inCustomLevel() then return end
    local z = trigger.get(name)
    if not z then return end
    if what == "leave" then
        lowZones[name] = nil
        if sounds[name] then stopSounds({ [name] = true }) end
        flak[name], sounds[name] = nil, nil
        if warn[name] then
            warn[name] = nil
            showWarning()
        end
        return
    end
    if z.action == "kill" then
        log("triggers: " .. name .. ": kill zone")
        player.destroy()
    elseif z.action == "respawn" then
        local p = player.position()
        local ok = player.set_respawn({ x = z.x, y = z.y, z = z.z, yaw = p and p.yaw or nil, pitch = 0 })
        log(string.format("triggers: %s: respawn point%s", name, ok and "" or " (no craft)"))
    elseif z.action == "out_of_bounds" then
        warn[name] = WARN_SECONDS
        showWarning()
    elseif z.action == "flak" then
        if not active() or isSpace(z) then return end  -- (SPACE flak goes by distance: spaceTick)
        flak[name] = 0
        log("triggers: " .. name .. ": flak")
    elseif z.action == "sound" then
        if not active() then return end
        if not soundOf(z) then return log("triggers: " .. name .. ": no sound " .. tostring(z.target)) end
        sounds[name] = 0
    elseif z.action == "music" then
        if active() and not musicPlayed[name] then musicWait[name] = musicWait[name] or 0 end
    elseif z.action == "spawner" then
        if not active() then return end
        local t = spawner.decode(z.target)
        local sname = "zone_" .. name
        t.zone = name
        if spawner.info(sname) then spawner.set(sname, t)  -- (it waited outside the zone; the editor may have changed it)
        else
            t.name = sname
            local ok, why = spawner.create(t)
            log(string.format("triggers: %s: endless TIEs%s", name, ok and "" or (": " .. tostring(why))))
        end
    elseif z.action == "flyby" then
        if not active() then return end
        local t = flyby.decode(z.target)
        t.zone = name
        flyby.start("zone_" .. name, t)  -- (made once, then it waits while the player is outside; settings taken again)
        log("triggers: " .. name .. ": ambient flybys")
    elseif waveOf(z) then
        if active() and not wavesSent[name] then waveWait[name] = waveWait[name] or 0 end
    elseif z.action == "stay_low" then  -- (the first shot one interval after flying in, as the trench's timer)
        if active() then
            local _, every = z.target:match("^(%d+)@([%d%.]+)$")
            lowZones[name] = tonumber(every) or 0.25
        end
    elseif z.action == "weather" then  -- (every time flown into: target "type@amount@fade")
        if not active() then return end
        local wt, wa, wf = weather.decode(z.target)
        local ok, why = weather.set(wt, wa, wf)
        log(string.format("triggers: %s: weather %s %s over %g s%s", name, wt, wa, wf, ok and "" or (": " .. tostring(why))))
    elseif z.action == "destroy" then  -- (once a play: target "targets@delay@explosion")
        if not active() or destroySent[name] then return end
        destroySent[name] = true
        local list, delay, fx = destroy.decode(z.target)
        local ok, why = destroy.run(list, { delay = delay, effects = fx })
        log(string.format("triggers: %s: destroy %s after %g s%s", name, destroy.format(list), delay, ok and "" or (": " .. tostring(why))))
    elseif z.action == "train" then  -- (once a play: target "path@speed", 0 stops it)
        if not active() or trainsSent[name] then return end
        trainsSent[name] = true
        local tname, speed = z.target:match("^([%w_]+)@?([%d%.]*)$")
        speed = tonumber(speed)
        local ok, why
        if not tname then ok, why = false, "no train picked"
        elseif speed == 0 then ok, why = train.stop(tname)
        else ok, why = train.go(tname, speed) end
        log(string.format("triggers: %s: train %s%s", name, tostring(tname), ok and "" or (": " .. tostring(why))))
    elseif z.action == "attack" then
        local h = flockHandle(z.target)
        if not h then return log("triggers: " .. name .. ": no flight group " .. tostring(z.target)) end
        ai.release(h)  -- (default_ai.lua: off its loop)
        local ok, why = engine_ai.attack(h, "player")
        log(string.format("triggers: %s: %s goes after the player%s", name, z.target, ok and "" or (" (" .. tostring(why) .. ")")))
    end
end)

events.on("update", function(dt)
    if next(warn) == nil then return end
    local out = false
    for name, t in pairs(warn) do
        if not trigger.get(name) then warn[name] = nil  -- (its sequence is over)
        else
            warn[name] = t - (dt or 0)
            if warn[name] <= 0 then out = true end
        end
    end
    if out then
        log("triggers: out of bounds too long")
        warn = {}
        player.destroy()
    end
    showWarning()
end)

-- FLIGHT CEILING zones: over one (its x / z box, any height) the player's craft is held under its top; the lowest of
-- those it is over. Looked at 10 times a second
local ceilingNow, ceilingWait = nil, 0
local function setCeiling(h)
    if h == ceilingNow then return end
    ceilingNow = h
    if player.set_ceiling then player.set_ceiling(h) end
    log(h and string.format("triggers: flight ceiling %.0f", h) or "triggers: flight ceiling off")
end
if player.set_ceiling then player.set_ceiling(nil) end  -- (Ctrl+R: a ceiling the old copy set goes)
events.on("update", function(dt)
    ceilingWait = ceilingWait - (dt or 0)
    if ceilingWait > 0 then return end
    ceilingWait = 0.1
    local p = active() and inCustomLevel() and player.position()
    local h = nil
    if p then
        for _, z in ipairs(trigger.list()) do
            if z.action == "ceiling" and math.abs(p.x - z.x) <= z.sx / 2 and math.abs(p.z - z.z) <= z.sz / 2 then
                local top = z.y + z.sy / 2
                h = h and math.min(h, top) or top
            end
        end
    end
    setCeiling(h)
end)

local function reset()
    stopSounds(sounds)
    stopSounds(camSounds)
    warn, shown, flak, sounds, camFlak, camSounds = {}, nil, {}, {}, {}, {}
    hud.close_panel(PANEL)
    setCeiling(nil)
end
events.on("level_end", reset)
events.on("player_died", reset)

-- ---- RUN ACTION SCRIPT (2026-12-16, thread "Overhaul the lander path drop") ----
-- (2026-12-16: the shuttle trigger zones were removed; a zone the player flies into runs a craft's action script
-- instead.) The zone's target is "id:<placed id>@<order>":
-- the player flying in runs that craft's action script: takeoff / land / toggle (LAND / TAKE OFF, land_takeoff.lua) or
-- drop (a lander's DROP waiting for its call, drop_cargo.lua). The old LAND, DROP CARGO, FLY-BY DROP, LAND / TAKE OFF
-- and TAKE OFF zones are gone: saved zones that still have one do nothing (logged once).
local landTakeoff = require("land_takeoff")
local drops = require("drop_cargo")
local function placedOf(target)
    local id, order = tostring(target or ""):match("^id:(%d+)@?(%a*)")
    id = tonumber(id)
    if not id then return nil end
    for _, s in ipairs(world.spawned()) do
        if s.id == id then return s.handle, order ~= "" and order or "takeoff" end
    end
    return nil, order
end
-- TIMES (2026-12-17): a target ending "#<n>" runs at most n times a play (none: every time the player flies in)
local actionRuns = {}  -- zone name -> times run this play
events.on("level_play", function() actionRuns = {} end)
events.on("level_end", function() actionRuns = {} end)
trigger.script("craft_action", function(name, who, what)
    if what ~= "enter" or who ~= "player" then return end
    local z = trigger.get(name)
    local times = tonumber(tostring(z and z.target or ""):match("#(%d+)$"))
    if times and times > 0 then
        if (actionRuns[name] or 0) >= times then return end
        actionRuns[name] = (actionRuns[name] or 0) + 1
    end
    local h, order = placedOf(z and z.target)
    if not h then return log("triggers: " .. name .. ": run action script: no craft (" .. tostring(z and z.target) .. ")") end
    local ok, why
    -- (a lander with a DROP: its drop sets off, whatever ACTION the zone names)
    if order == "drop" or drops.state(h) then ok, why = drops.go(h)
    elseif order == "land" then ok, why = landTakeoff.land(h)
    elseif order == "toggle" then ok, why = landTakeoff.toggle(h)
    else ok, why = landTakeoff.takeoff(h) end
    log(string.format("triggers: %s: %x %s%s", name, h, order, ok and "" or (": " .. tostring(why))))
end)
local removedSaid = {}
for _, old in ipairs({ "land", "drop_cargo", "flyby_drop", "land_takeoff", "takeoff" }) do
    trigger.script(old, function(name)
        if removedSaid[name] then return end
        removedSaid[name] = true
        log("triggers: " .. name .. ": the " .. old .. " zone action was removed (2026-12-16): shuttles use their ACTION SCRIPTS; this zone does nothing")
    end)
end

-- targets placed in the editor (TRIGGERS: ADD TARGET, a zone's SPOT) get their object in a play test, and again after
-- a STOP SCENE took it (ai.revive_targets)
local reviveWait = 0
events.on("update", function(dt)
    reviveWait = reviveWait - (dt or 0)
    if reviveWait > 0 or not engine_ai.revive_targets then return end
    reviveWait = 1
    if player.exists() or editor.is_scene_playing() then engine_ai.revive_targets() end
end)
