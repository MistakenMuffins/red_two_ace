// Player ion stun (API 2.5, 2026-12-12): ion shots stun your craft as they stun the AI's (player_ion.cpp).
// See API\LUA-API.md "Player ion stun".
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <vector>

struct PADStatus;

namespace rt::lua::playerion {
// Adds player.set_ion_stun / get_ion_stun / get_ion / set_ion / set_stunned / is_stunned / get_handle
// (lua_core.cpp start, after player::bind).
void bind(sol::state& lua);
// Mods reload: off, not stunned.
void reset();
// hle_PlayerCraftDamage (hle_game.cpp, game thread): true when an ion hit went to the ion meter only (r3 = the
// health Damage returns); false: the game's own Damage runs as before.
bool damage(Ctx& c);
// Guest thread, once a frame (lua_update.cpp, after player::frame): the stun counts down, the meter refills, the
// sparks go when it ends.
void frame(Ctx& c, bool inMission, double dt);
// Input thread (input.cpp, after cutscene::filterPad): while stunned the game keeps what you held (momentum), easing into a slow drift; no other buttons
// (START stays its own).
void filterPad(PADStatus& port1);
// lua_player.cpp frame: the ion hits since last frame, for the "player_ion" event
struct Hit {
    double amount, left;
    bool stunned;
    u32 attacker;
};
std::vector<Hit> takeHits();
}  // namespace rt::lua::playerion
