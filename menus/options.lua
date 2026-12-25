-- The Options screen (screen 6), built by Lua instead of the game's own code. It is made to match
-- the original exactly: the same text, places, background, sounds and animations.
--
--   Compare: press Ctrl+O in the menus to switch between this and the game's own Options.
--   Turn off: rename this file to _options.lua (the game's own Options screen comes back).
--   Edit:     change this file while the game runs and press Ctrl+R to see it.
--   If this file has an error, the game's own Options is used and the error is in debug\lua.log.
--
-- Each row's text sits on a point (a "node") of the 3D backdrop, so it unfolds when the screen
-- opens and folds away when you leave. Its spinning icon sits on another node (icon_node).

menu.replace("options", {
    -- The 3D backdrop behind the screen (the game's three layer numbers for Options).
    backdrop = { 6, 11, 24 },

    -- The title, in gold: the game's own text "OPTIONS", on node 3.
    title_key = "FrntEnd_opts_main_options", -- FrntEnd_opts_main_options
    title_node = 3,

    -- B (or BACK) goes back to the main menu, with OPTIONS (its 2nd row) selected there.
    parent = "main",
    parent_row = 2,

    -- Choosing a row also changes the background movie clip, as the game's Options does.
    new_clip_on_select = true,

    -- Up on the first row goes to the last and down on the last to the first (2026-11-29).
    -- The game's own screen stops at the ends instead: wrap = false does that.
    wrap = true,

    -- Leaving: the settings are saved to the memory card if any changed (as the game does).
    on_back = function()
        game.save_settings()
    end,

    items = {
        { key = "FrntEnd_opts_main_rogueLeaders",    node = 4,  icon_node = 5,  go = "rogue_leaders" },
        { key = "FrntEnd_opts_main_passcodes",       node = 6,  icon_node = 7,  go = "passcodes" },
        { key = "FrntEnd_opts_main_gameSettings",    node = 8,  icon_node = 9,  go = "game_settings" },
        { key = "FrntEnd_opts_main_videoSettings",   node = 10, icon_node = 11, go = "video_settings" },
        { key = "FrntEnd_opts_main_soundSettings",   node = 12, icon_node = 13, go = "sound_settings" },
        { key = "FrntEnd_opts_main_specialFeatures", node = 14, icon_node = 15, go = "special_features" },
        { key = "FrntEnd_opts_main_back",            node = 16, icon_node = 17, is_back = true },
    },
})
