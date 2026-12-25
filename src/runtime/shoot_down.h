// Destroyable missiles (weapon file "Destroyable", API\research\shootable-missiles\NOTES.md): a missile, torpedo or bomb
// an AI gun launches from such a weapon file can be shot down in flight by laser bolts, anyone's but its shooter's.
//
// The game's missiles are world objects (ObjectNew 0x188, HomingMissileLaunch 7FC71584) that are not in the collision
// tree and whose Damage (vt +0x18) is the blank WObject+::CutsceneUpdate? 7FC0E078, so a bolt flies through them. Here
// each flagged one is a sphere (HitRadius) at its position (+0xA8): every frame, each laser bolt's path (LaserBoltUpdate
// 7FC6E120, bolt_end.cpp's hook: its head before and after the game's update) is tested against them. A hit ends the
// bolt there (as the game's own hit: head on the point, hit flag) and takes the bolt's damage off MissileHealth; at 0 the
// missile is held where it is with no damage left (+0xE8 hold, +0xE0 damage 0: WPNHomingClusterMissile+::Update
// 7FC706F8 then only feeds its trail) and, next frame on the game thread, its Effect plays there and it is removed
// (ObjectRemove? 7FC0CFC8). Nothing is hurt.
#pragma once
#include "ctx.h"

#include <string>

namespace rt::shootdown {
constexpr double kDefaultRadius = 6.0;  // world units (a TIE missile is about 2 long: a bolt needs some room)
struct Settings {
    bool on = false;
    double health = 1;               // MissileHealth: the bolt damage it takes (1: any bolt)
    double radius = kDefaultRadius;  // HitRadius
    std::string effect = "blast";    // the weapon file's Effect, played where it is shot down ("": none)
};
// `obj` was just launched by `owner` (a handle) from a weapon file with these settings (s.on false: nothing)
void add(u32 obj, u32 owner, const Settings& s);
// Any missile to test against (the bolt hook's fast path)
bool any();
// LaserBoltUpdate hook, after the game's update of `bolt` (a locked-cache address) whose head was at `from`: true when
// it hit a destroyable missile on the way (the bolt's head, hit flag and shrink are written)
bool boltStep(u32 bolt, const float from[3]);
// Once a frame (lua_update.cpp, game thread): the missiles shot down explode and go; gone ones are dropped
void frame(Ctx& c);
}  // namespace rt::shootdown
