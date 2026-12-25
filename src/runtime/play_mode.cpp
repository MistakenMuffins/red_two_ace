// Edit and play in custom levels: no player craft until level.play (play_mode.h).
#include "play_mode.h"
#include "control.h"

#include "camera_api.h"
#include "bomb_bay.h"
#include "camera_rig.h"
#include "craft_swap.h"
#include "craft_variant.h"
#include "custom_mission.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hud_panels.h"
#include "hw/musyx_dsp.h"
#include "runtime.h"
#include "sound_limit.h"
#include "hook_chain.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rt::level {
std::string currentId();  // (custom_level.h: "" until the level runs)
std::string stageName();  // (custom_level.h: "editor" while the level editor is on)
bool setCraftPose(u32 craft, double x, double y, double z, bool hasYaw, double yaw, double pitch);  // (custom_level.h, without its Lua)
}
namespace rt::worldspawn {
void playBegin();  // (world_spawn.h, without its Lua)
void playEnd();
bool scenePlaying();
bool quietSound(u32 em);
void noteEmitter(u32 em);
void restartTumbles();
}
namespace rt::cutscene {
bool playing();  // (cutscene.h, without its Lua)
}

namespace rt::playmode {

namespace {

constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;          // the player struct: +0 craft, +4 its handle, +0x70 respawn matrix
constexpr u32 kMatrixCraft = 0x84;               // the craft's matrix: rows right, up, forward, then position (+0xA8)
constexpr u32 kMatrixRespawn = 0x70;             // the player's respawn matrix, same layout (position +0x94)
constexpr u32 kCheckpoint = 0xB4;                // a respawn object's handle (0: the matrix above)
constexpr u32 kCraftIndex = 0x368;               // the craft's index (craft_swap.cpp)
constexpr gaddr::GameAddr kHangarPick{0x7FDE826Cu};          // the hangar's craft pick (-1 none): an index into kHangarCrafts
constexpr gaddr::GameAddr kHangarCrafts{0x7FDBEA78u};        // hangar pick -> craft index (u32 each; PlayerCreate)
constexpr u32 kStreamedCraft = 0xC8;             // the player's craft whose files are streamed in (15 none)
constexpr u32 kCraftState = 0x370;               // the craft's state: 0 flying, 8 respawn fly-in (debug-overlay FINDINGS)
constexpr const char* kRig = "level";            // our name on the camera rig
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr double kCamBack = 40.0, kCamUp = 12.0, kCamPitch = -10.0;  // the edit camera's first view, behind the start

enum class Mode { Off, Edit, Play };

// armed by level.load
bool s_armed = false;
int s_host = -1;
bool s_armEdit = true;
Start s_start;
Start s_playAt;             // this play test's start (level.play{...}), when s_playAtSet
bool s_playAtSet = false;
int s_craft = -1;
std::string s_id;
bool s_hostLoaded = false;  // PlayerCreate ran in the host since arm: this run of the host really loaded

std::atomic<int> s_mode{int(Mode::Off)};
std::atomic<bool> s_craftless{false};
std::atomic<u32> s_parked{0};
u32 s_createPlayer = 0, s_createLevel = 0;  // PlayerCreate's arguments, kept for level.play
bool s_haveCreate = false;
bool s_posed = false;        // the edit camera got its first pose
bool s_swapPending = false;
// FLY from the camera: the heading the new craft must keep, checked on its first frames (Dec 5 test bug 3: the craft
// came out at the camera but facing elsewhere; something after Play turns it back, logged here to find out what)
u32 s_poseCraft = 0;
int s_poseFrames = 0;
Start s_poseWant;  // the level's craft, once the new craft flies
int s_request = 0;           // 1 play, 2 stop (the next frame)
bool s_autoPlay = false;     // a "mode": "play" level made no craft at its load (onPlayerCreate): Play once the camera is up
int s_playWait = 0;          // Play asked for: frames spent waiting for the level's craft files (0 none)
bool s_nextReal = false;     // the Play asked for is REAL PLAY (requestPlay real / a level that plays itself)
std::atomic<bool> s_real{false};  // the play now is real
bool s_flyInWanted = false;  // a real play: the fly-in once the entrance cutscenes are over (cutscene.cpp)
u32 s_flyInCraft = 0;        // the fly-in runs on this craft (watched: ended after kFlyInMax frames)
int s_flyInFrames = 0;
constexpr int kFlyInMax = 600;
Events s_events;

Mode mode() { return Mode(s_mode.load()); }
void setMode(Mode m) { s_mode = int(m); }



bool inHost() { return s_armed && rd32(gaddr::kMainMode) == 3 && cmission::gameLevel() == s_host; }

// the edit camera's first view: behind and above the player start, looking along its heading
void poseAtStart() {
    if (camrig::Pose p; startView(p)) camrig::setPose(kRig, p);  // (no start: the rig starts where the camera is)
}

// the rig shows the level (under the free camera, if that holds it)
void holdCamera(bool atStart) {
    if (!camrig::available()) return;
    if (!camrig::holds(kRig)) {
        camrig::takeBelow(kRig);
        if (atStart) poseAtStart();
        else if (camrig::Pose p; camrig::currentPose(p)) p.fov = 0.0, camrig::setPose(kRig, p);  // (stays as it is)
    }
}

// the craft's pose becomes the player's respawn point
void respawnHere(u32 craft) {
    for (u32 i = 0; i < 12; i++) wr32(kPlayer + kMatrixRespawn + i * 4, rd32(craft + kMatrixCraft + i * 4));
    wr32(kPlayer + kCheckpoint, 0);
}

// the camera follows the craft again (as custom_level.cpp / craft_swap.cpp rebindCamera). While the rig still
// holds the camera this view is kept and comes in when the rig lets go.
void attachCamera(Ctx& c) {
    const u32 cam = pk32(gaddr::kCameraPtr);
    if (!guestPtr(cam)) return;
    const u32 m = pk32(cam + 0xE20);
    const double blend = double(bflt(pk32(gaddr::kSwapCameraBlend)));
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = cam, t.r[4] = m, t.f[1] = t.ps1[1] = rsingle(blend); }, gfn::CameraAttach);
}

