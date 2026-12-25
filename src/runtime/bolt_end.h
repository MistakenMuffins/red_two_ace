// Laser bolt end effects (thread "Add mini explosions where laser bolts end", 2026-12-03). Doc:
// API\research\bolt-end\BOLT-END.md.
//
// Every laser bolt, the player's and the AI's, is run by LaserBoltUpdate 7FC6E120 (hooked), which returns 0 when the bolt
// is to be freed. A bolt ends one of two ways:
//   range: its distance flown (+0x60) reached its range (+0x4C, 2 x its speed): it fades from 95% and vanishes where
//          its head is (+0x1C), with nothing shown (the gap this fills);
//   hit:   a collision ray hit something: the hit point goes into +0x1C, the hit flag 0x02 is set on +2, the target's own
//          damage / world hit effects play, and the streak shrinks into the point over the next frames.
// Each end is queued and handled next frame (game thread, lua_update.cpp frame): the shooter's LaserEnd fields
// (objects.cpp: object files, mods, the custom level, stats.set) pick an effect, and Lua gets "bolt_end".
//
//   events.on("bolt_end", function(e) ... end)   e = {x, y, z, dx, dy, dz, how = "range" | "hit", owner (handle),
//                                                object (0 when gone), player, ion}
//   fx.effect(name, x, y, z [, {scale =, time =, sound =, dx =, dy =, dz =}])   "puff" | "spark" | "both", next frame,
//                                                or an effect file (objects\effects\<name>.json, effects.cpp E1)
// A LaserEnd naming anything but puff / spark / both / none / weapon plays that effect file (LaserEndScale = its scale).
//
// Effects (the game's own): puff = ExplosionSmall 7FC7C844 (the small fireball sprite the probe droid dies with; with a
// sound, 7FC7C878 and sound 0x92); spark = HitEffect 7FC85500 (the laser hit spark burst of ground and object hits), not
// attached to anything (handle -1). At most kMaxPerFrame effects a frame, so a big fight doesn't flood their pools.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::boltend {
// A bolt's colour 0xRRGGBB from its look (bolt +3), flags (+2) and shooter (+8) (bolt_glow.cpp)
int colourOf(u8 look, u8 flags, u32 owner);
// While the game updates a laser bolt (its hit runs the target's Damage from inside): that bolt's head, the hit point
// once it hits. false outside a bolt's update (a missile, a bomb, a splash, world.damage)
bool updatingBoltAt(float out[3]);
// The object (handle) that bolt struck (lua_player.cpp noteShot): its LaserEnd effect rides it. Nothing outside an update
void struck(u32 handle);
// Game thread, once a frame (lua_update.cpp, before the mods' Lua): the queued bolt ends -> effects and "bolt_end",
// then fx.effect calls.
void frame(Ctx& c);
}  // namespace rt::boltend

namespace rt::lua::boltend {
// fx.effect (lua_core.cpp start, after worldspawn::bind)
void bind(sol::state& lua);
// Drops the Lua callbacks and queued fx.effect calls (lua_core.cpp reload)
void reset();
// events.on("bolt_end") (lua_menu.cpp)
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::boltend
