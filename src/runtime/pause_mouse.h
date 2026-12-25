// The mouse on the game's pause menu (lua_pause.cpp), for hle_game.cpp mouseMenuUpdate. No sol2 here.
#pragma once
#include "ctx.h"
#include "runtime.h"

namespace rt::lua::pause {
// While the game is paused (the pointer in the menus' 640x480 layout): pointing moves the game's cursor
// to that row (a row a frame, as down / up), a click is A once it is there, and while a volume is set,
// dragging sideways changes it (left / right) and letting go ends it. Works on the game's pages and the
// mods' alike, without Lua.
struct MouseResult {
    bool overRow = false;  // the pointer is on a selectable row
    bool editing = false;  // a volume is being set (A ends it, left / right change it)
    bool open = false;     // the pause menu takes input
    bool pressA = false;   // pulse A now (a volume drag let go: ends the setting)
};
MouseResult mouse(Ctx& c, const gfx::GameMouse& m);
}  // namespace rt::lua::pause
