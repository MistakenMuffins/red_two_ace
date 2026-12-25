// The camera's keyboard keys (cam_keys.cpp): the free cam's (Controls > FREE CAM) and the ones tools add
// (ext::viewKeys, under their own section). Keyboard only; the launcher's Controls page rebinds them like the
// hotkeys (hotkeys.cpp captures, action hotkeys::kCamKeyAction + i). Saved in settings.ini: freecam_key_<name>
// (a tool's: <group>_key_<name>), a combination written like the hotkeys': SDL key names joined by " + ".
//
// Matching (Blender's rules): Ctrl, Shift and Alt count as either side; the number row counts as the numpad
// (Emulate Numpad) and "." as numpad ".". A press fires a key when its key is the combination's last key and the
// Ctrl / Shift / Alt held are exactly the combination's. Held keys (fly movement, faster, slower) only need their
// keys down, whatever else is held.
//
// The mouse (middle drag orbit, Shift pan, Ctrl zoom, wheel) and the numpad views (1 3 7, 2 4 6 8, 9) are fixed.
#pragma once
#include <SDL3/SDL_keyboard.h>
#include <string>

namespace rt::camkeys {

// the free cam's keys (ids 0 .. FreeCount - 1); a tool's follow (find)
enum Key : int {
    Toggle = 0,   // the free camera on / off (a mod allows it: mods\freecam)
    FreeCam,      // fly (WASD) on / off
    Panel,        // the controls panel on the right
    FrameCraft,   // frame the selected object, else the player's craft
    GameCam,      // back to the game's camera
    PauseWorld,   // pause the world
    SmoothDown,
    SmoothUp,
    FlyForward,   // held (fly)
    FlyBack,
    FlyLeft,
    FlyRight,
    FlyUp,
    FlyDown,
    FlyFaster,
    FlySlower,
    TopView,      // straight down over the pointer's ground spot
    MapCenter,    // the map's middle from a raised angle
    FreeCount
};

int count();                      // the free cam's and every tool's
int find(const char* name);       // a key by its name ("grab"), -1 none
const char* name(int k);          // "free_cam"
// (the free cam's in the chosen language: the pointer stays good until the language changes)
const char* description(int k);   // its row on the Controls page ("Fly (WASD) on / off")
const char* section(int k);       // its heading there ("FREE CAM"); resetDefaults takes it
std::string keys(int k);          // in use ("" none)
std::string label(int k);         // for panels and toasts ("F", "Ctrl + Alt + Keypad 0", "-")
std::string labelUpper(int k);    // for toasts ("SHIFT + A")
void set(int k, const std::string& text);
void clear(int k);
void resetDefaults(const char* section);  // the defaults again for one section's keys

// event thread: the press of key s with these SDL modifiers fires key k
bool pressed(int k, SDL_Scancode s, SDL_Keymod mods);
// frame: key k's keys are all down now
bool held(int k, const bool* keyboardState);

}  // namespace rt::camkeys
