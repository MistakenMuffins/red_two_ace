// Custom cutscenes (step 1, thread "Possibly do decoding research on the cutscenes", 2026-12-07): a level's
// cutscenes and the player that shows them. Plan and test steps: API\research\cutscene-editor\CUTSCENE-EDITOR.md; how
// the game's own scenes work: API\research\cutscenes\ORIGINAL-CUTSCENES.md.
//
// A level has any number of cutscenes (or none), each with a number for good (deleting one never renumbers the others),
// a name and PLAY AT LEVEL START (entrance: these play, in number order, when the level starts for real play: a "play"
// level, a custom mission, the editor's TEST FLIGHT; never in edit mode). A cutscene is an ordered list of scenes (camera
// cuts, 1, 2, ...; deleting one moves the later ones up). A scene = one scene camera (the free camera's shots of the
// cutscene being edited, camera_api.h) + its settings: length, fade in / out, a black gap before the next scene, music
// ("keep", "none" or a music name: it starts with the scene unless it already plays, and plays on after the cutscene), letterbox, world ("run" or "freeze") and start
// ("continue" or "reset": the placed objects back where they were placed, editor.stop_scene).
//
// Storage: one JSON file per cutscene in a cutscenes\ folder next to the level's level.json (cutscenes\cutscene_01.json:
// name, entrance, scenes), written by level.save (the editor's SAVE) and read when the level starts, before level_start.
// Step 1's scene_NN.json files are read as one cutscene and replaced at the next save. level.json is not touched.
// Fields the player doesn't know are kept as the file had them (room for target, shake, keys, recordings).
//
// Playing: the camera rig's holder "scene" shows the scene camera; the picture fades in from black over FADE IN, the
// scene's clock runs on game time (game.set_speed slows it) for LENGTH, fades out over FADE OUT, stays black for GAP, then
// the next scene. B or START (keyboard: the keys bound to them) or Esc skips the rest of the list. Meanwhile the
// player's craft is frozen, hidden and takes no damage (hle_PlayerCraftUpdate / Damage / Draw), the game's HUD and the
// mod GUIs are hidden (hud_panels.h rule), letterbox bars are drawn over the game (gfx/menu.cpp); after it, the chase
// camera comes back (paused music resumes; a scene's song plays on until a MUSIC zone or script sets another) and every
// world.set_puppet is let go.
//
// Threads: frame, the Lua calls and the level hooks on the game thread; filterPad on the input thread; drawBars on the
// render thread (atomics).
// The player's data (types, the level's cutscenes, helpers) for code built on it: cutscene_data.h.
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <memory>
#include <string>
#include <vector>

struct ImDrawList;
struct PADStatus;

namespace rt::scenegraph {
struct Line;
}

