// The Custom Missions room's hooks and Lua requests (mission_select.cpp). The room itself, a copy of the game's
// mission select room with the mission grid taken out, is custom_missions_room.cpp.
//
// How it goes
//   missions.open_room(fn) (Lua, main menu) -> lua_menu.cpp flush goes to screen 27 (Select Mission), whose
//   own Enter starts the room loop (main loop mode 2, MissionSelectMode). The hooked MissionSelectInit /
//   MissionSelectUpdate / MissionSelectExit then run customroom::init / update / exit instead of the game's own
//   (the game's own mission select still gets the game's functions). The controllers are the mod window's
//   (mod_ui.h); with no mod window open, B leaves.
//   missions.launch(id) / level.load(id) in the room: the room leaves the way the game's L+R+A launch does
//   (mode 3, no hangar) into the custom level's host. missions.leave(): the room fades out the way B does, and
//   the front end opens on the main menu (screen byte 4). The save is never written.
//
// Threads: the game's thread (the hooks, Lua).
#pragma once
#include <string>
#include <vector>

namespace rt {
struct Ctx;
}

namespace rt::missionsel {
// Lua asked for the room (main menu only): "" on its way, else why not. name: what the room is opened as ("" the Custom
// Missions room; "multiplayer", menus\multiplayer.lua), its screen name in nav.h
std::string requestRoom(const std::string& name = "");
std::string roomName();
// The room is asked for or up (inRoom: only up)
bool roomWanted();
// The custom room is up (from its MissionSelectInit until its MissionSelectExit)
bool inRoom();
// Once, the first frame in the room: Lua's open_room callback runs then (lua_play.cpp)
bool takeRoomReady();
// lua_menu.cpp flush, once: go to Select Mission (27) to open the room. (Leaving it, the front end opens on the
// main menu itself: MissionSelectExit sets the screen byte to 4.)
bool takeOpenRoom();
// In the room: leave it into a custom level's host (mode 3, no hangar) / back to the main menu. "" or why not.
std::string requestLaunch(int host);
std::string requestLeave();
// A custom level's QUIT is on its way to the game's mission select (main mode 2): the room opens there instead,
// and missions.open_room's function runs again (custom_level.cpp applyReturn)
void armReturn();

// ---- Play modes (2026-12-05, first user Rogue Elites) -------------------------------------------------------
// The game's own mission select: once a mod has added a play mode (missions.add_mode), A on a playable mission picture
// doesn't launch: the mission select waits (its pad reads nothing: pad block 0x7FDE97E0 +0x20 pressed / +0x22 held /
// +0 stick, cleared for its update) and Lua gets "mission_pick" (menus\mission_modes.lua shows PLAY NORMAL + the modes).
// play(mode) then launches it the game's own way, a pressed A put into the pad block for one update; a mode with
// hangar = false also holds L+R, the game's hangar skip (MissionSelectUpdate: mode 1 -> 3, 0x7FDE826C = the config of
// MissionDefaultCraft? 7FC45F54's craft). activeMode() says which mode the mission was started in until the next
// mission select. Game thread.
struct PlayMode {
    std::string id, text;
    bool hangar = true;  // false: straight into the mission in its default craft (L+R+A)
};
std::string addMode(const PlayMode& m);  // "" or why not (a mode with that id is replaced)
bool removeMode(const std::string& id);
const std::vector<PlayMode>& modes();
void clearModes();                        // Lua reloads (lua_player.cpp reset)
bool takePick(int& level);                // once, after A was held back: the mission's level number
bool prompting();                         // A held back, waiting for play / cancel (Lua windows run: lua_play.cpp)
std::string play(const std::string& mode);  // "" = PLAY NORMAL; "" or why not
void cancel();
const std::string& activeMode();          // the mode the mission was started in ("" normal)
}  // namespace rt::missionsel
