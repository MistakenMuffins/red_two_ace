// Lua mods: the player's state and the mission's, read only, and the gameplay events (lua_player.cpp).
//   player.get_health / set_health / get_lives / set_lives / get_state / get_speed / get_boost / is_wings_closed /
//   is_guns_on / get_ammo / set_ammo / is_cockpit
//   mission.stats / mission.timers
//   events: player_hit, player_died, player_respawn, player_state, lives_changed, object_destroyed, object_hit, weapon_fire,
//   object_shot
//   world.damage / set_invulnerable / is_invulnerable, world.get_health / set_health / get_max_health / get_speed /
//   get_velocity / set_speed_scale / get_speed_scale / set_weapons_on / is_weapons_on (API 2.0 phase 2)
// See API\LUA-API.md "Player and mission data" and API\research\player-data\PLAYER-DATA.md.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::player {
// Adds the player.* reads and the mission table (lua_core.cpp start, after play::bind / level::bind).
void bind(sol::state& lua);
// Drops the Lua callbacks (lua_core.cpp reload).
void reset();
// events.on names handled here
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Guest thread, once a frame from lua_update.cpp (before the mods' update handlers): compares the
// player's state with the last frame's and hands the events to Lua. `game` is the frame's game seconds.
void frame(Ctx& c, bool inMission, double game);
// Hooks (guest thread): WeaponInit (hle_game.cpp, after the game's code) and StatsObjectDestroyed
// (object_track.cpp, around the game's code: stats r3, object r4).
void noteWeapon(u32 craft, u32 weapon);
// StatsObjectAdded (object r4, level record r5) and ObjectDamage (object r3; byPlayer: the player's hit)
void noteAdded(u32 obj, u32 record);
// (attacker: the hit's +0x04 handle, -1 none: object_destroyed's killer)
void noteDamage(u32 obj, bool byPlayer, u32 attacker);
// API 2.0 phase 2 (2026-12-11). world.set_invulnerable: ObjectDamage (object_track.cpp) zeroes the hit for these.
bool invulnerable(u32 obj);
// world.set_min_health (2026-12-19): obj's health floor (ObjectDamage keeps it there: object_track.cpp); false = none
bool minHealth(u32 obj, s32& hp);
// world.set_speed_scale (G8): AiMoveStep (ai_brain.cpp) runs this object's movement with its frame time x this (1 = none)
float speedScale(u32 obj);
// ObjectDamage, after the game's code: queues "object_hit" (before = its health before the hit; stunned = an ion hit
// (type 2) that emptied its ion meter just now: object_track.cpp)
// ObjectBaseInit (objects.cpp, after the class file's Health and the cheats): its full health for world.get_max_health
void noteBaseHealth(u32 obj);
void noteHit(u32 obj, u32 attacker, u32 type, s32 before, bool byPlayer, bool stunned = false);
// HitSound? 7FD50AFC (hle_HitSound, scorch.cpp; hit r3, before the game's code): every shot that struck something
// with a collision record (lasers, ion, missiles, ~25 classes' Damage / OnHit: fighters, capital ships, Star
// Destroyers, walkers, landers, debris). One that struck an object (record +0x4C surface 0) queues "object_shot":
// handle (record +0x58), x y z (record +0), nx ny nz (the struck face's normal, record +0x24), type, amount,
// attacker, by_player, class. Unlike object_hit it has the place, and comes for classes that never call
// ObjectDamage (Star Destroyers).
void noteShot(u32 hit);
// AiLaserBoltFire (world_spawn.cpp; mtx r3, owner r6), LaserBoltFire (hle_game.cpp, the player's) and
// HomingMissileLaunch / an AI's BombDrop (objects.cpp), AiIonBoltFire (bolt_pool.cpp): "weapon_fire" (e.weapon
// "laser", "missile", "bomb", "ion")
constexpr int kFireLaser = 0, kFireMissile = 1, kFireBomb = 2, kFireIon = 3;
void noteFire(u32 handle, u32 mtx, bool byPlayer, int weapon = kFireLaser);
// world.set_weapons_on(h, false [, kind]): this owner's shots of that kind are stopped (the same fire hooks skip the shot)
bool weaponsOff(u32 handle, int weapon);
// the next noteFire is this weapon, whatever its caller says (bolt_pool.cpp: a plain ion shot goes out through
// LaserBoltFire, whose hook says "laser")
void nextFireIs(int weapon);
// world.set_keep_on_death: a capital ship's Killed (hle_game.cpp hle_CapitalShipKilled, obj r3): true = keep it
// (Killed returns 1: not removed), and its object_destroyed says kept
bool keepOnDeath(Ctx& c, u32 obj);
void beforeDestroyed(u32 obj);
void afterDestroyed(u32 obj);
}  // namespace rt::lua::player
