// Custom levels (custom_level.cpp): level packs in mods, loaded into a host stage of the game.
//
// What a level pack is
//   A folder <mod folder>\levels\<name>\ with a level.json in it, inside an installed Lua mod. The id
//   of a level is "<mod>/<name>", e.g. "custom_levels/blank". level.json (every field optional):
//     {
//       "name": "Blank Test Level", "description": "...", "author": "...",
//       "host": 15,                  the game level it runs inside (default l15 Endurance, space)
//       "empty": true,               the host's own objects and mission scripts are off (default true)
//       "player": {
//         "craft": "xwing",          craft id as crafts.list() / player.craft() name it
//         "start": { "x": 0, "y": 100, "z": 0, "yaw": 0, "pitch": 0 }   where the player starts
//       },
//       "sky": "default",            "default", "none" or a sky name (sky.list(), sky.h)
//                                    (the level's picture is thumbnail.png beside level.json: level.thumbnail())
//       "mode": "edit"               "edit" (the default): no player craft until level.play (play_mode.h);
//                                    "play": the craft spawns with the level, as before
//       "editor": true               false: edit mode's tools stay off here (the Hangar)
//       "listed": "custom"           the Custom Missions room lists it; "official": the game's mission select grid too
//                                    (left of l00 Training, mission_grid.h); "hidden": neither
//       "type": "challenge"          a challenge map (leveleditor\scripts\challenge.lua; options in "editor_data"."challenge");
//                                    left out: "regular"
//       "grid": {"below": "l02"}     an "official" level sits under that original mission on the grid (row 2) instead
//       "hangar": "regular"          picked on the grid, the craft is chosen in the host mission's own hangar; "yavin",
//                                    "hoth", "mon_cal", "vader": that hangar; "none": straight in ("custom": later)
//       "return": "missions"         where the pause menu's QUIT and level.exit go: "missions" (the Custom
//                                    Missions room), "main_menu" or "mission_select" (the game's mission grid).
//                                    Left out: the room when started from it, else the main menu (Hangar, tests)
//     }
//   Left out, the player starts where the host puts them and flies the last craft used.
//   The level's mission script is the owning mod's business: it gets events.on("level_start", fn)
//   with the level's table and runs require("levels.<name>.scripts.mission") (the example mod does).
//
// How a level starts
//   level.load(id) (Lua, from the menus) reads level.json, asks the level's craft sounds to load with
//   the level (craftswap::setPreload), and starts the host the way level.load does (lua_menu.cpp
//   takes takeLaunch()). Once the player's craft has flown for a quarter second in the host, frame()
//   re-attaches the camera (the host's opening cutscene held it), moves the player to the start,
//   picks the sky, swaps to the level's craft and sends Lua "level_start". Leaving the host sends
//   "level_end".
//
// Threads: the game's thread (frame from hle_GameFrameDelta, the Lua calls).
#pragma once
#include "award_screen.h"
#include "ctx.h"
#include "lua_core.h"

#include <string>
#include <vector>

