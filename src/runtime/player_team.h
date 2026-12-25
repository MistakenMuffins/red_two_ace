// player.set_team / player.get_team: fly for the Empire (or the Rebels) in any mission (player_team.cpp).
// See API\LUA-API.md "Player and mission data" and API\research\decode-1212\DECODE-1212.md item 52.
#pragma once
#include "lua_core.h"
#include "runtime.h"

#include <string>

namespace rt::lua::playerteam {
// Adds player.set_team / get_team (lua_core.cpp start, after player::bind).
void bind(sol::state& lua);
// Guest thread, once a frame (lua_update.cpp, after player::frame): the radar's red / green follow the player's side.
void frame(bool inMission);
// guest thread: puts the player's craft on a side (1 rebel, 2 imperial) the game's own way; "" or why not
std::string setTeam(u32 team);
// the player's craft's team now (1 rebel, 2 imperial, 3 neutral), 0 when not flying
u32 team();
}  // namespace rt::lua::playerteam
