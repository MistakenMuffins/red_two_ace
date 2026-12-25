// Lua mods in the game's own pause menu (lua_pause.cpp): rows a mod adds to the pause menu's first
// page and pages of its own, drawn and driven by the game's pause menu code (same font, colours,
// cursor, sounds and fade). See API\LUA-API.md, "Pause menu".
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::pause {
// Adds the table pause (lua_core.cpp start, after play::bind).
void bind(sol::state& lua);
// Drops every Lua object kept here (lua_core.cpp reload).
void reset();
// events.on names handled here ("pause_open", "pause_close")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// TextLookup's first ask (mission_grid.cpp hle): our entry for a "PauseMenu/..." key (pause.set_text's words; in a
// custom level the Training variants give the plain texts), else 0
u32 textFor(u32 key);
// pause.set_text's words back to the game's (custom_level.cpp: a custom level's load and end)
void clearTexts();
}  // namespace rt::lua::pause
