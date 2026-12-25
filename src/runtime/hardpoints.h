// Hardpoints and custom weapon launches (hardpoints.cpp). Plan: API\research\object-json\OBJECT-JSON.md sections 15-16.
#pragma once
#include "ctx.h"
#include "guns.h"
#include "objects.h"

#include <array>
#include <vector>

namespace rt::hardpoints {
using objects::Fires;
// Custom weapons C1: a player shot whose point fires a torpedo, cluster missile or bomb (s.fires, objects::shapeShot /
// extraShots) leaves through the game's launcher instead of LaserBoltFire, from `matrix` (the shot's fire matrix,
// 0x40 bytes, position +0x24), with s.damage / s.speed / s.radius (0: the game's own) as `owner` (handle). Each point
// waits s.cooldown seconds between two. true: handled (fired or cooling), false: a bolt (laser / ion). Game thread.
// C2: s.count of them, each turned up to s.spread degrees off the aim; torpedoes / cluster missiles with s.radius get a
// blast where they end (s.blastDamage, 0: s.damage), bombs their own (BombDrop's radius).
bool fire(Ctx& c, u32 craft, u32 matrix, const objects::Shot& s, u32 owner);
// weapon.launch (2026-12-11, the Ship Gallery's FIRE): one torpedo, cluster missile, bomb or ion bolt from any object
// `obj` (its own matrix, from `ahead` units in front of its middle, along its nose), as the object's shot (owner = its
// handle). damage 0: the launcher's own (proton: X-wing, cluster: Vader's TIE, bomb / ion: Y-wing). Returns the
// missile / bomb (0 none; an ion bolt 1). `sound`: a game sound id (sounds.txt, e.g. 0x5 the X-wing's torpedo) played at
// the object as it launches (SoundPlay? 7FD512F8; the game's launchers make none, the player's craft plays its own);
// 0xFFFFFFFF none. Game thread, from a frame.
u32 launchFrom(Ctx& c, Fires kind, u32 obj, s32 damage, double ahead, u32 sound = 0xFFFFFFFFu);
// weapon.shoot (2026-12-11, node guns: the blockade runner / medical frigate firing from Ship Editor nodes): one game
// laser bolt (LaserBoltFire 7FC6F1D0) from `from` along `dir` (need not be unit), as `obj`'s shot (owner = its handle:
// its team, kills and friendly fire count as that object's). look: 0 green, 1 red, 2 ion, 3 pink, 4 pink large. damage /
// speed / width / length 0: the Y-wing's own laser numbers (objects::launchDefaults(Ion)). sound: a game sound id at
// `from`, 0xFFFFFFFF none. Game thread, from a frame. false: no such object or no direction.
// weapon.launch(h, "homing") (API 2.0 phase 2, 2026-12-11): one TIE fighter homing missile (HomingMissileLaunch 7FC71584,
// through its hook: the object's MissileSpeed / MissileDamage / MissileTurnRate) from `obj` (a flight group: its first
// fighter), at your craft, with the AI missile table's entry 1 (speed, damage unless `damage` > 0, turn rate). Returns
// the missile (0 none). Game thread, from a frame.
u32 launchHoming(Ctx& c, u32 obj, s32 damage, double ahead, u32 sound = 0xFFFFFFFFu);
// weapon.set_gun_fire (guns.h GunLaunch): one launch for AI gun `gun` (hle_AiGunFire, after the game's own AiGunFire).
// From each muzzle its own fire function shot from (`muzzles`: the matrices its bolts or missiles had, aimed, caught by
// muzzleCatch), else from a turret's barrel node +0x288, else the gun's node +0x70, else the owner's middle, bent at its
// target by AiGunAimFix? 7FCDF0E8; as the owner's shot; homing missiles home on the gun's own target (+8). Returns the
// missile / bomb (an ion bolt 1, 0 none). Game thread.
// A smoke trail's own colour (weapon file "TrailColor"): around OBJFXTrail::Draw (hle_OBJFXTrailDraw); true when
// GXSetTevColorIn's args were changed for it
void trailDrawBegin(Ctx& c, u32 trail);
void trailDrawEnd(Ctx& c);
bool trailTevColorIn(Ctx& c);
u32 gunLaunch(Ctx& c, u32 gun, const guns::GunLaunch& l, const std::vector<std::array<u32, 16>>& muzzles = {});
// The muzzle catch (2026-12-16: the Maw gun tower's missiles left from its base): around a swapped gun's AiGunFire its
// fire function runs as it always does; its shots don't go out: each AI bolt / ion bolt / homing missile hook hands its
// matrix (aimed, at the real muzzle) to muzzleCatch and stops, and its muzzle flash, blast and sounds are skipped
// (muzzleCatching). muzzleCatchEnd gives the matrices (at most 4). Game thread.
void muzzleCatchBegin();
std::vector<std::array<u32, 16>> muzzleCatchEnd();
bool muzzleCatching();
bool muzzleCatch(u32 mtx);  // true: caught (the shot must not go out)
bool shootFrom(Ctx& c, u32 obj, const double from[3], const double dir[3], int look, s32 damage, double speed, double width,
               double length, u32 sound = 0xFFFFFFFFu);
// weapon.shoot's "own collision" (2026-12-11: node gun bolts hit their own ship): the game's bolt sweep already
// passes through the shooter itself (LaserBoltUpdate 7FC6E120 hands CollisionSweep 7FCACD0C the bolt's owner list,
// bolt +8 owner, +5 count 1; ObjectsRefAdjust? 7FC0CECC bumps each one's +0x7A for the sweep and CollisionLeafTest?
// 7FCAC880 skips objects with +0x7A != 0), but not the objects that sit on it: a blockade runner's two guns, a world.spawn
// ship's parts, whatever a mod lists. setShotGroup gives an owner handle the objects its bolts pass through as well
// (replacing the last list; the owner itself is left out). shotGroupBegin / End go round each LaserBoltUpdate
// (bolt_end.cpp) and bump / unbump those objects' +0x7A the same way. Game thread.
void setShotGroup(u32 owner, const std::vector<u32>& objs);
void shotGroupBegin(u32 owner);
void shotGroupEnd();
void clearShotGroups();
// LaserMuzzles (objects::CraftExtras, 2026-12-22 the V-wing): which "_muzzle" markers of the model the player's craft
// wears its next shot leaves from: all of them, or the next in turn (moved on when `advance`: the bolt; the flash comes
// before it). Empty: none, it fires from the base craft's guns. fromMuzzle: dst = the shot's matrix src moved to marker
// i, turned to meet src's own line kMuzzleMeet units ahead (the barrels of a wide craft sit far off its aim).
std::vector<int> muzzlesFor(u32 craft, bool advance);
bool fromMuzzle(u32 craft, int i, u32 src, u32 dst);
// A trail (FXTrailCreate's handle) drawn in 0xRRGGBBAA instead of white, as a weapon file's TrailColor
void tintTrail(u32 handle, u32 rgba);
// C2 Spread: dst = the object matrix src (0x40 bytes) turned at random up to deg degrees off its forward row (cheats.cpp
// laserBoltFire: Count / Spread bolts).
void spread(u32 src, u32 dst, double deg);
// RS hold-to-lock missiles (locking_rocket.cpp): one missile from the player's craft (its secondary `weapon`: slot
// +0x520, the slot's damage and speed) homing on handle `target` (-1: none, it seeks), flying `weave`, with the
// weapon file's Model / Trail / BlastRadius / Effect. Returns the missile (0 none). Game thread, from a frame.
u32 fireLocked(Ctx& c, u32 craft, u32 weapon, u32 target, const objects::Weave& weave);
// The same launch with its numbers given (a LockOn primary, objects::OwnWeapons, 2026-12-15 the TIE bomber): damage /
// speed (0: the proton torpedo's), PlayerHomingParams slot, the weapon file's extras (Model, trail, BlastRadius, Effect);
// points: from the craft's SecondaryHardpoints, else its middle.
u32 fireLockedAs(Ctx& c, u32 craft, u32 target, s32 damage, double speed, u32 slot, const objects::SecondaryExtras& ex,
                 const objects::Weave& weave, bool points);
// C2: the blasts of torpedoes / cluster missiles that ended since the last frame (lua_update.cpp frame, every frame).
void frame(Ctx& c);
// A blast at pos now, as a torpedo's (C2): every object of list 9 but `owner` within radius takes damage x (1 - distance
// / radius) (ObjectDamageByHandle? 7FCDD6B4, attacker `owner`; 0xFFFFFFFF = none, as the game's own box does). Returns
// the handles hurt. No effect (the caller plays its own). Game thread, from a frame (big_bolt.cpp).
std::vector<u32> blastAt(Ctx& c, const double pos[3], double radius, double damage, u32 owner);
// hle SoundPlay (object_track.cpp): true = don't play. The player's torpedo launch sound (the launcher's vt +0x18
// 7FC66178: sound 5 / 6 after CraftSecondaryWeaponUpdate? 7FC39BF0 fires) when the craft's WeaponSecondary file has
// "Trail": false (the default with a Model: a custom projectile brings its own LaunchEffect). lr = SoundPlay's caller.
bool quietSound(u32 lr);
// TorpedoFire's hook (hle_game.cpp hle_TorpedoFire): the proton torpedo leaves through the craft's hardpoints
void torpedoFire(Ctx& c);
}  // namespace rt::hardpoints
