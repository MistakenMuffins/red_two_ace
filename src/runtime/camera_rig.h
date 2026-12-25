// The camera rig (camera_rig.cpp): our own views in the game's camera, for the free camera, Lua mods
// and (later) custom levels with no player craft. Plan: API\research\camera\CAMERA.md and the plan doc
// "Camera and player decoupling plan" (2026-12-01, phase 1).
//
// The game has one camera object ([0x80095DC8], CameraCreate 7FC1CC4C) with three 0x380-byte views:
// +0x384 the one drawn, +0x704 the one wanted, +0xA84 the one it blends away from. Every view change goes
// through CameraPushView 7FC19374 (the player's chase and cockpit views, the death and out of bounds
// cameras, cutscenes, script cameras, the hangar). A view either rides objects (eye / target handles) or
// stays where its four vectors put it (+0x00 left, +0x0C up, +0x18 forward, +0x24 eye).
//
// While someone holds the rig, the camera shows a fixed view of ours: taken with an instant push, then its
// pose written into +0x704 every frame just before CameraUpdate (hle_CameraUpdate), so the game draws,
// culls and places sounds from it as one of its own. The game's own pushes meanwhile are kept (the last
// one) instead of applied, and replayed with a blend when the rig is let go; with none kept, a player
// craft gets its chase view back (CameraAttach); with no craft the last pose stays.
//
// Holders: a stack of names ("editor", "lua"); the last to take it is the one shown. Missions only
// (main mode 3). A new level makes a new camera object: the rig takes the new one by itself.
#pragma once
#include <string>
#include <vector>

#include "ctx.h"

namespace rt::camrig {

// A camera pose in the game's own layout: left (= leftSign() * right), up, forward, eye; fov vertical
// degrees, 0 = the game's (what the camera had when the rig took it).
struct Pose {
    float m[12] = {-1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    double fov = 0.0;
};

// Game thread. take: `who` holds the rig (moves to the top if it already did); its pose starts as the
// camera's current one. release: `who` lets go.
void take(const std::string& who);
void release(const std::string& who);
// as take, but under the other holders (shown only when nobody else holds the rig): custom levels' edit view
void takeBelow(const std::string& who);
bool holds(const std::string& who);
std::string owner();            // the shown holder, "" = the game has the camera
bool active();                  // the rig's view is in the camera now
bool available();               // in a mission with a camera object
void setPose(const std::string& who, const Pose& p);
bool pose(const std::string& who, Pose& out);
// the camera's pose as drawn now (+0x384) and its fov; false: no camera
bool currentPose(Pose& out);
// the game's own fov when the rig took the camera (degrees)
double gameFov();
// +0x00 = leftSign() * right (the code says -1; measured from the game's view when the rig takes it)
double leftSign();
// a pose from an eye, a heading and a pitch (degrees: yaw 0 looks along +z, 90 along +x, pitch up +)
Pose fromAngles(double x, double y, double z, double yawDeg, double pitchDeg, double fov);
void toAngles(const Pose& p, double& x, double& y, double& z, double& yawDeg, double& pitchDeg);
// p turned about its own forward axis by rollDeg (+ = clockwise on screen; 2026-12-14, the HANDHELD sway)
void addRoll(Pose& p, double rollDeg);

// The lens (2026-12-14, Lua camera.zoom / zoom_fit / zoom_reset / handheld): a zoom and a hand-held sway laid over
// whichever view the rig shows (a Lua view, the editor's, a custom cutscene's), on real time. Not the game's own
// views (the player's chase camera): they are left as the game makes them. Game thread.
// zoom: to fov (vertical degrees) over secs (eased in and out unless ease is false); fov 0 = back to the view's own
// (the lens lets go once it is there)
void lensZoom(double fov, double secs, bool ease);
// zoom so the object at `obj` (its place +0xA8), `radius` across half, fills `share` of the screen's height, kept as
// it moves; it lets go if the object goes
void lensZoomFit(u32 obj, double radius, double share, double secs, bool ease);
// the sway: amount 0 (off) .. 3 (1 = a steady hand), reached over secs
void lensHandheld(double amount, double secs);
// the lens now: its fov (0: none), its sway amount
void lensState(double& fov, double& handheld);
// FOV kick (2026-12-15, the hyperspace exit, gfx/hyperspace.h): whatever view the camera shows (the game's own chase
// and cockpit views too, unlike the lens) starts at fov (vertical degrees) and eases back to its own over secs (eased
// in and out). fov 0 = off at once. Written into the wanted view just before the game's update and put back just after.
void fovKick(double fov, double secs);
// how long the game's view blends back in on release (seconds; 0 = cut)
double releaseBlend();
void setReleaseBlend(double s);
// what the game asked for while the rig held the camera: its view kind (+0x378), -1 none
int heldKind();

// Hooks (hooks.txt): CameraUpdate 7FC19638 (camera r3, frame time f1), CameraPushView 7FC19374
void onCameraUpdate(Ctx& c);
void onPushView(Ctx& c);

}  // namespace rt::camrig
