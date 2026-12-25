// Lua mods' cheats table (cheats.h does the work): cheats.set("game_speed", 2), cheats.run("win"), ...
// Every name is checked and every value clamped by the engine; a mod never reaches memory.
#pragma once
#include "lua_core.h"

namespace rt::lua::cheats {
// Makes the global table cheats (called from lua_core's start, after menu::bind).
void bind(sol::state& lua);
}  // namespace rt::lua::cheats
