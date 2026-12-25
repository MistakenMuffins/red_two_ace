-- The Sound Settings screen (screen 15), built by Lua instead of the game's own code. It is made
-- to match the original exactly: the same text, places, background, sounds and animations.
--
--   Compare: press Ctrl+O in the menus to switch between this and the game's own Sound Settings.
--   Turn off: rename this file to _sound_settings.lua (the game's own screen comes back).
--   Edit:     change this file while the game runs and press Ctrl+R to see it.
--   If this file has an error, the game's own screen is used and the error is in debug\lua.log.
--
-- The three volume rows open the game's own volume slider. MONO / STEREO is one row showing one
-- of its two texts; A, left or right switches it.

menu.replace("sound_settings", {
    -- The 3D backdrop behind the screen (the game's three layer numbers for Sound Settings).
    backdrop = { 11, 11, 24 },

    -- The title, in gold: the game's own text "SOUND SETTINGS", on node 4.
    title_key = "FrntEnd_opts_soundSettings_soundSettings",
    title_node = 4,

    -- B (or BACK) goes back to Options, with SOUND SETTINGS (its 5th row) selected there.
    parent = "options",
    parent_row = 5,

    -- Up on the first row goes to the last and down on the last to the first (wrap = false: the
    -- game's way, stopping at the ends).
    wrap = true,

    items = {
        -- the volumes: the game's slider (its own screen), no flash, as the game does
        { key = "FrntEnd_opts_soundSettings_musicVolume",  node = 5, flash = false, volume = "music" },
        { key = "FrntEnd_opts_soundSettings_fxVolume",     node = 7, flash = false, volume = "fx" },
        { key = "FrntEnd_opts_soundSettings_speechVolume", node = 9, flash = false, volume = "speech" },
        -- MONO or STEREO (the STEREO text is white, as the game draws it)
        {
            node = 11,
            choices = {
                { key = "FrntEnd_opts_soundSettings_mono" },
                { key = "FrntEnd_opts_soundSettings_stereo", color = { 255, 255, 255, 255 } },
            },
            value = function()
                return settings.get_game("stereo") and 2 or 1
            end,
            on_change = function(step)
                settings.set_game("stereo", not settings.get_game("stereo"))
            end,
        },
        -- RESTORE DEFAULTS asks first (the game's own question screen, shown over this one).
        { key = "FrntEnd_opts_soundSettings_restoreDefault", node = 13, flash = false, go = "sound_settings_defaults" },
        -- BACK: A on it plays the select sound (B plays the back sound), as the game does.
        { key = "FrntEnd_opts_soundSettings_back", node = 15, is_back = true, sound = sfx.SELECT },
    },
})
