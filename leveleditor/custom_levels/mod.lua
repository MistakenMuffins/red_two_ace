-- Custom Levels: CUSTOM MISSIONS on the main menu opens the Custom Missions room (the mission select room
-- without its mission grid, missions.open_room) and lists every level pack the switched-on mods have (a folder levels\<name>\ with a
-- level.json in a mod) in a window in the middle. A starts the one you pick (level.load), B goes back
-- to the main menu (missions.leave). A level runs inside its host stage (level.json "host").
--
--
-- This mod also owns the Blank Test Level (levels\blank). Its mission script is
-- levels\blank\scripts\mission.lua: it returns a function that runs when the level starts.
--
-- Edit level.json or the scripts while the game runs, then Ctrl+R in the menus.
-- debug\lua.log and the session log (tags "level", "missions") say what happened.

local WINDOW = "custom_missions"


-- (2026-12-20) a mission clicked: the list slides out to the left while its description stays, then the same
-- window turns detail (ui.window detail): the description moves to the middle and grows, PLAY MISSION / OPTIONS /
-- BACK in its foot. OPTIONS does nothing yet. BACK: the list again (the description shrinks back beside it).
local after = nil  -- { t = seconds left, fn }: the next screen once the list has slid out
events.on("update", function(dt)
    if not after then return end
    after.t = after.t - (dt or 0.016)
    if after.t <= 0 then
        local fn = after.fn
        after = nil
        fn()
    end
end)

local openList
local listDef = nil  -- the list window's last table (leave = true slides it out)

