-- The Rogue Leaders screen (screen 7, from Options), built by Lua instead of the game's own code.
-- It is made to match the original: the ten best pilots on the memory card, five a page, with
-- their mission, rank and medals. Left / right turn the page (it also turns by itself after about
-- 5.5 seconds), the rows sliding out and the next five sliding in, as the game's do.
--
--   Compare: press Ctrl+O in the menus to switch between this and the game's own screen.
--   Turn off: rename this file to _rogue_leaders.lua (the game's own screen comes back).
--   Edit:     change this file while the game runs and press Ctrl+R to see it.
--   If this file has an error, the game's own screen is used and the error is in debug\lua.log.
--
-- The game places this screen's texts in a 640 x 480 space; the Lua API takes percent of the
-- screen. px() and py() turn the game's numbers into percent, so the numbers below are the game's.

local function px(x) return x * 100 / 640 end
local function py(y) return y * 100 / 480 end

-- The list of pilots (game.leaders(): name, mission, rank, bronze, silver, gold, aces, ...).
-- Read again each time a page is filled (the caption's text comes first, see below).
local leaders = game.leaders()
local function pilot(page, row) return leaders[(page - 1) * 5 + row] or {} end

-- With ace mode on (a passcode), the medal columns move left to make room for a 4th: aces.
local function ace() return leaders.ace_mode end
local function column(dx) return function() return px((ace() and 449 or 500) + dx) end end

menu.replace("rogue_leaders", {
    -- The 3D backdrop and music (the game's own: the main menu's song goes on).
    backdrop = { 7, 10, 24 },
    music = { group = 88, song = 38, volume = 116 },

    -- The title, in gold: the game's own text "ROGUE LEADERS", on node 2 of the backdrop.
    title_key = "FrntEnd_opts_leaders_rogueLeaders",
    title_node = 2,

    -- B (or BACK) goes back to Options with ROGUE LEADERS (its 1st row) selected. (Shown after a
    -- game over, it goes back to the main menu instead, as the game's does.)
    parent = "options",
    parent_row = 1,

    -- The only row: BACK, on node 3 and 25 below it, its spinning icon 50 to the left. A plays
    -- the select sound on it, B the back sound (as the game's).
    items = {
        { key = "FrntEnd_opts_leaders_back", node = 3, y = py(25), scale = 0.64, icon_x = px(-50),
          is_back = true, sound = sfx.SELECT },
    },

    board = {
        pages = 2,
        -- The page shown first: after a game over the game marks the pilot just played, and opens
        -- on that pilot's page.
        page = function()
            leaders = game.leaders()
            return (leaders.you and leaders.you > 5) and 2 or 1
        end,
        rows = 5,
        y = py(145),        -- the first row
        spacing = py(50),   -- between rows
        slide = py(500),    -- how far the rows slide when the page turns

        -- "FIRST FIVE" / "SECOND FIVE" (the game's own texts), sliding the other way.
        caption = {
            x = px(70), align = "center", scale = 0.7, offset = { 0, py(25) }, slide = -1,
            text = function(page)
                leaders = game.leaders()  -- (the page is being filled: read the list again)
                return game.text(page == 1 and "FrntEnd_opts_leaders_firstFive" or "FrntEnd_opts_leaders_secondFive")
            end,
        },

        -- Each row, left to right. "\1", "\4" and the icons "\16" "\17" "\18" "\24" are the
        -- game's own control characters (the medal icons: bronze, silver, gold, aces).
        columns = {
            -- the pilot's name
            { x = px(115), align = "right", scale = 0.7,
              text = function(page, row) return "\1" .. (pilot(page, row).name or "") end },
            -- the medal icons over the counts
            { x = column(0), scale = 0.8,
              text = function() return ace() and "\4\16      \17      \18      \24" or "\4\16      \17      \18" end },
            -- the mission and the rank, two lines, white, sliding the other way
            { x = px(160), y = py(-12), scale = 0.5, color = { 255, 255, 255, 255 }, offset = { 0, py(-12) }, slide = -1,
              text = function(page, row)
                  local p = pilot(page, row)
                  return (p.mission or "") .. "\n" .. (p.rank or "")
              end },
            -- bronze, silver, gold, aces (aces only with ace mode on)
            { x = column(6), align = "right", scale = 0.5,
              text = function(page, row) return "\4" .. (pilot(page, row).bronze or 0) end },
            { x = column(55), align = "right", scale = 0.5,
              text = function(page, row) return "\4" .. (pilot(page, row).silver or 0) end },
            { x = column(104), align = "right", scale = 0.5,
              text = function(page, row) return "\4" .. (pilot(page, row).gold or 0) end },
            { x = column(153), align = "right", scale = 0.5, visible = ace,
              text = function(page, row) return "\4" .. (pilot(page, row).aces or 0) end },
        },
    },
})
