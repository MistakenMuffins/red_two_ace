-- CHALLENGE MAPS (2026-12-12, thread "Make a custom challenge map"): runs a custom level whose level.json says
-- "type": "challenge" (LEVEL > SETTINGS > MAP TYPE) from its CHALLENGE options (core.challenge; the level editor's
-- CHALLENGE button). Only while the level is played: from the menus, or the editor's FLY / TEST FLIGHT.
--
-- SURVIVAL ("just trigger zones"): the placed objects marked OBJECTIVE (right-click > OBJECTIVE) are what the
-- player defends. The waves come from the SURVIVAL WAVE trigger zones: every zone with wave number n goes when wave n
-- starts. A zone in the sky makes TIE flight groups there (core.spawner), half of each row's groups going for the
-- nearest objective, the rest for the player. A zone on the ground makes AT-STs / AT-PTs there, which walk to the
-- nearest objective (control.walk_to) and shoot it, or the player when they come close. A sky zone's capital ship rows
-- (2026-12-17): a Star Destroyer high over the zone, facing the nearest objective, its own guns fighting (down once
-- its bridge is shot off: it blows up and dives); an Imperial tanker flying straight at the nearest objective
-- (path.attach) that blows up on it, a heavy hit, unless shot down first. READY? / BEGIN!, then WAVE n;
-- a box on the left shows the wave, the enemies left, kills, the objectives standing, lives and time. A wave is over when every enemy it
-- made is down (those of its battle cards too, 2026-12-24: core.wave_battles; battle_when.lua sends them): WAVE COMPLETED, the bonus (3 cones to choose from: green HEALTH, red AMMO, blue REPAIR the objectives;
-- or one random; or none; each ahead of the player, or at a pickup cone of its colour placed in the editor: OBJECTS >
-- PICKUPS, hidden between bonuses), a break, the next wave. After the last wave: won. Every objective down (each one the
-- player marked counts) or out of lives (0 = unlimited): lost. Both go to the award screen; in an editor test
-- flight a toast shows instead and the test stops. The best result per level is kept (storage).
-- Logs: tag "challenge:" in lua.log. Edit the numbers below and press Ctrl+R.

local spawner = require("core.spawner")
local C = require("core.challenge")
local powerUps = require("power_ups")
local wave = require("wave")
local battleWhen = require("battle_when")
local waveBattles = require("core.wave_battles")

local waves = require("core.waves")

