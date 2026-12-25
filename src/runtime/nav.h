// Where the player is and where "back" goes (nav.cpp): the menu structure (2026-12-11).
//
// Every screen belongs to one stage:
//   MENU            the front end: the intro, the main menu, every settings page, EXTRAS, mods' menu pages
//   MISSION SELECT  the game's mission grid (the briefing room) or the Custom Missions room
//   HANGAR          the game's craft select, or a custom level whose level.json says "stage": "hangar"
//   MISSION         the 3D game (a custom level with its level editor on shows as EDITOR)
//   PAUSE           over a mission only
// A custom level or the Custom Missions room remembers the menu place it was opened from (a Lua screen such as
// EXTRAS, or a game screen), and leaving it (the pause menu's QUIT, level.exit, the award screen's row, B in the
// room) goes back there instead of always to the main menu. The game's own missions keep the game's own ways back.
//
// Threads: everything on the game's thread except debugText (any thread: a copy).
#pragma once
#include "ctx.h"

#include <string>

namespace sol {
class state;
}

namespace rt::nav {

// A place to go back to. kind: "menu" (a Lua screen by name, or a game screen by number: main = 4), "missions"
// (the Custom Missions room), "mission_select" (the game's mission grid)
struct Place {
    std::string kind = "menu";
    std::string luaScreen;  // a Lua menu screen (menu.screen), e.g. "extras"
    int screen = 4;         // else this game screen (4 the main menu)
    int row = 0;            // the row selected there
};

// Once per game frame (hle_game.cpp, after the menus' mouse): which stage and screen are shown now, and the last
// menu place (what a level or the room started from goes back to). Also the text drawn by draw().
void frame(Ctx& c);

// custom_level.cpp load(): a custom level is starting. fromRoom: from the Custom Missions room; fromLevel: from
// inside another custom level (the editor's LOAD: it keeps that level's way back)
void noteLevelStart(bool fromRoom, bool fromLevel);
// mission_select.cpp requestRoom(): the Custom Missions room is opening from the menu place shown now
void noteRoomOpen();

// Where the running custom level goes back to
const Place& levelReturn();
// level.set_return(where): "missions", "mission_select", "main_menu", or a menu screen's name (a Lua screen such as
// "extras", or a game screen of menu.SCREEN such as "options"). "" = fine, else why not.
std::string setLevelReturn(const std::string& where);
// The name a place is shown and given back as (level.return_to): "missions", "mission_select", "main_menu",
// "extras", "options" ...
std::string placeName(const Place& p);
// The award screen's row: "BACK TO EXTRAS", "BACK TO CUSTOM MISSIONS" ...
std::string backText(const Place& p);

// Going back to the front end (main mode 6): the main menu opens first (the only front-end screen the game can open
// straight after a level or the briefing room), then lua_menu.cpp moves on to the place's screen at once. Call with
// the place; the caller sets the mode / screen byte as before.
void toMenu(const Place& p);
// The Custom Missions room closing back to the menus (not into a level): where it was opened from
void leaveRoom();

// Any thread: the line "On: MENU, options" / "On: HANGAR, hangar/hangar, RETURN: EXTRAS" for a developer tool to show
// (ext.h statusText); debugSwitch: what Lua's nav.debug(on) asked for (1 on, 0 off, -1 the tool's own setting)
std::string debugText();
// Any thread: the screen part of that line ("main", "options", "mission_select", a level id; "" none): automated runs
// wait for one (R2_INPUT until:<screen>, R2_SCREENSHOT=<screen>)
std::string currentScreen();
int debugSwitch();

// nav.current() / nav.return_to() / nav.debug(on) (lua_core.cpp)
void bind(sol::state& lua);

}  // namespace rt::nav