void leave(const char* why) {
    if (mode() == Mode::Off && !s_craftless) return;
    camrig::release(kRig);
    setMode(Mode::Off);
    // Still no craft (aborted from the pause menu in edit mode): the game runs a few more frames of the level, and
    // its HUD and per-frame code would read the null craft (the crash 2026-12-02, HudUpdate). Stay "craftless"
    // (those hooks skipped, the null page on) until the game makes a craft again (frame / onPlayerCreate).
    if (!guestPtr(pk32(kPlayer))) {
        if (s_craftless) logf("level", "left the custom level with no craft: per-frame player code stays skipped until a craft is made (%s)", why);
    } else if (s_craftless) {
        s_craftless = false;
        nullPageSet(false);
    }
    s_parked = 0;
    s_haveCreate = false;
    s_posed = false;
    s_swapPending = false;
    s_request = 0;
    s_playWait = 0;
    s_autoPlay = false;
    s_nextReal = false, s_real = false, s_flyInWanted = false, s_flyInCraft = 0;
    logf("level", "%s: edit / play off (%s)", s_id.c_str(), why);
}

// The respawn reset (7FC3F938) leaves the craft in state 8 (respawn fly-in) and pushes the fly-in camera; the
// camera's fly-in end (7FC1B230) is what sets the craft flying (state 0). The rig hands the camera straight to the
// craft, so that end never comes and the craft stayed frozen with no controls (2026-12-02). Do what
// 7FC1B230 does: keep the old state in +0x374, state 0, then the craft's +0xE0 part's method 0x38.
u32 s_dispatchTo = 0;
void dispatchTo(Ctx& c) { dispatch(c, s_dispatchTo); }
void endFlyIn(Ctx& c, u32 craft) {
    if (rd32(craft + kCraftState) != 8) return;
    wr32(craft + 0x374, 8);
    wr32(craft + kCraftState, 0);
    const u32 part = craft + 0xE0;
    const u32 vt = pk32(part + 0xC0);
    const u32 fn = guestPtr(vt) ? pk32(vt + 0x38) : 0;
    if (!guestPtr(fn)) {
        logf("level", "%s: play: fly-in ended, but the craft part's method 0x38 is missing (vtable %08X)", s_id.c_str(), vt);
        return;
    }
    s_dispatchTo = fn;
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = part; }, dispatchTo);
}

// FLY from the camera: the craft turned to the camera's heading. Writing its matrix alone doesn't hold (the log
// 2026-12-05 06:49: still the host start's yaw -135 two frames later, the game keeps its own turn): so the matrix
// becomes the respawn point and the game respawns the craft there, as after a death, which sets its turn up afresh
void faceAt(Ctx& c, u32 craft, const Start& st) {
    level::setCraftPose(craft, double(bflt(rd32(craft + 0xA8))), double(bflt(rd32(craft + 0xAC))),
                        double(bflt(rd32(craft + 0xB0))), true, st.yaw, st.pitch);
    respawnHere(craft);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = 1; }, gfn::PlayerRespawn);
    endFlyIn(c, craft);
}

