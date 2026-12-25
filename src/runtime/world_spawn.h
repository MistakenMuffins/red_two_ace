// world.spawn (world_spawn.cpp): Lua mods and custom level scripts spawn any object class the game can make,
// in any level, with the object's model and textures brought over from the level that has them (level_assets.h).
//
// A spawn, on the game's thread:
//   1. the record: one of the level's own records of the class when the level has one (its model is loaded), else
//      a record of the class read from another level's "dat" on the disc (the disc index), relocated as the level
//      loader relocates records (+0x0C, +0x34, +0x4C model name; LevelSpawnSetup 7FC1DED4);
//   2. its model: when the model name is not in the model registry, a donor pack with it (level_assets.cpp);
//   3. a private copy of the record (the game's operator new): no script id, no death / hit scripts, the position
//      and heading asked for; LevelClassPreload 7FC21F58 (once per class, as the level load does), LevelObjectSpawn.
// Steps 1-2 may take a few frames (reading the disc); done(handle) / done(nil, why) says how it went.
//
// Threads: the game's thread (frame from lua_update.cpp, the Lua calls).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace rt::worldspawn {
// Game thread, once a frame (lua_update.cpp): donor packs that finished, then the queued spawns / despawns.
void frame(Ctx& c, bool inMission, double dt);
// Asleep objects (game thread): the game's flag +0 & 0x10 makes ObjectListUpdate skip their Update; kept set every
// frame (the game may clear it) and their AI guns hold fire (hle AiGunFire). world.set_asleep, the editor's Frozen.
void setAsleep(u32 obj, bool on);
bool asleep(u32 obj);
// every asleep object still standing (its vtable as when it went to sleep)
std::vector<u32> asleepObjects();
// Space debris and asteroids tumble while awake (OBJspaceDebris+::Update 7FD05304). A real play's entrance cutscenes
// run before the play really starts, so at the fly-in (playmode::flyIn) they are turned back to their angles as made:
// the level then plays as PLAY does from its first frame (2026-12-10: in REAL PLAY a rock had turned 24 s further
// and the convoy's path round it didn't fit). Game thread.
void restartTumbles();
// PLAY SCENE is on (editor.play_scene): the placed objects run with no craft, so path riders ride (spline_path.cpp)
bool scenePlaying();
// plain edit mode (no craft, no PLAY SCENE / cutscene playing): AI guns and lasers hold fire (hle AiGunFire /
// AiLaserBoltFire); weapon.fire's shots and a driven object's go
bool editSilent();
// PLAY SCENE on / off (a tool's editor.play_scene / stop_scene): "" or why not. A scene's START "reset" (cutscene.cpp) ends it and,
// once spawnsPending() is false (the layout made again), begins it again.
std::string sceneBegin();
std::string sceneEnd();
bool spawnsPending();
// A scene's START "reset" in a real play (no PLAY SCENE): the level's saved objects removed and placed again as at the
// level's start, let go once all are made (placedWaiting() false then). "" or why not.
std::string realReset();
bool placedWaiting();
// Puppets (world.set_puppet): every one let go on the next frame (cutscene.cpp at a cutscene's end; the mission's end
// clears them too). requestPuppet: one made a puppet / let go on the next frame; isPuppet: it is one now.
void releasePuppets();
void requestPuppet(u32 obj, bool on);
bool isPuppet(u32 obj);
// Placed-object ids (cutscene puppets): every world.spawn object gets one, 1, 2, ... in the order the level places
// them (from 1 again each mission: a level script placing the same objects in the same order gives them the same ids);
// it stays the same when the object is made again (Stop, STOP SCENE, a START reset). placedId: of a handle / address (0: not a
// world.spawn object; a flight group's member: the group's); objectOfId: the object now (0: none, or destroyed; a
// flight group, also PLAY's stand-in for a lone TIE: its first member).
u32 placedId(double handleOrObject);
u32 objectOfId(u32 uid);
// Every object a placed id stands for now (cutscene events): a flight group's live members, else the object itself;
// group: the id's own object (a flight group's OBJflock, which has no model; 0 none).
std::vector<u32> objectsOfId(u32 uid, u32* group = nullptr);
// Cutscene SPAWN events (cutscene.cpp; 2026-12-07: a mid-game cutscene needs units made after the level's start):
// a unit made with the placed id uid (a cutscene's own, never one of the level's 1, 2, ...), run by the game at once
// (world.spawn act = true), standing at pos facing yaw (degrees), or riding followPath from its start. A fighter with no
// path comes as a flight group of `count` (1..12; as PLAY's stand-ins: a lone AI fighter has no mover). "" or why not.
struct SceneSpawn {
    u32 uid = 0, cls = 0;
    int count = 1;
    double pos[3] = {0, 0, 0}, yaw = 0;
    std::string followPath;
    double followSpeed = 0;  // 0: its own
};
std::string spawnForScene(const SceneSpawn& s);
// A wingman in a level with no wingman record (a custom level's emptied host; wingmen_ext.cpp giveGameSlots): class
// 0x77-0x7C made as world.spawn act = true makes it (its record from the disc), at pos facing yaw (degrees); the game's
// WingmanRegister (LevelObjectSpawn) gives it a free wingman slot. "" or why not. Game thread.
std::string spawnWingman(u32 cls, const double pos[3], double yaw);
bool idPending(u32 uid);  // a spawn of this placed id waits in the queue
void despawnId(u32 uid);  // every object of this placed id goes (and a waiting spawn of it)
// Puts an object at pos with the turn rot (+0x84 rows right, up, nose; unscaled: its own size kept), its pin, draw
// pose and collision following (cutscene tracks). Game thread.
void setPose(u32 obj, const float pos[3], const float rot[9]);
// hle ObjectRegister: an object was made (noted while a play test runs; Stop removes leftover smoke / fire effects)
void noteMade(u32 obj);
void keepAsleep();
// Asleep objects are still drawn (hle ObjectListDraw lifts the flag for the draw).
// Hidden objects (cutscene SHOW / HIDE events): not drawn (hle ObjectListDraw sets the game's flag 0x10 for the draw
// only); they still update, collide and fire. Forgotten at the mission's end (and when the object is gone).
void setHidden(u32 obj, bool on);
bool hidden(u32 obj);
// Draw skipped, nothing else (weapon_models.h skins: a custom model drawn in its place): as a hidden object for the draw
// (hle ObjectListDraw), but its sounds, update, collision and guns go on. Forgotten when the object is gone. Game thread.
void setDrawSkipped(u32 obj, bool on);
bool drawSkipped(u32 obj);  // (its model lights are left out too: ship_lights.cpp hle ModelLightsUpdate)
// Muted (a skin's host, its Entity "Quiet": an AT-PT under a tank skin, no footsteps or servos): its own sounds play at
// volume 0 (quietSound: an emitter inside it) or not at all (hle SoundPlay: mutedAt, the place it is played at lies
// inside it); shots played at a muzzle matrix of their own (the skin's) are still heard. Forgotten as setDrawSkipped.
void setMuted(u32 obj, bool on);
bool mutedAt(u32 at);
// Their sounds (2026-12-07: frozen / hidden TIEs still made noise): a 3D sound's emitter (hle SndEmitterAddEx,
// play_mode.cpp) lies inside the object that plays it. quietSound: the emitter at em belongs to an asleep or hidden
// object (its sounds start / update at volume 0). noteEmitter: one started (the frame stops the running ones of asleep /
// hidden objects, whose own update no longer turns them down, and of the objects world_spawn removes: the game's
// removal leaves their loops playing on forever). Game thread.
bool quietSound(u32 em);
void noteEmitter(u32 em);
// Powered down (world.set_power, 2026-12-11: "no engine lights, no sound, etc. not the same as turning off ai"): the
// object still updates, moves and animates, but its sounds play at volume 0 (quietSound) and its engine glows are not
// drawn (terrain.cpp hle_FlareAdd / hle_GlowFxDraw ask unpowered). Forgotten at the mission's end and when it is gone.
void setPowered(u32 obj, bool on);
bool unpowered(u32 obj);
// The placed object a 3D sound's emitter at em lies inside (a flight group's fighter too): its placed id and the
// object; false: none (sound_limit.cpp). Game thread.
bool soundOwner(u32 em, u32& uid, u32& obj);
// Pinned objects (world.pin): repin makes their spot and turn where they are now (the free camera moved / turned /
// scaled one), so they aren't put back.
void repin(u32 obj);
// Destroying (world.destroy, the editor's Destroy; game thread): mode 0 = SHIP_DESTROY_INSTANT (explodes on the
// spot), 1 = SHIP_DESTROY_CRASH (an AI fighter dives down burning, an AT-ST falls over on its legs; other classes die
// their one way). Wakes an asleep object first (its death runs in its Update); lets go of a pinned fighter that crashes.
// destroyMode: the mode used when none is given (world.set_destroy_mode; instant, again at each mission start).
void destroy(u32 obj, int mode);
// The editor's Delete: the object gone from the level outright (no death, no wreck; a placed one with its parts and its
// flight group, and no longer saved). false: nothing there. Game thread.
bool deleteObject(u32 obj);
int destroyMode();
void setDestroyMode(int mode);
// Held objects (2026-12-03: an object does nothing until a Lua script gives it something to do): everything
// world.spawn makes without act = true is pinned to its spot, its AI guns and AI lasers silent (hle AiGunFire,
// hle AiLaserBoltFire), a gun turret level with no target (turret.cpp). held: one of them; letGo: the game runs it
// (world.set_held(h, false), world.turret(t, false), walker.drive). firingOnPurpose(true / false) around shots Lua asked
// for (weapon.fire on a turret), which held objects let through.
bool held(u32 obj);
void letGo(u32 obj);
// Holds it again (control.release back to held: control.cpp); cls its world.spawn class (0: none).
void hold(Ctx& c, u32 obj, u32 cls);
void firingOnPurpose(bool on);
// true while such a shot is being fired (lua_player.cpp weaponsOff: world.set_weapons_on lets Lua's own shots through)
bool firingOnPurposeNow();
// lua_update.cpp frame: the game thread's registers while Lua runs there (terrain.get_height calls the game); nullptr after
void setLuaCtx(Ctx* c);
// The game thread's registers for a guest call from a Lua binding: Lua's frame's, else the current ones (a key
// binding, the console)
Ctx& luaCtx();
// HIDDEN FOR CUTSCENE (2026-12-10: "I spawn in the objects (flock group -> tie bombers), add a name to it ... in the
// graph SPAWN -> that group and then the group is activated"): a placed object with the object script "hidden"
// ({ name = "hidden", call = "BOMBERS" }) is taken away as a play starts (PLAY SCENE, FLY, REAL PLAY, a mission) and made
// again, the same (its placed id, place, path, scripts), when a cutscene's or the mission graph's CALL names it: it then
// rides its path from the start. In edit mode it stays where it is (edit it as any object); Stop puts it back.
// callWaiting: how many were made again (0: none waiting by that name; names compare without case).
int callWaiting(const std::string& name);
// the CALL names of the level's placed objects with "hidden" (sorted, once each): the graph's SPAWN > HIDDEN list
std::vector<std::string> waitingNames();
// Editor markers (2026-12-23): a placed object with an object script that has a "marker" text (RESPAWN POINT: { name =
// "respawn_point", marker = "respawn_point" }) is only a spot with a direction. The game never draws it (the level editor
// draws a see-through sphere and an arrow, edit_tools.cpp), it is not there in a play, and scripts find it with
// world.get_placed. markerOf: that text for a live object, "" for any other.
std::string markerOf(u32 obj);
// While world.spawn is making one of its objects (ClassPreload + LevelObjectSpawn): cheats' enemy_spawns makes no twin of it.
bool creating();
// LevelObjectSpawn's say while world.spawn makes an object: true = this record is one of its parts and its model isn't loaded
// yet, don't make it (the whole object is made again once the model is here).
bool partWaits(u32 rec);
// The enemy_spawns cheat (cheats.cpp): an extra enemy fighter of class cls at pos, heading yaw (degrees): a flight
// group of one (OBJflock, no path, script id or death script), run by the game at once, so its member circles the spot
// and chases the player. false and why ("not in a mission", "no flight group template for this class", ...).
bool queueTwin(u32 cls, const double pos[3], double yaw, std::string& why);
// The class of an object world.spawn made (-1: not one of ours), and every one of them (object, class).
int spawnedClass(u32 obj);
// a flight group riding one of our paths: its fighters fly at this spot (its patrol point, mover mode 5)
void flockSteerAt(u32 flock, double x, double y, double z);
std::vector<std::pair<u32, u32>> spawnedObjects();
// Runs an asleep object's update once, next frame (world.turret on a frozen turret: its gun moves to the new angles,
// its weapon.fire shots go). Awake objects run it anyway.
void updateOnce(u32 obj);
// The object a world.spawn handle names (0: not one of ours, or gone). turret.cpp: world.turret takes either.
u32 spawnedObject(u32 handle);
// A block of the game's heap is being freed (hle_HeapFree, before it goes back; block = the pointer HeapAlloc gave).
// Every list here that still names an object inside it lets go of it at once (thread "Find the gameplay heap
// corruption crash", 2026-12-11): pins, holds, path rides and flight groups wrote a destroyed object's place and turn
// into its freed memory for up to half a second, which broke the heap's free list (FATAL in HeapAllocFrom) or a new
// object made there. Logged once per freed object ("spawn ... freed while still ..."). Game thread.
void blockFreed(u32 block);
// A save state was loaded (hle_game.cpp hleAfterLoad, game thread, before any other code runs on the loaded memory):
// the game's objects are the saved moment's, so every list here lets go of the objects that are not live in the loaded
// game (code health review 2026-12-11: nothing was told, and pins / holds / puppets kept writing through pointers of
// the session before). Objects that are still there keep their pins, scripts and path rides.
void stateLoaded();
// obj is a live game object: its handle (+0x14) still gives it (the game's own tables, no call) and it isn't going
bool liveObject(u32 obj);
// a live object from a world.spawn handle, any game handle or an object's address (0: none)
u32 anyObject(double hd);
// The world.spawn handle of one of our objects (0: not one of ours). pickup.cpp's "pickup" event.
u32 spawnedHandle(u32 obj);
// Changes any AI object's team (1 rebel, 2 imperial, 3 neutral) next frame, as world.set_team does (ObjectSetTeam?
// 7FCDC76C). false: not an object, a bad team, or too many changes waiting. objects.cpp stats.set_object "Team".
bool setTeam(u32 obj, u32 team);
// Keeps an AI object, and the parts it carries (a Star Destroyer's guns), off the player's radar, from the next frame;
// false gives the blips back. Only the blip goes: AI, targeting and damage stay. stats.set_object "HideFromRadar".
void setRadarHidden(u32 obj, bool hidden);
// A flight group's (OBJflock, class 0x87) living members (array +0x130, u16 count +0x12A); none for anything else.
// The editor moves / turns them with their group (the level editor's tools), stats.set_object changes all of them (objects.cpp).
std::vector<u32> flockMembers(u32 obj);
// A part of another object that the editor doesn't pick on its own: a blockade runner's slave guns (they sit inside
// it, go with it when it is despawned or destroyed, and follow it while it sleeps).
bool isPartObject(u32 obj);
// The ground's height at (x, z) (GroundHeightAt? 7FCB4280; game thread). false: no heightmap there (space, the Death
// Star). world.spawn ground / at_pointer, the free camera's move (keeps ground objects on the ground).
bool groundHeight(Ctx& c, double x, double z, double& y);
// The ground under a point at height y (the level editor's moves, when one starts): groundHeight, but a solid placed
// model's roof higher than `above` over y doesn't count (a pasted copy inside its original, a model under a bridge):
// then the terrain alone. false: no heightmap there
bool groundBelow(Ctx& c, double x, double y, double z, double above, double& gy);
// What stands at (x, z) to land on: the highest of the ground and anything the collision ray down hits there (a
// landing platform, a building, any object: CollisionRay? 7FCACF80, mask 0xE), cast from 3000 over the ground.
// `ignore` (the lander itself) is moved out of the collision tree for the cast. onWhat: set when something stood higher
// than the ground. Game thread. (2026-12-08: the shuttle's LAND "ignoring the platform")
bool surfaceHeight(Ctx& c, double x, double z, double& y, u32 ignore = 0, bool* onWhat = nullptr);
// An object's size: half the diagonal of its model's box (modelbounds: read from the disc, cached), at its scale
// (world.scale'd rows). false: its model is unknown or unreadable. 2026-12-14: the cutscene ZOOM FIT / camera.zoom_fit.
// The first ask for a model may take a few hundred ms (its geometry read). Game thread.
bool modelRadius(u32 obj, double& r);
// An object's model name, as its level record names it (or the one world.spawn gave it); "" unknown. Game thread.
// 2026-12-18: the level editor's object boxes (camera.set_boxes) are per class and model.
std::string objectModel(u32 obj);
// The collision ray straight down from (x, y, z), at most `length` (CollisionRay? 7FCACF80, mask 0xE as surfaceHeight):
// hitY = where it hit. For a floor inside a room (the hangar: from just above the floor, under its roof). Game thread.
bool rayDown(Ctx& c, double x, double y, double z, double length, double& hitY);
// Play testing a custom level (play_mode.cpp, game thread): at Play the world.spawn objects as they are become the
// layout and the asleep ones wake; at Stop every world.spawn object goes and the layout is made again (same place
// and turn, asleep as before, full health; new handles).
void playBegin();
void playEnd();
// Objects made for a tool (no Lua; game thread): a frozen object of this class, done(handle or 0, why, the level its
// record came from, its model) once it is made or refused (not called when the request is dropped: the mission ended,
// Lua reloaded). "" queued, else why not. despawn: removed on the next frame. canConstruct: world.spawn can make the
// class. inMission: a mission (or a custom level's edit mode) runs, spawns can be made.
using SpawnDone = std::function<void(u32 handle, const std::string& why, const std::string& from, const std::string& model)>;
std::string spawnFrozen(u32 cls, const std::string& who, SpawnDone done);
void despawn(u32 handle);
bool canConstruct(u32 cls);
bool inMission();
// The level's placed objects in level.json "objects" (custom_level.cpp; 2026-12-08). placedJson: the placed
// objects (kEditorMod's) as Stop would make them again (during a test / PLAY SCENE: as they were placed), each { id, class,
// pos, rot (nine floats, scale too), asleep, how world.spawn made it, flock, follow_path, stats }. loadPlaced: makes
// them at the level's start with their saved ids (before the level's scripts start); play (the level played, not
// edited): awake, and let go once all are made, as FLY lets go. "" or why some couldn't be read. Game thread.
nlohmann::json placedJson();
// fresh (the level's start): forgets the saved entries first; false: one more (world.restore / unstash, START reset)
std::string loadPlaced(const nlohmann::json& list, bool play, bool fresh = true);
// Level edit undo (2026-12-19, the level editor's Ctrl+Z / Ctrl+Y): while a custom level is edited (no test, no PLAY
// SCENE) a placed object the level editor makes (world.spawn from the level_editor mod: placing, pasting) notes "add"
// with its placed id, and the editor's Delete notes "delete" with the object as a save would write it (placedOne).
// takeEditNotes hands them over once (camera.take_edits, edit_tools.cpp). snapshot: a placed object as saved (JSON text;
// "" none); restore: makes it again from that text with its own placed id ("" or why not: the id is in use). Game thread.
struct EditNote {
    std::string kind;  // "add" / "delete"
    u32 uid = 0;
    std::string json;  // delete: the object as saved
};
std::vector<EditNote> takeEditNotes();
std::string snapshot(u32 uid);
std::string restore(const std::string& json);
// Sequences (2026-12-19, the level editor's sequence switcher; world.stash / unstash / stashed): a placed object of
// another sequence put away. Editing: gone from the world, kept for SAVE (placedJson), unstash makes it again. Playing
// (test, PLAY SCENE, real play): only removed; unstash makes it again as placed and lets it go; Stop forgets. "" or why
std::string stash(u32 uid);
std::string unstash(u32 uid);
std::vector<u32> stashed();
bool putAway(u32 uid);  // (playing) not there because it is put away or still being made: not destroyed
// Spline path attachments (2026-12-03): a world.spawn object can carry the name of a spline path. In a custom
// level's edit mode it sits on the path's start; once the level plays (Play, or any mission) it rides the path
// (splinepath::frame). Play / Stop keep the name (the layout). Game thread.
// setFollowPath(obj, "") detaches; false: not a world.spawn object. renameFollowPath(old, "") detaches all of a path.
struct FollowPath {
    u32 obj, handle;
    std::string path;
    u32 cls = 0;
    double speed = 0;  // its own path speed (the editor's PATH SPEED, world.spawn follow_speed); 0 = the class's own
};
bool setFollowPath(u32 obj, const std::string& path);
bool setFollowSpeed(u32 obj, double speed);
bool followOf(u32 obj, FollowPath& out);  // false: not a world.spawn object (path "" when it follows none)
// A world.spawn object from a handle or its address (camera.get_selected gives the address), 0 none
u32 spawnedFrom(double handleOrObject);
// A C string in guest memory (a model name ...), at most max characters
std::string guestStr(u32 a, size_t max = 32);
std::vector<FollowPath> followPaths();
void renameFollowPath(const std::string& from, const std::string& to);
}  // namespace rt::worldspawn

namespace rt::lua::worldspawn {
// world.spawn / despawn / spawned / spawnable / spawn_classes / asset_packs (lua_core.cpp start, after
// wingcmd::bind made the world table)
void bind(sol::state& lua);
// Queued spawns go (their callbacks belong to the old state): lua_core.cpp reload
void reset();
}  // namespace rt::lua::worldspawn
