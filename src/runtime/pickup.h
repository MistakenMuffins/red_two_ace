// The spinning pickup cone as a plain object (thread "Add the spinning pickup as an editor object", 2026-12-03).
// The game's ship-swap point and Tatooine's fly-through trigger are one class, OBJcraftSelect (0x0A, model cSelCone);
// see API\research\pickup\PICKUP.md. world.spawn makes it with no craft link and no script (world_spawn.cpp), so it
// spins, fades in and blinks but does nothing on its own: flying through it raises the Lua event "pickup", and the
// mod's script decides what happens.
//
//   events.on("pickup", function(handle, object) ... end)   the player flew through one of ours
//   world.pickups()                       { {handle, object, on, color, rearm, show_range, craft}, ... } ours in the level now
//   world.pickup(h)                       its state as one of those entries; nil, why when h is no pickup
//   world.pickup(h, {on =, color =, rearm =, show_range =, craft =})   changes it, then returns its state
// craft = the world.spawn handle of a placed parked craft (classes 0x0B-0x17; 0 unlinks, 2026-12-22): the cone is then
// the game's own swap point. Flying through: the landing pose at the cone, the camera on the parked craft, the player
// switched into it where it stands (wingmen too), and the parked craft takes the craft the player left (its health
// kept): a cone that arms again swaps back. hle CraftSelectGetCraft gives the game that craft. "pickup" fires as the
// landing starts; rearm = false turns it off once the swap is done.
// color: the game's three, "red" (default), "green" (Tatooine's next waypoint), "blue" (a craft swap point); drawn
// with hle OBJcraftSelect::Draw (hooks.txt CraftSelectDraw), only for ours. Also "purple" and any "#rrggbb" (2026-12-23:
// the blue cone with its model's colours swapped, hle ModelSetColour).
//
// The game's own test (OBJcraftSelect::Update 7FCFC10C, state 1): only the player, while flying (craft state 0),
// within 50 units of its middle and past the plane through it across its up axis. It then goes "used" (state 5) and
// arms again once the player is 100 units away, unless rearm = false (then it turns off; on = true arms it again).
// In a custom level's edit mode (no craft, our objects asleep) the game's update doesn't run: frame() keeps the cone
// shown and spinning so the editor can see it.
//
// Threads: the game's thread (frame from lua_update.cpp, the Lua calls).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <string>

namespace rt::pickup {
// Game thread, once a frame (lua_update.cpp, after worldspawn::frame): edit-mode looks, fly-throughs -> "pickup".
void frame(Ctx& c, bool inMission, double dt);
// A pickup cone (OBJcraftSelect by its vtable), ours or the game's.
bool isPickup(u32 obj);
// Its colour ("red", "green", "blue", "purple", "#rrggbb"; red when never set) and setting it (false: not one of those). The level's
// save and the play test's Stop keep it (world_spawn.cpp). Game thread.
const char* colorOf(u32 obj);
bool setColor(u32 obj, const std::string& name);
// hle OBJcraftSelect::Draw 7FCFC8C0 (hle_CraftSelectDraw): our pickups in their colour
void draw(Ctx& c);
// hle ModelSetColour 7FC10868 (hle_ModelSetColour): a cone's own colour while draw() runs, else as the game gives it
void modelColour(Ctx& c);
// hle CraftSelectGetCraft 7FCFD0F0 (hle_CraftSelectGetCraft): a linked cone of ours -> its placed parked craft
void getCraft(Ctx& c);
}  // namespace rt::pickup

namespace rt::lua::pickup {
// world.pickup / world.pickups (lua_core.cpp start, after worldspawn::bind)
void bind(sol::state& lua);
// Drops the Lua callbacks (lua_core.cpp reload)
void reset();
// events.on("pickup") (lua_menu.cpp)
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::pickup
