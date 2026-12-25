-- WINGMAN ORDERS (2026-12-18, thread "Fix Empire-side wingmen in custom levels"): the d-pad wingman menu's two ATTACK
-- pages in every played custom level, for either side. The original levels fill RIGHT (their TIEs) and LEFT (their
-- guns) from their own level records (WingmanPagesFromRecords? 7FCD1198); a custom level has none, so its menu had
-- only FORM UP / LEAVE. Here:
--   RIGHT: every enemy fighter (the player's enemies only: team at craft +8), label TIEs (Rebel) / ATTACK (Empire)
--   LEFT:  every other enemy (walkers, guns, capital ships, ...), label GUNS
-- Flying for the Empire (level.json player.side "imperial" / player.set_team) the menu also gets the Imperial pilots'
-- voices, the Vader levels' own lines (l16 / l17 script action A27); the Rebels' levels set theirs by script, a custom
-- level has none, so a Rebel custom level stays silent as before.
-- A level's own order lines (LEVEL > ORDER VOICES, level.json editor_data "order_voices", core.order_voices; 2026-12-23)
-- win over the side's default, for either side.
-- A mod or level script that sets its own page (wingmen.set_page) or voices (wingmen.set_order_voices) keeps them:
-- this only fills a side nobody set. Edit the lists below and press Ctrl+R.

local STEP = 0.5  -- seconds between looks
local orderVoices = require("core.order_voices")

-- fighters and small craft: X-wing .. TIEs (0x23-0x27), the landers / shuttles / bombers (0x6C-0x74), the wingman
-- crafts (0x77-0x7C)
local FIGHTERS = {}
for c = 0x23, 0x27 do FIGHTERS[#FIGHTERS + 1] = c end
for c = 0x6C, 0x74 do FIGHTERS[#FIGHTERS + 1] = c end
for c = 0x77, 0x7C do FIGHTERS[#FIGHTERS + 1] = c end
-- never a LEFT target: the fighters, the invisible flight group leader (OBJflock 0x87), 0x76 and 0x0A
local NOT_GROUND = {0x87, 0x76, 0x0A}
for _, c in ipairs(FIGHTERS) do NOT_GROUND[#NOT_GROUND + 1] = c end

-- the Imperial pilots (voice ids as voice.play): {player's order, wingman's reply}
local IMPERIAL_VOICES = {
    ask = 696,               -- "What do you order, Lord Vader?"
    form_up = {2871, 750},   -- "Stay on my wing." / "Forming on your wing, my lord."
    right = {2866, 751},     -- "Attack their fighters!" / "Affirmative. Attacking their fighters."
    leave = {2879, 695},     -- "Break formation and disengage." / "Returning to the hangar."
    left = {2872, 754},      -- "Attack the rebel ground targets." / "Moving to attack the ground units."
}

local wait = 0
local lastSet = nil  -- (core.order_voices text)
local mine = {}  -- what this script set this mission: right / left / voices = the side it was set for

local function setPages(team)
    local right = {label = team == "imperial" and "attack" or "ties", classes = FIGHTERS, enemies = true}
    local left = {label = "guns", not_classes = NOT_GROUND, enemies = true}
    for side, page in pairs({right = right, left = left}) do
        local now = wingmen.get_page(side)
        -- (nobody's page, or ours from the other side: set it)
        if now == nil or (mine[side] and mine[side] ~= team) then
            local ok, why = wingmen.set_page(side, page)
            if ok then mine[side] = team else log("wingman_orders: " .. side .. " page: " .. tostring(why)) end
        end
    end
end

local function setVoices(team)
    local now = wingmen.get_order_voices()
    -- the level's own lines (any side): set once, kept while nobody else changed them
    -- (lastSet: the lines this script wrote last, kept over a new mission, so an edited set or a PLAY after editing
    -- replaces ours but never a mod's own)
    local own = orderVoices.read()
    if own then
        local want, have = orderVoices.encode(own), now and orderVoices.encode(now)
        if want ~= have and (now == nil or mine.voices ~= nil or have == lastSet) then
            if wingmen.set_order_voices(own) then mine.voices, lastSet = "level", want end
        end
        return
    end
    if team == "imperial" then
        if now == nil or mine.voices == "rebel" or mine.voices == "level" then
            if wingmen.set_order_voices(IMPERIAL_VOICES) then mine.voices = team end
        end
    elseif mine.voices ~= nil then  -- (switched back to the Rebels, or the level's lines went: ours go)
        wingmen.set_order_voices(nil)
        mine.voices = nil
    end
end

events.on("update", function(dt)
    wait = wait - (dt or 0)
    if wait > 0 then return end
    wait = STEP
    if not (wingmen and wingmen.get_page and level.current()) then return end
    local team = player.get_team()
    if team ~= "rebel" and team ~= "imperial" then return end
    -- (a new mission cleared every page: ours went with them)
    if mine.right and wingmen.get_page("right") == nil then mine = {} end
    setPages(team)
    setVoices(team)
end)
events.on("level_end", function() mine = {} end)
events.on("level_start", function() mine = {} end)
events.on("level_play", function() mine = {} end)
