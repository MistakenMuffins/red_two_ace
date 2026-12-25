// Player landing and take-off (2026-12-22): player.land / player.take_off drive the craft's own landing and launch
// states, the ones the ship-swap cones use (player_land.cpp). See API\LUA-API.md "Landing and take-off".
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::playerland {
// Adds player.land / player.take_off (lua_core.cpp start, after player::bind).
void bind(sol::state& lua);
// Mods reload: a waiting request is dropped.
void reset();
// Guest thread, once a frame (lua_update.cpp, after player::frame): runs a waiting request.
void frame(Ctx& c, bool inMission);
}  // namespace rt::lua::playerland