// PlayerCreate's own body, making the level's craft itself, never the host's (2026-12-03 / 2026-12-05: in the
// Tatooine host the Skyhopper showed before the swap to the X-wing; "kick out that skyhopper"). PlayerCreate
// (7FC4610C) forces the craft in levels 0, 7, 10, 11, 12 (MissionDefaultCraft? 7FC45F54); any other level number
// takes the player's last craft (+8, while [0x7FDE8230] > 0) or the hangar pick ([0x7FDE826C], an index into the
// table 0x7FDBEA78). So: level 13, both set to the level's craft. A craft with its own hangar slot uses that slot;
// one without borrows slot 0 for the call. Pick and slot put back after. s_craft < 0 (the level keeps the host's
// craft): the game's own call. The craft's files must be in already (Play waits for them; at a level's load the
// game streams the host's craft, so the level's craft comes by the swap in beginLevel if they aren't).
void createLevelCraft(Ctx& c, u32 player, u32 level) {
    if (s_craft < 0) {
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = player, t.r[4] = level; }, gfn::PlayerCreate_orig);
        return;
    }
    const u32 pickWas = rd32(kHangarPick), lastWas = rd32(player + 8);
    int pick = -1;
    for (int i = 0; i < 32 && pick < 0; i++)
        if (rd32(kHangarCrafts + u32(i) * 4) == u32(s_craft)) pick = i;
    const bool borrowed = pick < 0;
    const u32 slotWas = rd32(kHangarCrafts);
    if (borrowed) wr32(kHangarCrafts, u32(s_craft)), pick = 0;
    wr32(player + 8, u32(s_craft));
    wr32(kHangarPick, u32(pick));
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = player, t.r[4] = 13; }, gfn::PlayerCreate_orig);
    wr32(kHangarPick, pickWas);
    if (borrowed) wr32(kHangarCrafts, slotWas);
    const u32 craft = pk32(kPlayer);
    const int made = guestPtr(craft) ? int(rd32(craft + kCraftIndex)) : -1;
    if (made != s_craft) wr32(player + 8, lastWas);  // (not made as asked: the swap after brings it)
    logf("level", "%s: the level's craft %s made directly (host level %u%s): got %s", s_id.c_str(), craftswap::displayName(s_craft),
         level, borrowed ? ", hangar slot 0 lent" : "", made >= 0 ? craftswap::displayName(made) : "no craft");
}

std::string doPlay(Ctx& c) {
    if (mode() == Mode::Play) return "already playing";
    const bool fromCamera = s_playAtSet;
    const Start st = fromCamera ? s_playAt : s_start;  // (FLY from the camera, else the player start)
    const char* where = fromCamera ? "the camera" : "the player start";
    s_playAtSet = false;
    u32 craft = pk32(kPlayer);
    if (!guestPtr(craft)) {
        if (!s_haveCreate) return "no craft, and the level's PlayerCreate was never seen";
        s_craftless = false;
        nullPageSet(false);
        createLevelCraft(c, s_createPlayer, s_createLevel);  // (the level's own craft, never the host's forced one)
        craft = pk32(kPlayer);
        if (!guestPtr(craft)) {
            s_craftless = true;
            nullPageSet(true);
            return "PlayerCreate made no craft";
        }
        if (st.hasPos || st.hasYaw) {
            const double x = st.hasPos ? st.x : double(bflt(rd32(craft + 0xA8)));
            const double y = st.hasPos ? st.y : double(bflt(rd32(craft + 0xAC)));
            const double z = st.hasPos ? st.z : double(bflt(rd32(craft + 0xB0)));
            // (on this craft: setPlayerPose waits for a craft that flies, and this one only flies from the next frame:
            // 2026-12-02, Play left the craft at the host's own start)
            level::setCraftPose(craft, x, y, z, st.hasYaw, st.yaw, st.pitch);
        }
        respawnHere(craft);
        s_swapPending = s_craft >= 0 && int(rd32(craft + kCraftIndex)) != s_craft;
        variants::levelStart();  // (the level's craft variant: its model once its base craft is in, craft_variant.h)
        logf("level", "%s: play: craft %08X made at %s (x %.1f y %.1f z %.1f)", s_id.c_str(), craft, where,
             double(bflt(rd32(craft + 0xA8))), double(bflt(rd32(craft + 0xAC))), double(bflt(rd32(craft + 0xB0))));
    } else {
        // the parked craft again: respawned (full health, flying) at the respawn point, the player start; FLY from
        // the camera: moved there, which becomes the test's respawn point
        s_parked = 0;
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = 1; }, gfn::PlayerRespawn);
        if (fromCamera && st.hasPos) {  // (was s_playAtSet, already cleared here: the camera start never applied)
            level::setCraftPose(craft, st.x, st.y, st.z, st.hasYaw, st.yaw, st.pitch);
            respawnHere(craft);
        }
        logf("level", "%s: play: craft %08X respawned at %s", s_id.c_str(), craft, where);
    }
    s_parked = 0;
    endFlyIn(c, craft);
    if (fromCamera && st.hasYaw) {
        faceAt(c, craft, st);
        s_poseCraft = craft, s_poseFrames = 0, s_poseWant = st;
    }
    camrig::release(kRig);
    attachCamera(c);
    setMode(Mode::Play);
    s_real = s_nextReal;
    s_nextReal = false;
    s_flyInWanted = s_real.load();  // (REAL PLAY: the game's fly-in after the entrance cutscenes, cutscene.cpp)
    worldspawn::playBegin();  // (the placed objects wake for the test)
    s_events.play = true;
    logf("level", "%s: play: %s", s_id.c_str(), s_real ? "REAL PLAY (entrance cutscenes, then the game's fly-in)" : "test flight");
    return "";
}

