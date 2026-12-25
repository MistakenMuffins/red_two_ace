// Custom entity models (2026-12-16, API\research\custom-entity-models\PLAN.md, "host + skin"): a game object of a host
// class wears a custom .glb (weapon_models.h skins) and behaves as that class: AI, targeting, radar, team, damage, hit box
// (the host's collision), death and mission goals stay the game's own.
//
//  - Shots leave the skin's "_muzzle" nodes: every gun Fire function points its shot with AiGunAimFix? 7FCDF0E8 (gun r3,
//    muzzle matrix r4, aim point r5 or 0) right after taking its muzzle matrix (ModelNodeMatrix of the host's own barrel
//    node; OBJhothTurret::Fire? 7FD1BD54: node 4). hle AiGunAimFix: an owner (gun +0x68) wearing a skin with muzzles
//    gets the next muzzle's matrix (weapon_models skinMuzzle, one per shot, in turn) before the game bends it at the
//    target, so the bolt, its blast and its sound start there; weapon.set_gun_fire's catch then takes that matrix too
//    (hardpoints gunLaunch). The muzzle flash (AiLaserNozzleCreate) plays at that skin muzzle too (flashFromSkin).
//  - The model's <name>.json "Entity" block (model_settings.h keeps it): Host, Side, Scale, Offset, Turn, Health, Fire,
//    HeadSpeed, TurnMin, TurnMax, TiltMin, TiltMax, HideHost, Quiet, Gun, TurnAll. world.spawn{entity = "<model>"} makes the host with it (world_spawn.cpp).
//
// Lua: world.set_skin / get_skin / set_skin_part / get_skin_part / get_skin_nodes (LUA-API.md "Custom entity models").
// Game thread.
#pragma once
#include "ctx.h"
#include "lua_core.h"
#include "weapon_models.h"

#include <string>

namespace rt::skins {
// A model's Entity block as used. host: the class (0: the json names none / unknown); team 0 = the host's own.
struct Entity {
    u32 host = 0;  // "Host": turret, vehicle, ship, fighter, interceptor, bomber (by Side) or a class id
    int team = 0;  // 1 rebel, 2 imperial, 3 neutral
    wmodels::SkinOpts skin;
    double health = 0;    // 0: the host's
    int fire = 0;         // guns::Launch (0 Own: its own shot)
    std::string weapon;   // "Fire" naming a weapon file (objects\weapons\<id>.json): its guns fire that (its Model too)
    std::string gunFile;  // "Gun": a gun file (objects\weapons\<id>.json, as stats key Gun: LaserLook, MuzzleFlash*, ...)
    bool turnAll = false; // "TurnAll": a walker host's head turns all the way round (default: on for a "vehicle" host)
    bool quiet = false;   // "Quiet": the host's own sounds muted (default: on for a "vehicle" host, the walker's steps)
    double headSpeed = 0, tiltMin = 0, tiltMax = 0;  // degrees (a second); 0: the host's (a walker's tilt: walker::kSkinTilt*)
    bool hasTurn = false;                            // TurnMin / TurnMax given (both 0 or 360 apart: all the way round)
    double turnMin = 0, turnMax = 0;                 // degrees either side of its placed facing
    bool hasGun[9] = {};  // the Gun* stats keys (objects::GunStat order: GunRange, GunCone, GunBurst, GunShotGap, ...)
    double gun[9] = {};
};
// false + why: no such model, or its json has no Entity block / a bad one
bool entityOf(const std::string& model, Entity& out, std::string& why);
// After world.spawn made obj (an entity spawn): the skin, side, health, gun kind and turret numbers. Logged (tag skin).
void applyEntity(u32 obj, u32 cls, const std::string& model);
// AiLaserNozzleCreate (objects.cpp): the muzzle flash just made for the owner with this handle. A skinned owner's flash
// plays at the skin muzzle its shot leaves (the one hle AiGunAimFix took, else the next: the bolt comes after the flash)
// and follows it each frame (hle WPNLaserNozzleUpdate), its offset / drift along the muzzle's way. Game thread.
void flashFromSkin(u32 handle, u32 nozzle);
// The flash just made (nozzle) at muzzle marker i of what obj wears (the player craft's model too), following it likewise
void flashAt(u32 obj, u32 nozzle, int muzzle);
void flashUpdated(u32 nozzle);  // (hle WPNLaserNozzleUpdate, after the game's own)
// The AI bolt fire functions (hle AiLaserBoltFire, AiIonBoltFire; matrix mtx, owner handle): a skinned owner's bolt
// leaves its skin's next "_muzzle" (the matrix written over), unless hle AiGunAimFix moved this shot already. Hosts
// with no AiGunAimFix in their Fire (walkers: AtptGunFire? / AtstGunFire?, the AI fighters' lasers) aim with their own
// head / nose, which the skin follows, so the muzzle's way is the shot's.
void boltFromSkin(u32 handle, u32 mtx);
// A skinned object's name for panels and lists (the editor's object panel and hover, EDIT STATS, cutscene lists): its
// model's json "Name", else the model's file name. "" when it wears no skin (callers keep the class's name).
std::string nameOf(u32 obj);
}  // namespace rt::skins

namespace rt::lua::skins {
// world.set_skin / get_skin / set_skin_part / get_skin_part / get_skin_nodes (lua_core.cpp start, after worldspawn::bind)
void bind(sol::state& lua);
// placed.get_model_settings's `entity` (model_damage.cpp): the Entity block as a table, nil when none
sol::object entityTable(const std::string& model, sol::this_state ts);
}  // namespace rt::lua::skins