local STEP = 0.25            -- seconds between checks
local START_DELAY = 1.5      -- seconds after the player has control before WAVE 1 INCOMING
local CONTROL_WAIT = 15      -- (2026-12-18) seconds at most to wait for control after the craft is there (fly-in ~10 s)
local READY_TIME = 2         -- READY? on screen, then BEGIN!
local FIRST_WAVE_DELAY = 2   -- after BEGIN!
local INCOMING_TIME = 2.5    -- (2026-12-18) each wave: WAVE n INCOMING (the "next wave incoming" line), READY?, BEGIN!
local BONUS_TIME = 20        -- seconds the bonus cones wait
local END_DELAY = 4          -- seconds from the last wave's end / the loss to the award screen
local GROUP_EVERY = 0.5      -- seconds between a sky row's flight groups appearing
-- walkers
local WALK_STOP = 450        -- they stop this far from their objective
local WALK_CLOSE = 120       -- or this far, while the ground is between them and it (a hill)
local FIRE_RANGE = 800       -- and fire at it from this close
local PLAYER_NEAR = 500      -- the player closer than this: they shoot the player instead
local FIRE_EVERY = 1.6       -- seconds between bursts
local FIRE_SHOTS = 2
local HEAD_YAW, HEAD_UP, HEAD_DOWN = 100, 30, 15  -- (degrees) what they can aim at (their body doesn't turn to it)
local GUN_DROP = { [0x9C] = 10 }  -- (degrees) an AT-ST's bolts leave this far below its head (an AT-PT's along it)
local AIM_OFF = 8            -- they fire once the head is within this many degrees of the target
local SIGHT_EVERY = 0.4      -- seconds between a walker's line tests
-- AT-ATs (2026-12-14): shot down with any laser (StandingDamage), they walk a path of their own toward the objective
-- (control.take drives AT-STs / AT-PTs only) and always blow up once down (no wrecks blocking the way). They fire at
-- rebels while they walk (BUGS-AND-FIXES 2.85)
local ATAT = 0x9B
local ATAT_HEALTH = 1000
local ATAT_SPEED = 4         -- (path.attach: its walk)
local ATAT_STOP = WALK_STOP  -- its path ends this far from its objective (open, 2.76: there it walks on the spot)
-- an imperial player (LEVEL > SIDE, player.get_team): the sky waves fly the Rebel craft instead of the TIEs, and the
-- walkers (the Empire's only) are put on the Rebel side
local REBEL_CRAFT = { [0x23] = 0x6E, [0x25] = 0x6C, [0x26] = 0x6F, [0x27] = 0x6D }
-- capital ships (2026-12-17, sky zones' rows; core.challenge CAPITALS): Star Destroyers and Imperial tankers
local SD_HEIGHT = 1500       -- a Star Destroyer's middle at least this far over the ground under it
local SD_GAP = 2400          -- side by side this far apart
local SD_BRIDGE = 0x2B       -- its bridge part (world.parts): shot off, the ship is down (core.actions blow_up, dive)
local SD_BRIDGE_HEALTH = 500 -- (Endor's bridges; a spawned one comes with its donor record's 10000)
local SD_GUNS = { [0x2E] = true, [0x2C] = true }  -- its small guns and ion cannons: the game's attack order (ai.attack)
local SD_ORDER_EVERY = 4     -- seconds: on the player, then the nearest objective (a spawned SD's guns pick no target)
local TANKER_SPEED = 90      -- (path.attach) straight at the nearest objective
local TANKER_HEALTH = 400
local TANKER_GAP = 300       -- side by side this far apart
local TANKER_REACH = 120     -- it blows up this close to the objective's bound sphere (its own radius added)
local TANKER_HIT = 0.35      -- of the objective's full health (world.damage), plus a blast round it (fx.blast)
local TANKER_BLAST = { radius = 500, damage = 300 }  -- TIE fighter / interceptor / bomber / advanced -> X / A / Y / B-wing
local function imperialPlayer() return player.get_team and player.get_team() == "imperial" end
-- the bonus cones (world.spawn class 0x0A), ahead of the player; a placed one (core.challenge bonusSpots) shows from
-- this far
local CONE_AHEAD, CONE_SIDE = 600, 180
local SPOT_SHOW_RANGE = 30000
local VOICE = { ready = 1861, begin = 1862, wave = 1880, done = 1860 }
local PANEL = "challenge"     -- the stats box on the left (hud.panel)

local function logf(fmt, ...) log("challenge: " .. string.format(fmt, ...)) end

local S              -- this run's state (fresh())
local active = false
-- the level was opened in the level editor (a test flight), not played from the menus. (Every custom level starts in
-- edit mode and plays after level_start, so level.playing() can't tell them apart.)
local function editorRun()
    local cur = level.current()
    return cur ~= nil and cur.editor == true
end

local function fresh()
    S = {
        clock = 0, wait = 0, phase = "start", at = 0, later = {},
        opts = C.options(), waveList = {}, waveIndex = 0, zones = {},
        objectives = {},          -- { id, handle, max, down }
        spawners = {},            -- this wave's spawner names
        walkers = {},             -- handle -> { fireAt, dead }
        ships = {},               -- handle -> { kind = "sd" | "tanker", dead, ... }: this wave's capital ships
        atats = {},               -- handle -> true: this run's AT-ATs (a new wave keeps them: their wreck blows up later)
        battles = {},             -- this wave's battle cards (core.wave_battles of)
        cones = {},               -- handle -> kind: the bonus cones up now
        powerCone = nil,          -- the POWER-UP cone up now (core.challenge powerSpots)
        power = nil,              -- the power-up taken (power_ups.lua): for the next wave, then on until its end
        spots = nil,              -- the placed bonus cones by kind (core.challenge bonusSpots), hidden between bonuses
        deaths = 0, kills = 0, over = false, counter = "",
        startClock = 0, wavesDone = 0,
    }
end
fresh()

local function later(sec, fn) S.later[#S.later + 1] = { t = S.clock + sec, fn = fn } end

local function announce(text, secs, voiceId, color)
    if not (hud and hud.announce) then return end
    local t = { text = text, secs = secs or 2, color = color }
    if voiceId and S.opts.voice == 1 then t.voice = voiceId end
    hud.announce(t)
end

local function alive(h)
    if not h then return false end
    local i = world.info(h)
    return i ~= nil and (i.health == nil or i.health > 0)
end

local function dist2(a, b)
    local dx, dy, dz = a.x - b.x, (a.y or 0) - (b.y or 0), a.z - b.z
    return dx * dx + dy * dy + dz * dz
end

-- ---- objectives ----
local function findObjectives()
    local list = {}
    for _, s in ipairs(world.spawned()) do
        if type(s.scripts) == "table" then
            for _, e in ipairs(s.scripts) do
                if e.name == C.SCRIPT then
                    local h = math.tointeger(s.handle) or s.handle
                    list[#list + 1] = { id = s.id, handle = h, max = world.get_max_health and world.get_max_health(h) or nil }
                    break
                end
            end
        end
    end
    S.objectives = list
    logf("%d objective(s)", #list)
end

local function objectivesUp()
    local n = 0
    for _, o in ipairs(S.objectives) do
        if not o.down then
            if alive(o.handle) then n = n + 1 else o.down = true logf("objective #%s down", tostring(o.id)) end
        end
    end
    return n
end

-- each objective's health for the stats box (2026-12-16: the floating bars over them went; their health is a row of the
-- box, flashing red when hit): read every STEP, o.hitAt the run's clock when it last lost health
local HIT_FLASH = 1.0  -- seconds a hit objective's row stays red (blinking)
local function objectiveHealth()
    for _, o in ipairs(S.objectives) do
        local info = not o.down and world.info(o.handle)
        if info and info.health then
            if not o.max or info.health > o.max then o.max = info.health end
            if o.health and info.health < o.health then o.hitAt = S.clock end
            o.health = info.health
        else
            o.health = 0
        end
    end
end

local function nearestObjective(p)
    local best, bd
    for _, o in ipairs(S.objectives) do
        if not o.down and alive(o.handle) then
            local i = world.info(o.handle)
            local d = i and dist2(i, p)
            if d and (not bd or d < bd) then best, bd = o, d end
        end
    end
    return best
end

-- ---- the end ----
local function bestKey()
    local c = level.current()
    return c and ("challenge_best_" .. c.id:gsub("[^%w_%.%-]", "_")):sub(1, 64) or nil
end

local function fmtTime(sec)
    sec = math.floor(sec + 0.5)
    return string.format("%d:%02d", sec // 60, sec % 60)
end

local pauseGoals  -- (the pause screen's objectives, below)
local clearCones  -- (the bonus cones and their names away, below)
local clearPower  -- (the POWER-UP cone away, below)
local function endPower(now)
    powerUps.stop(now)
    S.power = nil
end
-- an OBJECTIVE SHIELD's objective: a random one that still stands (nil: none)
local function shieldObjective()
    local up = {}
    for n, o in ipairs(S.objectives) do
        if not o.down and alive(o.handle) then up[#up + 1] = { n = n, o = o } end
    end
    return up[1] and up[math.random(#up)]
end
local ENDED = lang.get("SURVIVAL_ENDED")  -- (the pause menu's END CHALLENGE)
local function finish(won, why)
    if S.over then return end
    S.over = true
    clearCones()
    clearPower()
    endPower()
    if waveBattles.any() then  -- (or their next ones would still come)
        battleWhen.stop()
        wave.clear()
    end
    spawner.clear()
    local total = #S.waveList
    local up = objectivesUp()
    local time = S.clock - S.startClock
    logf("%s (%s): %d of %d waves, %d kills, %s", won and "WON" or "LOST", why or "", S.wavesDone, total, S.kills, fmtTime(time))
    if won then pauseGoals(true) end
    local wing = wingmen and wingmen.status and wingmen.status()
    -- the best result: more waves, then the shorter time
    local best = nil
    local k = bestKey()
    if k and data and data.get then
        local ok, v = pcall(data.get, k)
        if ok and type(v) == "string" then
            local w, t = v:match("^(%d+),(%d+)$")
            if w then best = { waves = tonumber(w), time = tonumber(t) } end
        end
        local mine = { waves = S.wavesDone, time = math.floor(time) }
        if not best or mine.waves > best.waves or (mine.waves == best.waves and mine.time < best.time) then
            pcall(data.set, k, string.format("%d,%d", mine.waves, mine.time))
            best = nil
            S.newBest = true
        end
    end
    if hud and hud.close_panel then hud.close_panel(PANEL) end
    announce(won and lang.get("SURVIVAL_COMPLETE") or (why or lang.get("SURVIVAL_FAILED")), END_DELAY, nil, not won and "red" or nil)
    later(END_DELAY, function()
        if editorRun() then
            if hud and hud.toast then hud.toast(lang.get("EDITOR_TEST", won and lang.get("SURVIVAL_COMPLETE") or why == ENDED and ENDED or lang.get("SURVIVAL_FAILED"))) end
            later(2, function() if level.playing() then level.stop() end end)
            return
        end
        -- the award screen has 13 texts (a stat takes two, a centred line one) and 8 lines: the stats this map uses,
        -- then TIME and BEST as stats too (2026-12-16: every line a white label and a gold value; no pickups line)
        local lines = {
            { lang.get("SURVIVAL_WAVES_SURVIVED"), string.format("%d / %d", S.wavesDone, total) },
            { lang.get("ENEMIES_DESTROYED"), S.kills },
        }
        if #S.objectives > 0 then lines[#lines + 1] = { lang.get("SURVIVAL_OBJECTIVES_LEFT"), string.format("%d / %d", up, #S.objectives) } end
        local lives = S.opts.lives > 0 and string.format("%d / %d", math.max(0, S.opts.lives - S.deaths), S.opts.lives)
        local friends = wing and wing.total and wing.total > 0 and string.format("%d / %d", wing.alive or 0, wing.total)
        if lives then lines[#lines + 1] = { lang.get("SURVIVAL_LIVES_LEFT"), lives } end
        if friends then lines[#lines + 1] = { lang.get("SURVIVAL_FRIENDLIES_LEFT"), friends } end
        local bestText = S.newBest and lang.get("SURVIVAL_NEW_BEST") or best and lang.get("SURVIVAL_BEST_WAVES", best.waves, fmtTime(best.time))
        if bestText and 2 * (#lines + 2) > 13 then  -- (no room for its own line: after the time)
            lines[#lines + 1] = { lang.get("TIME"), S.newBest and lang.get("SURVIVAL_TIME_NEW_BEST", fmtTime(time))
                                                or lang.get("SURVIVAL_TIME_BEST", fmtTime(time), bestText) }
        else
            lines[#lines + 1] = { lang.get("TIME"), fmtTime(time) }
            if bestText then lines[#lines + 1] = { lang.get("SURVIVAL_BEST"), bestText } end
        end
        local info = { title = won and lang.get("SURVIVAL_COMPLETE") or why == ENDED and ENDED or lang.get("SURVIVAL_FAILED"), lines = lines }
        if won then level.win(info) else level.lose(info) end
    end)
end

-- ---- walkers (ground zones) ----
local function wrapDeg(a) return (a + 180) % 360 - 180 end
-- the head's yaw (from the body's front) and pitch toward a point
local function headTo(st, eye, p)
    local dx, dy, dz = p.x - eye.x, p.y - eye.y, p.z - eye.z
    return wrapDeg(math.deg(math.atan(dx, dz)) - st.heading), math.deg(math.atan(dy, math.sqrt(dx * dx + dz * dz)))
end
local function inReach(st, eye, p)
    local yaw, pitch = headTo(st, eye, p)
    return math.abs(yaw) <= HEAD_YAW and pitch <= HEAD_UP and pitch >= -HEAD_DOWN
end
-- no ground between (p.radius: its bound sphere, met before its middle)
-- (a power-up's shield over the target is no hill: they fire at it)
local function clearLine(eye, p, target)
    local hit = world.raycast { from = { eye.x, eye.y, eye.z }, to = { p.x, p.y, p.z }, objects = false }
    return not hit or (target and powerUps.on_shield(target, hit.x, hit.y, hit.z)) or hit.distance >= math.sqrt(dist2(eye, p)) - (p.radius or 0)
end

local function walkerStep(h, w)
    if w.atat then  -- (down once it falls: it blows up on its own, atat_down below)
        local st = world.get_atat_state(h)
        if not st or st.state ~= "standing" then
            w.dead = true
            path.delete(w.path)
        end
        return
    end
    if not alive(h) then
        w.dead = true
        control.release(h)
        return
    end
    local i = world.info(h)
    if not i then return end
    local st, head = control.state(h), control.head(h)
    if not st then return end
    local eye = head and head.x and head or { x = i.x, y = i.y + 14, z = i.z }
    local pp = player.position()
    local o = nearestObjective(i)
    local oi = o and world.info(o.handle)
    local mid = oi and { x = oi.cx or oi.x, y = oi.cy or oi.y, z = oi.cz or oi.z, radius = oi.radius }
    if S.clock >= (w.sightAt or 0) then
        w.sightAt = S.clock + SIGHT_EVERY
        w.seesPlayer = pp and dist2(pp, i) < PLAYER_NEAR * PLAYER_NEAR and inReach(st, eye, pp) and clearLine(eye, pp)
        w.seesObjective = mid and clearLine(eye, mid, o.handle)
    end
    -- the player when it is near and they can hit it, else the objective (none left: the player)
    local aim = (w.seesPlayer or not mid) and pp or mid
    if not aim then return end
    local yaw, pitch = headTo(st, eye, aim)
    local up = pitch + (GUN_DROP[w.class] or 0)
    control.set_head(h, { yaw = yaw, pitch = up })
    -- on toward the objective all the while: to WALK_STOP short of it, nearer while a hill hides it
    if oi then
        local dx, dz = oi.x - i.x, oi.z - i.z
        local d = math.sqrt(dx * dx + dz * dz)
        local stop = w.seesObjective and WALK_STOP or WALK_CLOSE
        if d > stop + 40 then
            local k = (d - stop) / d
            local to = { x = i.x + dx * k, y = i.y, z = i.z + dz * k }
            local slow = powerUps.enemy_speed()
            if not w.to or w.slow ~= slow or math.abs(w.to.x - to.x) + math.abs(w.to.z - to.z) > 60 then
                w.to, w.slow = to, slow
                control.walk_to(h, to, slow ~= 1 and st.max_speed * slow or nil)
            end
        elseif w.to then
            w.to = nil
            control.walk_to(h, nil)
        end
    elseif w.to then
        w.to = nil
        control.walk_to(h, nil)
    end
    local clear
    if aim == mid then clear = w.seesObjective else clear = w.seesPlayer end
    if clear and dist2(aim, i) < FIRE_RANGE * FIRE_RANGE and S.clock >= (w.fireAt or 0) then
        if math.abs(wrapDeg(yaw - st.head_yaw)) < AIM_OFF and math.abs(up - st.head_pitch) < AIM_OFF then
            w.fireAt = S.clock + FIRE_EVERY
            weapon.fire(h, FIRE_SHOTS)
        end
    end
end

-- ---- capital ships (sky zones) ----
local actions = require("core.actions")

-- a tanker's straight path from where it is to the objective's middle (no objective: the player)
local function tankerAim(h, t)
    local i = world.info(h)
    if not i then return end
    local o = nearestObjective(i)
    local oi = o and world.info(o.handle)
    local to = oi and { x = oi.cx or oi.x, y = oi.cy or oi.y, z = oi.cz or oi.z } or player.position()
    if not to then return end
    t.target = o and o.handle or "player"
    t.reach = TANKER_REACH + (oi and oi.radius or 0) + (i.radius or 0)
    t.aimAt = S.clock
    path.new(t.path, { { i.x, i.y, i.z }, { to.x, to.y, to.z } })
    path.group(t.path, "_challenge")
    path.attach(h, t.path, TANKER_SPEED)
end

local function shipDone(h, t)
    t.dead = true
    if t.path then path.attach(h, nil) path.delete(t.path) end
end

-- a tanker on the objective: the objective takes the hit, the tanker blows up
local function tankerHit(h, t, i)
    shipDone(h, t)
    S.hitAt = S.clock  -- (world.damage lands next frame: the wave can't end, as won, before an objective it kills is down)
    local cx, cy, cz = i.cx or i.x, i.cy or i.y, i.cz or i.z
    if t.target ~= "player" then
        local o
        for _, ob in ipairs(S.objectives) do if ob.handle == t.target then o = ob end end
        local max = o and (o.max or (world.get_max_health and world.get_max_health(o.handle))) or 1000
        world.damage(t.target, math.max(1, math.floor(max * TANKER_HIT + 0.5)))
    end
    fx.blast { x = cx, y = cy, z = cz, radius = TANKER_BLAST.radius, damage = TANKER_BLAST.damage, owner = h }
    fx.effect("fighter_explosion", cx, cy, cz, { scale = 4, sound = true })
    world.explode(h)
    later(0.3, function() world.despawn(h) end)
    logf("tanker %s blew up on %s", tostring(h), tostring(t.target))
end

local function shipStep(h, t)
    if t.kind == "sd" then
        local b = t.bridge and world.info(t.bridge)
        if t.bridge and not (b and (b.health == nil or b.health > 0)) then
            shipDone(h, t)
            logf("star destroyer %s: bridge down", tostring(h))
            actions.run("blow_up", h, { dive = true })
        elseif not world.info(h) then
            shipDone(h, t)
        elseif S.clock >= (t.orderAt or 0) and ai and ai.attack then
            t.orderAt = S.clock + SD_ORDER_EVERY
            local o = nearestObjective(world.info(h))
            local targets = { "player" }
            if o then targets[2] = o.handle end
            for _, g in ipairs(t.guns) do
                if alive(g) then ai.attack(g, targets) end
            end
        end
        return
    end
    -- a tanker: shot down, or on its objective
    if not alive(h) then
        shipDone(h, t)
        logf("tanker %s shot down", tostring(h))
        return
    end
    local i = world.info(h)
    local tgt = t.target == "player" and player.position() or (t.target and world.info(t.target))
    local gone = t.target ~= "player" and not alive(t.target)
    if gone or (t.target == "player" and S.clock - (t.aimAt or 0) > 2) or (t.target == "player" and nearestObjective(i)) then
        tankerAim(h, t)  -- (its objective down: the next one; chasing the player: aimed again every 2 s)
        return
    end
    if tgt then
        local c = { x = tgt.cx or tgt.x, y = tgt.cy or tgt.y, z = tgt.cz or tgt.z }
        local ic = { x = i.cx or i.x, y = i.cy or i.y, z = i.cz or i.z }
        if dist2(c, ic) < t.reach * t.reach then tankerHit(h, t, i) end
    end
end

local function spawnShips(z, row, n)
    local count = math.min(row.count, C.MAX_SHIPS)
    local o = nearestObjective(z)
    local oi = o and world.info(o.handle)
    local to = oi or player.position() or { x = z.x, z = z.z + 1 }
    local yaw = math.deg(math.atan(to.x - z.x, to.z - z.z))
    local rx, rz = math.cos(math.rad(yaw)), -math.sin(math.rad(yaw))  -- (its right, flat)
    local sd = row.craft == C.STAR_DESTROYER
    local gap = sd and SD_GAP or TANKER_GAP
    local run = S
    for k = 1, count do
        local side = (k - (count + 1) / 2) * gap
        local x, zz = z.x + rx * side, z.z + rz * side
        local y = z.y
        if sd then
            local g = terrain and terrain.get_height and terrain.get_height(x, zz) or 0
            y = math.max(y, g + SD_HEIGHT)
        end
        S.shipsPending = (S.shipsPending or 0) + 1
        local ok, why = world.spawn {
            class = row.craft, x = x, y = y, z = zz, yaw = yaw, act = true, free = true,
            scripts = { { name = "spawner", spawner = "challenge" } },
            done = function(h, w)
                if run ~= S then if h then world.despawn(h) end return end
                S.shipsPending = math.max(0, S.shipsPending - 1)
                if not h then return logf("wave %d: no %s (%s)", n, C.craftName(row.craft), tostring(w)) end
                if not active or S.over then world.despawn(h) return end
                world.set_team(h, "enemy")
                if sd then
                    local t = { kind = "sd", guns = {} }
                    for _, p in ipairs(world.parts(h) or {}) do
                        if p.handle and not p.gone then
                            world.set_team(p.handle, "enemy")
                            if p.class == SD_BRIDGE then
                                t.bridge = p.handle
                                world.set_health(p.handle, SD_BRIDGE_HEALTH)
                            elseif SD_GUNS[p.class] then
                                t.guns[#t.guns + 1] = p.handle
                            end
                        end
                    end
                    if not t.bridge then logf("star destroyer %s has no bridge: it can't be brought down", tostring(h)) end
                    S.ships[h] = t
                else
                    world.set_health(h, TANKER_HEALTH)
                    local t = { kind = "tanker", path = "_challenge_tanker_" .. tostring(h) }
                    S.ships[h] = t
                    tankerAim(h, t)
                end
                logf("wave %d: %s %s up", n, C.craftName(row.craft), tostring(h))
            end,
        }
        if not ok then
            S.shipsPending = math.max(0, S.shipsPending - 1)
            logf("wave %d: can't spawn %s (%s)", n, C.craftName(row.craft), tostring(why))
        end
    end
end

local function spawnWalkers(z, row, n)
    for k = 1, row.count do
        local x = z.x + (math.random() - 0.5) * math.max(0, z.sx - 60)
        local zz = z.z + (math.random() - 0.5) * math.max(0, z.sz - 60)
        local gy = terrain and terrain.get_height and terrain.get_height(x, zz) or z.y
        local o = nearestObjective({ x = x, y = gy, z = zz })
        local oi = o and world.info(o.handle)
        local yaw = oi and math.deg(math.atan(oi.x - x, oi.z - zz)) or 0
        local run = S
        if row.craft == ATAT and not S.atatRules then
            S.atatRules = true
            stats.set("ground_atat", { StandingDamage = true })
        end
        S.walkersPending = (S.walkersPending or 0) + 1
        local ok, why = world.spawn {
            class = row.craft, x = x, y = gy, z = zz, yaw = yaw, act = true, free = true, ground = true,
            scripts = { { name = "spawner", spawner = "challenge" } },
            done = function(h, w)
                if run ~= S then if h then world.despawn(h) end return end
                S.walkersPending = math.max(0, S.walkersPending - 1)
                if not h then
                    logf("wave %d: no %s (%s)", n, C.craftName(row.craft), tostring(w))
                    return
                end
                if not active or S.over then world.despawn(h) return end
                world.set_team(h, "enemy")  -- (the player's other side: rebel for an imperial player)
                if row.craft == ATAT then
                    world.set_health(h, ATAT_HEALTH)
                    local name = "challenge_atat_" .. tostring(h)
                    local stop = { x = x, z = zz }
                    if oi then
                        local dx, dz = oi.x - x, oi.z - zz
                        local d = math.sqrt(dx * dx + dz * dz)
                        local k = d > ATAT_STOP and (d - ATAT_STOP) / d or 0
                        stop = { x = x + dx * k, z = zz + dz * k }
                    end
                    local sy = terrain and terrain.get_height and terrain.get_height(stop.x, stop.z) or gy
                    path.new(name, { { x, gy, zz }, { stop.x, sy, stop.z } })
                    path.attach(h, name, ATAT_SPEED)
                    S.walkers[h] = { atat = true, path = name }
                    S.atats[h] = true
                    return
                end
                control.take(h, { pitch_up = HEAD_UP + (GUN_DROP[row.craft] or 0), done = function(_, why2)
                    if why2 == "destroyed" and S.walkers[h] then S.walkers[h].dead = true end
                end })
                S.walkers[h] = { class = row.craft, fireAt = S.clock + 2 + math.random() * FIRE_EVERY }
            end,
        }
        if not ok then
            S.walkersPending = math.max(0, S.walkersPending - 1)
            logf("wave %d: can't spawn %s (%s)", n, C.craftName(row.craft), tostring(why))
        end
    end
end

-- ---- waves ----
local function sendWave(n)
    S.spawners = {}
    local zones = S.zones[n] or {}
    for zi, z in ipairs(zones) do
        local w = C.decodeWave(z.target)
        for ri, row in ipairs(w.rows) do
            if C.WALKERS[row.craft] then
                spawnWalkers(z, row, n)
            elseif C.CAPITALS[row.craft] then
                spawnShips(z, row, n)
            else
                local o = nearestObjective(z)
                local name = string.format("challenge_w%d_%d_%d", n, zi, ri)
                local craft = imperialPlayer() and REBEL_CRAFT[row.craft] or row.craft
                local ok, why = spawner.create {
                    name = name, craft = craft, group = row.count, total = row.groups, max_groups = row.groups,
                    every = GROUP_EVERY, place = "point", at = { x = z.x, y = z.y, z = z.z },
                    scatter = math.max(0, math.min(z.sx, z.sz) / 2 - 50), despawn = 0,
                    target = o and o.handle or "player", target_groups = row.groups,  -- (every group goes for the objective; the player only once none is left)
                }
                if ok then S.spawners[#S.spawners + 1] = name
                else logf("wave %d zone %s row %d: %s", n, z.name, ri, tostring(why)) end
            end
        end
    end
    logf("wave %d sent: %d zone(s), %d spawner(s)", n, #zones, #S.spawners)
end

local function enemiesLeft()
    local n = (S.walkersPending or 0) + (S.shipsPending or 0)
    for h, w in pairs(S.walkers) do
        if not w.dead then n = n + 1 end
    end
    for _, t in pairs(S.ships) do
        if not t.dead then n = n + 1 end
    end
    for _, name in ipairs(S.spawners) do
        local i = spawner.info(name)
        if i then
            n = n + (i.alive or 0) + math.max(0, (i.total or 0) - (i.made or 0)) * (i.group or 1)
        end
    end
    for _, c in ipairs(S.battles) do  -- (up, on their way in, or sure to come yet)
        if c.counts then n = n + wave.get_left(c.name) + (c.sure and not battleWhen.is_done(c.name) and waves.size(c.w) or 0) end
    end
    return n
end

-- wave events (2026-12-18): the mission graph's ON CHALLENGE WAVE n START / END timelines go off and every mod gets
-- events.on("challenge_wave_start" / "challenge_wave_end", fn(n, index, total, how)); n = the zones' WAVE number
local function waveEvent(at, how)
    local n = S.waveList[S.waveIndex]
    if not n or not (cutscene and cutscene.challenge_wave) then return end
    local ok, why = cutscene.challenge_wave(n, at, { index = S.waveIndex, total = #S.waveList, how = how })
    if not ok then logf("wave %d %s event: %s", n, at, tostring(why)) end
end

local function startWave()
    S.waveIndex = S.waveIndex + 1
    local n = S.waveList[S.waveIndex]
    S.walkers, S.ships = {}, {}
    S.battles = waveBattles.of(n, S.waveNumbers)
    if S.power then
        local p = S.power
        if p.what.objective and not alive(p.objective) then
            local other = shieldObjective()
            p.objective = other and other.o.handle
        end
        powerUps.start(p.what, p.objective)
    end
    sendWave(n)
    S.phase, S.at = "wave", S.clock
    waveEvent("start", S.waveIndex == #S.waveList and "final" or "")
end

-- before every wave (2026-12-18: "Next wave incoming, Ready? Begin!"): WAVE n INCOMING with the announcer's
-- "next wave incoming", READY?, BEGIN!, then the wave is sent
local function introWave()
    if S.over or S.phase == "intro" then return end
    clearPower()
    S.phase, S.at = "intro", S.clock
    local next = S.waveIndex + 1
    announce(next == #S.waveList and lang.get("SURVIVAL_FINAL_WAVE_INCOMING") or lang.get("SURVIVAL_WAVE_INCOMING", next), INCOMING_TIME, VOICE.wave)
    later(INCOMING_TIME, function() announce(lang.get("SURVIVAL_READY"), READY_TIME, VOICE.ready) end)
    later(INCOMING_TIME + READY_TIME, function() announce(lang.get("SURVIVAL_BEGIN"), 2, VOICE.begin) end)
    later(INCOMING_TIME + READY_TIME + FIRST_WAVE_DELAY, function()
        if not S.over and S.phase == "intro" then startWave() end
    end)
end

-- ---- the bonus ----
local KINDS = {
    health = { color = "green", text = lang.get("SURVIVAL_HEALTH_RESTORED"), label = lang.get("SURVIVAL_CONE_HEALTH"), hex = "#6EF078" },
    ammo = { color = "red", text = lang.get("SURVIVAL_AMMO_RESTORED"), label = lang.get("SURVIVAL_CONE_AMMO"), hex = "#FF6E5A" },
    repair = { color = "blue", text = lang.get("SURVIVAL_OBJECTIVES_REPAIRED"), label = lang.get("SURVIVAL_CONE_REPAIR"), hex = "#6EBEFF" },
}

-- (2026-12-20: no "BONUS: GREEN HEALTH ..." text; a name floating over each cone instead) hud.world_bar, label only
local LABEL_UP = 60
-- (%d: a handle is 46.0, but 46 once it has been a table key: tostring gave the label two names, and it never closed)
local function labelName(h) return string.format("bonus_%d", h) end
local function labelCone(h, kind)
    if not (hud and hud.world_bar) then return end
    local i = world.info(h)
    if not i then return end
    pcall(hud.world_bar, labelName(h), { x = i.x, y = i.y + LABEL_UP, z = i.z, label = KINDS[kind].label,
                                         color = KINDS[kind].hex, bar = false, range = SPOT_SHOW_RANGE })
end

local function isSpot(h)
    for _, list in pairs(S.spots or {}) do
        for _, sp in ipairs(list) do if sp.handle == h then return true end end
    end
    return false
end

-- the placed bonus cones off (hidden, no fly-through) or back as placed
local function showSpots(on)
    for _, list in pairs(S.spots or {}) do
        for _, sp in ipairs(list) do
            world.pickup(sp.handle, on and { on = true, rearm = true, show_range = 1000 } or { on = false })
        end
    end
end

function clearCones()
    for h in pairs(S.cones) do
        if hud and hud.close_world_bar then pcall(hud.close_world_bar, labelName(h)) end
        if isSpot(h) then world.pickup(h, { on = false }) else world.despawn(h) end
    end
    S.cones = {}
end

-- ---- the POWER-UP cone (2026-12-23) ----
-- Placed in the editor (never made by itself); an extra beside the three. Each time between waves one of them may show
-- (its CHANCE), until it is taken or the next wave comes.
function clearPower()
    local h = S.powerCone
    if not h then return end
    S.powerCone = nil
    if hud and hud.close_world_bar then pcall(hud.close_world_bar, labelName(h)) end
    world.pickup(h, { on = false })
end

local function offerPower()
    local list = S.powerSpots or {}
    if #list == 0 then return end
    local sp = list[math.random(#list)]
    local shows = math.random(100) <= sp.chance
    logf("power-up cone %s: %s (chance %d%%)", tostring(sp.id), shows and "shows" or "not this time", sp.chance)
    if not shows then return end
    S.powerCone = sp.handle
    world.pickup(sp.handle, { on = true, rearm = false, show_range = SPOT_SHOW_RANGE })
    C.paintPower(sp.handle)
    pcall(hud.world_bar, labelName(sp.handle), { x = sp.x, y = sp.y + LABEL_UP, z = sp.z, label = lang.get("SURVIVAL_CONE_POWER"),
                                                 color = "#B978FF", bar = false, range = SPOT_SHOW_RANGE })
end

local function takePower()
    clearPower()
    local target = shieldObjective()
    local what = powerUps.random(target ~= nil)
    S.power = { what = what, name = what.name }
    if what.objective then
        S.power.objective = target.o.handle
        if #S.objectives > 1 then S.power.name = lang.get("POWER_UP_SHIELD_N", target.n) end
    end
    announce(S.power.name, 2.5)
    -- its line, not over another one: when the announcer is free, and only before WAVE n INCOMING
    local id, tries = what.voice or powerUps.VOICE, 0
    local function say()
        if S.over or S.phase == "intro" or S.phase == "wave" or S.opts.voice ~= 1 then return end
        if S.phase == "break" and S.at + S.opts["break"] - S.clock < 2 then return end
        if voice.playing() then
            tries = tries + 1
            if tries < 12 then later(0.25, say) end
            return
        end
        voice.play(id)
        logf("power-up voice %d", id)
    end
    say()
    logf("power-up taken: %s (%s)", what.id, S.power.name)
end

local function giveBonus(kind)
    if kind == "health" then
        local _, max = player.get_health()
        if max then player.set_health(max) end
    elseif kind == "ammo" then
        local _, max = player.get_ammo()
        if max then player.set_ammo(max) end
    elseif kind == "repair" then
        for _, o in ipairs(S.objectives) do
            if not o.down and alive(o.handle) then
                local max = o.max or (world.get_max_health and world.get_max_health(o.handle))
                if max then world.set_health(o.handle, max) end
            end
        end
    end
    announce(KINDS[kind].text, 2)
    logf("bonus: %s", kind)
end

local function offerBonus()
    local p = player.position()
    if S.opts.bonus == "off" or not p then return false end
    local kinds = { "health", "ammo", "repair" }
    if S.opts.bonus == "random" then kinds = { kinds[math.random(3)] } end
    local yaw = math.rad(p.yaw or 0)
    local fx, fz = math.sin(yaw), math.cos(yaw)
    local rx, rz = fz, -fx
    local run = S
    for k, kind in ipairs(kinds) do
        local side = #kinds == 1 and 0 or (k - 2) * CONE_SIDE
        local list = S.spots and S.spots[kind] or {}
        local sp = #list > 0 and list[math.random(#list)]  -- (several of one colour: one of them, each time)
        if sp then
            world.pickup(sp.handle, { on = true, color = KINDS[kind].color, rearm = false, show_range = SPOT_SHOW_RANGE })
            S.cones[sp.handle] = kind
            labelCone(sp.handle, kind)
            local st = world.pickup(sp.handle)
            if type(st) == "table" then
                logf("bonus spot %s (%s): on %s, colour %s", tostring(sp.id), kind, tostring(st.on), tostring(st.color))
            end
        else world.spawn {
            class = 0x0A, x = p.x + fx * CONE_AHEAD + rx * side, y = p.y, z = p.z + fz * CONE_AHEAD + rz * side, act = true,
            done = function(h)
                if not h then return end
                if run ~= S or S.over or S.phase ~= "bonus" then world.despawn(h) return end
                world.pickup(h, { color = KINDS[kind].color, rearm = false, show_range = 3000 })
                S.cones[h] = kind
                labelCone(h, kind)
            end,
        } end
    end
    return true
end

events.on("pickup", function(h)
    if not active then return end
    if S.powerCone and h == S.powerCone then return takePower() end
    if not S.cones[h] then return end
    local kind = S.cones[h]
    clearCones()  -- (the one taken too: a spawned one goes, a placed one is turned off)
    giveBonus(kind)
    S.phase, S.at = "break", S.clock
end)

-- ---- every STEP ----
-- the stats box on the left (2026-12-13: "smaller, in its own nice looking box"): hud.panel, columns
local function statsPanel()
    local n = math.max(1, S.waveIndex)
    local up = objectivesUp()
    local label = function(t) return { text = t, color = "hud" } end
    local num = function(t, c) return { text = t, color = c or "white", align = "right" } end
    local rows = {
        { span = true, { text = lang.get("SURVIVAL_TITLE"), color = "orange" } },
        { label(lang.get("SURVIVAL_WAVE")), num(string.format("%d/%d", n, #S.waveList)) },
        { label(lang.get("SURVIVAL_ENEMIES")), num(tostring(S.phase == "wave" and enemiesLeft() or 0)) },
        { label(lang.get("SURVIVAL_KILLS")), num(tostring(S.kills)) },
    }
    if #S.objectives > 0 then
        rows[#rows + 1] = { label(lang.get("SURVIVAL_OBJECTIVES")), num(string.format("%d/%d", up, #S.objectives), up < #S.objectives and "red" or nil) }
        -- each objective's health: a bar and its percent; red, blinking, for HIT_FLASH after a hit (up to 12 rows)
        local room = 12 - #rows - (S.opts.lives > 0 and 1 or 0) - (S.power and 1 or 0) - 3  -- (TIME, NEXT WAVE, SKIP WAVE)
        for i, o in ipairs(S.objectives) do
            if i > room then break end
            local name = #S.objectives == 1 and lang.get("SURVIVAL_HEALTH") or lang.get("SURVIVAL_OBJECTIVE_N", i)
            if o.down then
                rows[#rows + 1] = { label(name), { icon = "bar", value = 0, color = "grey" }, num(lang.get("SURVIVAL_DOWN"), "red") }
            else
                local v = (o.max and o.max > 0 and o.health) and math.max(0, math.min(1, o.health / o.max)) or 1
                local hit = o.hitAt and S.clock - o.hitAt < HIT_FLASH
                local blinkOn = hit and math.floor((S.clock - o.hitAt) / STEP) % 2 == 0
                local c = blinkOn and "red" or (v < 0.3 and "red" or v < 0.6 and "yellow" or "green")
                rows[#rows + 1] = { label(name), { icon = "bar", value = v, color = c },
                                    num(string.format("%d%%", math.floor(v * 100 + 0.5)), blinkOn and "red" or nil) }
            end
        end
    end
    if S.opts.lives > 0 then
        local left = math.max(0, S.opts.lives - S.deaths)
        rows[#rows + 1] = { label(lang.get("SURVIVAL_LIVES")), num(tostring(left), left <= 1 and "red" or nil) }
    end
    if S.power then rows[#rows + 1] = { label(lang.get("SURVIVAL_POWER")), num(S.power.name, S.phase == "wave" and "orange" or "grey") } end
    rows[#rows + 1] = { label(lang.get("TIME")), num(fmtTime(math.floor(S.clock - (S.startClock or S.clock)))) }
    -- the countdown to the next wave (2026-12-18): through the bonus (its time left, then the break) and the break
    local left
    if S.phase == "bonus" then left = (S.at + BONUS_TIME + 2 - S.clock) + S.opts["break"]
    elseif S.phase == "break" then left = S.at + S.opts["break"] - S.clock end
    if left and S.waveIndex < #S.waveList then
        rows[#rows + 1] = { label(lang.get("SURVIVAL_NEXT_WAVE")), num(fmtTime(math.max(0, math.ceil(left))), "orange") }
    end
    if game.is_developer and game.is_developer() then  -- (developer mode only: the skip key)
        rows[#rows + 1] = { label("SKIP WAVE"), num("KEYPAD ENTER", "grey") }
    end
    return rows
end

-- the pause screen's objectives (level.set_objective): the run's goals, done (the tick) once met. Set when they
-- change; with a win every goal is met
pauseGoals = function(won)
    if not (level and level.set_objective) then return end
    local total, up = #S.waveList, objectivesUp()
    local goals = {
        { lang.get(total == 1 and "SURVIVAL_GOAL_SURVIVE_1" or "SURVIVAL_GOAL_SURVIVE_N", total, math.max(1, S.waveIndex)),
          won or S.wavesDone >= total },
    }
    if #S.objectives > 0 then
        goals[#goals + 1] = { lang.get("SURVIVAL_GOAL_PROTECT", up, #S.objectives), won }
    end
    if S.opts.lives > 0 then
        local left = math.max(0, S.opts.lives - S.deaths)
        goals[#goals + 1] = { lang.get("SURVIVAL_GOAL_LIVES", left), won }
    end
    local key = {}
    for _, g in ipairs(goals) do key[#key + 1] = g[1] .. (g[2] and "+" or "") end
    key = table.concat(key, "|")
    if key == S.goals then return end
    S.goals = key
    for n = 1, 5 do
        local g = goals[n]
        level.set_objective(n, g and { text = g[1], state = g[2] and "done" or "shown" } or { text = "" })
    end
end

local function showStats()
    pauseGoals(false)
    if not (hud and hud.panel) then return end
    local rows = statsPanel()
    local key = {}
    for _, row in ipairs(rows) do
        for _, p in ipairs(row) do key[#key + 1] = tostring(p.text or p.icon) .. (p.color or "") .. (p.value and string.format("%.3f", p.value) or "") end
    end
    key = table.concat(key, "|")
    if key == S.counter then return end
    S.counter = key
    hud.panel(PANEL, { anchor = "left", x = 12, y = 0, scale = 1.0, border = "orange", columns = true, rows = rows })
end

local function step()
    if S.over then return end
    -- lost?
    local up = objectivesUp()
    if #S.objectives > 0 then
        if up == 0 then return finish(false, lang.get("SURVIVAL_OBJECTIVES_DESTROYED")) end
        -- one down (not the last): the centre text, as BEGIN! (2026-12-13)
        if S.lastUp and up < S.lastUp then
            announce(up == 1 and lang.get("SURVIVAL_OBJECTIVE_DOWN_LAST") or lang.get("SURVIVAL_OBJECTIVE_DOWN"), 2.5, nil, "red")
            logf("an objective is down: %d of %d left", up, #S.objectives)
        end
        S.lastUp = up
    end
    objectiveHealth()
    if S.opts.lives > 0 and S.deaths >= S.opts.lives then return finish(false, lang.get("SURVIVAL_OUT_OF_LIVES")) end

    if S.phase == "wave" and powerUps.current() then
        local groups = {}
        for _, name in ipairs(S.spawners) do
            for _, g in ipairs(spawner.groups(name)) do groups[#groups + 1] = g end
        end
        for _, c in ipairs(S.battles) do
            for _, g in ipairs(c.w.battle == "red" and wave.get_groups(c.name) or {}) do groups[#groups + 1] = g end
        end
        powerUps.step(groups)
    end
    for h, w in pairs(S.walkers) do
        if not w.dead then walkerStep(h, w) end
    end
    for h, t in pairs(S.ships) do
        if not t.dead then shipStep(h, t) end
    end

    if S.phase == "wave" and S.clock - S.at > 2 and S.clock - (S.hitAt or -1) > STEP * 2 and enemiesLeft() == 0 then
        S.wavesDone = S.waveIndex
        logf("wave %d done", S.waveIndex)
        endPower()
        waveEvent("end", "cleared")
        if S.waveIndex >= #S.waveList then
            return finish(true)
        end
        announce(lang.get("SURVIVAL_WAVE_COMPLETED"), 2, VOICE.done)
        S.phase, S.at = "bonus", S.clock
        later(2, function()
            if S.over or S.phase ~= "bonus" then return end
            offerPower()
            if not offerBonus() then S.phase, S.at = "break", S.clock end
        end)
    elseif S.phase == "bonus" and S.clock - S.at > BONUS_TIME + 2 then
        clearCones()
        S.phase, S.at = "break", S.clock
    elseif S.phase == "break" and S.clock - S.at >= S.opts["break"] then
        introWave()
    end

    showStats()
end

local function begin()
    S.opts = C.options()
    if S.opts.mode ~= "survival" then
        logf("mode %s is not built yet: nothing runs", S.opts.mode)
        S.over = true
        return
    end
    local by, _ = C.waves()
    S.zones = by
    S.waveNumbers = waveBattles.numbers(by)
    for n in pairs(S.waveNumbers) do S.waveList[#S.waveList + 1] = n end
    table.sort(S.waveList)
    findObjectives()
    if #S.waveList == 0 then
        logf("no SURVIVAL WAVE trigger zones: nothing to send")
        if hud and hud.toast then hud.toast(lang.get("SURVIVAL_NO_WAVE_ZONES")) end
        S.over = true
        return
    end
    logf("survival: %d wave(s), %d objective(s), lives %d, break %d s, bonus %s", #S.waveList,
         #S.objectives, S.opts.lives, S.opts["break"], S.opts.bonus)
    S.startClock = S.clock
    if pause and pause.set_text then  -- (the abort row and its YES / NO page's title)
        pause.set_text("Main/Abort", lang.get("SURVIVAL_END"))
        pause.set_text("Abort/Abort", lang.get("SURVIVAL_END_ASK"))
        -- (2026-12-18: an editor test flight still showed ABORT MISSION: the training keys too, in case the host's are used)
        pause.set_text("Main/AbortTraining", lang.get("SURVIVAL_END"))
        pause.set_text("Abort/AbortTraining", lang.get("SURVIVAL_END_ASK"))
    end
    introWave()
end

-- (2026-12-18) the pause menu hides the centre text (BONUS: ... showed through PAUSED); it doesn't come back
events.on("pause_open", function()
    if active and hud and hud.close_announce then hud.close_announce() end
end)

-- the pause menu's END CHALLENGE, YES: the run ends here with its results (best saved), not a plain quit
events.on("pause_quit", function()
    if not active or S.over then return end
    finish(false, ENDED)
    return true
end)

events.on("player_died", function()
    if not active or S.over then return end
    S.deaths = S.deaths + 1
    logf("player down (%d)", S.deaths)
    endPower()
end)
events.on("craft_swapped", function()
    if active and S.power then endPower() end
end)

-- an AT-AT shot down: a blast on its body as it starts to fall (the player sees it is destroyed), the kill counted
-- then (its explosion later has no attacker), and it blows up once down
events.on("atat_fell", function(e)
    local w = S and S.walkers[e.handle]
    if not (w and w.atat) then return end
    w.dead = true
    path.delete(w.path)
    if active and not S.over and e.cause == "damage" then S.kills = S.kills + 1 end
    local x, y, z = world.get_node_position(e.handle, 0x99)
    if x then
        fx.effect("fighter_explosion", x, y, z, { scale = 3, sound = true })
        later(0.2, function() fx.effect("blast", x, y + 8, z, { scale = 2 }) end)
    end
end)
events.on("atat_down", function(e)
    if not (S and S.atats[e.handle]) then return end
    S.atats[e.handle] = nil
    world.atat_explode(e.handle)
end)

events.on("object_destroyed", function(class, byPlayer, enemy)
    if active and not S.over and byPlayer and enemy then S.kills = S.kills + 1 end
end)

local function stopRun()
    if S then
        clearCones()
        clearPower()
        endPower(true)
        showSpots(true)
        for _, sp in ipairs(S.powerSpots or {}) do
            world.pickup(sp.handle, { on = true, rearm = true, show_range = 1000 })
        end
        for h, w in pairs(S.walkers) do
            if w.atat then path.delete(w.path) else control.release(h) end
        end
        for h, t in pairs(S.ships) do
            if t.path then path.delete(t.path) end
        end
        if S.atatRules then stats.reset("ground_atat", "StandingDamage") end
    end
    if hud and hud.close_panel then hud.close_panel(PANEL) end
    if level and level.clear_objectives then level.clear_objectives() end
    if pause and pause.set_text then
        pause.set_text("Main/Abort", nil)
        pause.set_text("Abort/Abort", nil)
        pause.set_text("Main/AbortTraining", nil)
        pause.set_text("Abort/AbortTraining", nil)
    end
end

events.on("update", function(dt)
    dt = dt or 0
    local cur = level.current()
    local now = cur ~= nil and cur.type == "challenge" and level.playing()
    if now ~= active then
        if not now then stopRun() end
        active = now
        fresh()
        if active then
            logf("play starts (%s, %s)", cur.id, editorRun() and "editor test" or "mission")
            S.spots = C.bonusSpots()
            showSpots(false)
            S.powerSpots = C.powerSpots()
            for _, sp in ipairs(S.powerSpots) do world.pickup(sp.handle, { on = false }) end
            if #S.powerSpots > 0 then logf("%d placed power-up cone(s)", #S.powerSpots) end
            local n = 0
            for _, list in pairs(S.spots) do n = n + #list end
            if n > 0 then logf("%d placed bonus cone(s)", n) end
        end
    end
    if not active then return end
    if cutscene and cutscene.playing and cutscene.playing() then
        if S.phase == "start" then S.engineCut = true end  -- (the level played its entrance cutscenes itself)
        return
    end
    S.clock = S.clock + dt
    for i = #S.later, 1, -1 do
        local l = S.later[i]
        if S.clock >= l.t then
            table.remove(S.later, i)
            local ok, e = pcall(l.fn)
            if not ok then logf("timer: %s", tostring(e)) end
        end
    end
    if S.phase == "start" then
        if not (player.exists() and player.position()) then S.at = S.clock return end
        -- (2026-12-18: "IF a cutscene is added, play it first before spawning in") the level's entrance
        -- cutscenes first: real play plays them itself; an editor test flight plays none, so the challenge plays
        -- them here, one after another, before anything spawns
        if S.cuts == nil then
            S.cuts = {}
            -- (only when nothing played yet: the editor's REAL PLAY plays them itself, TEST FLIGHT doesn't)
            if editorRun() and not S.engineCut and cutscene and cutscene.entrance then S.cuts = cutscene.entrance() or {} end
            S.cutAt = 1
        end
        if S.cutAt <= #S.cuts then
            local n = S.cuts[S.cutAt]
            S.cutAt = S.cutAt + 1
            local ok, why = cutscene.play(n)
            logf("entrance cutscene %s: %s", tostring(n), ok and "playing" or tostring(why))
            S.at = S.clock
            return
        end
        -- then wait for control (the entrance cutscenes and the fly-in over: the mission graph's clock runs)
        if cutscene and cutscene.mission_time and cutscene.mission_time() == nil and S.clock - S.at < CONTROL_WAIT then
            S.ctrlAt = S.clock
            return
        end
        if S.clock - math.max(S.at, S.ctrlAt or S.at) < START_DELAY then return end
        S.phase = "begin"
        begin()
        return
    end
    S.wait = S.wait - dt
    if S.wait > 0 then return end
    S.wait = STEP
    step()
end)

-- Developer: skip to the next wave (Keypad Enter, 2026-12-18: one key, shown in the challenge box). In a wave its enemies go (no kills counted); in the
-- bonus or the break the next wave starts at once; the last wave skipped wins the run.
local function skipWave()
    if not active or S.over then return end
    if S.phase == "wave" then
        for _, name in ipairs(S.spawners) do spawner.remove(name, true) end
        S.spawners = {}
        for h, w in pairs(S.walkers) do
            if w.atat then path.delete(w.path) else control.release(h) end
            if not w.dead then world.despawn(h) end
        end
        S.walkers, S.walkersPending = {}, 0
        for h, t in pairs(S.ships) do
            if t.path then path.delete(t.path) end
            if not t.dead then world.despawn(h) end
        end
        S.ships, S.shipsPending = {}, 0
        S.battles = {}  -- (battle_when.lua takes them away at the wave's end event)
        S.wavesDone = S.waveIndex
        logf("wave %d skipped", S.waveIndex)
        endPower()
        waveEvent("end", "skipped")
        if S.waveIndex >= #S.waveList then return finish(true) end
    elseif S.phase == "bonus" or S.phase == "break" then
        clearCones()
        logf("break skipped")
    else
        return
    end
    introWave()
end
if game.is_developer() then
    input.bind("challenge_skip_wave", { key = "Keypad Enter", label = "Challenge: skip to the next wave", editor = true }, skipWave)  -- (editor: also while the free camera has the keyboard)
end

-- opened in the editor, the level starts in edit mode (not playing); played from the menus it is playing at once

events.on("level_end", function()
    stopRun()
    active = false
    fresh()
end)

return {}
