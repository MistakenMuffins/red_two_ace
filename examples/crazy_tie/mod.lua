-- Crazy TIE: the sample mod. Read API\MODDING-GUIDE.md alongside it.
-- In every mission one TIE fighter flies at twice the speed and goes straight for you, pass after pass.
-- Shoot it down and another one comes a few seconds later.
-- Uses only the Lua API: events.on, world.spawn, world.flock, ai.attack, world.set_speed_scale, timer, hud, settings.

log(("%s %s loaded"):format(mod.title, mod.version))

local group = nil     -- the TIE's flight group while it flies (a handle)
local born = 0        -- when it was made (timer.time)
local waiting = false -- a new one is on its way
local watch = nil     -- the timer that checks on it

-- The TIE is a flight group of one: the game's own invisible group leader (class 0x87) with one TIE fighter.
-- The game's AI flies a fighter well only in a group; the group's attack order then sends it after you.
local function spawnTie()
    waiting = false
    if group or not player.position() then return end  -- (one at a time; none outside a mission)
    world.spawn {
        class = 0x87,
        flock = { craft = enemy_ships.TIE_FIGHTER, count = 1 },
        distance = 2000,  -- in front of you
        act = true,       -- the game's AI flies it at once
        done = function(h, why)
            if not h then
                log("no TIE: " .. tostring(why))
                return
            end
            group, born = h, timer.time()
            -- the whole group flies and turns this many times as fast
            local ok, err = world.set_speed_scale(h, settings.get("speed"))
            if not ok then log("speed: " .. tostring(err)) end
            -- the game's own attack order: the group goes after you and gives you to its fighter
            ok, err = ai.attack(h, "player")
            if not ok then log("attack: " .. tostring(err)) end
            hud.toast("CRAZY TIE INBOUND")
        end,
    }
end

local function nextTie()
    if waiting then return end
    waiting = true
    timer.after(settings.get("respawn_secs"), spawnTie)
end

-- true while the group still has its fighter
local function flying()
    local f = world.flock(group, { quiet = true })
    if not f then return false end
    return f.alive > 0 or timer.time() - born < 2  -- (the fighter may still be coming in)
end

-- Your craft appears (a mission or its next part starts, or you fly again after a death): check on the TIE
-- twice a second, and send one when none is flying. (Timers made in a mission run on game time and end with it.)
events.on("mission_start", function()
    if group and not world.flock(group, { quiet = true }) then group = nil end  -- (gone with the last mission)
    waiting = false
    if not group then nextTie() end
    if watch then timer.cancel(watch) end
    watch = timer.every(0.5, function()
        if group and not flying() then  -- shot down or crashed
            world.despawn(group)         -- (the empty group's leader)
            group = nil
            hud.toast("CRAZY TIE DOWN")
            nextTie()
        end
    end)
end)