namespace rt::cutscene {
// input.cpp init: the input layer that takes Esc while a cutscene plays
void init();
// Game thread (custom_level.cpp): a custom level started (its folder: its cutscenes\ folder is read and the editor
// camera's shots made from the first cutscene's scenes) / ended (the cutscenes go, one playing stops)
void load(const std::string& levelDir);
void unload();
// level.save (custom_level.cpp): writes cutscenes\cutscene_NN.json for every cutscene, removes the files of deleted ones
// (and step 1's scene_NN.json files).
// "" or why not.
std::string save(const std::string& levelDir);
// hle_GameFrameDelta, after game.set_speed scaled the frame time and before the editor's / a frozen scene's pause: the
// scene clock's step this frame (seconds)
void setClockStep(double gameSeconds);
// a playing scene with WORLD "freeze": hle_GameFrameDelta slows the world as the free camera's Space does
bool freezesWorld();
// the editor's PLAY with the mission graph on (cutscene.preview_mission) is paused: hle_GameFrameDelta gives the world
// next to no time (not Space's 2%) and the sound is muted; frame() stops the clocks and keeps the fighters still
bool previewPaused();
// Game thread, once a frame (lua_update.cpp): the editor's shots and the scenes kept the same, the player, then
// ext::cutsceneFrame
void frame(Ctx& c, bool inMission);
// Game thread (hle StatsObjectDestroyed): an object died; while a cutscene plays, its track and MOVE
// no longer move it
void objectDestroyed(u32 obj);
// Game thread (hle ObjectListUpdate, after the game's update and before the draw): the playing scene's puppets and MOVE
// objects back on the poses it gave them this frame (their own update moved them a little each frame: a jerk)
void keepPosed();
// Game thread (hle ObjectDamage / CraftHitIgnored, object_track.cpp): the player's shot hit an object of the player's
// own side (team): the mission graph's ON FRIENDLY FIRE timelines count it
void friendlyHit(u32 obj);
// A save state was loaded (hle_game.cpp hleAfterLoad): a cutscene that plays ends on the next frame, without moving
// its actors (the loaded game is at another moment than the scene's clock)
void stateLoaded();
// Any thread
bool playing();                // a cutscene plays now (the HUD rule hides mod GUIs, the editor's markers hide)
// the scene shown last (playing, scrubbed or in the mini camera): its PILOT IN COCKPIT placed ids, a flight group's
// as its members' (hi_detail.cpp seats the pilot in their hangar models). Game thread
std::vector<u32> scenePilots();
// the playing cutscene works on this placed id (an event of its own, or its flight group's): its own follow path waits
// until the cutscene ends (spline_path.cpp), and its flight group has it meanwhile (group_ctrl.cpp). Any thread
bool uses(u32 id);
// a FREEZE event has this placed object asleep now (until a WAKE, MOVE, BOOM or the end). Game thread
bool froze(u32 obj);
bool holdsPlayer(u32 craft);   // this craft is the player's, held for the cutscene (frozen, hidden, no damage)
// REC FLIGHT (2026-12-18, plan "Cutscene flight recording" R1): a take records the player flying a placed ship's part of
// a scene. cutscene.record_flight{id} (the editor's REC FLIGHT / End, edit mode in a custom level): the level's craft
// becomes the ship's (its player craft; a TIE bomber / interceptor: the craft variant of that name), a test flight
// starts at the ship's exact pose with the ship itself removed, 3-2-1 with the craft held (frozen, shown), then the
// scene plays from 0 as PLAY THIS (its puppets, MOVEs, events, spawns) while the player flies: the chase camera, no
// letterbox or fades, the controls the player's, no damage. Every frame the craft's pose is a sample on the scene's
// clock. End again (cutscene.stop_recording), the scene's end or a crash (the craft dying or respawning) stop it:
// the samples become the ship's puppet track in that scene (the one before kept for cutscene.undo_take), the play
// stops (the placed objects made again as before it), the level's craft goes back, and the editor camera and its
// selection come back. recording(): a take's countdown or recording runs (any thread)
bool recording();
// REC PATH (2026-12-20, the level editor's PATHS panel, path.record): the same take, but no scene plays and the
// flight becomes a new path in that editor group ("level" / "cutscene"; only its line, a node every so far and more in
// hard turns) instead of a track. id: a placed ship to fly from (its pose and craft; it is left as it was), 0: from
// the editor view, as craft (a craft name or variant id; "": the level's craft); stopKey: the key the REC line at the
// bottom names ("": End). While it flies the line flown and its nodes show. "" started, else why not.
// stopRecording ends any take (on the next frame; false: none ran); lastRecordedPath: the path the last REC PATH
// made ("" none, or it is gone). Game thread.
std::string recordPath(u32 id, const std::string& craft, const std::string& group, const std::string& stopKey);
bool recordingPath();
bool stopRecording();
std::string lastRecordedPath();
bool recordHolds(u32 craft);    // the take's countdown holds this craft (frozen, drawn) (hle PlayerCraftUpdate)
bool recordShields(u32 craft);  // the take's craft takes no damage (hle PlayerCraftDamage)
double fade();                 // the cutscene's black, 0 .. 1 (lua_play.cpp pauseDim)
// input.cpp poll, after control::filterPad: while a cutscene plays B / START skip it and the game sees idle controls
void filterPad(PADStatus& p1);
// render thread (gfx/menu.cpp, background list): the letterbox bars and TEXT overlays (also at a tool's size:
// ext::overlayWanted)
void drawBars(ImDrawList* dl, float w, float h);
// Guest thread (ui.pick's SOUND BROWSER tabs, lua_play.cpp): the voice lines (the subtitles mod's text\en.lua, with
// their missions from text\voice_levels.txt), the named sounds (game_constants.h kSoundNames) and the songs
void soundLists(std::shared_ptr<const std::vector<scenegraph::Line>>& voices, std::shared_ptr<const std::vector<scenegraph::Line>>& sounds,
                std::shared_ptr<const std::vector<scenegraph::Line>>& songs);
// Guest thread (sfx.get_name / set_name, sfx_event.cpp): a sound's name and category in that list (false: not in it);
// a name given for this session (empty: back to the built-in one; it shows in browsers opened after); all given back
bool soundName(int id, std::string& name, std::string& category);
void setSoundName(int id, const std::string& name, const std::string& category);
void clearSoundNames();
}  // namespace rt::cutscene

namespace rt::lua::cutscene {
// The table `cutscene` (lua_core.cpp start)
void bind(sol::state& lua);
// Ctrl+R: the handlers and the scene-clock timers go (the scenes stay; a cutscene playing stops)
void reset();
// events.on("cutscene_start" / "scene_start" / "scene_end" / "cutscene_end") (lua_menu.cpp)
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::cutscene