// Stop (chosen 2026-12-02 after parking in place kept jittering): the craft is removed and the level goes
// back to edit mode with no craft, as at load; Play makes a fresh craft at the player start.
std::string doStop(Ctx& c) {
    if (mode() != Mode::Play) return "not playing";
    const u32 craft = pk32(kPlayer);
    if (!guestPtr(craft)) return "no craft to remove";
    camrig::takeBelow(kRig);
    if (camrig::Pose p; camrig::currentPose(p)) p.fov = 0.0, camrig::setPose(kRig, p);  // (the view stays where it is)
    // (a craft in its bomb view (the TIE bomber's B, bomb_bay.h) leaves it first: deleted in it, the view's shutdown never
    // ran and edit mode stayed in the bomb view's black look with the ships as flat outlines, 2026-12-18 REC FLIGHT)
    bombbay::exitView(c, craft);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer; }, gfn::PlayerCraftDelete);  // PlayerCraftDelete?: craft 0, handle -1
    s_parked = 0;
    s_craftless = true;
    nullPageSet(true);
    setMode(Mode::Edit);
    s_real = false, s_flyInWanted = false, s_flyInCraft = 0;
    worldspawn::playEnd();  // (the placed objects as they were at Play, asleep again)
    s_events.stop = true;
    logf("level", "%s: stop: craft %08X removed (edit mode, no craft until Play)", s_id.c_str(), craft);
    return "";
}

}  // namespace

void arm(int host, bool edit, const Start& start, int craft, const std::string& id) {
    leave("a new level");
    s_armed = true, s_host = host, s_armEdit = edit, s_start = start, s_craft = craft, s_id = id;
    s_hostLoaded = false;
    logf("level", "%s: %s mode (%s)", id.c_str(), edit ? "edit" : "play", edit ? "no player craft until level.play" : "the craft spawns with the level");
}

void setStart(const Start& start) { s_start = start; }
void setCraft(int craft) { s_craft = craft; }
int craft() { return s_craft; }
bool placeCraft(Ctx& c, const float rows[9], const float pos[3]) {
    const u32 craft = pk32(kPlayer);
    if (mode() != Mode::Play || !guestPtr(craft)) return false;
    s_poseCraft = 0;  // (FLY's own turn checks don't fight it)
    // (the craft's own handedness kept, as setCraftPose: a mirrored matrix gets its first row turned round)
    const auto det = [](const double m[9]) {
        return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    };
    double now[9], want[9];
    for (u32 i = 0; i < 9; i++) now[i] = double(bflt(rd32(craft + kMatrixCraft + i * 4))), want[i] = rows[i];
    if ((det(now) < 0) != (det(want) < 0))
        for (int i = 0; i < 3; i++) want[i] = -want[i];
    for (u32 i = 0; i < 9; i++) wrf(craft + kMatrixCraft + i * 4, want[i]);
    for (u32 i = 0; i < 3; i++) wrf(craft + 0xA8 + i * 4, pos[i]);
    respawnHere(craft);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = 1; }, gfn::PlayerRespawn);
    endFlyIn(c, craft);
    return true;
}

void disarm(const char* why) {
    leave(why);
    s_armed = false;
    s_hostLoaded = false;
}

