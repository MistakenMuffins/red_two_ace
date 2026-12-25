// AT-ATs: shot down without the tow cable, made to fall from Lua, their state and the "atat_fell" event (2026-12-13).
// Decode: API\research\atat\ATAT-FALL.md.
//
// The game: a standing AT-AT (OBJatat, class 0x9B) never loses health (OBJatat::Damage 7FD1258C only sparks); the tow
// cable's last wrap calls AtatTowHit? 7FD118DC, which picks a fall (random 0-2), plays it (AtatFallStart? 7FD1277C) and
// downs it (AtatFall 7FD11A80: runs its record's script, health 200). A fallen one takes damage once its fall clip is
// done (+0x3E6), and only from hits on its head parts (collision node 0x87-0x89).
//
// The AT-AT class file (objects\, EDIT STATS, mods, stats.set):
//   StandingDamage  false = the game's. true: a standing AT-AT loses health from hits (not ion); at 0 it falls the way
//                   the tow cable makes it fall (its script runs, FallenHealth applies).
//   FallStyle       "random" (the game's pick), "up", "collapse" or "side": every fall, the tow cable's too.
//   FallenHitParts  "head" (the game's) or "any": a fallen AT-AT takes damage from a hit anywhere (a splash too).
// Lua:
//   world.atat_fall(h [, style])  -> true, or false and why: it falls next frame, the tow cable's way.
//   world.get_atat_state(h)       -> { state = "standing" | "falling" | "down" | "dead", style, tow, health } or nil
//   world.atat_explode(h)         -> true, or false and why: next frame a down AT-AT dies the game's way (a head hit)
//   events.on("atat_fell", fn(e))    e = { handle, style = "up" | "collapse" | "side", cause = "tow" | "damage" | "lua" }
//   events.on("atat_down", fn(e))    e = { handle }: its fall clip is done; from now on it can be hurt
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <cstddef>
#include <string>

namespace rt::atat {
// hooks.txt hle bodies (objects.cpp's AtatFall calls fell after the game's)
void damage(Ctx& c, void (*orig)(Ctx&));     // OBJatat::Damage 7FD1258C (atat r3, hit r4)
void fallStart(Ctx& c, void (*orig)(Ctx&));  // AtatFallStart? 7FD1277C (atat r3, style r4)
void fell(u32 obj);                          // after AtatFall 7FD11A80
// Game thread, once a frame (lua_update.cpp): the queued falls and world.atat_explode calls, then "atat_fell" and
// "atat_down"
void frame(Ctx& c);
// (for the Lua side) an OBJatat; the fall queue
bool isAtat(u32 obj);
// an AT-AT that has fallen (tow cable, StandingDamage, world.atat_fall): out of the fight, as the original missions count
// it (their fall scripts add to the stage's counter), though it keeps the game's fallen health until its head is shot.
// world.info's `down` and the mission graph's ON DEATH / ON ALL DESTROYED read it.
bool fallen(u32 obj);
void queueFall(u32 handle, int style);
bool fallQueued(u32 handle);
size_t fallsQueued();
void dropQueued();
bool queueExplode(u32 handle);  // false: queued already, or 64 waiting
// Path rides (spline_path.cpp): at a ride's end an AT-AT takes the game's stand pose next frame (it steps into its "in"
// pose and holds it, still aiming and firing) instead of walking on the spot; a new ride on it ends the hold (it steps
// out, then walks)
void standAtPathEnd(u32 handle);
void leaveStand(u32 obj);
}  // namespace rt::atat

namespace rt::lua::atat {
void bind(sol::state& lua);  // world.atat_fall, world.atat_explode, world.get_atat_state (lua_core.cpp)
void reset();                // Lua reloads: handlers and queued falls dropped
bool isEvent(const std::string& name);  // "atat_fell", "atat_down" (lua_menu.cpp events.on)
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::atat
