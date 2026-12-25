-- The main menu (screen 4), built by Lua instead of the game's own code. It is made to match the
-- original exactly: the same text, places, music, background, sounds and idle movie.
--
--   Compare: press Ctrl+O in the menus to switch between this and the game's own main menu.
--   Turn off: rename this file to _main.lua (the game's own main menu comes back).
--   Edit:     change this file while the game runs and press Ctrl+R to see it.
--   If this file has an error, the game's own main menu is used and the error is in debug\lua.log.
--
-- Mods still add their items with menu.extend("main", ...): they come after START and OPTIONS.

menu.replace("main", {
    -- Where the rows go. "free" puts them at places on the screen; left out, the first row is
    -- where the game puts START (x 25%, y 16.7%) and the next ones the game's spacing apart.
    layout = "free",

    -- The 3D backdrop behind the menu (the game's three layer numbers for this screen).
    backdrop = { 5, 10, 18 },

    -- The main menu's music: group 88, song 38, at volume 116 (the game's own choice).
    music = { group = 88, song = 38, volume = 116 },

    -- Up on the first row goes to the last and down on the last to the first (2026-11-29).
    -- The game's own screen stops at the ends instead: wrap = false does that.
    wrap = true,

    -- After 30 seconds with no button pressed, the attract movie plays (as the game does).
    idle_seconds = 30,
    idle_go = "attract_demo",

    -- The main menu has no BACK (B does nothing here).
    back = false,

    items = {
        -- key = the game's own text (in the game's language) and its style.
        -- start = true: the START button selects this row too (only START GAME, as in the game).
        { key = "FrntEnd_StartScrn_start", start = true, go = "save_select" },
        { key = "FrntEnd_StartScrn_options", go = "options" },
    },
    labels = {
    },
})
