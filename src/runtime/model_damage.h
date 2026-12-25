// Destroyable placed custom models + their light / glow markers (thread "Make custom models collide and destructible",
// 2026-12-16). Settings per model in objects\models\<name>.json (model_settings.h). Doc:
// API\research\custom-model-settings_working_feature\docs\MODEL-SETTINGS.md, LUA-API.md "Model settings files".
//
// Damage: a solid placed model's hit is written as a terrain hit (model_collision.cpp), so a shot into it ends in the
// world dummy's Damage (OBJWorldDummy::Damage 0x7FCEEB8C, hit r4: +4 attacker handle, +8 team, +0xC type, +0x10
// amount, +0x18 the collision record). model_collision.cpp notes which record holds which model's hit (noteHit);
// hle_WorldDummyDamage finds the model by the hit point and takes the amount off its health (laser
// shots and the game's weapons that hit it; a craft crashing into it too when the game hands the record on: untested). Blasts (hardpoints.cpp: torpedoes,
// cluster missiles, the orbital bombardment, fx.blast) hurt every destroyable model in reach too. Ion shots (type 2)
// and scripted kills (types 8 - 10) do nothing. Team: shots of the model's own team do nothing.
// At 0 health: its DeathEffect at its middle, then its dead model (<name>_dead.glb, DeadModel) stands in its place, or
// it is gone (not drawn, not solid). Health lives only while a level plays: back in level edit (STOP, STOP SCENE)
// every model is whole again.
// Markers: every frame, each placed model's and each live skin's (custom vehicles and turrets, posed as drawn: wmodels::
// skinLights) "_light" markers become lighting-engine lights (spots for flat ones) with a glow sprite on the spot, and
// its "_glow" markers glow sprites (ship_lights.cpp setStaticGlows), unless its file says OutputsLight no. A flying ship's
// (Type ship) "_light" markers are left to mods\ship_lights, which lights them as the X-wing's (world.get_ship_lamps).
// Game thread.
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

namespace sol {
class state;
}

namespace rt::mdamage {
// model_collision.cpp hle_CollisionSweep: hit record `rec` (guest address) holds a hit on placed model `id` at point
void noteHit(u32 rec, const float point[3], int id);
// hardpoints.cpp hurt (every blast): each destroyable placed model within radius of pos (its size counted) loses
// damage x (1 - distance / radius)
void blast(const double pos[3], double radius, double damage);
// Takes `amount` off placed model id's health (team: the shooter's, 0 unknown; byPlayer: the player's shot). false
// (why) when it is not destroyable, already destroyed, no such model, or a level is not being played.
bool damage(int id, double amount, int team, bool byPlayer, std::string* why = nullptr);
// Whole again (its health full, its own model back); id 0: every one
void repair(int id);
struct State {
    double health = 0, max = 0;
    bool destroyable = false, dead = false;
};
bool state(int id, const std::string& model, State& out);
// placed_models.cpp instances(): what stands at id now. 0: the model as placed; 1: its dead model (`out`); 2: nothing
int drawAs(int id, const std::string& model, std::string& out);
// lua_update.cpp, once a frame: back to whole in level edit; the markers' lights and glows
void frame(Ctx& c);
// placed_models.cpp clear / load: forget every model's health
void clear();
// no blink word (strobe, beacon, blink) in its name: a "_glow" marker of a ship is one of its engines (ship_parts.cpp)
bool isEngineGlow(const std::string& name);
// "model_hit" / "model_destroyed" (lua_player.cpp frame): since the last take (at most 256 kept)
struct Event {
    int id = 0;
    std::string model;
    double damage = 0, health = 0;
    bool destroyed = false, byPlayer = false;
    float pos[3] = {0, 0, 0};
};
std::vector<Event> takeEvents();
}  // namespace rt::mdamage

namespace rt::lua::mdamage {
// placed.get_model_settings / get_model_health / damage_model / repair_model (lua_core.cpp)
void bind(sol::state& lua);
}  // namespace rt::lua::mdamage
