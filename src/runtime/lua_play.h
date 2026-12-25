// Lua mods in a mission (lua_play.cpp): the player's craft, holding the game, the mod's window,
// key bindings and the in-mission events. The front-end menus' API is lua_menu.h; the parts the rest
// of the runtime sees (hold, window, bindings) are in mod_ui.h.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::play {
// Adds the tables player, ui, input and the game.set_hold / crafts.list functions (lua_core.cpp start,
// after menu::bind, before the constants are made read-only).
void bind(sol::state& lua);
// Drops every Lua object kept here (lua_core.cpp reload) and lets the game go.
void reset();
// events.on names handled here ("craft_swapped", "swap_failed", "mission_start", "mission_end", "state_loaded")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Guest thread, once per game frame (hle_GameFrameDelta, after craftswap::frame).
void frame(Ctx& c);
// A save state was loaded (hle_game.cpp hleAfterLoad): the "state_loaded" event goes out on the next frame.
void stateLoaded();
}  // namespace rt::lua::play
