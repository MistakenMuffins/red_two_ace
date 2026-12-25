// Cheats: checked native toggles that Lua mods, the F1 menu and passcodes all switch.
//
// A mod never touches memory: it calls cheats.set("game_speed", 2) (lua_cheats.cpp), and this
// module checks the name, clamps the value and does the work in its own hooks. Every value is
// per session (nothing goes to settings.ini): a fresh start has the cheats here off. The five F1
// cheats (invincibility, infinite lives, infinite bombs, perfect stats, all craft) stay settings
// of their own; their cheat is on when either the setting or the cheat says so.
//
// Kinds
//   toggle   on / off                      (invincible, no_overheat, no_bounds, free_cam, ...)
//   number   a multiplier, clamped         (game_speed 0.25..4, enemy_damage 0..10, enemy_health, enemy_spawns, ...)
//   action   done once when asked          (skip_cutscene, next_cutscene, next_objective, win)
//   (an entry marked unavailable is listed but does nothing yet; none now)
// free_cam is the free camera's own switch (camera_api.h, Ctrl+E), not a value kept here.
//
// Threads: set / get / run are safe from any thread (the F1 menu draws on the render thread,
// Lua runs on the game's); the hooks below run on the game's thread.
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

namespace rt::cheats {

enum class Kind { Toggle, Number, Action };

struct Info {
    const char* name;   // the Lua name: "game_speed"
    const char* label;  // for menus: "Game speed"
    const char* help;   // one sentence
    Kind kind;
    double min, max, step, def;  // numbers (toggles: 0 / 1)
    bool available;              // false: listed, not built yet (needs research)
};

// Every cheat, in menu order.
const std::vector<Info>& list();
const Info* find(const std::string& name);

// The value now (toggles 0 / 1, numbers the multiplier; an action 0). Unknown names: 0.
double get(const std::string& name);
// Sets a toggle or number (clamped, numbers snapped to their step); false for an unknown,
// unavailable or action name. `who` goes to the log ("F1 menu", the mod's name).
bool set(const std::string& name, double value, const char* who);
// Runs an action (skip_cutscene, next_cutscene, next_objective, win); false when unknown or
// not an action. The work happens on the game's next frame.
bool run(const std::string& name, const char* who);
// Every toggle and number back to its default.
void resetAll(const char* who);
// "game speed x2, invincible, ..." (empty when nothing is on): the F1 page and the overlay.
std::string summary();

// The F1 cheats: on when the setting or the cheat is.
bool invincible();
bool infiniteLives();
bool infiniteAmmo();
bool perfectStats();
bool allCraft();
bool noOverheat();    // the no_overheat cheat (objects.cpp laserHeatUpdate: lasers with a HeatTime never get hot)
bool friendlyFire();  // the friendly_fire cheat (object_track.cpp hle_ObjectDamage / hle_CraftHitIgnored)

// --- hooks (hle_game.cpp, object_track.cpp) ------------------------------------------------------
// hle_GameFrameDelta, after game.set_speed / the editor's pause: game_speed scales the frame time (f1).
void scaleFrameDelta(Ctx& c);
// hle_GameFrameDelta, once per frame with the other per-frame work: config multipliers, laser heat, boost.
void frame(Ctx& c);
// hle_GameFrameDelta's scene skip (hle_game.cpp): skip_cutscene was asked since the last call.
bool takeSceneSkip();
// object_track.cpp: next_cutscene / next_objective / win asked since the last call
// (0 none, 1 next cutscene, 2 next objective, 3 win)
int takeStoryRequest();
// hle_ObjectBaseInit (objects.cpp), after the stat files' health: enemy_health and enemy_spawns look at the new
// object a frame later (frame), once its team is set: an enemy's health is multiplied, an enemy fighter made by an
// original mission gets its twins (world.spawn copies).
void objectInit(u32 obj, u32 record);
// hle_PlayerCraftDamage (hle_game.cpp), in place of its call to the game's own body: enemy_damage.
void playerCraftDamage(Ctx& c);
// hle_AiGunUpdate (hle_game.cpp), in place of the game's own body: the enemy fire rate cheats.
void aiGunUpdate(Ctx& c);
// hle_CraftAtEdge (hle_game.cpp), in place of the game's own body: no_bounds.
void outOfBoundsCheck(Ctx& c);
// hle_BoltFire (hle_game.cpp), around the game's own body: a player craft made faster (ship_speed,
// or a bigger MaxSpeed in the object stat files) fires faster bolts, so they stay ahead of it.
void laserBoltFire(Ctx& c);
// The player's torpedoes, missiles and bombs follow the same speed-up as the bolts (2026-12-07: a faster X-wing left
// its torpedo behind): speed v x ship_speed x objects::speedScale (when > 1); lead: never slower than the craft + 150
// (not for bombs). hardpoints.cpp launch / launchAs.
double projectileSpeed(double v, bool lead);

}  // namespace rt::cheats
