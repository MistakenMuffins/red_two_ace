// Gun swaps (guns.cpp; 2026-12-01): the AI guns of an object and the function each fires with.
//
// An object's AI guns are a list at obj+0xE8 (next gun at gun+0x84; OBJsimpleAI+::WeaponsUpdate? 7FCDCAA0 walks it).
// Each gun (AiGunInit? 7FCDE874 -> 7FCDD730) has its owner at +0x68, ammo +0x98 (s16, -1 unlimited) and the function
// it fires with at +0x90: AiGunFire? 7FCDEF58 calls it as fire(owner r3, gun r4). The TIE bomber's gun (+0x2F4) fires
// 7FCF7E7C (BombDrop), the Calamari HQ's 7FD08E64 (OBJcalamariHeadquarter::Fire), ...
// A swap writes another fire function there. Fire functions may read fields only their own class has: an untried
// swap can crash. The kinds of guns are learned from the objects seen in play (<user>\debug\gun_types.txt) on top of
// the ones found in the code.
//
// Threads: list / setFire / frame on the game thread; types / label from any thread.
#pragma once
#include "ctx.h"
#include "objects.h"
#include "shoot_down.h"

#include <string>
#include <vector>

namespace rt::guns {
struct Gun {
    u32 addr = 0;  // the gun block
    u32 fire = 0;  // what it fires with now (gun +0x90)
    u32 orig = 0;  // what it fired with before a swap (= fire when not swapped)
    int ammo = -1; // gun +0x98 (-1 unlimited)
};
std::vector<Gun> list(u32 obj);
// index from 1; fire 0 = back to its own. false: no such gun / not a fire function
bool setFire(u32 obj, int index, u32 fire);

struct Type {
    u32 fire = 0;
    std::string from;  // the object it was seen on / found in ("TIE Bomber", "class 0x9B", ...)
};
std::vector<Type> types();
std::string label(u32 fire);  // "TIE Bomber (7FCF7E7C)" or "7FCF7E7C"
bool isFireFunction(u32 fire);

// weapon.set_gun_fire (2026-12-15, research TURRET-GUNS.md section 5B): a gun that launches a missile, bomb or ion bolt
// from its own muzzle at its own target instead of its fire function's shot. The game's AiGunFire still runs (ammo, burst,
// gaps: its timing stays the gun's own) with the fire function blanked, then hle_AiGunFire (world_spawn.cpp) launches
// ours (hardpoints::gunLaunch). Kept by gun block and owner until the mission ends.
enum class Launch { Own = 0, Homing, Proton, Cluster, Bomb, Ion };
struct GunLaunch {
    Launch kind = Launch::Own;
    int damage = 0;           // 0: the launcher's own
    u32 sound = 0xFFFFFFFFu;  // a game sound id at the muzzle, 0xFFFFFFFF: the kind's default
    double width = 0, length = 0;  // an ion bolt's (0: the Y-wing's own; EDIT STATS WEAPON: the file's)
    double speed = 0;              // the shot's speed (0: the kind's own; a weapon file's LaserSpeed (ion) / Speed)
    objects::ModelRef model;  // a missile / torpedo / bomb's model and trail (the weapon file's Model, ModelScale, ModelRotate, Spin, Trail)
    shootdown::Settings shootDown;  // a missile / torpedo / bomb bolts can shoot down (the weapon file's Destroyable, MissileHealth, HitRadius, Effect)
};
// gun: a gun block of `owner` (objects::gunsOf)
void setLaunch(u32 gun, u32 owner, const GunLaunch& l);
// the gun's launch (kind Own: none); `gun` a gun block, its owner +0x68 must still be the one it was set for
GunLaunch launchOf(u32 gun);
const char* launchName(Launch k);  // "laser" (Own), "homing", "proton", "cluster", "bomb", "ion"
void frame(double dt, bool inMission);  // learns the guns of the objects in the level; mission end: forgets swaps
}  // namespace rt::guns
