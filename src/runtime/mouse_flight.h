// Mouse flying (mouse_flight.cpp): the mouse steers the player's craft in flight, on top of the
// main stick. Settings: mouseMode / mouseSensitivity / mouseInvertY (F1 > Controls > MOUSE
// FLYING). The buttons are pad bindings (input.cpp defaultKeyboard: left = A, right = B).
#pragma once
#include "runtime.h"

struct PADStatus;
struct ImDrawList;

namespace rt::mouse {

void init();  // with Aurora's pads (input.cpp init): registers the input layer that reads the mouse
// once per retrace from input::poll, after the gyro: adds the mouse to port 1's main stick and
// buttons while the player's craft flies
void apply(PADStatus& port1);
// render thread (gfx/menu.cpp), inside an ImGui frame: the virtual stick's cursor
void draw(ImDrawList* dl, float ui);
bool active();  // the mouse flies the craft now (captured, pointer hidden)

// Mouse aim (mouse_mode=aim): the flight camera and the player's craft each game frame
// (hle_game.cpp, game thread); vectors in world space (y is height)
struct View {
    bool valid = false;
    float eye[3], right[3], up[3], back[3];  // the camera: its eye and axes (it looks down -back)
    float proj[16];                          // its 4x4 projection (view +0xA4)
    float aspect;                            // the picture it fills (view +0x12C), centred in the window
    float craftPos[3], craftFwd[3];          // the craft's position and nose (+0x84 matrix row 3)
    float craftRight[3];                     // its right wing (+0x84 matrix row 0): the bank (mouse aim's auto-level)
};
void setView(const View& v);
// game thread, from LaserAutoAim: the world point the guns should fire at and how far (radians)
// they may turn toward it; false: not aiming with the mouse (the game's own aim)
bool gunTarget(float out[3], float& maxTurn);
// game thread (Lua world.pick, wingman_cmd.cpp): the mouse aim's ray, the camera eye and the aim's unit
// direction in world space; false when mouse aim isn't steering now
bool aimRay(float eye[3], float dir[3]);
// any thread: a copy of the flight camera and craft (set every frame there is a player craft, whatever the
// mouse mode; wingman_cmd.cpp's lock icon); false: none now
bool view(View& out);
// any thread: the middle mouse button is held while the mouse flies the craft (wingman_cmd.cpp input.mouse_held)
bool middleHeld();
// game thread (hle CraftAutoRollRate): 0..1, how much of the game's roll back to level to use now: eases in
// (smoothstep) from when mouse aim let go of the stick to level the craft; 1 otherwise
float levelEase();

}  // namespace rt::mouse
