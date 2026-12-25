// Lua: the free camera and its scene cameras (lua_camera.cpp, on camera_api.h). See
// API\LUA-API.md, "Camera".
#pragma once
#include "lua_core.h"

namespace rt::lua::camera {
// Adds the table camera (lua_core.cpp start, after pause::bind).
void bind(sol::state& lua);
// Ctrl+R: the toggle key off until a mod (freecam) asks for it again.
void reset();
}  // namespace rt::lua::camera
