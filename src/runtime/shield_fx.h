// Placeable shields (thread "Add placeable Maw-style shields", 2026-12-17: "right click -> action scripts -> set
// as shield. New shield gui window. Set as flat plane, or dome. Each with size settings. Transparent settings and
// color. Then have a optional linker event ... if that gets destroyed, the shield goes away").
// Background: API\research\maw-shield\MAW-SHIELD.md (the Maw's force field and the game's own cutscene shield sphere).
//
// A shield is our own see-through energy shell, drawn by us every world pass (no game object, no model file):
//   dome  = the upper half of an ellipsoid standing on its spot: RADIUS across, HEIGHT up;
//   plane = an upright wall standing on its spot: WIDTH across, HEIGHT up, turned TURN degrees (from the object's facing
//           when it rides one, else from +z).
// Its look: COLOUR (#rrggbb) at OPACITY (0..1), brighter at its edges seen side on (EDGE GLOW 0..1, a fresnel rim, and
// the line where a dome meets the ground / a wall's border), a slow hex shimmer drifting over it (SHIMMER 0..3 its speed).
// style "rs1" (2026-12-17): Rogue Squadron 1's own effect, as its Shield.c does it (API\research\maw-shield\RS1-SHIELD.md):
// a 20 x 5 faceted dome (a wall: 12 x 6), clear except for up to 4 glowing waves (a lasting blue band running up and
// down, white -> blue / teal / lavender waves sweeping round it, world.shield_hit flashes, a bright fall when removed);
// OPACITY 0.5 = the original's alpha, SHIMMER = wave speed, cycle false: the waves use COLOUR; no edge glow;
// smooth (default true, "too pixelated"): the same waves on a fine round shell (32 x 128), soft edged, colours
// mixed by alpha; false: RS1's facets. Hits (world.shield_hit): small soft glows, not RS1's big wave.
// Default style "hex": two layers: a soft alpha blended tint, then the shimmer added on top. Depth tested, not written (what is inside or
// behind still shows), both sides drawn.
//
// It rides one object (world.spawn handle or any game handle; follows it as it moves; LIFT units over its origin) or
// stands at x, y, z. Its object gone (destroyed and removed, or the level made again): the shield fades out by itself
// over 0.6 s and is dropped. Lua fades one out on purpose with world.remove_shield(id, seconds) (the level editor's
// link: scripts\shield.lua). A new level / Lua reload drops them all.
//
// SOLID (default on): every collision test that asks for the world shapes (CollisionSweep flags & 0xC: crafts, laser
// bolts, bombs, missiles, AI sight) hits it as the ground (model_collision.cpp hle_CollisionSweep writes it as a terrain
// hit, surface 3): crafts crash into it, shots spark on it, AI can't see through. A dome only stops what comes from
// outside (shots fired inside it go out; a craft inside can leave); a wall stops both ways.
//
// Threads: the game thread (Lua, the world pass, collision).
#pragma once
#include "ctx.h"

namespace sol {
class state;
}

namespace rt::shield {
// hle_game.cpp hle_SprayParticlesDraw, once per world pass (after the custom effect models)
void draw();
// model_collision.cpp hle_CollisionSweep: the nearest solid shield hit along p0 + t dir (unit), t in [0, before), for
// a sphere of `radius` swept along it (0: a ray). false: none
bool sweep(const float p0[3], const float dir[3], double radius, double before, double& dist, float point[3], float normal[3]);
// every shield dropped (Lua reload, lua_core.cpp)
void clear();
}  // namespace rt::shield

namespace rt::lua::shield {
// world.add_shield / set_shield / remove_shield / shield_hit / get_shield / shields (lua_core.cpp, after worldspawn::bind)
void bind(sol::state& lua);
void reset();
}  // namespace rt::lua::shield
