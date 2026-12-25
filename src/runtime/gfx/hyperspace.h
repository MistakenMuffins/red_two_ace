// Hyperspace exit (gfx/hyperspace.cpp; thread "Recreate the hyperspace exit effect", 2026-12-15): the drop out of
// lightspeed from a reference clip. At the start a white flash; the screen is full of long star streaks pointing
// out from one spot (the middle of the screen, where you are heading) that shrink to dots and fade; the camera's FOV
// starts wide and eases back to its own (camrig::fovKick); the edges of the picture are smeared toward that spot (a
// radial zoom blur, sharp in the middle) and clear as the streaks shrink; your craft is carried forward at a speed that
// eases off to nothing, the chase camera with it (so the craft stays put on the screen).
//
// How: start() sets it going on the camera clock (CameraUpdate's frame time: it waits while the game is paused).
// cameraStep (camera_rig.cpp onCameraUpdate, before the game's update) moves the craft and the camera's views on.
// mark() (hle_SprayParticlesDraw, after the game's spray particles, before the screen warp) queues this frame's look
// and puts the marker 0x7E000000 | kHyperMagic | n into the GX stream; at the marker the bridge (gx_bridge.cpp) calls
// run(): the streaks are drawn just in front of the cleared depth (behind every model, as the real stars), then the
// picture so far is copied (resolve_pass) and drawn back blurred and flashed. The cockpit and the HUD (drawn later)
// stay sharp. Nothing runs while it is not playing.
//
// The tunnel (2026-12-15: "need to do that tunnel effect too"; "ship can remain stationary in the warp tunnel"):
// with Exit.tunnel > 0 the exit is put off that long and the hyperspace tunnel plays first: a deep navy sky with wide
// soft white beams rushing outward from a flickering white core in the middle (2nd reference clip, 2026-12-18), going
// paler near the end, ending in a white-out that becomes the exit's flash. It covers everything farther than Exit.keep from the camera (a
// full-screen quad at that depth: your craft and anything that close stay in front), drawn at the same marker before
// the blur pass. Your craft is held where it was (no speed push) until the exit begins.
#pragma once
#include "../ctx.h"

namespace sol {
class state;
}

namespace rt::gfx::hyper {

constexpr u32 kHyperMagic = 0x5C53C0;  // (4 values)

struct Exit {
    double secs = 2.5;      // the whole exit (streaks to dots, FOV back, speed gone; 3rd clip ~1.3 s, setting 2026-12-18: 2.5)
    double fov = 0.0;       // the FOV it starts at (vertical degrees; 0 = no FOV kick; picked 2026-12-15: 0)
    // the wide FOV on the background only (2026-12-15: "our ship should remain completely fine, the fov
    // stretches it" / "same goes for the cockpit"): the camera keeps its own FOV; the blur pass squeezes everything
    // farther than `keep` toward the middle of the screen as a wider FOV would (the streaks drawn spread out to match),
    // so your craft (chase view) and the cockpit (drawn after the pass) are never changed. Where the squeeze would need
    // picture from past the screen's edge it smears the edge and darkens it. true = the old real FOV kick (camrig).
    bool fovReal = false;
    double keep = 200.0;    // things closer to the camera than this are left alone (your craft): the squeeze, the tunnel
    double streaks = 2.0;   // the streaks' starting length outward from their star (1 = 0.3 - 1.2 x its distance from the middle; 0 = none)
    double count = 2.0;     // how many (1 = 1500)
    double width = 2.0;     // their thickness (1 = about 1.5 pixels at 1080 lines)
    double brightness = 4.0;
    double blur = 0.8;      // the zoom blur (0 none .. 1 strong)
    double flash = 1.0;     // the white flash at the start (0 none .. 1 full white)
    double flashSecs = 0.1;  // (3rd clip: the white-out ends in a hard cut to space)
    float flashColour[3] = {0.91f, 0.95f, 1.f};
    float streakColour[3] = {0.82f, 0.9f, 1.f};
    double speed = 0.0;     // the extra forward speed at the start (units a second; 0 = none): held, then down to 0
    // arrive from far away (2026-12-15: "the craft would have to actually be really far away THEN hyperspace in"):
    // > 0: the craft (and camera) jump back this far along its nose at the start, then cover it in `secs`: full speed from the
    // flash, then a hard brake over the last `brake` share (2026-12-18, 3rd clip), arriving where it was when the exit began. Out of bounds is
    // off meanwhile (the no_bounds cheat, put back after). Replaces `speed`. 0 = the speed push instead.
    double distance = 10000.0;
    // the share of `secs` spent braking at the end (speed (1 - u)^2 through it; full speed before). 3rd clip: about 0.4
    double brake = 0.4;
    float centre[2] = {0.f, 0.f};  // the spot the streaks point out of (screen, -1..1 each way; 0, 0 the middle)
    // the tunnel before the exit (0 = none: the exit at once)
    double tunnel = 2.0;       // seconds (the clip: about 1.9; 0 = none)
    double tunnelSpin = 0.05;  // its turn round the middle (turns a second; minus = the other way; 2nd clip: barely)
    double tunnelCurl = 0.0;   // how much the beams curl round the middle (a swirl; 0 = straight, as the 2nd clip)
    double tunnelSpeed = 4.0;  // how fast the beams rush outward (setting 2026-12-18)
    float tunnelColour[3] = {0.17f, 0.3f, 0.74f};  // the sky's blue (2026-12-15: a little darker and bluer than the clip)
};

// game thread
void start(const Exit& e);
void stop();
bool playing();
double progress();  // 0..1 through the tunnel and the exit together (1 when not playing)
bool inTunnel();    // true while the tunnel plays (before the exit)
// camera_rig.cpp onCameraUpdate, before the game's update (camera r3, frame time): the clock, the speed push
void cameraStep(u32 cam, double dt, bool rigHolds);
// after the game's camera update (camera_rig.cpp): during the exit, pins the chase camera where it sat on the craft
void cameraAfter(u32 cam, bool rigHolds);
// hle_SprayParticlesDraw: queue this frame's look and write the marker (not playing: nothing)
void mark();
// gx_bridge.cpp at the marker (a perspective view)
void run(u32 n);

}  // namespace rt::gfx::hyper

namespace rt::lua::hyper {
void bind(sol::state& lua);  // fx.hyperspace_exit / hyperspace_stop / get_hyperspace_state (lua_core.cpp)
void reset();                // Lua reloading: it stops
}  // namespace rt::lua::hyper
