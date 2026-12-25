// The Hangar Bay (hangar_bay.cpp): a cleared-out COPY of a ship-select hangar, its own screen. No
// custom map, no level editor, no free camera, and none of the game's hangar code (OBJhangar, the pilot, the parked
// ships) or the game's own hangar model: the room is the disc's model copied to a .glb (rl_import.h "rl:<model>@full"),
// drawn as a placed model. The game's own hangars before the story missions are untouched.
//
// A bay is a built-in folder leveleditor\hangarbay\levels\<bay>\ (the Mon Cal one: mon_cal) whose level.json loads like
// the ship-select hangar does: its host is that hangar level (l19 for Mon Cal) with "empty": true, so the hangar's
// level file is emptied (custom_level.cpp bareLevel: no room, pilot, parked ships or decorations of the game's) and
// the copied room, listed under "models", stands in the hangar's own coordinates. "stage": "hangar" (never in a
// mission list; BACK returns to the page it was opened from, nav.h), edit mode (no player craft), "editor": false.
// Its "bay" object: "spot" [x, y, z] (where a ship stands: the middle of the floor), "floor" / "ceiling" (heights the
// camera stays between: the room has no collision), "camera" {yaw, pitch, dist, min, max} (the first view round the
// spot and the zoom limits).
//
// While a bay runs, this holds the camera (camera rig holder "hangarbay") and the mouse:
//   - an orbit round a point: any drag (left, middle, right; Alt + left) spins round it, Ctrl + drag and the wheel zoom,
//     both eased over `smooth` seconds;
//   - a left click (pressed and let go without a drag) in the world counts for Lua (hangarbay.clicks) and its ray is
//     the pointer's (pointerRay: nodes.pick casts it against a ship's hull);
//   - Lua's marks (camera.marks) are drawn in the world.
// A mod window with input = "mouse" keeps the clicks over it (lua_play.cpp editorOwnsMouse). The keyboard stays the
// game's (START opens the pause menu, QUIT leaves).
//
// Lua: hangarbay.open([bay]) / close() / is_open() / info() / camera([t]) / clicks() (LUA-API "Hangar bay").
// Threads: the input layer on the event thread, frame on the game thread, draw on the render thread; one mutex.
#pragma once
#include "ctx.h"
#include "camera_api.h"

#include <string>
#include <vector>

struct ImDrawList;

namespace sol {
class state;
}

namespace rt::hangarbay {

void init();  // input.cpp init: the input layer
// Game thread, once a frame (hle_GameFrameDelta, after cam::frame): opens / closes with the bay level, eases the orbit,
// writes the pose into the camera rig. real = real seconds since the last frame.
void frame(Ctx& c, double real);
void draw(ImDrawList* dl, float ui);  // render thread (gfx/menu.cpp, beside freecam::draw): marks; the pointer's ray
bool active();                        // a bay is open and holds the camera (any thread)
bool pointerBusy();                   // a spin / zoom drag is going on (any thread; lua_play.cpp mouse sharing)
// The mouse pointer's ray (eye, unit direction; world) as last drawn; false while no bay is open
bool pointerRay(double eye[3], double dir[3]);
// camera.marks (lua_camera.cpp): the same list the free camera gets, drawn here while a bay is open
void setMarks(std::vector<cam::Mark> marks);

}  // namespace rt::hangarbay

namespace rt::lua::hangarbay {
void bind(sol::state& lua);  // the table hangarbay (lua_core.cpp)
}  // namespace rt::lua::hangarbay
