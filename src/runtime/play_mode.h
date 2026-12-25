// Edit and play in custom levels (play_mode.cpp): a custom level loads with NO player craft (edit mode, the
// camera rig shows the level), and Play makes the craft at the level's player start. Plan: the doc "Camera and
// player decoupling plan" (2026-12-01, phase 2) and API\research\camera\CAMERA.md.
//
// Requirement (2026-12-01): "custom levels should not have a player craft spawn, that's only for playing. It avoids the
// whole craft-cutscene spawn state." Stop removes the craft (2026-12-02; parking it in place jittered); a death while playing respawns at the
// player start (no lives lost) and Lua gets the usual player_died / player_respawn events.
//
// How
//   level.json "mode": "edit" (the default) or "play" (the old way: the craft spawns with the level; the Hangar
//   and the AT-ST test ground use it). In edit mode:
//   - PlayerCreate 7FC4610C (from LevelRun and LevelResetAfterIntro? 7FC02BA4) makes no craft: the player struct
//     keeps craft 0 / handle -1 (PlayerCraftDelete? 7FC44200), and its arguments are kept for level.play.
//   - The per-frame code that reads the craft without checking it is skipped while there is none: HudUpdate
//     7FCCB1FC, HudDraw 7FCCB418, WingmenUpdate 7FCE88C8, TargetingViewSetup? 7FCD771C, TargetingPass 7FCD7D28.
//     Anything else that reads through the null craft reads zeros (the null page, memory.cpp) and is logged
//     once ("null page" in the session log) so it can get its own guard.
//   - The camera rig is held as "level" (under the free camera), starting behind the player start; letting go
//     of the free cam leaves the view where the free cam was.
//   level.play(): the first time PlayerCreate's own body (craft, matrix, respawn), then the craft is moved to the
//   start and that pose becomes the respawn point (player +0x70, checkpoint +0xB4 = 0); a craft that already
//   exists is respawned there (PlayerRespawn? 7FC45144). The camera goes back to the craft (CameraAttach).
//   level.stop(): the craft is deleted (PlayerCraftDelete?), back to edit mode with no craft; the rig keeps the view.
//
// Threads: the game's thread (hooks, frame, the Lua calls); the flags are atomic for the rest.
#pragma once
#include "ctx.h"

#include <string>

namespace rt::camrig {
struct Pose;  // (camera_rig.h)
}

namespace rt::playmode {

struct Start {
    bool hasPos = false, hasYaw = false;
    double x = 0, y = 0, z = 0, yaw = 0, pitch = 0;
};

// custom_level.cpp, level.load: the next run of host level `host` is custom level `id`; edit = no craft until
// level.play. craft: the level's craft index (-1 keep), swapped to on the first Play.
void arm(int host, bool edit, const Start& start, int craft, const std::string& id);
// The level's craft changed (level.set_craft): the next Play makes this one (-1: the host's own)
void setCraft(int craft);
int craft();  // the craft the next Play makes (-1: the host's own)
// Game thread, while playing: the player's craft put at this exact pose (rows right, up, nose; place), flying: it
// becomes the respawn point and the craft is respawned there (as FLY's faceAt: the game keeps its own turn otherwise).
// false: no craft. (cutscene.cpp REC FLIGHT: the take starts at the recorded ship's pose)
bool placeCraft(Ctx& c, const float rows[9], const float pos[3]);
// custom_level.cpp: the custom level ended or never started
void disarm(const char* why);
// custom_level.cpp, level.set_start: the player start moved (the next Play and respawns use it)
void setStart(const Start& start);
// Guest thread, once a frame (custom_level.cpp frame, first thing)
void frame(Ctx& c);

// Any thread
// The armed host really loaded (its PlayerCreate ran since arm). The main mode and level number alone can't
// tell: after leaving a level to the menus they still read 3 / the old level (Hangar BACK then HANGAR again).
bool hostLoaded();
bool inLevel();    // a custom level runs (edit or play): the Lua side's "in a mission" without a craft
bool craftless();  // a custom level runs with no player craft now (edit mode, no Play yet)
bool editing();    // a custom level is in edit mode (no craft until level.play)
bool playing();    // a custom level is being played (level.play, or level.json "mode": "play")
const char* modeName();  // "edit", "play", "" (no custom level)

// The edit camera's first view in the level armed now: behind and above its player start (level.json player.start),
// looking along its heading. false: no level armed or no start. (the camera API starts there in a level just opened:
// before its first frame the camera has drawn nothing to start from)
bool startView(camrig::Pose& out);

// Hooks (guest thread)
// HudUpdate / HudDraw / WingmenUpdate / TargetingViewSetup / TargetingPass: skip them (no craft, or edit mode)
bool skipPlayerFrame();
// LoseLife: a custom level being played never loses a life (a death respawns at the player start)
bool keepLives();
// The cockpit view, as HudDraw decides it (play_mode.cpp; also weapon_models.cpp: no player skin from the cockpit)
bool cockpitView();

// Lua (custom_level.cpp binds them): "" when asked for (done next frame), else why not
// at: where this play test starts instead of the player start (the level editor's FLY: the camera, 2026-12-05);
// the saved player start stays as it is
// real (2026-12-07, REAL PLAY): the level as a player gets it: its PLAY AT LEVEL START cutscenes first
// (cutscene.cpp), then the game's own fly-in (flyIn), then control. Not real (TEST FLIGHT): the craft at once, no
// cutscenes, no fly-in. A level that plays itself (custom missions, "mode": "play") is real.
std::string requestPlay(const Start* at = nullptr, bool real = false);
std::string requestStop();
// The play now is real (above): cutscene.cpp plays the entrance cutscenes then
bool realPlay();
// The custom level started in edit mode (the level editor: its plays are play tests), not as a mission that plays
// itself (cutscene.cpp: the mission graph's WIN / LOSE stop a play test instead of ending the level)
bool startedInEdit();
// A real play waits for the fly-in: cutscene.cpp calls flyIn once no cutscene plays (game thread). The craft respawns
// at its respawn point (PlayerRespawn? 7FC45144: state 8, the fly-in camera) and the game's own fly-in runs; one that
// never ends (the camera rig held over it) is ended after 10 s as Play ends it.
bool flyInWanted();
void wantFlyIn();
void flyIn(Ctx& c);

// For Lua's events (custom_level.cpp luaFrame): level_play / level_stop since the last call
struct Events {
    bool play = false, stop = false;
};
Events takeEvents();

}  // namespace rt::playmode
