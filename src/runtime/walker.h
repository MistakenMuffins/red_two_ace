// Walkers under engine control (walker.cpp): the walker profile of control.h. Thread "Make walkers and turrets fully
// drivable" (2026-12-06), replacing the cutscene-flag puppet and the parked player craft of 2026-12-01.
//
// How the game moves a walker (static read 2026-12-06): an AT-ST / AT-PT has no steering of its own. Its AI state
// (WalkerState1? 7FD160A4 for the AT-ST) calls AiMoveStep 7FCE54F8 on its mover (+0x10C), which only follows a level
// path record (PathFollowerStep? 7FCE59D0: writes the matrix +0x84, place +0xA8, velocity +0xB4 and speed +0xC0
// itself). The state then snaps it to the ground (ObjectSnapToGround?, GroundHeightAt?, a CollisionRay down) and,
// in cutscene mode (flag +0 & 0x20), picks the walk or stand clip from the speed +0xC0 (AnimPlayClip?, clip ids at
// 0x7FDF8230 / +4). A free-spawned walker has no path: its mover does nothing.
//
// So under control the walker is moved the way its path follower moves it, at the same point of its own update:
// hle AtstUpdate 7FD165D0 / AtptUpdate 7FD049E8 (OBJatst / OBJatpt::Update, vt +0xC). For a controlled walker:
//   1. the step: speed eases to the input (accel), heading turns (turn rate), a CollisionRay ahead (mask 0xC, as the
//      ground ray) stops it at buildings and steep ground; rows +0x84 / +0x90 / +0x9C, x / z +0xA8 / +0xB0, velocity
//      +0xB4..+0xBC and speed +0xC0 written, as the path follower does;
//   2. the head: joint 0 (yaw) and joint 4 (-pitch) of the anim (AT-ST +0x1A0, AT-PT +0x1B8) with JointAngleSet?
//      7FC98BD4, before the update's model step (ObjectAddModel? runs the pose), so the pose is this frame's;
//   3. the game's own Update with the cutscene flag on for the call only: its path step (AiMoveStep) and head AI
//      (AtstHeadAim? / AtptHeadAim?) are skipped, the ground snap and the clip by speed run as for a scripted walker;
//   4. after it: the head node's matrix (ModelNodeMatrix 7FC1171C, AT-ST node 0x28, AT-PT 0x0A) for the camera and
//      control.head, and shots (AtstGunFire? 7FD14B90 / AtptGunFire? 7FD0375C) when asked, at fire_interval.
// The AI guns hold fire (hle AiGunFire, world_spawn.cpp: control::holdsFire).
// A walker riding one of our paths (spline_path.cpp, cutscene flag on) is not controlled: its head AI (AtstHeadAim? /
// AtptHeadAim?), which Update skips under the flag, runs before its Update (walker.cpp pathHeadAim), so it aims as off one.
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <string>

namespace rt::control {
struct Entry;
}

namespace rt::walker {
// control.take: an AT-ST or AT-PT? Fills the entry's kind, heading and right-row sign from the object. false + why.
bool accept(Ctx& c, control::Entry& e, std::string& why);
// The class's own values for the options control.take left out (speed: objects::walkSpeed).
void tune(control::Entry& e);
// control.release: the walker stands (velocity and speed 0).
void released(Ctx& c, control::Entry& e);
// "AT-ST" / "AT-PT"
const char* kindName(const control::Entry& e);
// Cutscene playback (cutscene.cpp, 2026-12-07: a recorded AT-ST slid as a puppet): an AT-ST / AT-PT moved along
// its track is no puppet; each frame the cutscene puts it in place and calls script with its ground speed (world units
// a second; under 0.5: standing). Its next Update then runs as a controlled walker's (step 3 above) with that speed,
// so its legs walk at that pace (or it stands). head: {yaw, pitch} degrees body-relative onto its head joints (a
// recorded head; nullptr: left as it is). Not for a controlled one.
bool isWalker(u32 obj);
void script(u32 obj, double speed, const double* head = nullptr);
// hle JointAngleSet? 7FC98BD4 (anim, joint, angle radians): while a skinned walker updates, its head joints (0 yaw,
// 4 -pitch) go to its skin as the host's aim (wmodels::setHostAim), so the skin's "_head" / "_barrel" turn with them.
void jointAngle(u32 anim, u32 joint, double angle);
// A skinned walker's aim (its Entity): while its own head AI aims, its skin's barrel pitches from the skin's first muzzle
// up / down to the AI's target, within tiltMin..tiltMax degrees (both 0: kSkinTiltMin..kSkinTiltMax), at rate deg / s
// (0: 120). all (TurnAll): its head turns all the way round, past its class's head limits: under control (control.take:
// its turn_all default) the head yaw wraps; its head AI's yaw goes to its skin as the way to its target (the short way
// round at rate), so its skin's head and muzzles face it. The hidden host's own head keeps its limits. Game thread.
constexpr double kSkinTiltMin = -20.0, kSkinTiltMax = 80.0;
void setSkinAim(u32 obj, bool all, double rate, double tiltMin, double tiltMax);
}  // namespace rt::walker
