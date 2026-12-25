-- The Game Settings screen (screen 9), built by Lua instead of the game's own code. It is made to
-- match the original exactly: the same text, places, background, sounds and animations.
--
--   Compare: press Ctrl+O in the menus to switch between this and the game's own Game Settings.
--   Turn off: rename this file to _game_settings.lua (the game's own screen comes back).
--   Edit:     change this file while the game runs and press Ctrl+R to see it.
--   If this file has an error, the game's own screen is used and the error is in debug\lua.log.
--
-- Each of the six settings is one row showing ON or OFF. The game has two texts for each
-- ("COCKPIT VIEW: ON" and "COCKPIT VIEW: OFF" in its own words) in the same place, and shows the
-- one that matches the setting. A, left or right switches it (the select sound, no flash).

-- One setting row: its ON and OFF text keys, on a node of the 3D backdrop, and the option it
-- switches (settings.get_game / settings.set_game). The OFF text is white, as the game draws it.
local function setting(name, keyName, node)
    return {
        node = node,
        choices = {
            { key = "FrntEnd_opts_gameSettings_" .. keyName .. "On" },
            { key = "FrntEnd_opts_gameSettings_" .. keyName .. "Off", color = { 255, 255, 255, 255 } },
        },
        -- which text is shown: 1 = ON, 2 = OFF
        value = function()
            return settings.get_game(name) and 1 or 2
        end,
        -- A, left or right: the other value (the settings are saved when you leave Options)
        on_change = function(step)
            settings.set_game(name, not settings.get_game(name))
        end,
    }
end

menu.replace("game_settings", {
    -- The 3D backdrop behind the screen (the game's three layer numbers for Game Settings).
    backdrop = { 9, 12, 24 },

    -- The title, in gold: the game's own text "GAME SETTINGS", on node 1.
    title_key = "FrntEnd_opts_gameSettings_gameSettings",
    title_node = 1,

    -- B (or BACK) goes back to Options, with GAME SETTINGS (its 3rd row) selected there.
    parent = "options",
    parent_row = 3,

    -- Up on the first row goes to the last and down on the last to the first, as the other Lua
    -- screens (the game's own screen stops at the ends: wrap = false does that).
    wrap = true,

    items = {
        setting("cockpit",   "cockpit",   2),
        setting("enemy_cam", "enemyCam",  4),
        setting("roll",      "roll",      6),
        setting("level",     "level",     8),
        setting("crosshair", "crosshair", 10),
        setting("rumble",    "rumble",    12),
        -- RESTORE DEFAULTS asks first (the game's own question screen, shown over this one).
        { key = "FrntEnd_opts_gameSettings_restoreDefault", node = 16, flash = false, go = "game_settings_defaults" },
        -- BACK: A on it plays the select sound (B plays the back sound), as the game does.
        { key = "FrntEnd_opts_gameSettings_back", node = 14, is_back = true, sound = sfx.SELECT },
    },
})
