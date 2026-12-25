// Crash and collision events (API 2.5, 2026-12-12): "player_collide" and "object_crash" (collide_events.cpp).
// See API\LUA-API.md "Crashes and collisions".
#pragma once
#include "ctx.h"

#include <vector>

namespace rt::lua::collide {
// hle_PlayerCraftCollide (hle_game.cpp): PLAYERcraft::Collide? 7FC3C35C, the game's body inside
void playerCollide(Ctx& c);
// hle_AiMoveCollide (hle_game.cpp): AiMoveCollide? 7FCE3E0C, the game's body inside
void aiMoveCollide(Ctx& c);

struct PlayerHit {
    int surface;          // the collision record's +0x4C: 0 an object, 3 ground, 4 water, other: another world shape
    u32 handle;           // the object hit (surface 0), else 0xFFFFFFFF
    float point[3], normal[3];
    double damage;        // health your craft lost
    bool hard;            // the game's hard-crash path (r5: a fixed damage)
};
struct ObjectCrash {
    u32 handle, cls;
    float pos[3];
    double damage;        // health it lost (0 when the hit did nothing)
    bool destroyed;       // it went down with it (health 0, or the object went)
};
// lua_player.cpp frame: what happened since last frame (at most 64 / 256 kept)
std::vector<PlayerHit> takePlayerHits();
std::vector<ObjectCrash> takeObjectCrashes();
// lua_player.cpp addEvent: only queued while a mod listens; reset (mods reload): nobody listens
void want(bool player, bool objects);
void reset();
}  // namespace rt::lua::collide
