-- What the level editor's battle cards set off (2026-12-24; core.waves "clips"): a voice line, a sound, a song, a text or the player healed, when
-- the first ships of a card arrive, when they are all destroyed or when so many of them are. Each once a play; one that comes
-- again and again: with its first group. They wait for the player to have control and for a cutscene to end, not for the mission graph: a map without
-- mission events has them too.
--
--   local clips = require("battle_clips")
--   clips.look(name, w)     ten times a second for each battle card (w: waves.decode) while the clock runs
--   clips.play(w)          all of a card's on its own (core.waves "cue"), now
--   clips.reset()           a play begins or ends: the texts go, and the song one of them began in the level editor

local wave = require("wave")
local happened = require("battle_events")

local M = {}
local PANEL = "battle_text"
local WIDE = 44                      -- a text's line: letters at most
local MAX_LINES = 4                  -- ... and lines
local MAX_TEXTS = 3                  -- texts at once
local SECONDS, A_LETTER = 3, 0.06    -- a text stays this long, and so much longer for each letter
local FADE = 2                       -- seconds from one song to the next

local played = {}    -- zone name -> { [its clip's number] = true }
local texts = {}     -- shown now: { rows, left = seconds }
local song = false   -- a card began a song

local function wrap(text)
    local rows, row = {}, ""
    for word in tostring(text):gmatch("%S+") do
        if row ~= "" and utf8.len(row .. " " .. word, 1, -1, true) > WIDE then
            rows[#rows + 1], row = row, word
        else
            row = row == "" and word or row .. " " .. word
        end
    end
    if row ~= "" then rows[#rows + 1] = row end
    while #rows > MAX_LINES do table.remove(rows) end
    return rows
end
local function draw()
    if #texts == 0 then return hud.close_panel(PANEL) end
    local rows = {}
    for _, t in ipairs(texts) do
        for _, r in ipairs(t.rows) do rows[#rows + 1] = { { text = r, color = "white" } } end
    end
    hud.panel(PANEL, { anchor = "bottom", align = "center", x = 0, y = 110, scale = 1.3, rows = rows })  -- (over the subtitles)
end

local function play(c)
    if c.what == "" then return end
    local n = math.tointeger(tonumber(c.what))
    if c.kind == "voice" and n then voice.play(n)
    elseif c.kind == "sound" and n then sfx.play(n)
    elseif c.kind == "music" and music[c.what] then
        song = true
        music.set(music[c.what], { fade = FADE })
    elseif c.kind == "heal" then
        local hp, full = nil, nil
        if player.exists() then hp, full = player.get_health() end
        local to = full and math.floor(full * math.min(100, n or 100) / 100)
        if hp and hp > 0 and hp < to then player.set_health(to) end
    elseif c.kind == "text" then
        if #texts >= MAX_TEXTS then table.remove(texts, 1) end
        texts[#texts + 1] = { rows = wrap(c.what), left = SECONDS + A_LETTER * #c.what }
        draw()
    end
end
local function try(c)
    local ok, why = pcall(play, c)
    if not ok then log("battle: " .. c.kind .. " " .. c.what .. ": " .. tostring(why)) end
end
function M.play(w)
    for _, c in ipairs(w.clips) do try(c) end
end

function M.look(name, w)
    if #w.clips == 0 or not wave.is_sent(name) then return end
    local p = played[name] or {}
    played[name] = p
    for i, c in ipairs(w.clips) do
        if not p[i] and (not c.gone or c.n and happened.killed(name, c.n) or not c.n and happened.destroyed(name)) then
            p[i] = true
            try(c)
        end
    end
end

function M.reset()
    if #texts > 0 then
        texts = {}
        draw()
    end
    local cur = level.current()
    if song and cur and cur.editor and music.stop then music.stop() end  -- (back in the editor it would go on)
    played, song = {}, false
end

events.on("update", function(dt)
    if #texts == 0 then return end
    local n = #texts
    for i = n, 1, -1 do
        texts[i].left = texts[i].left - (dt or 0)
        if texts[i].left <= 0 then table.remove(texts, i) end
    end
    if #texts ~= n then draw() end
end)

return M