void frame(Ctx& c) {
    const bool here = inHost();
    if (mode() != Mode::Off && !here) leave("left the level");
    if (s_craftless && mode() == Mode::Off && guestPtr(pk32(kPlayer))) {  // left the level craftless, now a craft exists
        s_craftless = false;
        nullPageSet(false);
        logf("level", "a player craft exists again: per-frame player code back on");
    }
    if (s_craftless) nullPageFrame();  // (wiped once a frame: writes through the null craft don't pile up)
    if (!here) return;
    if (mode() == Mode::Off) {
        // a "mode": "play" level: its craft spawned with it (a real play: its entrance cutscenes, cutscene.cpp)
        if (!s_armEdit && guestPtr(pk32(kPlayer))) setMode(Mode::Play), s_real = true;
        return;
    }
    if (mode() == Mode::Edit) {
        if (!camrig::holds(kRig)) {
            holdCamera(!s_posed);
            if (camrig::holds(kRig)) s_posed = true;
        } else if (camrig::owner() != kRig && camrig::active()) {
            // while someone else shows (the free cam), we keep their view: letting go leaves it there
            if (camrig::Pose p; camrig::currentPose(p)) p.fov = 0.0, camrig::setPose(kRig, p);
        }
    }
    if (s_poseCraft) {
        const u32 craft = pk32(kPlayer);
        if (mode() != Mode::Play || craft != s_poseCraft) {
            s_poseCraft = 0;
        } else if (++s_poseFrames == 2 || s_poseFrames == 10) {
            // its forward row (object matrix +0x84: rows right, up, forward, then the position +0xA8)
            const double fx = bflt(rd32(craft + 0x9C)), fz = bflt(rd32(craft + 0xA4));
            const double yaw = std::atan2(fx, fz) / kDeg;
            const double off = std::remainder(yaw - s_poseWant.yaw, 360.0);
            const bool turn = std::abs(off) > 10.0 && s_poseFrames == 2;
            logf("level", "%s: play: frame %d after FLY the craft faces yaw %.1f (wanted %.1f)%s", s_id.c_str(), s_poseFrames,
                 yaw, s_poseWant.yaw, turn ? ": respawned facing it again" : "");
            if (turn) faceAt(c, craft, s_poseWant);
            if (s_poseFrames >= 10) s_poseCraft = 0;
        }
    }
    if (s_swapPending && craftswap::currentIndex() >= 0 && craftswap::whyNot().empty()) {
        s_swapPending = false;
        if (s_craft != craftswap::currentIndex()) {
            const bool ok = craftswap::request(s_craft, false, craftswap::kWingMatch);
            logf("level", "%s: craft %s %s", s_id.c_str(), craftswap::displayName(s_craft), ok ? "asked for" : "could not be asked for");
        }
    }
    // (a level that plays itself starts playing once it runs: level_start sent, its objects placed. Its files can be in
    //  before that now that it loads before its first frame, custom_mission.cpp)
    if (s_autoPlay && mode() == Mode::Edit && s_posed && !level::currentId().empty()) {
        s_autoPlay = false;
        s_request = 1;
        s_nextReal = true;  // (the level plays itself: as a player gets it)
    }
    if (s_flyInCraft) {
        const u32 craft = pk32(kPlayer);
        if (mode() != Mode::Play || craft != s_flyInCraft) {
            s_flyInCraft = 0;
        } else if (rd32(craft + kCraftState) != 8) {
            logf("level", "%s: real play: the fly-in ended after %d frames, the player has control", s_id.c_str(), s_flyInFrames);
            s_flyInCraft = 0;
        } else if (++s_flyInFrames >= kFlyInMax) {
            logf("level", "%s: real play: the fly-in never ended (%d frames): ended as Play ends it", s_id.c_str(), s_flyInFrames);
            endFlyIn(c, craft);
            s_flyInCraft = 0;
        }
    }
    int req = s_request;
    s_request = 0;
    // Play with no craft yet: the level's craft's files first (as a ship swap loads them), so PlayerCreate makes
    // that craft straight away (doPlay). At most ~10 s, then Play goes on anyway.
    if (req == 1 && s_craft >= 0 && !guestPtr(pk32(kPlayer)) && s_playWait == 0) {
        if (rd32(kPlayer + kStreamedCraft) != u32(s_craft)) {
            ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = u32(s_craft); }, gfn::CraftReadAhead);
            logf("level", "%s: play: loading %s's files first", s_id.c_str(), craftswap::displayName(s_craft));
        }
        s_playWait = 1, req = 0;
    }
    if (s_playWait > 0) {
        const bool ready = (::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer; }, gfn::PlayerCraftAssetsReady) & 0xFF) != 0;
        if (ready || ++s_playWait > 600) {
            if (!ready) logf("level", "%s: play: %s's files still not in after 10 s, making the craft anyway", s_id.c_str(), craftswap::displayName(s_craft));
            s_playWait = 0, req = 1;
        }
    }
    if (req == 1) {
        const std::string why = doPlay(c);
        if (!why.empty()) logf("level", "%s: level.play: %s", s_id.c_str(), why.c_str());
    } else if (req == 2) {
        const std::string why = doStop(c);
        if (!why.empty()) logf("level", "%s: level.stop: %s", s_id.c_str(), why.c_str());
    }
}


