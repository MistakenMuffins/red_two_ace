-- Play modes on the mission select (2026-12-05): once a mod adds a mode with missions.add_mode, picking a
-- mission picture asks how to play it: PLAY NORMAL (the hangar and craft select, as always) or one of the modes.
--
--   missions.add_mode({ id = "rogue_elites", text = "ROGUE ELITE MODE", hangar = false })
--   -- hangar = false: no hangar, the mission's own craft (the game's L + R + A)
--   if missions.mode() == "rogue_elites" then ... end      -- in the mission: the mode it was started in
--
-- The engine holds the A press back (mission_select.cpp) and sends "mission_pick"; this file shows the choice.

local WINDOW = "mission_modes"

local function start(mode)
    ui.close(WINDOW)
    local ok, why = missions.start(mode)
    if not ok then print("missions.start failed: " .. tostring(why)) end
end

events.on("mission_pick", function(level)
    local items = { { text = lang.get("PLAY_NORMAL"), on_select = function() start(nil) end } }
    for _, m in ipairs(missions.modes()) do
        items[#items + 1] = { text = m.text, on_select = function() start(m.id) end }
    end
    items[#items + 1] = { text = lang.get("BACK"), cancel = true }
    ui.window(WINDOW, {
        title = lang.get("MISSION_" .. tostring(level)),  -- (MISSION_<level> in menus\text)
        anchor = "center",
        style = "elite",                      -- black with orange text, centred title (2026-12-06)
        hint = { select = lang.get("HINT_PLAY"), back = lang.get("HINT_BACK") },  -- (A PLAY B BACK on the pad, CLICK / RIGHT CLICK with the mouse)
        columns = 1,
        size = 1.2,
        items = items,
        on_cancel = function()
            ui.close(WINDOW)
            missions.cancel()
        end,
    })
end)
