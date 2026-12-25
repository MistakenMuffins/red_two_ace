// Distant battle fire (thread "Decode and hook Endor's distant laser fire", 2026-12-14). Doc:
// API\research\endor-distant-fire\ENDOR-DISTANT-FIRE.md, LUA-API.md "Distant battle fire".
//
// The game's background battles are one effect object per level, the "FXHarvey" classes (RTTI names in main.dol),
// made by FxHarveyCreate? 7FC7F2D0 at every level load (EffectsSystemInit 7FC73908) from a table by level, kept at
// [0x80095EB8] and run once a frame by FxHarveyUpdate 7FC7F4EC (EffectsUpdate 7FC73E2C):
//   endor  (l09, vtable 0x7FDC9674, 0x1B0 bytes): 6 far guns round (-3800, 6700, 11700) (data 0x8005CD10), radius 4000,
//          only in the level's second part and while that spot (radius 5000) is in view; green harmless bolts (look 0,
//          width 0.62, length 100, speed 800) in bursts of 3, the green muzzle blast; far explosions round the same
//          spot (+0x28); flak round the camera while 10+ fighters swarm the rebel fleet (+0x24; the fleet's centre is
//          averaged from the capital ships' positions, FxHarveyAddPoint? 7FC7F524).
//   ds1    (l01, l10, l15, l16, vtable 0x7FDC96A0): 8 surface guns 1000-3000 ahead of the camera, flak (+0x04).
//   bespin (l08, vtable 0x7FDC9614): 8 surface guns, second part only, near (1045, 0, 470) (0x8005CD1C), flak (+0x04).
//   razor  (l05, vtable 0x7FDC9644): explosions on the Star Destroyer (+0x20), no guns.
// A gun (64 bytes, FxGunStart 7FC7DA9C / FxGunUpdate 7FC7DE60): +0 pos, +0xC dir, +0x18 life, +0x1C cooldown,
// +0x20 shots left in the burst, +0x24 look, +0x28 width, +0x2C length, +0x30 speed, +0x34 burst, +0x38 blast kind,
// +0x3C on. Its bolts go out through LaserBoltFireAt 7FC6F2EC (no damage, no owner), whose only caller it is.
//
// Lua (fx table; settings last until the next level loads or Lua reloads):
//   fx.get_distant_fire()          -> {kind, on, explosions, flak, every_part, guns, max_guns, active, center, radius,
//                                     look, width, length, speed, burst, blast}, nil when the level has no battle
//   fx.set_distant_fire{ on, explosions, flak, every_part, guns, center = {x, y, z}, radius, look, width, length,
//                        speed, burst, blast }  -> true; keys left out keep their value
//   fx.reset_distant_fire()        the game's own battle again
//   fx.distant_shot(x, y, z, dx, dy, dz [, {look, width, length, speed, blast, blast_size}])  one harmless bolt
//   events.on("distant_fire", function(e) end)  e = {x, y, z, dx, dy, dz, look, speed, width, length, kind}: every
//                                                bolt a background gun fires (handed over next frame)
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::distantfire {
// LaserBoltFireAt's hook (bolt_pool.cpp), before the game's body: notes the shot for "distant_fire"
void noteShot(const Ctx& c);
// Game thread, once a frame (lua_update.cpp): queued fx.distant_shot calls, then "distant_fire"
void frame(Ctx& c);
}  // namespace rt::distantfire

namespace rt::lua::distantfire {
void bind(sol::state& lua);  // fx.get_ / set_ / reset_distant_fire, fx.distant_shot (lua_core.cpp)
void reset();                // Lua reloading: the game's own battle again, handlers dropped
bool isEvent(const std::string& name);  // "distant_fire" (lua_menu.cpp events.on)
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::distantfire
