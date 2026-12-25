// HUD panels from Lua mods (lua_hud.cpp): small boxes of text and icons that a mod puts on the flight HUD
// while a mission runs (the wingman_status mod's "WINGMEN 2/2"). Lua: hud.panel / hud.close_panel /
// hud.is_panel_open; see API\LUA-API.md "HUD panels".
//
// Threads: the Lua side runs on the guest thread; the panels are copied under a mutex and drawn on the
// render thread (gfx/menu.cpp, after the wingman lock icon). They show only while the player flies (the game
// state is "play": not paused, loading or in a cutscene) and the launcher / F1 menu is closed.
#pragma once
#include "lua_core.h"

namespace rt::lua::hudui {
// Adds hud.panel / close_panel / panel_open to the `hud` table (lua_core.cpp start)
void bind(sol::state& lua);
// Every panel goes (lua_core.cpp reload, before the state goes)
void reset();
// Guest thread, once a frame (lua_update.cpp): a failed mod's panels go, and all of them when the mission ends
void frame(bool inMission);
}  // namespace rt::lua::hudui
// (the drawing: hud_panels.h)