namespace rt::level {

// Guest thread, once per game frame (hle_GameFrameDelta, after modui::frame).
void frame(Ctx& c);
// (frame's last step: "level_start" / "level_end" handed to Lua)
void luaFrame();
// The host level a level.load asked for, once (-1 none): lua_menu.cpp flush starts it.
int takeLaunch();
// A custom level that wants its host empty ("empty": true, the default) is loading or running in it: the
// host's level records (LevelSpawnUpdate) and mission scripts (ScriptRun) are skipped.
bool emptyHost();
// A custom level just ended (QUIT, level.exit) and its host is still fading out before the menus: the host stays
// empty and a mod's game.set_fade stays on until it is gone (lua_play.cpp), so nothing of Hoth shows or speaks.
bool leavingHost();
// The id of the custom level running now ("" none) and whether one is loading.
std::string currentId();
// The custom level being loaded or running ("" none): currentId is "" until it runs (terrain.cpp: a ground map
// read during the load belongs to it)
std::string loadingId();
bool loading();
// The running custom level's folder (UTF-8, "" none): where its own files are (sky_objects.cpp: its pictures)
std::string currentDir();
// The folder of the custom level being loaded or running ("" none): objects.cpp reads its objects\ while it loads
std::string loadingDir();
// CustomMissionRun, once the level's own mods are loaded (lua::startMap): a craft of theirs that level.json names
// ("player"."craft", crafts.add_variant) is only known now
void resolveCraft();
// The host level of the custom level loading or running (-1 none): LevelRun runs it as a custom mission
// (custom_mission.cpp missionStart)
int launchHost();
// WORLD: SPACE (level.space_maps, Ison remake 2026-12-09): hosts with no ground map, where a custom level is all
// space: no ground, no cloud layer, no shader planet, the space look at every height (weather.cpp dustNow, zones.lua).
// spaceWorld(): a custom level on one is loading or running now.
bool spaceHost(int host);
bool spaceWorld();
// A custom level on no original mission is loading or running (every custom level but a hangar host's, unless
// level.json "empty": false):
// its template's level file is emptied before the game reads it (custom_mission.cpp bareDat)
bool bareLevel();
// The level gets the space debris field's records and piece models at its load (custom_mission.cpp addDebrisField):
// every custom level (2026-12-10: "always load it"), so DEBRIS FIELD and level.set_debris_field work live
// anywhere; the field stays parked while off (custom_level.cpp debrisFrame)
bool debrisWanted();
// The out-of-bounds box of the custom level (level.json "bounds"; custom_level.cpp applyBounds): CustomMissionRun calls
// it after the load's systems and again before the first frame, level.set_bounds when it changes
void applyBounds();
// CustomMissionRun (custom_mission.cpp) loads the level before its first frame: true once it is all there (started,
// its saved objects made, a level that plays itself has its craft and its entrance cutscene or fly-in begun)
bool readyToShow();
// CustomMissionRun once the mission's last frame is drawn (GameFrame returned): the level ends (level_end to Lua)
void missionOver();
// Pause menu objectives (2026-12-11): a custom level's own lines on the pause screen, where the originals show
// their "PauseMenu/Objectives/lNN/n" texts (PauseObjectivesLoad 7FCDB0E0 reads them at every pause: hle in
// custom_level.cpp). n 1 .. kObjectives; state kObjShown (the game's pale gold, a dot), kObjDone (green with a tick,
// as ScriptObjectiveState?(i, 2)) or kObjHidden. One with no words is not shown. All empty at the level's start and
// when a play test stops. Set by the mission graph's OBJECTIVE and Lua level.set_objective.
inline constexpr int kObjectives = 5;
enum ObjectiveState { kObjShown = 0, kObjDone = 1, kObjHidden = 2 };
struct Objective {
    std::string text;
    int state = kObjShown;
};
// text nullptr: its words stay; state -1: its state stays. "" done, else why not
std::string setObjective(int n, const std::string* text, int state);
Objective objective(int n);
void clearObjectives();
// The view distance (far clip) of custom levels: level.json "view_distance", level.set_view_distance, else
// kDefaultView. viewDistance(): the one to use now, 0 when no custom level is loading or running in its host (the
// host's own then). hle_FarPlane (hle_game.cpp) returns it; the terrain tables are sized for kViewMax at the load.
inline constexpr double kViewMin = 2000.0, kViewMax = 40000.0, kDefaultView = 30000.0;
double viewDistance();
// level.set_view_distance: "" done (shows the next frame; level.save writes it), else why not
std::string setViewDistance(double d);
// Starts a custom level from the menus, as Lua's level.load(id [, {editor = true}]) and a tool's quick start: "" when it is on
// its way, else why not. Main loop modes 6/7 (front end) only.
std::string load(const std::string& id, bool editor = false);
// The endless mission select grid (mission_grid.cpp): the custom levels it shows, in the loader's order: level.json
// "listed": "official" (2026-12-11: only levels that ask for it; the Custom Missions room lists them too), no error,
// not a hangar. below: level.json "grid": {"below": "l02"} puts it under
// that original mission (0-17; the cell shows once that mission is playable), else -1 (left of l00 Training)
// hangar: level.json "hangar": a hangar level 18-21 (hoth 18, mon_cal 19, yavin 20, vader 21) or one of these
inline constexpr int kHangarRegular = -1, kHangarNone = -2, kHangarCustom = -3;
struct GridLevel {
    std::string id, name;
    int host = 0;
    int below = -1;
    int hangar = kHangarRegular;
    std::string thumbnail;  // its thumbnail.png path (there or not); preview.movie sits beside it (mission_previews.h)
};
std::vector<GridLevel> gridLevels();
// The game's mission select launches a custom level picked on its grid (main mode 2, the game's own L+R+A launch
// then goes into its host): "" armed, else why not. QUIT goes back to the game's mission select.
std::string loadFromGrid(const std::string& id);
// The grid's pick was taken back (B out of the craft select, back from the hangar): the armed level is let go
void dropGridLaunch(const char* why);
// The hangar level (18-21) the armed grid level asked for by name, else -1 (regular / none / custom)
int gridHangar();
// Leaves the running custom level as the pause menu's QUIT does (Lua level.exit): "" done, else why not.
std::string exitLevel();
// Ends the running custom level won / lost (Lua level.win() / level.lose()): it leaves as the pause menu's QUIT does,
// but on to the custom award screen (award_screen.h) with the mod's title and lines on it; its one row goes to the
// level's return destination. "" done, else why not.
std::string finish(bool won, const award::Info& info = {});
// The running level's return destination (nav.h placeName: "missions", "main_menu", "extras" ...) / change it
// (nav.h setLevelReturn): "" or why not
std::string returnTo();
std::string setReturn(const std::string& where);
// The running custom level's stage for nav.h: "hangar" (level.json "stage"), "editor" (opened for editing), "mission";
// "" none running
std::string stageName();
// Moves the player's craft (position, and its heading when hasYaw: degrees, yaw 0 along +z, pitch up +). false: no
// craft flying. (play_mode.cpp: the craft level.play makes goes to the player start)
bool setPlayerPose(double x, double y, double z, bool hasYaw, double yaw, double pitch);
// the same on this craft (play_mode.cpp: the craft PlayerCreate just made, before it counts as flying)
bool setCraftPose(u32 craft, double x, double y, double z, bool hasYaw, double yaw, double pitch);
// A level's thumbnail.png path (UTF-8, whether it is there or not), "" for no such level (lua_play.cpp: the image
// "level:<id>")
std::string thumbnailPath(const std::string& id);

}  // namespace rt::level

namespace rt::lua::level {
// Adds the tables level and sky, and player.position / player.set_position (lua_core.cpp start,
// after play::bind and camera::bind).
void bind(sol::state& lua);
// Drops the Lua callbacks (lua_core.cpp reload).
void reset();
// events.on names handled here ("level_start", "level_end")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Runs the mods' events.on handlers of a level event (those above, and "level_thumbnail" / "level_preview" from a tool)
void emit(const char* name, const sol::object& arg);
// The Custom Missions room (mission_select.h): runs missions.open_room's function once the room is up
// (lua_play.cpp frame, while the room shows)
void roomFrame();
}  // namespace rt::lua::level