-- the mods a mission ships, and the ones it wants from the player's mods folder that aren't running
local function modsOf(lv)
    local has, lines = {}, {}
    for _, m in ipairs(level.get_mods and level.get_mods(lv.id) or {}) do
        local name = m.name .. ((m.version or "") ~= "" and (" " .. m.version) or "")
        if m.source == "map" then has[#has + 1] = name
        elseif m.source == "off" then lines[#lines + 1] = lang.get("MOD_SWITCHED_OFF", name)
        elseif m.source == "missing" then lines[#lines + 1] = lang.get("MOD_MISSING", name) end
    end
    if #has > 0 then table.insert(lines, 1, lang.get("INCLUDES_MODS", table.concat(has, ", "))) end
    return #lines > 0 and ("\n\n" .. table.concat(lines, "\n")) or ""
end

local function infoOf(lv)
    return ((lv.description or "") ~= "" and lv.description or lang.get("NO_DESCRIPTION"))
        .. ((lv.author or "") ~= "" and ("\n\n" .. lang.get("BY_AUTHOR", lv.author)) or "")
        .. modsOf(lv)
end

local function openDetail(lv)
    local info, img = infoOf(lv), lv.thumbnail
    local function back() openList() end
    ui.window(WINDOW, {
        title = string.upper(lv.name),
        anchor = "center",
        style = "hologram",
        title_top = true,
        detail = true,
        hint = { select = lang.get("HINT_SELECT"), back = lang.get("HINT_BACK") },
        size = 1.5,
        columns = 3,
        items = {
            { text = lang.get("PLAY_MISSION"), info = info, image = img, on_select = function()
                ui.close(WINDOW)
                local ok, why = level.load(lv.id)
                if not ok then
                    print("level.load failed: " .. tostring(why))
                    openList()
                end
            end },
            { text = lang.get("OPTIONS"), info = info, image = img, on_select = function() end },  -- (to come)
            { text = lang.get("BACK"), info = info, image = img, on_select = back },
        },
        on_cancel = back,
    })
end

local function pick(lv)
    if after then return end
    if listDef then
        listDef.leave, listDef.busy = true, true
        ui.window(WINDOW, listDef)
    end
    after = { t = 0.28, fn = function() openDetail(lv) end }
end

openList = function()
    after = nil
    local items = {}
    for _, lv in ipairs(level.list()) do
        if lv.listed == "hidden" then goto continue end  -- (LEVEL > SETTINGS: LISTED HIDDEN)
        local label = string.upper(lv.name)
        if lv.error then label = label .. " " .. lang.get("BROKEN") end
        items[#items + 1] = {
            text = label,
            -- the level's own description, author and thumbnail (SAVE in the level editor writes thumbnail.png)
            info = infoOf(lv),
            image = lv.thumbnail,
            text_color = lv.type == "challenge" and "#FF9A1E" or nil,  -- (challenge maps in orange, 2026-12-13)
            disabled = lv.error ~= nil,
            on_select = function() pick(lv) end,  -- (its own screen first, 2026-12-20)
        }
        ::continue::
    end
    if #items == 0 then
        items[1] = { text = lang.get("NO_CUSTOM_MISSIONS"), disabled = true }
        print("no level packs found (mods\\<mod>\\levels or leveleditor\\<tool>\\levels\\<name>\\level.json)")
    end
    items[#items + 1] = { text = lang.get("BACK"), cancel = true }
    listDef = {
        title = lang.get("CUSTOM_MISSIONS"),
        anchor = "center",
        style = "hologram",
        title_top = true,          -- the title over the room, where the game's "SELECT MISSION" is
        hint = { select = lang.get("HINT_START"), back = lang.get("HINT_BACK") },  -- (pad: A START B BACK; mouse: CLICK / RIGHT CLICK; 2026-12-11)
        size = 1.5,
        min_rows = 6,
        columns = 1,
        items = items,
        on_cancel = function()
            ui.close(WINDOW)
            missions.leave()
        end,
    }
    ui.window(WINDOW, listDef)
end

-- (QUIT from a mission with mods of its own: every mod was loaded again, open_room's function went with the old ones)
if missions.on_room then missions.on_room(function() openList() end) end

-- (on the main menu only while a mod in the mods folder has a mission for the room: the built-in tools' own levels, such
-- as the Blank Test Level, don't count)
local function anyMission()
    for _, lv in ipairs(level.list()) do
        if not lv.core and lv.listed ~= "hidden" then return true end
    end
    return false
end

menu.extend("main", {
    text = lang.get("CUSTOM_MISSIONS"),
    visible = anyMission,
    on_select = function()
        local ok, why = missions.open_room(openList)
        if not ok then print("missions.open_room failed: " .. tostring(why)) end
    end,
})


-- The level's own script: levels\<folder>\scripts\mission.lua, for the levels in this mod.
events.on("level_start", function(lv)
    print("level_start: " .. lv.id .. " (" .. lv.name .. "), sky " .. sky.shown())
    -- (the level's music, level.json "music": the engine plays it, custom_level.cpp musicFrame)
    if lv.mod ~= mod.name then return end
    local ok, run = pcall(require, "levels." .. lv.folder .. ".scripts.mission")
    if not ok then
        print("no mission script for " .. lv.id .. ": " .. tostring(run))
        return
    end
    if type(run) == "function" then run(lv) end
end)

events.on("level_end", function(id)
    print("level_end: " .. id)
end)


events.on("level_play", function(id) print("level_play: " .. id) end)
events.on("level_stop", function(id) print("level_stop: " .. id) end)
events.on("player_died", function(lives)
    if level.current() and level.playing() then print("player_died in " .. level.current().id .. ": respawning at the start") end
end)

-- Won / lost: level.win() / level.lose() end the level on the custom award screen (its one row goes back where the
-- level came from). Test keys while a custom level runs: Left Ctrl + Left Shift + W wins, + X loses.
if (game.is_developer and game.is_developer()) then  -- (test keys: developer mode only, F1 > GAMEPLAY > DEVELOPER)
input.bind("level_win_test", { key = "Left Ctrl + Left Shift + W", label = "Custom level: win (test)", editor = true }, function()
    if not level.current() then return end
    local ok, why = level.win({
        title = "MISSION COMPLETE",
        lines = { "A TEST OF THE AWARD SCREEN", { "ENEMIES DESTROYED", 42 }, { "SHOT ACCURACY", "87%" }, { "TIME", "3:25" } },
    })
    if not ok then print("level.win: " .. tostring(why)) end
end)
input.bind("level_lose_test", { key = "Left Ctrl + Left Shift + X", label = "Custom level: lose (test)", editor = true }, function()
    if not level.current() then return end
    local ok, why = level.lose({ title = "MISSION FAILED", lines = { { "ENEMIES DESTROYED", 7 } } })
    if not ok then print("level.lose: " .. tostring(why)) end
end)
end
