// Wingman commands from mods (wingman_cmd.cpp): pick an object under the aim, and order the wingmen
// to attack it or to form up, through the game's own command code. Step 1 of
// API\research\ai\WINGMAN-ATTACK-DEFEND.md, plus step 2's lock icon and prompt (wingman_hud.h).
//   world.pick([opts]) / world.info(handle)
//   wingmen.attack(handle [, opts]) / wingmen.form_up() / wingmen.target()
//   hud.lock / hud.unlock / hud.lock_state / hud.prompt / hud.close_prompt / hud.prompt_open (step 2)
//   wingmen.defend(handle [, opts]) / wingmen.defending() / hud.voice(id) (step 3: the FollowPlayer hook, hle_AiWingmanFollowPlayer)
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::wingcmd {
// Adds world.* and the wingmen.* orders (lua_core.cpp start, after player::bind made `wingmen`).
void bind(sol::state& lua);
// Guest thread, once a frame (lua_update.cpp, after player::frame): runs the orders the mods asked for
// since the last frame (they need the game's registers) and watches the attack target. dt: the frame's
// game seconds (0 while paused).
void frame(Ctx& c, bool inMission, double dt);
// Drops the Lua callbacks (lua_core.cpp reload, before the state goes).
void reset();
// Guest thread, from hle_AiWingmanFollowPlayer (the hook is in wingman_cmd.cpp): flies a defending wingman round
// its anchor; false = not defending, the game's own FollowPlayer runs.
bool followPlayer(Ctx& c);
// Guest thread, from hle_WingmanTagTargetGroups: a d-pad page set by wingmen.set_page tags its objects (r3 = any);
// false = not ours, the game's body runs.
bool tagTargetGroups(Ctx& c);
// handle -> object, read from the game's handle tables the way ObjectFromHandle? 7FC0DC60 does (0: gone). Any thread
// state: no registers needed (world.attach places children with it after every object list).
u32 objectOfHandle(u32 h);
}  // namespace rt::lua::wingcmd