bool hostLoaded() { return s_armed && s_hostLoaded; }
bool inLevel() { return mode() != Mode::Off; }
bool craftless() { return s_craftless.load(); }
bool editing() { return mode() == Mode::Edit; }
bool startedInEdit() { return s_armed && s_armEdit; }
bool playing() { return mode() == Mode::Play; }
const char* modeName() {
    switch (mode()) {
    case Mode::Edit: return "edit";
    case Mode::Play: return "play";
    default: return "";
    }
}

bool skipPlayerFrame() { return mode() == Mode::Edit || s_craftless.load(); }
bool keepLives() { return mode() == Mode::Play; }

std::string requestPlay(const Start* at, bool real) {
    if (!inHost() || mode() == Mode::Off) return "not in a custom level";
    if (mode() == Mode::Play) return "already playing";
    if (s_playWait > 0) return "";  // (already starting)
    s_nextReal = real;
    s_playAtSet = at != nullptr;
    if (at) s_playAt = *at;
    s_request = 1;
    return "";
}
std::string requestStop() {
    if (!inHost() || mode() == Mode::Off) return "not in a custom level";
    if (mode() != Mode::Play) return "not playing";
    s_request = 2;
    return "";
}

bool realPlay() { return mode() == Mode::Play && s_real.load(); }
bool startView(camrig::Pose& out) {
    if (!s_armed || !s_start.hasPos) return false;
    const double yaw = s_start.hasYaw ? s_start.yaw : 0.0;
    const double fx = std::sin(yaw * kDeg), fz = std::cos(yaw * kDeg);
    out = camrig::fromAngles(s_start.x - fx * kCamBack, s_start.y + kCamUp, s_start.z - fz * kCamBack, yaw, kCamPitch, 0.0);
    return true;
}
bool flyInWanted() { return mode() == Mode::Play && s_flyInWanted; }
void wantFlyIn() {
    if (mode() == Mode::Play) s_flyInWanted = true;
}
void flyIn(Ctx& c) {
    s_flyInWanted = false;
    const u32 craft = pk32(kPlayer);
    if (mode() != Mode::Play || !guestPtr(craft)) return;
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = 1; }, gfn::PlayerRespawn);  // (state 8, the fly-in camera)
    s_flyInCraft = craft, s_flyInFrames = 0;
    logf("level", "%s: real play: the game's fly-in (craft %08X state %u)", s_id.c_str(), craft, rd32(craft + kCraftState));
    // (the play starts here, after the entrance cutscenes: the debris turns from where it was made, as in PLAY)
    worldspawn::restartTumbles();
}

Events takeEvents() {
    const Events e = s_events;
    s_events = {};
    return e;
}

// PlayerCreate 7FC4610C (player r3, level r4): in an edit mode custom level it makes no craft
void onPlayerCreate(Ctx& c) {
    const bool inArmedHost = s_armed && cmission::gameLevel() == s_host;
    if (inArmedHost) s_hostLoaded = true;
    const bool skip = inArmedHost && s_armEdit && (mode() == Mode::Off || s_craftless);
    if (!skip && inArmedHost && s_craft >= 0 && mode() != Mode::Play) {
        // A "mode": "play" custom level's craft at its load (2026-12-05: "kick out that skyhopper"): made
        // directly when its files are in. Else (a forced-craft host like Tatooine streams its own craft) no craft yet,
        // as in edit mode, and the level plays itself at once: Play loads the craft's files first (frame), then
        // makes it at the player start (doPlay).
        const u32 player = c.r[3], level = c.r[4];
        if (rd32(player + kStreamedCraft) == u32(s_craft)) {
            createLevelCraft(c, player, level);
            if (s_craftless && guestPtr(pk32(kPlayer))) s_craftless = false, nullPageSet(false);
            return;
        }
        s_createPlayer = player, s_createLevel = level, s_haveCreate = true;
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = player; }, gfn::PlayerCraftDelete);  // PlayerCraftDelete?: craft 0, handle -1
        wr32(player + kCheckpoint, 0);
        s_craftless = true;
        nullPageSet(true);
        setMode(Mode::Edit);
        s_autoPlay = true;
        logf("level", "%s: the host streamed craft %d, not the level's %s: no craft yet, the level plays itself once its files are in",
             s_id.c_str(), int(rd32(player + kStreamedCraft)), craftswap::displayName(s_craft));
        return;
    }
    if (!skip) {
        gfn::PlayerCreate_orig(c);
        if (s_craftless && mode() == Mode::Off && guestPtr(pk32(kPlayer))) s_craftless = false, nullPageSet(false);
        return;
    }
    s_createPlayer = c.r[3], s_createLevel = c.r[4], s_haveCreate = true;
    const u32 player = c.r[3];
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = player; }, gfn::PlayerCraftDelete);  // PlayerCraftDelete?: craft 0, handle -1 (a stale one deleted)
    wr32(player + kCheckpoint, 0);
    s_craftless = true;
    nullPageSet(true);
    setMode(Mode::Edit);
    logf("level", "%s: no player craft made (edit mode; level.play makes it)", s_id.c_str());
}

}  // namespace rt::playmode

