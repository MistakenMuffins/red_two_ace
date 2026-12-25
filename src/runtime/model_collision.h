// Solid placed models (thread "Find licensed Rogue Squadron style assets", 2026-12-09: "how do we get collision
// working for custom models"). Decode: API\research\collision\COLLISION.md.
// Every collision test of the game goes through CollisionSweep (0x7FCACD0C; CollisionRay 0x7FCACF80 is it with radius
// 0): crafts crashing, laser bolts, bombs and missiles, AI line of sight and steering, walkers. hle_CollisionSweep runs
// the game's own test, then, when the call asks for the world shapes (flags & 0xC, the terrain), tests the solid placed
// models' triangles (placed_models.cpp, weapon_models.cpp collision()) along the same segment; a nearer hit is written
// as a terrain hit (kind 1, surface 3, the world dummy's handle [0x7FDF4C00]), so the game treats a wall like the
// ground: a craft crashes, a shot stops and sparks (OBJWorldDummy::Damage, WorldHitEffect), AI can't see through it.
// GroundHeightAt (0x7FCB4280: the heightmap's height under x, z) gets the highest upward-facing surface of a solid
// model there (roofs are ground: landing, walkers, ground marks, AI altitude); not on levels with no heightmap.
// Game thread.
#pragma once
#include "ctx.h"

namespace rt::mcoll {
// a segment from p0 along unit dir for len (radius 0: a ray, else a sphere of that radius swept along it): the nearest
// hit of a solid placed model nearer than `before` (distance from p0); false when none
struct Hit {
    double dist = 0;
    float point[3], normal[3];
    int id = 0;  // the placed model's
};
bool sweep(const float p0[3], const float dir[3], double len, double radius, double before, Hit& out);
// the highest upward-facing surface of a solid placed model under x, z (not setIgnored's); false when none
bool groundAt(double x, double z, double& y, float normal[3]);
// a placed model groundAt leaves out (0 none, kIgnoreAll every one: the terrain alone): the one the level editor is
// moving or dropping, so the ground it is put on is never its own roof (placed_models.cpp frame). Game thread
constexpr int kIgnoreAll = -1;
void setIgnored(int id);
int ignored();
// tests done / hits found since the level started (debug)
void counts(unsigned long long& tests, unsigned long long& hits);
}  // namespace rt::mcoll
