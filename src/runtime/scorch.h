// Scorch marks on objects (2026-12-20): black burn marks where shots strike
// a ship, a walker, a building, any object with a model. Seen only: nothing is saved, the model's own textures are
// not touched, and the marks go with the object (gone, destroyed and removed, the mission changed).
//
// Why not the game's own burn marks: BurnMarkAdd 7FC806F8 (pool 512, "burnMark") makes world-fixed flat quads or
// heightmap decals, no parent object, and only ground / world effects make them (WorldHitEffect? 7FCEF914, bombs,
// walker steps and deaths): a ship's Damage never adds one, and one couldn't follow a moving ship.
//
// How: each object keeps its spots in its own frame (+0x84 rows right / up / nose, +0xA8 its place), so they ride
// it. hle_ModelDraw (terrain.cpp) asks drawBegin() for every model draw; for an object with spots (matched as model
// looks match one, model_look.h: its model instance +0xC8, or the draw matrix standing at its place) the spots go
// into camera space (the game's view [0x7FDE9AD0 + 0x3418] + 0x74 x the object's place: the space the model's draws
// come in) and the draw is bracketed by gfx::kScorchMagic | slot / gfx::kScorchEnd. The bridge draws the model as it
// is, keeps its solid triangles and draws the burns over the ones near each spot (gfx/scorch_draw.cpp: a mesh decal).
// Spots that land on (near) one already there make that one bigger and darker instead of stacking.
//
// Lua (LUA-API.md "Scorch marks"):
//   fx.scorch(h, { x, y, z | pos = {x, y, z}, normal = {x, y, z}, size = 4, strength = 1, heat = 0, life = 0,
//                  variant, angle, glow_colour = {r, g, b} 0-255 or "#rrggbb" (default orange) })  -> true, or false and why
//   fx.scorch_clear([h])  -> how many went (no h: every object's)
//   fx.scorches(h)  -> a list of { x, y, z, nx, ny, nz, size, strength } (world, now), {} when none
//   fx.scorch_settings{ max_per_object = 128, colour = {r, g, b} }  -> the settings now (a table)
// The event "object_shot" (lua_player.h noteShot) gives a shot's place and face normal on any object: mods\scorch_marks
// puts marks there.
// Game thread.
#pragma once
#include "ctx.h"

#include <cstddef>
#include <functional>

namespace sol {
class state;
}

namespace rt::scorch {
struct Mark {
    float size = 4.f;      // half width (world units)
    float strength = 1.f;  // 0..1 how dark
    float heat = 0.f;      // seconds the fresh burn glows (fading out)
    float glow[3] = {1.f, 0.42f, 0.08f};  // the glow's colour 0..1 (default orange; B-wing focus cannon: red, 2026-12-20)
    float life = 0.f;      // seconds before it fades away over 2 s; 0 = until the object or the mission goes
    int variant = -1;      // burn picture 0-3 (-1: picked from the place)
    float angle = -1.f;    // its turn round the normal, radians (< 0: picked from the place)
};
// A mark on object obj at world point pos, out of the hull along normal (world; none or zero: from the object's middle
// out to the point). false + why: not an object, a bad number.
bool add(u32 obj, const float pos[3], const float normal[3], const Mark& m, const char** why = nullptr);
int clear(u32 obj);  // 0: every object's; how many marks went
// hle_ModelDraw (terrain.cpp), before the game's code: true when this draw (model instance r3, world matrix r5) is
// of an object with marks; slot is then the bridge's set for the kScorchMagic marker (the caller writes it, and
// gfx::kScorchEnd after the draw)
bool drawBegin(u32 instance, u32 matrix, u32& slot);
// the same for a draw that is the object's own (hle_CraftDraw, hle_game.cpp: the player's craft is drawn through
// CraftDraw 7FC350A4, never ModelDraw): true when obj has marks
bool drawBeginObject(u32 obj, u32& slot);
// A point near an object's hull moved onto the hull as it is drawn (its collision shape is coarser: Home One's bow stands
// up to 44 units out of it). Asked in the world now, answered by the object's next draw (none while it is out of sight):
// snapAsk's number (0: no such object), then snapAnswer once a frame until it is true (local: the point in the object's
// own axes, as world.to_world takes it) or snapDrop
u32 snapAsk(u32 obj, const float pos[3]);
bool snapAnswer(u32 id, float local[3]);
void snapDrop(u32 id);
// fx.scorch_settings: marks kept per object (1-256; when full a new one joins the nearest, none is dropped), the soot's colour at a burn's rim (0-255)
void setMax(size_t n);
size_t maxPer();
void setColour(const float rgb[3]);
void colour(float out[3]);  // (0..1)
// an object's marks as they stand now: world middle, world normal, size, strength (x its life's fade)
void forEach(u32 obj, const std::function<void(const float*, const float*, float, float)>& fn);
}  // namespace rt::scorch

namespace rt::lua::scorch {
void bind(sol::state& lua);  // fx.scorch / scorch_clear / scorches / scorch_settings (lua_core.cpp)
void reset();                // Lua reloading: settings back to their defaults (the marks stay)
}  // namespace rt::lua::scorch