namespace rt {
void chain::playerCreate(Ctx& c) { playmode::onPlayerCreate(c); }
// The per-frame code that reads the player's craft without checking it (no craft in edit mode)
void hle_HudUpdate(Ctx& c) {
    if (playmode::skipPlayerFrame()) return;
    gfn::HudUpdate_orig(c);
}
namespace {
bool s_hideRadar = false, s_hideHud = false;  // (this HudDraw call: hud.set_radar / hud.set_cockpit_only)
}  // namespace
// The cockpit view, as HudDraw itself decides it (its hud +0xBB5, written at its start): the camera's cockpit view
// (cam::cockpitView: [r13-0x4FD8 = 0x80095DC8] +0xE04 set and +0xA7C == 1), and the player's craft (0x7FDEFE14) view
// +0x384 has +0xC8
bool playmode::cockpitView() {
    if (!rt::cam::cockpitView()) return false;
    const u32 pl = rd32(GA(0x7FDEFE14u));
    if (!rt::guestPtr(pl)) return false;
    const u32 view = rd32(pl + 0x384);
    return rt::guestPtr(view) && rd32(view + 0xC8) != 0;
}
void hle_HudDraw(Ctx& c) {
    if (playmode::skipPlayerFrame() || hudui::cleanView()) return;  // (the clean view: no HUD; HudUpdate still runs)
    // hud.set_radar(false) / hud.set_cockpit_only(true) outside the cockpit: RadarDraw? 7FCD4E34 (r3 = the radar 0x7FDF6F20,
    // called twice from here) draws nothing while its byte +0x270 is set; set around the HUD's draw only, the game's
    // own value put back after. The frame and the HUD parts are skipped in their own hooks below
    const u32 kRadarSkip = GA(0x7FDF6F20u) + 0x270;
    s_hideHud = hudui::cockpitOnly() && !playmode::cockpitView();
    s_hideRadar = s_hideHud || hudui::radarHidden();
    if (!s_hideRadar) {
        gfn::HudDraw_orig(c);
        return;
    }
    const u32 was = rd8(kRadarSkip);
    wr8(kRadarSkip, 1);
    gfn::HudDraw_orig(c);
    wr8(kRadarSkip, was);
    s_hideRadar = s_hideHud = false;
}
// hud.set_radar(false): the radar's frame too (RadarFrameDraw 7FCCB704, drawn between the two RadarDraw? passes)
void hle_RadarFrameDraw(Ctx& c) {
    if (s_hideRadar) return;
    gfn::RadarFrameDraw_orig(c);
}
// hud.set_cockpit_only(true) outside the cockpit: the HUD's other parts HudDraw draws in both views (health, secondary
// and one more: which is which not seen yet)
void hle_HudPartADraw(Ctx& c) {
    if (s_hideHud) return;
    gfn::HudPartADraw_orig(c);
}
void hle_HudPartBDraw(Ctx& c) {
    if (s_hideHud) return;
    gfn::HudPartBDraw_orig(c);
}
void hle_HudPartCDraw(Ctx& c) {
    if (s_hideHud) return;
    gfn::HudPartCDraw_orig(c);
}
void hle_WingmenUpdate(Ctx& c) {
    if (playmode::craftless()) return;
    gfn::WingmenUpdate_orig(c);
}
void hle_TargetingViewSetup(Ctx& c) {
    if (playmode::skipPlayerFrame()) return;
    gfn::TargetingViewSetup_orig(c);
}
// More per-frame calls through the craft's methods (a null craft = a call to address 0): the first load crashed
// in PlayerFrameStats? (2026-12-02). Skipped while there is no craft.
void chain::statsTick(Ctx& c) {
    if (playmode::craftless()) return;
    gfn::StatsTick_orig(c);
}
void hle_PlayerCraftOverlayDraw(Ctx& c) {
    if (playmode::craftless()) return;
    gfn::PlayerCraftOverlayDraw_orig(c);
}
void hle_PauseMenuOptionStep(Ctx& c) {
    if (playmode::craftless()) return;
    gfn::PauseMenuOptionStep_orig(c);
}
// the second load (2026-12-02): PlayerCraftLoadUpdate? loads the craft's textures by the player's craft name
// (+0xCC), empty with no craft ("plCraft/_crft"), and the resource loader crashed. Skipped while there is no craft;
// on Play, PlayerCreate sets the name and the next frame loads them as a mid-mission ship swap does.
void hle_PlayerCraftLoadUpdate(Ctx& c) {
    if (playmode::craftless()) return;
    gfn::PlayerCraftLoadUpdate_orig(c);
}

// World sounds in edit mode (2026-12-07: "sound should only be on for play/cutscene"): while a custom level is
// in edit mode and nothing plays (no PLAY SCENE, PLAY THIS / PLAY ALL), the 3D sounds (engine loops, guns,
// explosions) are made at volume 0. Every 3D sound goes through MusyX's emitter calls: SndEmitterAddEx? 0x80021F30
// (r9 max volume, r10 min volume) starts one (through SndEmitterAdd? 0x80022180, or 0x800221D8 for the engine loops:
// hooking only the first left a flight group's TIEs loud, 2026-12-07) and SndEmitterUpdate? 0x80021DDC (r6
// volume) sets it each frame, so a loop that is running when the scene starts playing comes back on its next update.
// Music and the menus' sounds (2D, 0x80011C98) don't use them. Original missions are never in edit mode.
// Only while the level editor is on (level.json "editor"): a craftless edit-mode level without it (the Ship Gallery,
// a mod's viewer) is a scene to watch and keeps its sounds (2026-12-11: the gallery's ships fired in silence).
namespace {
bool worldQuiet() {
    return playmode::editing() && level::stageName() == "editor" && !worldspawn::scenePlaying() && !cutscene::playing();
}
}  // namespace
// An asleep (frozen) or hidden object is quiet too, in a custom level (worldspawn::quietSound: the emitter inside it),
// and world_spawn.cpp stops the running sounds of asleep and removed objects (noteEmitter).
// The sound watch's list of the running 3D sounds (musyx_dsp.cpp: what holds the voices when they run full): each
// emitter started, with its sound (fx r7) and who started it (lr), until it stops (sndCheckEmitter? +0x10 & 0x10000).
namespace {
struct Started {
    u32 fx = 0, lr = 0;
};
std::mutex s_startedMu;
std::unordered_map<u32, Started> s_started;
}  // namespace
std::string runningSoundsText() {
    std::lock_guard<std::mutex> lock(s_startedMu);
    std::erase_if(s_started, [](const auto& kv) { return !guestPtr(kv.first) || !(pk32(kv.first + 0x10) & 0x10000u); });
    std::map<std::pair<u32, u32>, int> by;  // (fx, lr) -> running
    for (const auto& [em, st] : s_started) by[{st.fx, st.lr}]++;
    std::vector<std::pair<int, std::pair<u32, u32>>> top;
    for (const auto& [k, n] : by) top.push_back({n, k});
    std::sort(top.rbegin(), top.rend());
    std::string out = std::to_string(s_started.size()) + " 3D sounds running";
    for (size_t i = 0; i < top.size() && i < 8; i++) {
        char b[64];
        snprintf(b, sizeof b, "%s%d x fx %X (from %08X)", i ? ", " : ": ", top[i].first, top[i].second.first, top[i].second.second);
        out += b;
    }
    return out;
}
void hle_SndEmitterAddEx(Ctx& c) {
    const u32 em = c.r[3];
    if (worldQuiet() || worldspawn::quietSound(em)) c.r[9] = c.r[10] = 0;
    else sndlimit::added(em, c.r[4], u32(c.lr), c.r[9], c.r[10]);  // (the nearest 3 engines of a kind, VOLUME)
    const u32 fx = c.r[7];
    gfn::SndEmitterAddEx_orig(c);
    if (c.r[3] != 0xFFFFFFFFu) {
        worldspawn::noteEmitter(em);
        std::lock_guard<std::mutex> lock(s_startedMu);
        if (s_started.size() < 4096) s_started[em] = {fx, u32(c.lr)};
    }
}
void hle_SndEmitterUpdate(Ctx& c) {
    if (worldQuiet() || worldspawn::quietSound(c.r[3])) c.r[6] = 0;
    else sndlimit::update(c.r[3], c.r[4], c.r[6]);
    gfn::SndEmitterUpdate_orig(c);
}
}  // namespace rt
