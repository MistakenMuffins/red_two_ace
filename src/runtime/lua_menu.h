// Lua mods in the game's own front-end menus (lua_menu.cpp): the hook on the screens' Enter and
// Update calls, and the Lua API for menus, sounds and events. See lua_core.h for the mods.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::menu {
// Puts the API tables (menu, sfx, events) into a new state (lua_core.cpp start).
void bind(sol::state& lua);
// Drops every Lua object the menus keep, before the state is thrown away (lua_core.cpp reload).
void reset();
// In a mission (hle_game.cpp, after the Lua update): plays a song music.play / music.set queued, on the mission's
// music channel as the level scripts and cutscenes do (the menus play it in their own frame).
void missionFrame(Ctx& c);
// Queues a song by its MusyX song id as music.play does (default volume, a cut; a song that already plays goes on).
// Played by missionFrame in a mission (cutscene.cpp: a scene's music). Unknown ids are ignored.
void queueSong(int song);
// As music.set: the song playing fades out and this one in over `fade` seconds (cutscene.cpp: the mission graph's MUSIC)
void setSong(int song, double fade);
// Queues a sound effect (0 - 521, volume 0 - 127) as sfx.play does; played by the menus' frame, or missionFrame in a
// mission (cutscene.cpp: the graph's SOUND; sfx.play in a mission was silent before, nothing played it there)
void queueSound(int id, int volume);
// level.load(n) for an original level l00-l16 (custom_level.cpp): leaves the menus and starts it without the hangar.
// "" when it starts, else why not.
std::string launchLevel(int level);

// ---- for nav.cpp (where the player is, where back goes) ----------------------------------------------------------
// The Lua screen shown now (menu.screen / menu.replace name), or "" (a game screen of its own, or none)
std::string shownScreen();
// The selected row now (0 with no menu)
int cursorRow();
// Where B goes from the Lua screen shown now: a Lua screen's or game screen's name ("main", "extras"); "" when the
// game's own screen decides
std::string backName();
// A game screen's menu.SCREEN name ("options"), or ""; and the other way (-1: none)
std::string gameScreenName(int screen);
int gameScreenNumber(const std::string& name);
bool luaScreenExists(const std::string& name);
// A board (menu.screen / menu.replace board: Rogue Leaders, Rogue Elites) shows now: the mouse wheel turns its page
bool boardShown();
// Back from a level or the Custom Missions room (nav.h toMenu): once the main menu is up, go on to this Lua screen
// (luaScreen) or game screen, with `row` selected there and B from it back to the main menu
void returnTo(const std::string& luaScreen, int screen, int row);
// The game's text table entry for a key (keys compare without case, / and _ the same), looked up now (not cached:
// a text group such as "pauseMenu" comes and goes); 0 none
u32 findTextEntry(const std::string& key);
}  // namespace rt::lua::menu
