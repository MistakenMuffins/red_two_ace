// multiplayer.*: online co-op (coop_net.h) for the game's own Lua menus (lua_coop.cpp; menus\multiplayer.lua is its screen).
#pragma once
#include "lua_core.h"

namespace rt::lua::coopapi {
void bind(sol::state& lua);
}  // namespace rt::lua::coopapi
