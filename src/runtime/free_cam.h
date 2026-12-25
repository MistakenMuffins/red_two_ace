// The free cam (free_cam.cpp): Blender's viewport controls on the camera API (camera_api.h), for anyone - the freecam
// mod (Ctrl+E), trailer_shots, the free_cam cheat, the level editor. Mouse and keyboard only. The keys below are the
// defaults: the launcher's Controls > FREE CAM rebinds them (cam_keys.h); the mouse and the numpad views are fixed.
//
// Ctrl+E turns the camera on in a mission once a mod allows it (camera.set_toggle_key). It takes the flight
// camera's place: the game keeps running (Space pauses the world) and draws from where the camera is.
//
//   Orbit / pan / zoom        middle mouse drag / Shift + middle drag / wheel or Ctrl + middle drag
//                             (Alt + left drag does the middle button's job: Blender's Emulate 3 Button Mouse);
//                             with an object selected the orbit circles it and the wheel zooms toward it
//   Views                     Numpad 1 / 3 / 7 front / right / top (Ctrl: back / left / bottom),
//                             Numpad 4 / 6 / 8 / 2 orbit 15 degrees, Numpad 9 the other side.
//                             The number row works the same (Emulate Numpad).
//   Frame                     Numpad . the selected object, else the player's craft; Home: back to the game's camera
//   Top view / map middle     T straight down over the pointer's ground spot / Shift + C the map's middle
//   Fly                       F: W A S D, Q / E down / up, mouse looks, Shift faster, Alt slower, wheel = speed;
//                             F or left click keeps the spot, right click or Esc goes back to where it started
//   Zoom                      never stops at the orbit point (it is pushed ahead), unlike Blender
//   Panel                     N shows / hides the panel on the right (switches, speeds, keys)
//   World                     Space pauses / runs the world (the camera keeps moving)
//   Smoothing                 [ and ] : how long the camera eases after the input (0 to 2 s)
//   Esc                       leaves a scene camera's view, else deselects
//   Mod windows               a mouse-only one (spawn_test) keeps the camera on: the mouse over it is the window's,
//                             the rest is the camera's
//
// Tools add their own work through ext.h: keys and mouse presses before the free cam's (camToolKey / camToolMouse),
// drawing in the world with its view and its clicks (camToolDraw), rows in its panel (camPanelRows), keys on the
// Controls page (viewKeys).
//
// Threads: the input layer runs on the event thread, the controller on the game thread (the camera API's frame),
// draw on the render thread.
#pragma once
#include <SDL3/SDL_keyboard.h>

#include "camera_api.h"

struct ImDrawList;

namespace rt::freecam {

void init();                          // input.cpp init: the input layer (keyboard and mouse while the camera is on)
void draw(ImDrawList* dl, float ui);  // render thread (gfx/menu.cpp): the grid, Lua's marks, the tools, status, panel
bool walking();                       // fly (WASD) is on (Lua camera.free_cam())
// Enter (the player's START key) pressed while the camera holds the keyboard: true for a few controller polls
// (input.cpp adds START)
bool startPulse();

// ---- for tools (ext.h camToolKey / camToolMouse / camToolDraw) ----------------------------------------------------
// A key press (not a repeat) while the camera has the keyboard. early: before the toggle key (a tool's key that
// shares it), only when not flying; else after the fly keys, before the free cam's own.
struct ToolKey {
    SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
    SDL_Keymod mods = SDL_KMOD_NONE;
    bool early = false;
};
// A mouse button press, or the wheel (notches: + = up) while the camera has the mouse and is not flying
struct ToolMouse {
    bool wheel = false;
    int notch = 0;
    int button = 0;  // SDL_BUTTON_*
    SDL_Keymod mods = SDL_KMOD_NONE;
    float x = 0, y = 0;  // window pixels
};
// Inside the free cam's draw: the view, the pointer and this frame's click
struct ToolDraw {
    ImDrawList* fg = nullptr;     // over everything (hints)
    ImDrawList* world = nullptr;  // under the GUIs (markers in the world)
    float ui = 1.f;
    cam::View view;
    float mx = -1, my = -1;       // the pointer (display pixels; mx < 0: not known)
    float sx = 1, sy = 1;         // window pixels to display pixels
    bool click = false, right = false;  // a press in the world this frame (left / right), at cx, cy
    float cx = 0, cy = 0;
    bool held = false;            // the left button still down since a press in the world
    bool walk = false;            // flying (the pointer is the view's)
    bool overPanel = false;       // the pointer is over the free cam's panel or an ImGui window
    bool clickOnPanel = false;    // the click was
    float panelBottom = 0;        // where a tool's panel on the right goes (under the free cam's)
    // out: the click was the tool's (camera.clicks does not count it)
    bool clickTaken = false;
};

}  // namespace rt::freecam
