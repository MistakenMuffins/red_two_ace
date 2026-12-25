// Game-side hooks (hooks.txt) for the port's options: frame rate, skips, cheats (settings.h).
#include "table.h"
#include "control.h"
#include "bolt_pool.h"
#include "game_funcs.h"
#include "pause_mouse.h"
#include "custom_mission.h"
#include "hardpoints.h"
#include "lang.h"
#include "locking_rocket.h"  // (playerSecondaryWeapon)
#include "game_addrs.h"
#include "craft_swap.h"
#include "cheats.h"
#include "cutscene.h"
#include "spline_path.h"
#include "flight_ceiling.h"
#include "scene_voice_hold.h"
#include "mod_ui.h"
#include "lua_play.h"
#include "mission_select.h"
#include "lua_menu.h"
#include "lua_update.h"
#include "lua_player.h"
#include "player_ion.h"
#include "collide_events.h"
#include "wingman_tune.h"
#include "objects.h"
#include "coop.h"
#include "coop_menu.h"
#include "hook_chain.h"
#include "runtime.h"
#include "ext.h"
#include "object_track.h"
#include "nav.h"
#include "discord.h"
#include "gyro.h"
#include "mouse_flight.h"
#include "camera_api.h"
#include "placed_models.h"
#include "hangar_bay.h"
#include "hi_detail.h"
#include "custom_level.h"
#include "play_mode.h"
#include "scorch.h"
#include "game_sky.h"
#include "shield_fx.h"
#include "sky.h"
#include "weather.h"
#include "effects.h"
#include "bolt_glow.h"
#include "big_bolt.h"
#include "sound_memory.h"
#include "space_debris.h"
#include "weapon_models.h"
#include "world_spawn.h"
#include "terrain.h"
#include "lighting.h"
#include "gfx/bloom.h"
#include "gfx/warp.h"
#include "gfx/hyperspace.h"
#include "environment.h"
#include "gfx/gx_bridge.h"
#include "pacing.h"
#include "settings.h"
#include "tunables.h"
#include "hw/gx_fifo.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rt {
namespace gfx {
void toast(const std::string& text);  // gfx/menu.cpp
}

// GameFrameDelta (0x7FD46244): the seconds the frame advances the game by, stored at 0x7FDE8288
// by the per-frame update (0x7FC02CF0) of every main loop. The game computes
// 1 / (59.94 - lost) with `lost` the frames per second it measured missing (0x7FE0C6A4,
// from its retrace callback 0x7FD46A10, capped at 29.97): 1/59.94 s when it keeps up. At a
// higher retrace rate (settings fps) it would keep stepping 1/59.94 s per frame and run fast,
// so there the delta is the real time since the previous frame.
static void frameDelta(Ctx& c) {
    ORIG(GameFrameDelta)(c);
    const double hz = viRate();
    if (hz < 60.5) return;  // 59.94 Hz: the game's own measure
    // Real time rather than retraces: those can fire late when the host is busy, which would
    // run the game a few percent slow. Capped like the game's own measure (1/29.97 s), e.g.
    // after a load; no real lower bound, or short frames (two updates in one, as loading
    // screens' 0x7FC03BC4 can do) would add time and run the game fast.
    static u64 lastTb = 0;
    const u64 tb = tbNow();
    const double dt = lastTb ? double(tb - lastTb) / double(kTbClock) : 1.0 / hz;
    lastTb = tb;
    // (without the timer's jitter while the game holds its rate: pacing.cpp)
    c.f[1] = c.ps1[1] = rsingle(std::clamp(pacing::frameStep(dt, hz), 0.00025, 1.0 / 29.97));
}

// The player's craft (0x7FDEFE14 in missions), or 0 when that pointer holds something else:
// a craft's vtable (+0x80) has CraftDestroy (0x7FC3E528).
static u32 s_craftLast = 0;  // playerCraft's cache (a state load clears it)
static bool s_craftLastIsCraft = false;
static u32 playerCraft() {
    u32& last = s_craftLast;
    bool& lastIsCraft = s_craftLastIsCraft;
    const u32 p = rd32(GA(0x7FDEFE14u));
    if (p != last) {
        last = p;
        lastIsCraft = false;
        const u32 vt = p ? rd32(p + 0x80) : 0;
        if (vt >= 0x7F000000 && vt < kGuestRamEnd)
            for (u32 o = 0; o < 0x400 && !lastIsCraft; o += 4) lastIsCraft = rd32(vt + o) == gaddr::kCraftDestroyFn;
    }
    return lastIsCraft ? p : 0;
}

// R2_GYRO_LOG: twice a second the player's craft's turn rate - the angle of its rotation (3x3 at
// +0x84) since the last line, whichever way the matrix is stored (trace of R1 R0^T) - against what
// the gyro sent (gyro.cpp logs that): to measure the turn rate a stick deflection gives
static void gyroProbe(u32 craft, bool flying) {
    static const bool log = envFlag("R2_GYRO_LOG");
    if (!log) return;
    static float last[9];
    static u64 lastTb = 0;
    const u64 tb = tbNow();
    if (!craft || !flying) {
        lastTb = 0;
        return;
    }
    if (lastTb && tb - lastTb < kTbClock / 2) return;
    float m[9];
    for (int i = 0; i < 9; i++) {
        const u32 w = rd32(craft + 0x84 + u32(i) * 4);
        memcpy(&m[i], &w, 4);
    }
    if (lastTb) {
        double tr = 0;
        for (int i = 0; i < 9; i++) tr += double(m[i]) * double(last[i]);
        const double ang = std::acos(std::clamp((tr - 1.0) / 2.0, -1.0, 1.0)) * 57.29577951;
        const double dt = double(tb - lastTb) / double(kTbClock);
        // (rows: right, up, forward - heading atan2(m6, m8), pitch asin(m7); y is height)
        logf("gyro", "craft turns %.1f deg/s; m %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f", ang / dt, m[0], m[1],
             m[2], m[3], m[4], m[5], m[6], m[7], m[8]);
    }
    memcpy(last, m, sizeof m);
    lastTb = tb;
}
static void mouseAimFrame(u32 craft);  // (mouse aim: below, at CameraSetup)


// Skippable cutscenes (settings): one press of B skips. The game has a skip of its own, offered
// only for scenes seen before (SceneSkipAllowed); the press arms it for every scene: the scene player
// ends the running scene at once (its end script and end callback run, its voice lines stop) and
// every scene that follows (the crawl, then the mission intro) until play resumes: the player's
// craft flies (state +0x370 = 0) in a frame that is not letterboxed (the VI shows 304 lines in a
// letterboxed cinematic, 450 in flight). See scene_voice_hold.h.
// The letterboxed sequences no scene runs are the player's death and respawn (skipPlayerSequence): they end
// the game's own way too. Until 2026-12-09 they ran flat out (600 Hz, 8x frame time, nothing drawn,
// "SKIPPING" on screen; from ZeDctr's Red Two Plus fork): that fast-forward is gone. The hint in the
// corner (gfx/menu.cpp) is from that fork.
// With fast loading, the loading screen before the intro still runs flat out: retraces at kSkipHz,
// kSkipStep game seconds per frame, nothing drawn (gx_bridge.cpp), the audio clock as fast and silent,
// disc reads faster, at most kSkipMaxSeconds.
constexpr double kSkipStep = 8.0 / 60.0;
constexpr int kSkipHz = 600;
constexpr double kSkipMaxSeconds = 10.0;
constexpr double kArmedMaxSeconds = 20.0;  // armed with nothing to skip that long: disarm
static bool s_bootSkipping = false;      // the loading screen before the intro run flat out (fast loading)
static std::atomic<bool> s_skipDraws{false};
static bool s_sceneSkipArmed = false;    // scenes end at once until play resumes (scene_voice_hold.cpp)
static bool s_bootIntroSkip = false;     // the boot intro: the game's own skip asked for (as a player's press)
constexpr double kBootIntroLead = 0.5;   // real seconds the intro plays first (Skip intro logos)
bool sceneSkipArmed() { return s_sceneSkipArmed; }
bool cinematicSkip() { return s_skipDraws.load(std::memory_order_relaxed); }
// the player's craft flies: not paused, in a cutscene or in the front end (invert Y, input.cpp)
static std::atomic<bool> s_playerFlying{false};
bool playerFlying() { return s_playerFlying.load(std::memory_order_relaxed); }

namespace {
struct CutsceneSkipState {
    std::mutex mu;
    bool active = false;
    u64 lastHintTb = 0;
} s_skipUi;
}  // namespace

CutsceneSkipOverlay cutsceneSkipOverlay() {
    std::lock_guard lk(s_skipUi.mu);
    CutsceneSkipOverlay out;
    if (!s_skipUi.active) return out;
    if (s_skipUi.lastHintTb) {  // a button pressed: the hint shows for 2.2 s, fading out
        const double age = double(tbNow() - s_skipUi.lastHintTb) / double(kTbClock);
        if (age < 2.2) {
            out.visible = true;
            out.alpha = age < 1.7 ? 1.f : float((2.2 - age) / 0.5);
        }
    }
    return out;
}

// The game has a skip of its own for scenes seen before (this session): SceneSkipAllowed
// (0x7FD56FD8; scene id r3) returns A pressed if SceneSeen (0x7FD56E5C) says so, scenes 13 and 23
// always, and in game mode 5 (the attract demo) as its exit. The scene player (0x7FD544B8,
// 0x7FD5540C, 0x7FD554DC) then goes on to the next scene, not to play. With skippable cutscenes
// on, that tap of A does nothing outside the attract demo and the hangar's launch (the hint shows instead):
// scenes skip by pressing B. The credits (13), the ending credits (14), the audio test (23) and front-end
// screens 0x23 / 0x24 stand alone: B is theirs (no skip offered there).
static bool standaloneScene() {
    const u32 scene = rd32(GA(0x7FDE822Cu));
    const u8 screen = u8(rd8(GA(0x800962EFu)));  // r13-19121: the front end's screen (0x15 boot, 0x04 title)
    return scene == 13 || scene == 14 || scene == 23 || screen == 0x23 || screen == 0x24;
}

// A screen over the game's pause screen (ext::pauseCovered): the game asks for the pause as Start does and the tool's
// window sits on its dimmed picture and turning insignia; the pause menu's texts and the yellow dots beside its rows
// are not drawn (2026-12-02). PauseMenuDraw 7FCDA190 draws the texts with TextLayerDraw(0, 0), returning to 7FCDA348.
constexpr gaddr::GameAddr kRetTextsInPauseDraw{0x7FCDA348u};
// TextLayerDraw 7FD3F324 (layer r3, dt f1)
void hle_TextLayerDraw(Ctx& c) {
    if (c.lr == kRetTextsInPauseDraw && ext::pauseCovered()) return;
    gfn::TextLayerDraw_orig(c);
}
// PauseRowMarksDraw? 7FCDB598 (from PauseMenuDraw, after the texts)
void hle_PauseRowMarksDraw(Ctx& c) {
    if (ext::pauseCovered()) return;
    gfn::PauseRowMarksDraw_orig(c);
}

// GameFrame's FrameEnd? 7FC02E44: the world is drawn, the frame not shown yet. A tool may draw the world a second time
// here (ext::frameEnd: c.lr 7FC01184 is GameFrame's flight path; a handler leaves c as it found it).
void hle_FrameEnd(Ctx& c) {
    ext::frameEnd(c);
    gfn::FrameEnd_orig(c);
}

// The explosion fireballs (effects.h ExplosionLooks): ExplosionSpritesDraw 7FC7C03C (camera r3) draws every live one with
// ExplosionSpriteDraw 7FC7BDAC (sprite r3); those with one of our looks are left out there and drawn right after
void hle_ExplosionSpriteDraw(Ctx& c) {
    if (!effects::explosionIsOurs(c.r[3])) gfn::ExplosionSpriteDraw_orig(c);
}
void hle_ExplosionSpritesDraw(Ctx& c) {
    const auto marker = [](u32 v) {
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | v);
    };
    const bool custom = env::active();  // (a custom level's fog is heavier than the game's: no pale squares, gx_bridge.cpp addedFog)
    if (custom) marker(gfx::kAddedFogMagic);
    gfn::ExplosionSpritesDraw_orig(c);
    if (custom) marker(gfx::kAddedFogMagic | 1);
    effects::drawExplosions();
}

// OBJFXTrail::Draw 7FC7B278: a contrail fades by the frame's time in each draw (its points' alpha +0x18, its live head
// +0x108); in a second view of the world (ext::secondView) it is drawn as it is (the alphas put back)
// (a weapon file's "TrailColor" tints it: hardpoints::trailDrawBegin / End)
void hle_OBJFXTrailDraw(Ctx& c) {
    const u32 trail = c.r[3];
    hardpoints::trailDrawBegin(c, trail);
    const u32 pts = guestPtr(trail) ? peekGuest32(trail + 0xE0) : 0;
    if (!guestPtr(pts) || !ext::secondView()) {
        gfn::OBJFXTrailDraw_orig(c);
        return hardpoints::trailDrawEnd(c);
    }
    const u32 n = std::min<u32>(peekGuest32(trail + 0xEC), 512);  // capacity (75 for missiles)
    u32 alpha[512];
    const u32 head = rd32(trail + 0x108);
    for (u32 i = 0; i < n; i++) alpha[i] = rd32(pts + i * 28 + 0x18);
    gfn::OBJFXTrailDraw_orig(c);
    hardpoints::trailDrawEnd(c);
    if (peekGuest32(trail + 0xE0) != pts) return;  // (freed meanwhile)
    for (u32 i = 0; i < n; i++) wr32(pts + i * 28 + 0x18, alpha[i]);
    wr32(trail + 0x108, head);
}

// The hangar's launch (scenes 18-21, one per hangar): A goes straight on to the mission, as on the
// GameCube, also with skippable cutscenes on (issue #110).
static bool hangarScene() {
    const u32 scene = rd32(GA(0x7FDE822Cu));
    return scene >= 18 && scene <= 21;
}

static u64 s_sceneSkipTb = 0;  // the player last skipped a scene (hle_SceneStart)
void hle_SceneSkipAllowed(Ctx& c) {
    if (s_sceneSkipArmed || s_bootIntroSkip) {  // the skip asked for: yes for every scene (once each, +0x102)
        s_sceneSkipTb = tbNow();
        coop::skipped(c.r[3]);  // (online co-op: the partner's game skips it too)
        c.r[3] = 1;
        return;
    }
    if (coop::skipWanted(c.r[3])) {
        s_sceneSkipTb = tbNow();
        logf("skip", "scene %u skipped by the partner", c.r[3]);
        c.r[3] = 1;
        return;
    }
    ORIG(SceneSkipAllowed)(c);
    if (standaloneScene()) return;
    if (settings::get().skipCutscenes && (c.r[3] & 0xFF) && rd8(GA(0x800962EFu)) != 5 && !hangarScene()) {
        static u32 lastScene = ~0u;
        if (const u32 scene = rd32(GA(0x7FDE822Cu)); scene != lastScene) {
            lastScene = scene;
            logf("skip", "scene %u: the game's own skip (A) held back, press B to skip (mode %u, screen %02X)", scene,
                 rd32(gaddr::kMainMode), rd8(gaddr::kScreenByte));
        }
        c.r[3] = 0;
        std::lock_guard lk(s_skipUi.mu);
        s_skipUi.lastHintTb = tbNow();
    } else if (c.r[3] & 0xFF)
        s_sceneSkipTb = tbNow();
}

// Skip intro logos (settings): the boot screen (mode 5, screen 22 at 0x7FDE8254/0x7FDE822C, see
// the top-level loop 0x7FC00030) shows the legal notice, checks the memory card, then plays the
// 3D LucasArts intro and the logos; mode 6 with front-end screen 0x15 follows when the intro was
// cut short. The intro is skipped the game's own way, as a player's press: it plays kBootIntroLead
// at normal speed, drawn, then SceneSkipAllowed answers yes (at once for B without the setting).
// Until 2026-12-06 it ran flat out (600 Hz, 8x frame time, nothing drawn, from ZeDctr's Red Two
// Plus fork): the first Select Mission visit afterwards came up half built (no grid, letterbox
// bars kept). Not the legal notice (mode 0): the memory card check runs there, and at
// 600 Hz the game gave up on the card ("Memory Card is not inserted."). The legal notice and the
// black loading screen before the intro keep countdowns of their own (0x7FDE85C8, 0x7FDE8660)
// after the loading is done: those are cut short (with fast loading the loading screen also runs
// flat out, at most kSkipMaxSeconds).
static bool bootScreen() {
    const u32 mode = rd32(GA(0x7FDE8254u));
    return (mode == 5 && rd32(GA(0x7FDE822Cu)) == 22) || (mode == 6 && rd8(GA(0x800962EFu)) == 0x15);
}
static bool s_bootSkipStopped = false;  // ran kSkipMaxSeconds: not again until the boot is over

static void keepHealth();
static void keepAmmo();
static void craftDiffProbe();
static void cutsceneClockFrame();
static void retryFrame(u32 craft, bool cinematic);
static void medalFrame(Ctx& c, u32 craft, bool cinematic);
static void refundFrame();
static void patchTerrainLimitsFrame();
static void objectivePullFrame(u32 craft);
static void resultsTest(Ctx& c);
static void unlocksFrame();
static bool moviePaused();
static void commentaryUpdate(Ctx& c);
static void mouseMenuUpdate(Ctx& c);

// The player's death and respawn, letterboxed with no scene: ended the game's own way while the skip is armed.
// Exploding (craft state +0x370 = 1, set by CraftDestroy 7FC3E528): the death timer +0x724 runs down by the frame
// time, at 0 CraftSetDead? 7FC3F538 sets state 2 and PlayerDeathCheck 7FC45AFC takes a life and respawns (or
// the game is over). The respawn fly-in (state 8, PlayerCraftRespawnReset? 7FC3F938, camera kind 14) ends in
// CameraFlyInEnd? 7FC1B230 (camera, r4 = 1 as the craft's own call at 0x7FC3FAEC): flying again (state 0).
// Read from the generated code, 2026-12-09.
constexpr u32 kCraftState = 0x370, kCraftDeathTimer = 0x724;
constexpr u32 kStateExploding = 1, kStateFlyIn = 8;
constexpr u32 kCameraKindFlyIn = 14;
// The fly-in is ended only by a skip of the death and respawn itself (asked for while the craft explodes or
// flies in): a skip that began in a cutscene - the mission's opening, the hangar's launch (Complete skip) -
// leaves the fly-in to play, the craft flying into the battle instead of a cut straight into flight
// (2026-12-16). B during that fly-in skips it.
static bool s_skipEndsFlyIn = false;
static void skipPlayerSequence(Ctx& c, u32 craft) {
    static u32 lastLogged = ~0u;
    const u32 state = rd32(craft + kCraftState);
    if (state == kStateExploding && rd32(craft + kCraftDeathTimer) != 0) {
        if (lastLogged != state) logf("skip", "the craft's explosion: its death timer ends now (%.2f s left)", s2d(rd32(craft + kCraftDeathTimer)));
        wr32(craft + kCraftDeathTimer, 0);  // (0.0f)
        s_skipEndsFlyIn = true;
    } else if (state == kStateFlyIn && !s_skipEndsFlyIn) {
        logf("skip", "the fly-in: the skip began in a cutscene, left to play (skip done; B skips the fly-in)");
        s_sceneSkipArmed = false;
    } else if (state == kStateFlyIn) {
        // only when the game's own A/B skip of the fly-in would call it (0x7FC3FAA0..0x7FC3FAEC): the camera is
        // on (byte +0xE04) and its kind (+0x704 +0x378) is 14, the fly-in; else (the mission's start, Hoth
        // 2026-12-09: a crash in the sound code 1.5 s later) the fly-in plays on
        const u32 cam = rd32(gaddr::kCameraPtr);
        if (!cam || !rd8(cam + 0xE04) || rd32(cam + 0x704 + 0x378) != kCameraKindFlyIn) {
            if (lastLogged != state) logf("skip", "the fly-in: camera kind %u, not the fly-in camera: left to play", cam ? rd32(cam + 0x704 + 0x378) : 0u);
            lastLogged = state;
            return;
        }
        if (lastLogged != state) logf("skip", "the respawn fly-in: ended the game's own way");
        ::rt::control::guestCall(c, gfn::CameraFlyInEnd, rd32(gaddr::kCameraPtr), 1);
    }
    lastLogged = state;
}

void hle_GameFrameDelta(Ctx& c) {
    cmission::frameStart(c.lr);  // (custom missions: the level number 99 kept outside the wrapped functions)
    frameDelta(c);
    const settings::Settings& s = settings::get();
    // Skip intro logos, or a tool's boot shortcut (ext.h bootShortcut) on its way
    const bool skipLogos = s.skipLogos || ext::bootShortcut();
    static u64 lastTb = 0;  // real time since the previous frame
    const u64 tb = tbNow();
    const double real = lastTb ? std::max(double(tb - lastTb) / double(kTbClock), 0.0001) : 1.0 / 60.0;
    lastTb = tb;

    const bool cinematic = viXfbLines() < 400;
    const PadState pad = padState(0);
    const bool b = !gfx::menuOpen() && (pad.buttons & 0x0200) != 0;         // PAD_BUTTON_B
    const bool anyBtn = !gfx::menuOpen() && (pad.buttons & 0x1F00) != 0;  // A, B, X, Y, START
    static bool anyWas = false;
    const bool anyPressed = anyBtn && !anyWas;
    anyWas = anyBtn;

    // GameFrameDelta called from the boot screen's loading loop (0x7FC03074, through 0x7FC03BC4):
    // the legal notice (mode 0) and the black screen before the intro (mode 5, screen 22) wait
    // out countdowns of their own once the loading is done. Cut short (0x7FDE8660 kept just
    // above 0 so its end, 0x7FD4CFDC(0x7D0), still runs this frame).
    const u32 mode = rd32(gaddr::kMainMode);
    const bool inBootSplash = c.lr == gaddr::kRetBootLoadingStep && mode == 0;
    const bool inPreIntroLoad = c.lr == gaddr::kRetBootLoadingStep && mode == 5 && rd32(gaddr::kMission) == 22;
    if ((inPreIntroLoad && (s.fastDisc || skipLogos)) || (inBootSplash && skipLogos)) {
        if (s2d(rd32(gaddr::kBootSplashTimer)) > 0.0) wr32(gaddr::kBootSplashTimer, 0);
        if (s2d(rd32(gaddr::kPreIntroTimer)) > 0.001) wr32(gaddr::kPreIntroTimer, d2s(rsingle(0.001)));
    }
    // The PAL discs' boot question "Do you want to display the game in 60 Hz mode?"
    // (shown since the port turns EuRGB60 on, hw.cpp sramInit; 0x7FC03DE8 in GSWP64): 10 s of its own
    // countdown with Yes highlighted, then that answer. Its state is at the game object + 0x708
    // (GSWP64's 0x7FDE9708, ...; the USA and Japanese discs have no such screen): +41 shown, +48
    // seconds left. Taken at once, always (it was with
    // Skip intro logos only): No gave the PAL 50 Hz picture, which the port does not draw right -
    // each 498-line frame is two 226-line EFB copies the hardware stretches by 1.1 (BP 0x4E, copy
    // bit 10) to lines 0 and 248, and the composed XFB placed them unstretched: a black band in
    // the middle of every screen and bars below (2026-12-06, looking into issue #84). The port's
    // own frame rate setting decides the speed anyway.
    if (regionPal() && rd8(regionGameObject() + 0x731) && s2d(rd32(regionGameObject() + 0x738)) > 0.0) {
        wr32(regionGameObject() + 0x738, 0);
        static bool logged = false;
        if (!logged) logf("boot", "the 60 Hz question answered Yes (the 50 Hz picture is not drawn right)");
        logged = true;
    }

    static bool bWas = false;
    const bool bPressed = b && !bWas;
    bWas = b;
    static bool skipBootOnce = false;
    const bool inBoot = bootScreen();  // (not the legal notice, inBootSplash: see bootScreen)
    const bool inFrontEndMenu = mode == 6;  // the front end (also its letterboxed audio test)
    const bool inStandaloneScene = standaloneScene();
    const bool scene = scenePlaying();
    if (!inBoot) skipBootOnce = s_bootSkipStopped = false;
    const bool inCinematic = !inFrontEndMenu && !inStandaloneScene && (cinematic || scene);
    const bool canSkipBoot = inBoot && !skipLogos && !skipBootOnce && s.skipCutscenes;
    const bool canSkip = !s_sceneSkipArmed && s.skipCutscenes && (inCinematic || canSkipBoot);
    {
        std::lock_guard lk(s_skipUi.mu);
        s_skipUi.active = canSkip;
        if (canSkip && anyPressed && !bPressed) s_skipUi.lastHintTb = tb;
        if (!canSkip) s_skipUi.lastHintTb = 0;
    }
    static double armedFor = 0;
    static u32 armedLevel = 0;  // the level the skip was asked for in
    auto arm = [&](const char* why) {
        s_sceneSkipArmed = true;
        armedFor = 0;
        armedLevel = rd32(gaddr::kCurrentLevel);
        const u32 cr = playerCraft();
        const u32 st = cr ? rd32(cr + kCraftState) : ~0u;
        s_skipEndsFlyIn = !scene && (st == kStateExploding || st == kStateFlyIn);  // (a death or a fly-in, no scene)
        logf("skip", "%s: skipping (%s, mode %u, level %u)", why, scene ? "a scene is running" : "no scene running",
             mode, rd32(gaddr::kCurrentLevel));
    };
    // the skip_cutscene cheat (cheats.cpp): as pressing B. Mod windows hide during cutscenes, so the cheat is
    // mostly picked in flight: it then waits for the next cutscene of this mission and skips that one.
    static bool cheatSkipWaiting = false;
    if (cheats::takeSceneSkip()) {
        if (!s_sceneSkipArmed && inCinematic) {
            arm("skip_cutscene cheat");
        } else if (!cheatSkipWaiting) {
            cheatSkipWaiting = true;
            logf("skip", "skip_cutscene cheat: no cutscene playing, the next one is skipped");
            gfx::toast(lang::text("CHEAT_NEXT_CUTSCENE_SKIPPED"));
        }
    }
    if (cheatSkipWaiting && (!playerCraft() || inFrontEndMenu)) cheatSkipWaiting = false;  // (left the mission)
    if (cheatSkipWaiting && !s_sceneSkipArmed && scene && inCinematic) {  // (a scene, not a death)
        cheatSkipWaiting = false;
        arm("skip_cutscene cheat (waited)");
    }
    if (canSkip && bPressed) {
        // the boot intro always takes the game's own skip (it fades into the title): the instant end left the
        // intro's X-wing flying, drawn and steerable for ~0.5 s before the title (it could fire; 2026-12-06)
        if (inBoot) {
            if (!skipBootOnce) logf("skip", "skipping the intro and logos (B pressed): the game's own skip");
            skipBootOnce = true;
        } else {
            arm("B pressed");
        }
    }
    if (s_sceneSkipArmed) {
        armedFor += real;
        // (a scene ends by itself: the scene player takes the skip, scene_voice_hold.cpp)
        // (not in a custom level: its play mode runs the death and fly-in itself, play_mode.cpp)
        if (const u32 cr = playerCraft(); cr && !scene && !inFrontEndMenu && !inBoot && !level::emptyHost())
            skipPlayerSequence(c, cr);
    }
    // the boot intro (a scene): skip intro logos or B asks for the game's own skip (see bootScreen)
    static double introFor = 0;
    const bool inIntro = inBoot && mode == 5 && scene;
    introFor = inIntro ? introFor + real : 0;
    const bool introSkip = inIntro && (skipBootOnce || (skipLogos && introFor >= kBootIntroLead));
    if (introSkip && !s_bootIntroSkip) logf("skip", "boot intro: the game's own skip after %.1f s", introFor);
    s_bootIntroSkip = introSkip;
    // the loading screen before the intro run flat out with fast loading
    static double bootSkipFor = 0;
    const bool wantBootSkip = !s_bootSkipStopped && inPreIntroLoad && s.fastDisc;
    bootSkipFor = s_bootSkipping ? bootSkipFor + real : 0;
    if (s_bootSkipping && bootSkipFor > kSkipMaxSeconds && inBoot) {
        s_bootSkipStopped = true;
        logf("skip", "boot skip stopped after %.0f s (a memory card question waiting for an answer?): normal speed", bootSkipFor);
    }
    if ((wantBootSkip && !s_bootSkipStopped) != s_bootSkipping) {
        s_bootSkipping = !s_bootSkipping;
        if (s_bootSkipping) {
            viSetRate(kSkipHz);
            presentPaced(false);
            setDvdBoost(50.0);
        } else {
            logf("skip", "loading screen before the intro run fast (fast loading) for %.1f s", bootSkipFor);
            viSetRateHz(frameRateHz());
            presentPaced(true);
            setDvdBoost(1.0);
        }
    }
    // (the 3D intro, a scene, is NOT ended at once: the front end sets itself up while it plays, and ending it
    // at time 0 left the first Select Mission visit half built: no grid, bars kept. 2026-12-06)
    const u32 craft = playerCraft();
    static int flyingFrames = 0;  // (the craft passes through state 0 while it is set up)
    flyingFrames = !cinematic && craft && rd32(craft + 0x370) == 0 ? flyingFrames + 1 : 0;
    const bool flying = flyingFrames >= 10 && !scene;
    // Complete skip off (settings): a skip asked for in a hangar (levels 18-21: the launch after the ship pick) ends
    // with the hangar - the mission's opening cutscene then plays (B skips it on its own)
    if (s_sceneSkipArmed && !s.completeSkip && armedLevel >= 18 && armedLevel <= 21 && rd32(gaddr::kCurrentLevel) != armedLevel) {
        s_sceneSkipArmed = false;
        logf("skip", "skip done after %.2f s: the hangar's launch only (complete skip off), level %u", armedFor,
             rd32(gaddr::kCurrentLevel));
    }
    if (s_sceneSkipArmed &&
        ((!s.skipCutscenes && !inBoot) || inFrontEndMenu || flying || (!scene && armedFor > kArmedMaxSeconds))) {
        s_sceneSkipArmed = false;
        logf("skip", "skip done after %.2f s%s", armedFor, flying ? ": flying" : "");
    }
    // (the front end is drawn while the boot skip runs into it: screen 0x15 leads to the title)
    // between skipped scenes (the next one loading, game state 1) the world from before would show: nothing drawn
    const bool betweenScenes = s_sceneSkipArmed && !scene && !inBoot && rd32(gaddr::kGameState) != 0;
    s_skipDraws.store((s_bootSkipping && !inFrontEndMenu) || betweenScenes, std::memory_order_relaxed);
    if (s_bootSkipping) {
        c.f[1] = c.ps1[1] = rsingle(kSkipStep);
        setAudioSpeed(std::min(kSkipStep / real, 64.0), true);
    } else {
        // (a paused documentary, a mod's hold, a tool's ext::muteGame: silent)
        setAudioSpeed(1.0, moviePaused() || ext::muteGame() || cutscene::previewPaused());
    }
    // a Lua mod holds the game (game.set_hold, lua_play.cpp): the frame advances it by next to nothing, so
    // nothing moves and no timer runs while it keeps drawing and reading files (a craft's files load)
    // game.set_speed (slow motion) eases the frame time the same way (modui::timeScale)
    if (!s_bootSkipping)
        if (const double k = modui::timeScale(real); k < 0.9999 || k > 1.0001)
            c.f[1] = c.ps1[1] = rsingle(std::max(c.f[1] * k, double(modui::holdStep())));
    // a tool's fixed clock (ext::frameStep: a video render's 1/60 s a frame, or held while its frames are taken)
    if (double step = 0; !s_bootSkipping && ext::frameStep(step)) c.f[1] = c.ps1[1] = rsingle(step);
    // a custom cutscene's clock runs on game time (game.set_speed slows it), not on its own WORLD "freeze" (cutscene.cpp)
    const bool still = !s_bootSkipping && cutscene::previewPaused();  // (the editor's PLAY paused: the clock stops too)
    cutscene::setClockStep(still ? 0.0 : c.f[1]);
    // the free camera's Space pauses the world: 2% speed (camera_api.cpp; the hold's 1e-5 s frame stopped
    // the debris but not the ships); the camera itself runs on real time. A scene with WORLD "freeze" does the same.
    if (still)
        c.f[1] = c.ps1[1] = modui::holdStep();
    else if (!s_bootSkipping && (cam::worldPaused() || cutscene::freezesWorld()))
        c.f[1] = c.ps1[1] = rsingle(std::max(c.f[1] * cam::pausedSpeed(), double(modui::holdStep())));
    // the game_speed cheat, on top of game.set_speed and the editor's pause (cheats.cpp)
    if (!s_bootSkipping) cheats::scaleFrameDelta(c);
    coop::frame(c, cinematic);
    keepHealth();
    keepAmmo();
    tune::poll();  // engine_scripts\*.json: changed engine values (tunables.h)
    track::frame(c.f[1]);  // tracked objects, the mission's parts, the cheats' story actions (object_track.cpp)
    track::guestActions(c);  // the objects destroyObject was asked for
    ext::gameFrame(c, c.f[1]);  // the tools' frame (ext.h)
    cheats::frame(c);  // the cheats' config multipliers, laser heat, boost (cheats.cpp)
    craftswap::frame(c);  // player craft swaps (the spawn menu's "Swap my craft" rows; craft_swap.cpp)
    modui::frame(c);  // Lua mods in a mission: bindings, their window, swap events (lua_play.cpp)
    level::frame(c);  // custom levels: start / end in the host stage, level_start for Lua (custom_level.cpp)
    lua::update::frame(c, real, c.f[1]);  // Lua mods' events.on("update"), timers, frame budget (lua_update.cpp)
    lua::menu::missionFrame(c);  // music.play in a mission (lua_menu.cpp)
    pmodels::frame(c);  // placed models dropped at the pointer and "rl:" models still loading (placed_models.cpp)
    cam::frame(c, real, playerCraft());  // the camera API: a taken view, the free cam (camera_api.cpp, free_cam.cpp)
    hangarbay::frame(c, real);  // a hangar bay open: its orbit camera (hangar_bay.cpp)
    ::rt::hidetail::frame(c);  // hi-detail ships in cutscenes: hangar models loaded and posed (hi_detail.cpp)
    // R2_MISSION_WIN=<seconds>[:<n>[:<r>]] (tests: a mission's end without flying it, e.g. Strike at
    // the Core's finale, issues #33 / #50): once the player's craft has flown that long, what the
    // mission script's end-mission action (0x2F, ScriptRun's table entry 0x7FC96128) does with a
    // record {2F, 01, r, n}: game object 0x7FDE8000 +0x271 = r (1 won; mission mode's start 0x7FC002C0
    // sets 1, a failure writes 0), +0x274 = n + 1, +0x21A = 1.
    // r = 0 is a failure (+0x274: the reason, "FrntEnd_missionFailed_level10_<n+1>"; Strike at the
    // Core's 2F 01 00 00 = "The Millennium Falcon was destroyed"), r = 1 a win.
    if (static const char* win = getenv("R2_MISSION_WIN"); win && *win) {
        static double flown = 0;
        static bool done = false;
        flown = craft && !cinematic && rd32(craft + 0x370) == 0 ? flown + real : flown;
        if (!done && flown >= atof(win)) {
            done = true;
            u32 n = 0, r = 0;
            if (const char* c1 = strchr(win, ':')) {
                n = u32(atoi(c1 + 1));
                if (const char* c2 = strchr(c1 + 1, ':')) r = u32(atoi(c2 + 1));
            }
            // the game object 0x7FDE8000: +0x21A ends the mission, +0x271 won, +0x274 the reason
            if (rd8(GA(0x7FDE821Au)) == 0) {
                wr8(GA(0x7FDE8271u), r ? 1 : 0);
                wr32(GA(0x7FDE8274u), n + 1);
                wr8(GA(0x7FDE821Au), 1);
                logf("test", "R2_MISSION_WIN: end-mission action {2F 01 %02X %02X} after %.0f s of flight", r, n, flown);
            }
        }
    }
    // R2_EVENT_TEST=<seconds>:<bit, hex>: once the craft has flown that long, sets a mission script
    // event bit (words at 0x7FDE8294; the scripts' conditions 0x14 and actions 0x54 name bit n of word
    // w as 0x80 | w << 5 | n) - e.g. Battle of Endor's 7, the frigate lost - or, c<n>=<value>, a
    // script counter (s32 at 0x7FDE82A4) - Endor's c10=4: the last bombers shot down, Lando's "Only the
    // fighters are attacking", the Death Star's shot 5 s later
    if (static const char* ev = getenv("R2_EVENT_TEST"); ev && *ev) {
        static double flown = 0;
        static bool done = false;
        flown = craft && !cinematic && rd32(craft + 0x370) == 0 ? flown + real : flown;
        if (const char* sep = strchr(ev, ':'); !done && sep && flown >= atof(ev)) {
            done = true;
            if (int n = 0, v = 0; sscanf(sep + 1, "c%d=%d", &n, &v) == 2 && n >= 0 && n < 32) {
                wr32(GA(0x7FDE82A4u) + u32(n) * 4, u32(v));
                logf("test", "R2_EVENT_TEST: counter %d = %d", n, v);
            } else {
                const u32 bit = u32(strtoul(sep + 1, nullptr, 16)) & 0x7F, word = GA(0x7FDE8294u) + (bit >> 5) * 4;
                wr32(word, rd32(word) | 1u << (bit & 31));
                logf("test", "R2_EVENT_TEST: event bit %02X set", bit);
            }
        }
    }
    craftDiffProbe();
    cutsceneClockFrame();
    retryFrame(craft, cinematic);
    medalFrame(c, craft, cinematic);
    refundFrame();
    patchTerrainLimitsFrame();
    objectivePullFrame(craft);
    resultsTest(c);
    unlocksFrame();
    commentaryUpdate(c);
    mouseMenuUpdate(c);
    nav::frame(c);  // where the player is and where back goes, the debug line (nav.cpp)
    // widescreen: the flight HUD goes to the screen edges (not the menus: their layout is 4:3).
    // Nor the pause screen, drawn while the craft exists: its objectives' check marks and dots
    // sit left of the centered text and were moved out to the left (by the 4:3 margin, 240 px
    // at 1080p). GameState 0x7FDE8668 (setter 0x7FC03CD8): 0 in play, 2 paused (0x7FCD95D4,
    // back to 0 at 0x7FCD96B8), 3 in front-end loops; found diffing dumps flying / paused.
    const bool inPlay = rd32(GA(0x7FDE8668u)) == 0;
    // gyro aiming steers only the craft in flight: menus, the pause screen and cutscenes read the
    // main stick too
    gyro::setFlight(flyingFrames > 0 && inPlay);
    gyroProbe(craft, flyingFrames > 0);
    mouseAimFrame(playerCraft());
    gfx::setHudAnchoring(s.hudEdges && s.aspect != settings::Aspect::R4_3 && playerCraft() && !cinematic && inPlay);
    // menu screens only (no player craft; not the boot screen's intro and logos, whose 2D draws
    // also look like a run of panels, nor letterboxed cinematics): the background's panels
    // repeat into the sides
    gfx::setMenuTiling(s.tileMenus && !playerCraft() && !bootScreen() && !cinematic);
    // Discord Rich Presence (discord.cpp names the mission from the level the game loaded): the
    // front end (the boot screen, GameState 3 in its loops, game mode 5 - byte r13-19121 =
    // 0x800962EF, tested by the attract demo's exit 0x7FD79648), paused (GameState 2 with the
    // craft: checked first, the pause screen may be letterboxed), a letterboxed cinematic (the
    // crawl, briefings, cutscenes; also while the port skips one), flying (the player's craft
    // exists), else none (loading, the results).
    {
        using discord::Phase;
        const u32 gameState = rd32(GA(0x7FDE8668u));
        Phase phase = Phase::None;
        if (bootScreen() || rd8(gaddr::kScreenByte) == 5) phase = Phase::FrontEnd;
        else if (craft && gameState == 2) phase = Phase::Paused;
        else if (cinematic) phase = Phase::Cutscene;
        else if (gameState == 3) phase = Phase::FrontEnd;
        else if (craft) phase = Phase::Flying;
        discord::gameFrame(phase);
        s_playerFlying.store(phase == Phase::Flying, std::memory_order_relaxed);
    }
    // R2_DT_LOG: every 10 s, frames and the game time they advanced against the wall clock
    static const bool dtLog = envFlag("R2_DT_LOG");
    if (!dtLog) return;
    static u64 logTb = 0, frames = 0;
    static double simulated = 0;
    if (!logTb) logTb = tb;
    frames++;
    simulated += c.f[1];
    if (tb - logTb >= 10 * kTbClock) {
        logf("dt", "%llu frames, %.2f s game time in %.2f s", (unsigned long long)frames, simulated,
             double(tb - logTb) / kTbClock);
        logTb = tb;
        frames = 0;
        simulated = 0;
    }
}

// Widescreen at the source. Aurora widens perspective projections on a wider target, but the
// game culls with its own 4:3 view volume: the world camera (0x7FCDA190) passes 4/3 from its
// small-data constant to the camera setup 0x7FC14CEC, which keeps the aspect (camera +0x12C),
// derives the horizontal field of view (+0x130) and builds the projection from them
// (0x7FD43668 -> MTXPerspective). Each camera function has its own copy of the constant; the
// ones below take the display aspect, so the game renders and culls for it. Aurora leaves
// projections that are already wide alone (Aurora patch 0009).
static std::atomic<float> s_displayAspect{4.f / 3.f};
// Aspects written into the constants before (the window was resized, or the setting changed):
// camera objects copied the default when they were created and keep passing the old value.
static std::atomic<float> s_oldAspects[8];
static std::atomic<u32> s_oldAspectCount{0};
constexpr u32 k43 = 0x3FAAAAAB;  // 4/3
static u32 s_aspectWritten = k43;  // the value setGameAspect last put into the constants

// the aspects cameras have of their own: 4:3, and what letterboxed cinematics and the hangar use
// (2.105 = 4/3 * 480/304; some pass 2.1). Never an old display aspect: with one of them in the list,
// every cinematic camera was taken for a stale flight camera and drawn at the display's aspect,
// stretched (issue #111: cinematic bars with Match window, where the one frame after a cinematic
// still had the cinematic's shape).
static bool cameraOwnAspect(double aspect) {
    return std::abs(aspect - 4.0 / 3.0) < 0.001 || std::abs(aspect - 4.0 / 3.0 * 480.0 / 304.0) < 0.007;
}

static bool oldGameAspect(double aspect) {
    const u32 n = std::min<u32>(s_oldAspectCount.load(std::memory_order_relaxed), 8);
    for (u32 i = 0; i < n; i++)
        if (std::abs(aspect - double(s_oldAspects[i].load(std::memory_order_relaxed))) < 0.0005) return true;
    return false;
}

void setGameAspect(double aspect) {
    const float previous = s_displayAspect.exchange(float(aspect), std::memory_order_relaxed);
    if (previous != float(aspect) && !cameraOwnAspect(previous) && !oldGameAspect(previous)) {
        const u32 i = s_oldAspectCount.fetch_add(1, std::memory_order_relaxed);
        s_oldAspects[i % 8].store(previous, std::memory_order_relaxed);
    }
    // (The flight camera culls with the camera-object default. HUD cameras built from it, such
    // as the radar globe's, aim off-center; Aurora keeps that offset in the 4:3 HUD layout.
    // 0x8009935C, the HUD's own MTXPerspective calls, stays 4:3.)
    static const u32 kCameraAspect[] = {
        GA(0x80096C64u),  // 0x7FC150B0: camera object defaults (+0x274)
        GA(0x80099444u),  // 0x7FCD3C38: camera object (+0x58)
        GA(0x800994F4u),  // 0x7FCD771C
        GA(0x80099548u),  // 0x7FCDA190: the world camera
    };
    u32& written = s_aspectWritten;
    const float f = float(aspect);
    u32 bits;
    memcpy(&bits, &f, 4);
    if (bits == written) return;
    for (u32 a : kCameraAspect) {
        const u32 cur = rd32(a);
        if (cur == k43 || cur == written) wr32(a, bits);
        else logf("wide", "camera aspect at %08X is %08X, left alone", a, cur);
    }
    written = bits;
    logf("wide", "game camera aspect %.4f", aspect);
}

// CameraSetup (0x7FC14CEC; view r3, matrix r4, aspect f1, vertical fov f2 in degrees) derives a
// camera's culling volume - a pyramid from the camera to the far plane's corners (+0x138..+0x168,
// side planes after them; horizontal fov +0x130) - from the aspect and fov its camera object
// holds (+0x274/+0x270), and keeps them (+0x12C, +0x134) for the projection 0x7FC153C0 builds
// next. Not every camera takes the patched constants above: the LucasArts intro's has its own
// 1.3333, letterboxed cinematics and the hangar use 2.105 (4/3 * 480/304) and 4/3. Aurora shows
// such a projection opened up to fill the screen (patch 0009, widescreen_scale): with k = display
// aspect / (4/3) and v = 480 / the XFB's lines in a letterboxed frame (1 otherwise), r = k / v
// opens it r times wider if r > 1, 1/r times taller if r < 1.
//
// So the culling volume is computed for that opened view, and outside free flight (intro,
// menus, the hangar, cinematics) kSceneMargin times wider and taller still for objects (the
// frustum planes): objects whose bounds sit just outside the edge while part of them shows (a
// trooper's feet below the screen) no longer drop out. The margin stays small and the
// horizontal fov (+0x130, which e.g. the terrain grid walk 0x7FC269C4 sizes its area by) stays
// the screen's: a 3x margin overflowed the game's per-frame buffers (heap chunk lists freed
// with bad pointers in the logos and the menus). In missions the flight camera (already at the
// display aspect: setGameAspect) and the rest take kTerrainMargin, the horizontal fov included
// (the terrain, below).
// The projection: a full frame opened sideways gets the game's aspect widened r times with the
// game's fov (4:3 -> the display's aspect; a cinematic camera's 2.105 drawn inside a full
// 450-line frame, like the take-off, -> 2.105 r), which Aurora shows as it is (the same
// picture; anything else the game tests against the projection sees the whole screen);
// otherwise (taller, letterboxed) the game's own aspect and fov, which Aurora opens. The
// camera's own copy of the projection (+0xA4) follows: the game places the engine glows with
// it. R2_GAME_CULLING=1 keeps the game's own volumes, R2_CULL_MARGIN=<f> sets the margin (1 =
// exactly the screen).
constexpr double kSceneMargin = 1.2;
constexpr double kTerrainMargin = 1.2;

// CameraHFovAtan (0x7FC8DE3C; only caller CameraSetup, 0x7FC14D30): atan of f1 clamped to
// [-1, 1]. CameraSetup takes the horizontal fov (+0x130) as 2 * this(aspect * tan(fovY / 2)), so
// it never passes 90 degrees, and the far-plane corners and side planes derived from it neither:
// plenty at 4:3 (the cockpit's 55-degree view is 69.5 wide), but the cockpit at 2.13:1 shows 96
// degrees (106 with the margin) and the Death Star's terrain (TerrainDraw 0x7FCBCCC4 lays out
// the tiles inside the hull of the camera and the far corners seen from above) left the sides
// out in a sawtooth, at 32:9 all but a wedge in the middle. While hle_CameraSetup sets up a widened volume in a mission the full atan
// (0x8005348C, the SDK's) is taken, up to 76 degrees (152 wide: 52:9's cockpit shows 143, 149
// with the margin; 70 until the 52:9 limit): the terrain span array (kSpanRowsScale times its
// rows, hle_HeapAlloc) holds a footprint twice the far corners' distance across. The heightmap
// terrain (Hoth) sizes its own table the same way and overflowed it in the cockpit at 21:9:
// hle_TerrainRows.
static bool s_wideVolume = false;
constexpr double kMaxHalfTan = 4.0107809;  // tan(76 degrees)

void hle_CameraHFovAtan(Ctx& c) {
    static const bool keepCap = envFlag("R2_HFOV_CAP");  // tests: the game's 90-degree cap
    if (s_wideVolume && !keepCap && std::abs(c.f[1]) > 1.0) {
        c.f[1] = std::clamp(c.f[1], -kMaxHalfTan, kMaxHalfTan);
        dispatch(c, GA(0x8005348Cu));
        return;
    }
    ORIG(CameraHFovAtan)(c);
}

// MTXPerspective (SDK 0x8002FEA4; fovY f1, aspect f2, near f3, far f4). The HUD's cameras (the
// radar globe: 0x7FCD22C4, 0x7FCD4F60, 0x7FCD50F4) build their projections here, not through
// CameraSetup, from the aspect their objects copied when the mission started: after a window
// resize they kept the old window's (2.37 at 1280x1024: the globe drew squeezed). An aspect
// setGameAspect wrote before is a widened 4:3 one, like in hle_CameraSetup: today's instead.
void hle_MTXPerspective(Ctx& c) {
    const double aspect = c.f[2];
    const double display = s_displayAspect.load(std::memory_order_relaxed);
    if (std::abs(aspect - display) >= 0.0005 && oldGameAspect(aspect)) c.f[2] = c.ps1[2] = rsingle(display);
    ORIG(MTXPerspective)(c);
}

// Mouse aim (mouse_flight.cpp): the views CameraSetup set up since the last frame; at the next
// frame the flight camera among them (a perspective one whose eye is within 600 units of the
// player's craft, the farthest far plane - as the debug overlay's labels pick it) goes to
// mouse::setView with the craft's position and nose. Its matrices after the setup: +0x74 the 3x4
// world -> camera, +0xA4 the 4x4 projection, +0x128 far, +0x12C aspect.
static std::vector<u32> s_mouseViews;
static void mouseAimFrame(u32 craft) {
    mouse::View best;
    float bestFar = -1.f;
    if (craft) {  // (every mouse mode: the wingman lock icon draws with it too)
        auto f = [](u32 a) { return float(s2d(rd32(a))); };
        float pos[3], fwd[3], right[3];
        for (int i = 0; i < 3; i++) {
            pos[i] = f(craft + 0x84 + 0x24 + u32(i) * 4);
            fwd[i] = f(craft + 0x84 + 0x18 + u32(i) * 4);
            right[i] = f(craft + 0x84 + u32(i) * 4);
        }
        for (size_t k = 0; k < s_mouseViews.size(); k++) {
            const u32 view = s_mouseViews[k];
            bool dup = false;
            for (size_t j = 0; j < k; j++) dup |= s_mouseViews[j] == view;
            if (dup) continue;
            float m[12], p[16];
            for (int i = 0; i < 12; i++) m[i] = f(view + 0x74 + u32(i) * 4);
            for (int i = 0; i < 16; i++) p[i] = f(view + 0xA4 + u32(i) * 4);
            if (!(std::fabs(p[14] + 1.f) < 0.01f && p[0] > 0.f && p[5] > 0.f)) continue;  // perspective (w = -z)
            const float eye[3] = {-(m[0] * m[3] + m[4] * m[7] + m[8] * m[11]), -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]),
                                  -(m[2] * m[3] + m[6] * m[7] + m[10] * m[11])};
            const float d = std::sqrt((eye[0] - pos[0]) * (eye[0] - pos[0]) + (eye[1] - pos[1]) * (eye[1] - pos[1]) +
                                      (eye[2] - pos[2]) * (eye[2] - pos[2]));
            const float farPlane = f(view + 0x128);
            if (!(d < 600.f) || farPlane <= bestFar) continue;
            bestFar = farPlane;
            best.valid = true;
            for (int i = 0; i < 3; i++) {
                best.eye[i] = eye[i];
                best.right[i] = m[i];
                best.up[i] = m[4 + i];
                best.back[i] = m[8 + i];
                best.craftPos[i] = pos[i];
                best.craftFwd[i] = fwd[i];
                best.craftRight[i] = right[i];
            }
            memcpy(best.proj, p, sizeof p);
            best.aspect = f(view + 0x12C);
        }
    }
    s_mouseViews.clear();
    static bool had = false;
    if (best.valid || had) mouse::setView(best);  // (a frame without the flight camera: none)
    had = best.valid;
}

void hle_CameraSetup(Ctx& c) {
    if (s_mouseViews.size() < 64) s_mouseViews.push_back(c.r[3]);  // (mouse aim and the wingman lock icon)
    double aspect = c.f[1];
    const double fov = c.f[2];
    const double display = s_displayAspect.load(std::memory_order_relaxed);
    // A camera object made before the window was resized (or the aspect setting changed) still
    // holds the aspect it copied then: it is a widened 4:3 camera like the rest, so it takes
    // today's. (It kept the old one: the flight camera's culling was opened from it and the
    // radar globe drew squeezed.)
    if (std::abs(aspect - display) >= 0.0005 && oldGameAspect(aspect)) {
        aspect = display;
        c.f[1] = c.ps1[1] = rsingle(display);
    }
    // R2_CAM_LOG=1: each camera setup (view, caller, aspect, fov) when it changes
    static const bool camLog = envFlag("R2_CAM_LOG");
    if (camLog) {
        struct Seen {
            u32 view, lr;
            float aspect, fov;
        };
        static std::vector<Seen> seen;
        const Seen s{c.r[3], c.lr, float(aspect), float(fov)};
        Seen* e = nullptr;
        for (Seen& x : seen)
            if (x.view == s.view && x.lr == s.lr) e = &x;
        if (!e || e->aspect != s.aspect || e->fov != s.fov) {
            if (e) *e = s;
            else if (seen.size() < 256) seen.push_back(s);
            logf("cam", "setup view %08X from %08X: aspect %.4f fov %.2f (display %.4f, xfb %u lines)", s.view, s.lr,
                 aspect, fov, display, viXfbLines());
        }
    }
    if (ext::watchingCameras()) ext::cameraSetup(c.r[3], c.r[4], aspect, fov, c.lr);  // (tools: labels over objects, logs)
    static const bool gameCulling = envFlag("R2_GAME_CULLING");
    if (gameCulling || display < 4.0 / 3.0 + 0.01 || !(aspect > 0.5 && aspect < 8.0) || !(fov > 1.0 && fov < 170.0)) {
        ORIG(CameraSetup)(c);
        return;
    }
    const u32 view = c.r[3];
    const u32 matrix = c.r[4];
    const u32 craft = playerCraft();
    // In a custom level every camera culls like the flight camera: edit mode and scripted shots have no player
    // craft, and the Death Star surface (patch terrain) on a wide screen lost its sides in a sawtooth at the
    // 90-degree cap (Death Star culling thread, 2026-12-10)
    const bool flight = craft || level::viewDistance() > 0;
    // already at the display's aspect (setGameAspect: the flight and HUD cameras): not opened
    const bool widened = std::abs(aspect - display) < 0.002;
    const u32 lines = viXfbLines();
    const double k = widened ? 1.0 : display * 0.75;
    const double v = !widened && lines && lines < 408 ? 480.0 / lines : 1.0, r = k / v;
    static const double sceneMargin = [] {
        const char* e = getenv("R2_CULL_MARGIN");
        return e ? std::clamp(atof(e), 1.0, 20.0) : kSceneMargin;
    }();
    static const double terrainMargin = [] {
        const char* e = getenv("R2_TERRAIN_MARGIN");
        return e ? std::clamp(atof(e), 1.0, 3.0) : kTerrainMargin;
    }();
    // In a letterboxed frame every camera culls for at least the letterboxed picture: the hangar
    // (ship select) renders at 2.105 but sets the camera up once more per frame at 4:3, and that
    // volume decides what is there (the bay's sides popped in as the camera panned).
    const double base = v > 1.0 ? std::max(aspect, 4.0 / 3.0 * v) : aspect;
    const double margin = flight ? terrainMargin : sceneMargin;
    // in missions the horizontal fov may pass 90 degrees (hle_CameraHFovAtan)
    struct WideVolume {
        explicit WideVolume(bool on) { s_wideVolume = on; }
        ~WideVolume() { s_wideVolume = false; }
    } wideVolume(flight);
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    auto setup = [&](double m) {  // the volume opened for the screen, m times more
        const double wider = std::max(1.0, r) * m, taller = std::max(1.0, 1.0 / r) * m;
        c.r[3] = view;  // (the call keeps the non-volatile registers; arguments again)
        c.r[4] = matrix;
        c.f[1] = c.ps1[1] = rsingle(base * wider / taller);
        c.f[2] = c.ps1[2] = rsingle(std::min(2.0 * std::atan(std::tan(fov * 0.5 * kRad) * taller) / kRad, 170.0));
        ORIG(CameraSetup)(c);
    };
    if (widened && margin == 1.0) {
        ORIG(CameraSetup)(c);
        return;
    }
    // Outside missions the horizontal fov stays the screen's (see above); in missions it takes
    // the margin too: the terrain (the Death Star's surface) is laid out from the volume, whole
    // tiles inside it, and the tiles at the sides dropped out in a sawtooth just inside the edges
    // (and past 90 degrees everywhere outside that: hle_CameraHFovAtan).
    u32 hfov = 0;
    if (margin != 1.0 && !flight) {
        setup(1.0);
        hfov = rd32(view + 0x130);
    }
    setup(margin);
    if (hfov) wr32(view + 0x130, hfov);
    // The projection. A full frame opened sideways: the game's view widened r times (4:3 ->
    // the display's aspect; a cinematic camera's 2.105 inside a full frame -> 2.105 r), which
    // Aurora is told to show as it is. Otherwise (letterboxed, or a display taller than the
    // camera) the game's own, which Aurora opens.
    const bool sideways = v == 1.0 && r >= 1.0;
    const double projAspect = sideways ? aspect * r : aspect;
    if (sideways) gfx::noteWidenedAspect(float(projAspect));
    wr32(view + 0x12C, d2s(projAspect));
    wr32(view + 0x134, d2s(fov));
    // The camera keeps its own copy of the projection (+0xA4, and +0xE4 derived from it; built
    // by 0x7FC14B8C from the aspect, fov and near/far): the game projects points with it, e.g.
    // to place the engine glows. Built for the culling volume above, it put them closer to the
    // center than the ships' engines; rebuilt here for the projection that is shown.
    c.r[3] = view;
    c.r[4] = view + 0xA4;
    c.r[5] = view + 0xE4;
    dispatch(c, GA(0x7FC14B8Cu));
}

// The terrain's span array. TerrainSetup (0x7FD89210) allocates it at a mission's start with
// one 4-byte (left, right) pair per grid row, as many rows as the view distance spans for the
// game's own 4:3 view; every frame TerrainSpans (0x7FCBAA0C) rasterizes the view footprint onto
// the terrain grid and writes one pair per row it covers, with no bound. Widened views (the
// display's aspect, the terrain margin above) cover more rows: the pairs ran past the array
// into the next heap block's header (the tile records, 0x80095FA4), and the game crashed in
// HeapFree when the mission ended (or later). That one allocation (this return address) gets
// kSpanRowsScale times the room: 4 held 185 rows in the 32:9 cockpit (284 rows in mission 1);
// 52:9's cockpit volume (76 degrees a side, hle_CameraHFovAtan) reaches ~1.7 times as far out.
// The heightmap terrain's visible-tile list (HeightTerrainLists 0x7FD8AA18, this return address)
// gets kTileListScale times its 0xC000 bytes too: hle_HeightTerrainTiles.
constexpr u32 kSpanRowsScale = 8;
constexpr u32 kTileListRet = 0x7FD8AA58u, kTileListBytes = 0xC000, kTileListScale = 5;  // (USA address)
static u32 s_tileListRecords = kTileListBytes / 12;
static u32 s_heightRowsExtra = 0;  // rows hle_TerrainRows added for HeightTerrainSetup's block

// The enlarged tables live outside the game's heap. Taken from it (MEM1, 22 MiB, mission data
// filling most of it), the extra room moved every block allocated after them, and the heap ran
// short where it never does on hardware: the user's Revenge on Yavin (bonus row) stopped ~5
// minutes in with "*** OUT OF MEMORY (size 530352, free 1019424)! ***" from the loader thread
// (0x7FD5B1BC, a level resource read in 256 KiB pieces), which then read the disc into the null
// pointer it got (fault at 0x0002F880). Their state, 22 s into that mission: 962 KB free in 23
// pieces, the largest 485 KB, and the 4x visible-tile list alone took 147 KB more than the game
// planned. So each table takes its original size from the game's heap, as on hardware (the heap's
// layout and history stay the game's own), and the game gets an enlarged block of the port's
// (kPortArena, past the end of MEM1, saved in states) whose header copies the original's;
// HeapFree of it frees the original. One slot per table: a mission sets each up once.
struct PortTable {
    const char* name;
    u32 lrUsa;             // HeapAlloc's return address in the table's setup (USA; regionAddr)
    u32 offset, room;      // the slot in the port arena (data at kPortArena + offset)
    u32 block = 0, size = 0;  // the game's own (original-size) block, the enlarged size
};
static PortTable s_portTables[] = {
    {"terrain span array", 0x7FD893E8u, 0x00100, 0x03F00},   // TerrainSetup (the Death Star; 2272 bytes at 8x)
    {"heightmap terrain rows", 0x7FD8A3C8u, 0x04100, 0x3BF00},  // HeightTerrainSetup (~95 KB in Yavin, 183 KB in Hoth)
    {"heightmap visible-tile list", kTileListRet, 0x40100, kTileListBytes * kTileListScale},  // HeightTerrainLists
};
static_assert(0x40100 + kTileListBytes * kTileListScale <= kPortScratch - kPortArena);  // (the scratch comes after)

// The patch terrain's per-frame cell buffers (TerrainSetup 0x7FD89210: the 12-byte cell list at 0x7FD893F4 and
// the three 12-byte vertex arrays at 0x7FD8940C, both sized by the cell budget): in custom levels the budget is
// raised (hle_PatchTerrainParamsLoad), so they come from the heap extension and the game's own heap keeps its room.
constexpr gaddr::GameAddr kRetPatchCellList{0x7FD893F8u}, kRetPatchCellArrays{0x7FD89410u};
static bool s_patchCellsRaised = false;
// The model queue's two arrays (ModelQueueInit 0x7FC14850: draw records allocated at 0x7FC14890, matrices at
// 0x7FC148A0; read in its generated code), raised (hle_ModelQueueInit): from the heap extension as well. (Until the
// 1.5.5 merge the matrices' return address was taken as 0x7FC148AC, a call that does not exist: that block stayed
// in MEM1's heap.)
constexpr gaddr::GameAddr kRetModelQueueDraws{0x7FC14894u}, kRetModelQueueMatrices{0x7FC148A4u};
static bool s_modelQueueRaised = false;

// HeapAlloc's caller (its LR), for hle_HeapAllocFrom's log: that hook cannot read it from HeapAlloc's stack frame,
// since r1 in the Ctx may be stale there (BUGS-AND-FIXES 2.56)
static thread_local u32 s_heapCaller = 0;

void hle_HeapAlloc(Ctx& c) {
    const u32 lr = c.lr;
    s_heapCaller = lr;
    if (((lr == kRetPatchCellList || lr == kRetPatchCellArrays) && s_patchCellsRaised) ||
        ((lr == kRetModelQueueDraws || lr == kRetModelQueueMatrices) && s_modelQueueRaised)) [[unlikely]] {
        heapExtFirst(true);
        gfn::HeapAlloc_orig(c);
        heapExtFirst(false);
        logf("wide", "%s from the heap extension at %08X",
             lr == kRetPatchCellList        ? "patch terrain: cell list"
             : lr == kRetPatchCellArrays    ? "patch terrain: vertex arrays"
             : lr == kRetModelQueueDraws    ? "model queue: draw records"
                                            : "model queue: matrices",
             c.r[3]);
        return;
    }
    u32 original = 0, enlarged = 0;
    if (lr == GA(0x7FD893E8u)) [[unlikely]] {
        original = c.r[3], enlarged = c.r[3] * kSpanRowsScale;
        logf("wide", "terrain span array: room for %u rows instead of %u", enlarged / 4, original / 4);
    } else if (lr == GA(kTileListRet) && c.r[3] == kTileListBytes) [[unlikely]] {
        // custom levels see up to level::kViewMax (hle_FarPlane): as many records as the u16 indices reach (from 1)
        original = c.r[3], enlarged = level::viewDistance() > 0 ? 0xFFFF * 12 : c.r[3] * kTileListScale;
        s_tileListRecords = enlarged / 12;
        logf("wide", "heightmap terrain: room for %u visible tiles instead of %u", s_tileListRecords, original / 12);
    } else if (lr == GA(0x7FD8A3C8u) && s_heightRowsExtra && c.r[3] > s_heightRowsExtra * 6) [[unlikely]] {
        // rows * 6 + n * 86 bytes: the table (4 bytes a row), a 2-byte array by rows, records
        enlarged = c.r[3], original = c.r[3] - s_heightRowsExtra * 6;
        s_heightRowsExtra = 0;
    }
    PortTable* t = nullptr;
    for (auto& e : s_portTables)
        if (enlarged && regionAddr(e.lrUsa) == lr) t = &e;
    if (!t || enlarged > t->room) [[likely]] {
        // (too big for the port: the heap extension first, so the game's own heap keeps its room)
        if (t) logf("wide", "%s: %u bytes do not fit the port's %u: taken from the heap extension", t->name, enlarged, t->room);
        if (enlarged) c.r[3] = enlarged, heapExtFirst(true);
        gfn::HeapAlloc_orig(c);
        if (enlarged) heapExtFirst(false);
        return;
    }
    const u32 flags = c.r[4];
    c.r[3] = original;
    ORIG(HeapAlloc)(c);  // the game's own block, as on hardware
    const u32 block = c.r[3];
    if (!block) return;  // out of memory: the game's own handling
    if (t->block) logf("wide", "%s: the previous one (game block %08X) was never freed", t->name, t->block);
    const u32 p = kPortArena + t->offset;
    for (u32 o = 0; o < 0x20; o += 4) wr32(p - 0x20 + o, rd32(block - 0x20 + o));  // its header
    if (flags & 0x100) memset(g_base + p, 0, enlarged);  // HeapAlloc's clear flag
    t->block = block, t->size = enlarged;
    c.r[3] = p;
    logf("wide", "%s: %u bytes at %08X (the game's %u-byte block at %08X stays as on hardware)", t->name, enlarged, p,
         original, block);
}

// The game's heap extension. Vengeance on Kothlis (the user's session, 16:10, ~5 minutes into
// the mission) stopped with "*** OUT OF MEMORY (size 4096, free 3136)! ***" twice, then a
// store through the null pointer it got (fatal at address 0, guest lr 0x7FC0ED1C): the MEM1
// heap had 772 KB free in 9 pieces in the user's save state two minutes before, 3 KB then.
// HeapAllocFrom (0x80006CD0: the game's heap record r3 - MEM1 0x80068088, VM 0x800680A4 -,
// size r4 rounded to 32, report r5), HeapAlloc's only way into OSAllocFromHeap (0x80028AC4),
// prints that line when the allocation fails with report set (OSCheckHeap's free count), calls
// 0x800074F8(0, 3) and returns 0, which HeapAlloc's callers do not check. Callers that can live
// with a failure pass flag 0x40000 (report 0): they still get 0, as on hardware. The others now
// get a block of the extension: 232 MiB right after MEM1 (kMem1Ext, runtime.h; 8 MiB until
// 2026-12-03), but only once the game's own heap has no piece that fits - until then
// its layout and history are the game's own, as on hardware. Each block has the SDK's 32-byte
// cell header (prev and next 0, the cell's size), behind which HeapAlloc writes its fields as
// for any block (size, flags, heap record: the MEM1 one); HeapFree gives them back here
// instead of to OSFreeToHeap (they are in none of the SDK's lists). First fit by address, like
// OSAlloc. Logged as "heap" lines with HeapAlloc's caller; kept in save states (version 4; the
// blocks' bytes from version 6, memory.cpp). heapExtFirst: donor packs (level_assets.cpp) take
// the extension first, so mod assets leave the level's own 24 MiB alone.
constexpr u32 kHeapExtBase = 0x80000000u + kMem1Size, kHeapExtEnd = 0x80000000u + kMem1Mapped;
#define kMem1HeapRecord GA(0x80068088u)  // (GA: the release's address, once the game runs)
static std::map<u32, u32> s_extFree, s_extUsed;  // cell address -> cell size (header included)
static u32 s_extInUse = 0, s_extPeak = 0;
static thread_local bool s_extFirst = false;
struct ExtCell {
    u32 cell, size;
};  // (save states)

void heapExtFirst(bool on) { s_extFirst = on; }

void heapExtCells(std::vector<std::pair<u32, u32>>& out) {
    out.assign(s_extUsed.begin(), s_extUsed.end());
}

static u32 heapExtAlloc(u32 size) {
    // first use: all of it but the reserved room at its end (runtime.h kExtReservedSize: bolt banks, bolt textures,
    // mission select pictures)
    if (s_extFree.empty() && s_extUsed.empty()) s_extFree[kHeapExtBase] = kMem1Ext - kExtReservedSize;
    if (size > kMem1Ext - kExtReservedSize) return 0;
    const u32 need = (size + 0x20 + 0x1F) & ~0x1Fu;
    for (auto it = s_extFree.begin(); it != s_extFree.end(); ++it) {
        if (it->second < need) continue;
        const u32 cell = it->first, left = it->second - need;
        u32 take = need;
        s_extFree.erase(it);
        if (left >= 0x40) s_extFree[cell + need] = left;  // (OSAlloc's smallest cell)
        else take += left;
        s_extUsed[cell] = take;
        wr32(cell, 0), wr32(cell + 4, 0), wr32(cell + 8, take);
        s_extInUse += take;
        // past the uncached mirror (runtime.h kMem1Uncached): fine for everything the game
        // reads cached; an uncached use of such a block would reach the hardware registers
        static bool pastUncached = false;
        if (!pastUncached && cell + take > 0x80000000u + kMem1Uncached) {
            pastUncached = true;
            logf("heap", "heap extension past %u MiB: block %08X has no uncached mirror (%u KiB in use)",
                 kMem1Uncached >> 20, cell + 0x20, s_extInUse >> 10);
        }
        return cell + 0x20;
    }
    return 0;
}

static void heapExtFree(u32 p) {
    const auto used = s_extUsed.find(p - 0x20);
    if (used == s_extUsed.end()) {
        logf("heap", "HeapFree of %08X in the heap extension: not a block of it (ignored)", p);
        return;
    }
    u32 cell = used->first, size = used->second;
    s_extUsed.erase(used);
    s_extInUse -= size;
    if (size >= 0x40000)  // (level data, at a mission's end)
        logf("heap", "heap extension: %u KiB at %08X freed (%u KiB in use)", size >> 10, p, s_extInUse >> 10);
    auto next = s_extFree.lower_bound(cell);
    if (next != s_extFree.end() && cell + size == next->first) {
        size += next->second;
        next = s_extFree.erase(next);
    }
    if (next != s_extFree.begin()) {
        if (auto prev = std::prev(next); prev->first + prev->second == cell) {
            prev->second += size;
            cell = 0;
        }
    }
    if (cell) s_extFree[cell] = size;
    if (!s_extInUse) logf("heap", "heap extension empty again (the game's heap has room)");
}

void hle_HeapAllocFrom(Ctx& c) {
    const u32 heap = c.r[3], size = c.r[4], report = c.r[5];
    if (heap != kMem1HeapRecord || !report) {
        gfn::HeapAllocFrom_orig(c);
        if (heap == kMem1HeapRecord && c.r[3] && ext::heapAlloc) ext::heapAlloc(c, c.r[3], size);  // (a tool's heap check)
        return;
    }
    // R2_HEAP_EXT_TEST=<n> (tests): every n-th of these goes to the extension with the heap not
    // full - blocks there read from the disc, drawn from, run (code modules) and freed
    static const u32 testEvery = [] {
        const char* e = getenv("R2_HEAP_EXT_TEST");
        return e ? u32(strtoul(e, nullptr, 10)) : 0u;
    }();
    static u32 testCount = 0;
    const bool toExtension = testEvery && ++testCount % testEvery == 0;
    if (!s_extFirst && !toExtension) {
        c.r[5] = 0;  // no report yet: the extension may take it
        gfn::HeapAllocFrom_orig(c);
        if (c.r[3]) {
            if (ext::heapAlloc) ext::heapAlloc(c, c.r[3], size);
            return;
        }
    }
    const u32 caller = s_heapCaller;  // (HeapAlloc's caller: hle_HeapAlloc)
    const u32 before = s_extInUse;
    if (const u32 p = heapExtAlloc(size)) {
        // the first block since it was empty, then every new 256 KiB of peak use
        if (!before || s_extInUse >= s_extPeak + 0x40000) {
            logf("heap", "%s: %u bytes at %08X from the heap extension for %08X (%u KiB of %u in use)",
                 s_extFirst ? "mod asset" : "MEM1 heap full", size, p, caller, s_extInUse >> 10, kMem1Ext >> 10);
            s_extPeak = std::max(s_extPeak, s_extInUse);
        }
        c.r[3] = p;
        return;
    }
    if (s_extFirst) {  // (a mod asset: MEM1 may still have room)
        c.r[3] = heap, c.r[4] = size, c.r[5] = 0;
        gfn::HeapAllocFrom_orig(c);
        if (c.r[3]) return;
    }
    logf("heap", "MEM1 heap full and the heap extension too (%u bytes for %08X, %u KiB in use)", size, caller,
         s_extInUse >> 10);
    c.r[3] = heap, c.r[4] = size, c.r[5] = report;
    ORIG(HeapAllocFrom)(c);  // the game's own report, and 0
}

// HeapFree (0x80007270, ptr r3): a port table's block frees the game's own; a block of the heap
// extension goes back to it.
void hle_HeapFree(Ctx& c) {
    const u32 p = c.r[3];
    if (ext::heapFree) ext::heapFree(c, p);  // (a tool's heap check)
    worldspawn::blockFreed(p);  // (our pin / hold / path / flight group lists let go of an object dying here)
    if (p >= kHeapExtBase && p < kHeapExtEnd) [[unlikely]] {
        heapExtFree(p);
        return;
    }
    if (p >= kPortArena && p < kPortArena + kPortArenaSize) [[unlikely]] {
        PortTable* t = nullptr;
        for (auto& e : s_portTables)
            if (p == kPortArena + e.offset) t = &e;
        if (!t || !t->block) {
            logf("wide", "HeapFree of %08X in the port arena: not a block of it (ignored)", p);
            return;
        }
        logf("wide", "%s freed (the game's block %08X)", t->name, t->block);
        c.r[3] = t->block;
        t->block = 0, t->size = 0;
    }
    ORIG(HeapFree)(c);
}

// FlockUpdate? (0x7FCF5418, flock r3; hle, hooks.txt): an original bug in its slot loop. The flock
// keeps 20-byte member slots at +0x18C (count u16 +0x12A, offset xyz first; slot 0 the leader's,
// the loops start at 1) and the leader at +0x130. When a member leaves (r23 set, or +0x12C == 1)
// the code jumps straight to block 0x7FCF58C8, which reads slot r31 for the leaving member's
// position - but r31 is only set by the two slot loops it skipped, so it still holds the caller's
// value (0x800ABFB4 in Battle of Hoth): a read 13.4 MiB past the slots (0x822D2D30 in the user's
// log, 2026-12-02). On hardware that is past MEM1 or random heap data; with the 232 MiB heap
// extension it would be a ship model's bytes. Entering with r31 = 0 makes that read slot 0, the
// leader's own; the caller's r31 comes back after (the function restores the 0 it saved).
void hle_FlockUpdate(Ctx& c) {
    const u32 callerR31 = c.r[31];
    c.r[31] = 0;
    gfn::FlockUpdate_orig(c);
    c.r[31] = callerR31;
}

// Ship self-shadows (an original game bug: striped "shadow acne" and saw-tooth shadow edges on the
// craft, worst on flat panels like the A-wing's fins). ShadowRender? (7FD3C8F8) draws each shadowed
// model from the sun with an ortho camera and copies the depth as Z8 (8 bits) into the model's
// shadow texture; ShadowTevApply? (7FD3CBEC) then compares it, per pixel, with the pixel's own
// depth read from an 8-bit ramp texture (ShadowRampInit? 7FD3C644: 256 x 4 I8, value = x, linear
// filter) through texture matrix 0x4F, which ShadowMatrices (this hook) writes at shadow +0x90:
// s = (-z - (1000 - r)) / 2r, the same 0..1 the ortho depth covers. Lit only when map > own depth
// (GX_TEV_COMP_R8_GT), with no bias: a lit surface's own depth is truncated in the map but filtered
// in the ramp, so half of every 8-bit depth step fails the test and draws as a dark stripe. Moving
// the ramp lookup toward the sun by a few steps (s offset, row 0 column 3 = +0x9C) keeps lit panels
// lit; a real occluder is still many steps nearer. The matrix is only rebuilt while +0xF0 is set,
// so only then is the bias added (never twice). engine_scripts\shadows.json "ship_bias".
RT_TUNE(kShipShadowBias, "shadows", "ship_bias", 2.5f, 0.f, 16.f, 1.f / 256.f,
        "8-bit depth steps the ship self-shadow test is moved toward the sun (0 = the original striped look)");

// A world.scale'd ship (the editor's S, the Ship Editor's big ships at 24%: 2026-12-11, black patches and saw
// teeth on the blockade runner): ShadowRender rebuilds the model's turn from its matrix (its r4, the request, whose
// first rows are the matrix with the axes as columns, scaled) with unit axes, so the shadow map held the ship at FULL
// size, in a box of its full radius, while the ship itself is drawn scaled: its pixels looked up the wrong spots of a
// too-big ship. Before the matrices are built here, the caster's matrix (ShadowRender's stack +0xC4 = light view x
// model) gets the scale back in its axes and the box radius (+0x2C) shrinks with it.
// Both come from arguments, never from the caller's registers: in a hooked function only the arguments are current
// in the Ctx (1.5.4's recompiler keeps the rest in locals). The request is ShadowRender's r4 (hle_ShadowRender); the
// caster is 0x30 past ShadowMatrices' r4 (ShadowRender passes its stack +0x94 there).
static u32 s_shadowRequest = 0;  // the request ShadowRender is drawing now (0 none)
void hle_ShadowRender(Ctx& c) {
    const u32 was = s_shadowRequest;
    s_shadowRequest = c.r[4];
    gfn::ShadowRender_orig(c);
    s_shadowRequest = was;
}
static void shadowScaleFix(Ctx& c, u32 shadow) {
    const u32 m = s_shadowRequest;
    if (!guestPtr(m) || !guestPtr(c.r[4])) return;
    float s2 = 0.f;
    for (u32 r = 0; r < 3; r++) s2 += bflt(rd32(m + 0x10 * r)) * bflt(rd32(m + 0x10 * r));
    const float s = std::sqrt(s2);
    if (!(s > 0.01f && s < 10.f) || std::abs(s - 1.f) < 0.01f) return;
    const u32 caster = c.r[4] + 0x30;  // (3 x 4 rows; the axes are its first three columns)
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) {
            const u32 at = caster + 0x10 * r + 4 * k;
            wr32(at, fbits(bflt(rd32(at)) * s));
        }
    wr32(shadow + 0x2C, fbits(bflt(rd32(shadow + 0x2C)) * s));
}

void hle_ShadowMatrices(Ctx& c) {
    const u32 shadow = c.r[3];
    shadowScaleFix(c, shadow);
    gfn::ShadowMatrices_orig(c);
    if (kShipShadowBias > 0.f && settings::get().fixShadowStripes && rd8(shadow + 0xF0)) {
        const u32 at = shadow + 0x90 + 0xC;  // texture matrix 0x4F, row 0 (s) translation
        wr32(at, fbits(bflt(rd32(at)) - kShipShadowBias));
    }
}

// The heightmap terrain (Hoth and the other ground missions; state 0x7FDF5E60) has the same
// kind of span table, sized by TerrainRows (0x7FC92B7C: the footprint of a view 41 degrees to
// each side, at the mission's view distance) - but HeightTerrainSetup (0x7FD8A240) allocates it
// in one block with arrays laid out after it by that row count (+0x248 = table + rows * 4, then
// 86-byte records), so its row count itself gets kHeightRowsScale times the rows. The widened cockpit view
// (21:9: 112 degrees with the margin, past the game's 90-degree cap: hle_CameraHFovAtan) spans
// more rows than the game's count: HeightTerrainSpans (0x7FCBD92C, no bound) wrote past the
// table into those arrays, and the walk over the heightmap (0x7FCBE5F0) then met an inverted
// span (left > right): a row ends only when the column equals its end, so it slid down from
// MEM1 through the whole VM, every page it touched taking one of the pager's 1536 ARAM slots:
// "FATAL VM ERROR: Out of ARAM memory" seconds into a fight (or a call through a pointer the
// overflow had overwritten: 0x4D657461, "Meta"). The Death Star's TerrainSetup (0x7FD893BC)
// keeps its count (its table is a block of its own: hle_HeapAlloc). 4x held 200 of Hoth's 484
// rows in the 21:9 cockpit (53 degrees a side with the margin); 52:9's 76 degrees reach ~2.5
// times as far out at the sides.
constexpr u32 kHeightRowsScale = 8;
void hle_TerrainRows(Ctx& c) {
    const u32 lr = c.lr;
    ORIG(TerrainRows)(c);
    if (lr == GA(0x7FD8A308u)) {
        logf("wide", "heightmap terrain: room for %u rows instead of %u", c.r[3] * kHeightRowsScale, c.r[3]);
        s_heightRowsExtra = c.r[3] * (kHeightRowsScale - 1);  // its block comes from the port (hle_HeapAlloc)
        c.r[3] *= kHeightRowsScale;
    }
}

// FarPlane (0x7FC08418, -> f1): the view distance, the far clip: 40000 in mission 8 part 0, 20000 in mission 10
// parts 1 / 3, else the render table's (0x7FDBB57C + 128 x level + 4; Tatooine l00 8800, Endurance l15 4000).
// Custom levels have their own (custom_level.cpp viewDistance: level.json "view_distance", level.set_view_distance,
// default 30000). The camera (CameraSetup 0x7FC14CEC, view +0x128) asks every frame, so a change shows at once; the
// terrain's span tables (TerrainRows, from both terrain setups) and the level records' despawn radius
// (LevelRecordsInit? 0x7FC1EF50: [0x7FDED060] = far^2 + 500^2) are sized from it once, at the load: those calls get
// level::kViewMax, so the distance can go up to it later without running past the tables.
void hle_FarPlane(Ctx& c) {
    const u32 lr = c.lr;
    gfn::FarPlane_orig(c);
    const double want = level::viewDistance();
    if (want <= 0) return;
    constexpr gaddr::GameAddr kRetTerrainRows{0x7FC92B9Cu}, kRetRecords1{0x7FC1F258u}, kRetRecords2{0x7FC1F260u};
    const bool sizing = lr == kRetTerrainRows || lr == kRetRecords1 || lr == kRetRecords2;
    const double d = sizing ? std::max(want, level::kViewMax) : want;
    if (sizing) logf("wide", "custom level: view distance %.0f for the tables (FarPlane from %08X)", d, lr);
    c.f[1] = c.ps1[1] = rsingle(d);
}

// FrameScratchSize (0x7FC08164, r3 -> bytes): the size of each buffer of the per-frame ring ModelDrawMeshes takes every
// model's matrix palette from (FrameScratchAlloc 0x7FD27618), the u16 KB at 0x7FDB8D5C + 2 x (level x 4 + part); read once
// at the level's start (FrameScratchCreate 0x7FD27504, 2 or 3 buffers). A full buffer returns 0 and the model is skipped,
// and so is every model after it that frame: on busy custom maps (Endor 2.0, Star Destroyers in view, the camera zoomed
// out) the sky, drawn late, went black and its cloud layer (its last draw) vanished first (Endor's ~144 KB, GPU dumps
// 2026-12-19). Custom levels get kFrameScratchScale x the host's size (what doesn't fit the game's heap comes from the
// heap extension), and so do the hangars (levels 18-21) online, for the partner's pilot, drawn after the game's own.
constexpr u32 kFrameScratchScale = 4;
void hle_FrameScratchSize(Ctx& c) {
    ORIG(FrameScratchSize)(c);
    const u32 scene = rd32(GA(0x7FDE822Cu));
    const bool coopHangar = coop::session() && scene >= 18 && scene <= 21;
    if (level::viewDistance() <= 0 && !coopHangar) return;  // (original levels: the game's own size)
    const u32 size = c.r[3];
    c.r[3] = size * kFrameScratchScale;
    logf("wide", "%s: model matrix buffer %u KiB instead of %u KiB", coopHangar ? "co-op hangar" : "custom level", c.r[3] >> 10, size >> 10);
}

// PatchTerrainParamsLoad (0x7FC084CC; state r3 = 0x7FDF5A90; only caller TerrainSetup 0x7FD89260): copies the
// render table's +0x50..+0x6B (0x7FDBB57C + 128 x level) into the patch terrain's state (the Death Star surface and
// the other bmap/tmap levels: l01, l07, l10, l15, l16; l08/l13/l14 a small one). State +4 (s16) is the CELL BUDGET:
// PatchTerrainEmitVertex? (0x7FCBB73C) adds one flat quad per visible cell and silently drops every cell past it
// (count [r13-0x4E00] >= [state +4], 0x7FCBB884). l01/l07/l10/l15/l16 have 1792, made for their 4000 view distance.
// A custom level on such a host sees up to level::kViewMax (hle_FarPlane): the walk (PatchTerrainCellBuild?
// 0x7FCBAD28, rows outward from the camera's row) ran out of budget ~4500 units out and the rest of the footprint
// was never drawn: the jagged edge of the Death Star surface against the stars. Custom levels get kPatchCellBudget
// (cell quads index their vertex array with u16, the budget is read with lha: s16; 28000 x 12 bytes per array is
// the size the heightmap's draw list already uses on Kothlis). Cells inside the model fade (state +8 / +0xC, 1170 /
// 1660 on l01) are unchanged: the budget only adds far flat cells. Doc API\research\patch-terrain\PATCH-TERRAIN.md
// The original levels' own views fill it too at 16:9 and wider (upstream issue #78: whole tiles and, from 21:9, a whole
// side of the surface missing in Endurance): they get kPatchCellScale times it (upstream 1.5.5's x4). The game sizes the
// cell list and vertex arrays (TerrainSetup) by the budget, and they come from the heap extension (hle_HeapAlloc).
constexpr int kPatchCellBudget = 28000, kPatchCellScale = 4;
static int s_patchCellBudgetGame = 0;  // the level's own budget, while ours is in place (patchTerrainLimitsFrame)
void hle_PatchTerrainParamsLoad(Ctx& c) {
    const u32 state = c.r[3];
    gfn::PatchTerrainParamsLoad_orig(c);
    s_patchCellsRaised = false;
    s_patchCellBudgetGame = 0;
    const int budget = static_cast<s16>(rd16(state + 4));
    if (budget < 1000) return;  // (l08 / l13 / l14's small terrain)
    const bool custom = level::viewDistance() > 0;
    const int raised = custom ? std::max(budget, kPatchCellBudget) : std::min(budget * kPatchCellScale, 0x7FFF);
    if (raised <= budget) return;
    wr16(state + 4, static_cast<u16>(raised));
    s_patchCellsRaised = true;
    s_patchCellBudgetGame = budget;
    logf("wide", "%s: patch terrain cell budget %d instead of %d", custom ? "custom level" : "wide view", raised, budget);
}

// PatchTerrainAddCell (0x7FCBB73C; bucket r5): one visible cell of the patch terrain (the Death Star surface: l01, l07,
// l10, l15, l16 and the start-up intro l22). A flat cell is chained into its bucket (+0x28 head, +0x2C tail: indices
// into the 12-byte cell list [r13-0x4DFC], record +0 = next) BEFORE the game checks the frame's count [r13-0x4E00]
// against the cell budget (s16 0x7FDF5A94): past the budget the tail becomes the budget itself, and the next cell
// dropped in that bucket writes next = budget into list[budget], the first word of the next heap block's header (the
// vertex arrays, allocated right after the list at 0x7FD89410): "HEAP BROKEN ... points back to 00000700" (1792).
// The game's own bug; at 4:3 the budget never fills, the widened culling volume (hle_CameraSetup) fills it. A cell
// past the budget is still run through the game's body (its f1 result), with the bucket's head set to -1 so nothing
// is linked, then the bucket is put back: the cell is dropped, as the game meant. Model cells (byte +0x24 == 0) go
// to the model queue and are left alone. (First build, 2026-12-20 11:12, had that test the wrong way round: no effect.) BUGS-AND-FIXES 2.182.
void hle_PatchTerrainAddCell(Ctx& c) {
    const u32 bucket = c.r[5];
    const s32 count = static_cast<s32>(rd32(c.r[13] - 0x4E00u));
    const s32 budget = static_cast<s16>(rd16(GA(0x7FDF5A94u)));
    if (rd8(bucket + 0x24) == 0 || count < budget) [[likely]] {  // (+0x24 == 0: a model cell, to the model queue)
        ORIG(PatchTerrainAddCell)(c);
        return;
    }
    static u32 s_logged = 0;
    if (s_logged < 3) {
        s_logged++;
        logf("wide", "patch terrain: cell budget %d full, further cells dropped this frame (not linked)", budget);
    }
    const u32 head = rd32(bucket + 0x28), tail = rd32(bucket + 0x2C);
    wr32(bucket + 0x28, 0xFFFFFFFFu);
    ORIG(PatchTerrainAddCell)(c);
    wr32(bucket + 0x28, head);
    wr32(bucket + 0x2C, tail);
}

// ModelQueueInit (0x7FC14850; r3 = caps: high half draw records, low half matrices; from opkgInit? 0x7FC0FA80 at a level's
// start with LevelModelQueueCaps 0x7FC08198 = the u16 pair at 0x7FDB8E2C + 4 x level: l01/l16/l22 2100/780, l10/l15
// 2700/760, l08 1400/820, l07 300/300, the heightmap levels 0/0 (no queue)). The Death Star's surface cells that are
// models (ModelQueueAdd? 0x7FC142E8 / ModelQueueAddFaded? 0x7FC14504 from the patch terrain) queue one matrix (48 bytes,
// count [r13-0x4FE0] against [r13-0x5006]) and draw records (24 bytes, [r13-0x4FE4] against [r13-0x5008]) each; a full
// queue drops the model silently. With the custom levels' view distance and wide culling the far cells overflowed
// the 780: holes in the surface far out. The original levels' own views overflow it from 16:9 on (upstream issue #78;
// Endurance's 4:3 cockpit already needs up to 657 / 2644 of 760 / 2700): every level with a queue gets kModelQueueScale
// times its caps (upstream 1.5.5's x8), custom levels at least kModelQueueCap of each. The game takes its limits
// ([r13-0x5008] / [r13-0x5006] = 0x80095D98 / 0x80095D9A) from the caps; the arrays come from the heap extension.
constexpr u32 kModelQueueCap = 16000, kModelQueueScale = 8;
static u32 s_modelQueueCapsGame = 0;  // the level's own caps, while ours are in place (patchTerrainLimitsFrame)
void hle_ModelQueueInit(Ctx& c) {
    const u32 caps = c.r[3], draws = caps >> 16, matrices = caps & 0xFFFF;
    s_modelQueueCapsGame = 0;
    if (draws && matrices) {
        const bool custom = level::viewDistance() > 0;
        u32 d = std::min(draws * kModelQueueScale, 0xFFFFu), m = std::min(matrices * kModelQueueScale, 0xFFFFu);
        if (custom) d = std::max(d, kModelQueueCap), m = std::max(m, kModelQueueCap);
        c.r[3] = (d << 16) | m;
        s_modelQueueRaised = true;
        s_modelQueueCapsGame = caps;
        logf("wide", "%s: model queue %u draws / %u matrices instead of %u / %u", custom ? "custom level" : "wide view", d, m,
             draws, matrices);
    }
    gfn::ModelQueueInit_orig(c);
    s_modelQueueRaised = false;
}

// The patch terrain's and the model queue's use against the raised limits, for the log (the peaks, from 3/4 of the
// level's own limit on); R2_TILE_LIMIT=1 (tests) puts the level's own limits back, as upstream 1.5.5's test switch
// did. Counts: cells [r13-0x4E00] = 0x80095FA0 against the budget 0x7FDF5A94; the queue's draw records / matrices
// 0x80095DBC / 0x80095DC0 against 0x80095D98 / 0x80095D9A.
static void patchTerrainLimitsFrame() {
    static const bool own = envFlag("R2_TILE_LIMIT");
    static u32 peak[3] = {};
    const u32 game[3] = {s_modelQueueCapsGame >> 16, s_modelQueueCapsGame & 0xFFFF, u32(s_patchCellBudgetGame)};
    static const char* const kName[3] = {"model queue draw records", "model queue matrices", "patch terrain cells"};
    for (u32 i = 0; i < 3; i++) {
        if (!game[i]) {
            peak[i] = 0;
            continue;
        }
        const u32 limitAt = i < 2 ? GA(0x80095D98u) + i * 2 : GA(0x7FDF5A94u);
        if (own) wr16(limitAt, u16(game[i]));
        const u32 n = rd32(i < 2 ? GA(0x80095DBCu) + i * 4 : GA(0x80095FA0u)), limit = rd16(limitAt);
        if (n > 0x10000 || n < peak[i] + game[i] / 4 || n < game[i] * 3 / 4) continue;
        peak[i] = n;
        logf("wide", "%s: %u of %u used (the level's own limit: %u)%s", kName[i], n, limit, game[i],
             n >= limit ? ": FULL, left out" : "");
    }
}

// HeightTerrainSpans (0x7FCBD92C): uses rows 0..[+0x23C] of the span table ([+0x240] rows).
// Logs the most used so far (every 8 more) and, once, a footprint the table cannot hold.
static u32 s_heightRowsMax = 0;
void hle_HeightTerrainSpans(Ctx& c) {
    ORIG(HeightTerrainSpans)(c);
    const u32 kState = GA(0x7FDF5E60u);
    const u32 used = rd32(kState + 0x23C) + 1, rows = rd32(kState + 0x240);
    if (used >= s_heightRowsMax + 8 || (used > rows && s_heightRowsMax <= rows)) {
        logf("wide", "heightmap terrain: %u of %u span rows used%s", used, rows,
             used > rows ? " - PAST THE TABLE (memory after it overwritten)" : "");
        s_heightRowsMax = used;
    }
}

// HeightTerrainTiles (0x7FCC0A00): every tile inside the spans goes into the +0xC0 list (12-byte
// records, u16 indices from 1, chained per material through the buckets at +0xBC: u16 head, tail,
// 6 bytes each, 384 of them, cleared each frame), with no capacity check, and is then drawn
// through the jump table 0x7FDCB5A8 by its record's level byte. The game's 0xC000 bytes hold
// 4096; the widened cockpit at 21:9 saw more, the list ran on into the next heap block, and a
// record read back as garbage called 0x4D657461 or 0x30000000 (0x7FCC09E0). hle_HeapAlloc gives
// it kTileListScale times the room (20480 records; the indices stay u16). The largest bucket tail after the
// call is the number of records used: the most so far is logged (every 512 more), and once a
// count the list cannot hold.
static u32 s_tilesMax = 0;
void hle_HeightTerrainTiles(Ctx& c) {
    ORIG(HeightTerrainTiles)(c);
    const u32 kState = GA(0x7FDF5E60u);
    const u32 buckets = rd32(kState + 0xBC);
    if (!buckets) return;
    u32 used = 0;
    for (u32 i = 0; i < 0x900 / 6; i++) used = std::max(used, rd16(buckets + i * 6 + 2));
    if (used >= s_tilesMax + 512 || (used > s_tileListRecords && s_tilesMax <= s_tileListRecords)) {
        logf("wide", "heightmap terrain: %u of %u visible tile records used%s", used, s_tileListRecords,
             used > s_tileListRecords ? " - PAST THE LIST (memory after it overwritten)" : "");
        s_tilesMax = used;
    }
}

// AreaTriggerUpdate (0x7FC23008; object r3, position r4) runs after an object with a trigger list
// moves (the player's craft after each step, 0x7FC36168). The list (+0x34) holds object indices
// (low half, from 1, into [[0x7FDECF10] + 0x54]; bit 31 = inside; 0xFFFFFFFF ends it). An area
// trigger is a level record read in place: half 0x001F, byte +2 the shape (6 box, 7 cylinder of
// radius +0x1C), id +4, min corner +0x10 and size +0x28 (x, y, z); +0x3C an event bit and
// +0x40/+0x44 a counter threshold that must hold first, +0x48 nonzero = height ignored, +0x4C the
// actions on entering (event bit, value, counter, amount, script offset from the record), +0x60
// those on leaving. Prisons of the Maw lays two gates across the approach to the prison's force
// field, x -2000..3000, y 4300..7300, 100 deep: 0x82 at z 4900 (counter 21: two voice lines) and
// 0x7C at z -100 (counter 15: the force field lines, then "You should switch to ion cannons").
// The user flew over 0x7C at y ~7500 and never heard them; asked for "a wall the player flies
// through", both get the game's own ignore-height flag (that mission's 0x7D has it): full height,
// the width and depth as they were.
static void mawGateWalls(u32 list) {
    struct Gate { u32 id, minZ, counter; };
    static constexpr Gate kGates[] = {{0x7C, 0xC2C80000u /* -100 */, 0x0004000Fu},
                                      {0x82, 0x45992000u /* 4900 */, 0x00040015u}};
    u32 table = 0;
    for (u32 i = 0; i < 4096; i++) {
        const u32 w = rd32(list + i * 4);
        if (w == 0xFFFFFFFFu) break;
        const u32 index = w & 0xFFFF;
        if (!index) continue;
        if (!table) table = rd32(rd32(GA(0x7FDECF10u)) + 0x54);  // read as the game does, for a list with entries
        const u32 rec = rd32(table + (index - 1) * 4);
        if (rd32(rec) != 0x001F0600u || rd32(rec + 0x48) != 0) continue;
        const u32 id = rd32(rec + 4) >> 16;
        for (const Gate& g : kGates) {
            if (id != g.id || rd32(rec + 0x18) != g.minZ || rd32(rec + 0x54) != g.counter) continue;
            if (rd32(rec + 0x10) != 0xC4FA0000u || rd32(rec + 0x14) != 0x45866000u ||  // -2000, 4300
                rd32(rec + 0x28) != 0x459C4000u || rd32(rec + 0x2C) != 0x453B8000u ||  // 5000, 3000
                rd32(rec + 0x30) != 0x42C80000u)                                        // 100
                continue;
            wr32(rec + 0x48, 1);
            logf("game", "Prisons of the Maw: gate %X (counter %u) reaches from the ground to the sky (record %08X)",
                 id, g.counter & 0xFFFF, rec);
        }
    }
}

void hle_AreaTriggerUpdate(Ctx& c) {
    const u32 object = c.r[3], position = c.r[4];
    const u32 list = rd32(object + 0x34);
    if (list) mawGateWalls(list);
    // tools (ext.h areaTriggers): where the object's position is, and the triggers it entered or left (the list's
    // words before the game's code, up to its 0xFFFFFFFF end)
    const bool watched = ext::watchingAreaTriggers();
    u32 before[256];
    int n = 0;
    if (watched && list)
        for (; n < 256; n++)
            if ((before[n] = rd32(list + u32(n) * 4)) == 0xFFFFFFFFu) break;
    if (!coop::areaTriggers(c, gfn::AreaTriggerUpdate_orig)) gfn::AreaTriggerUpdate_orig(c);  // (co-op: each player's own)
    if (watched) ext::areaTriggers(object, position, list, before, n);
}

// Prisons of the Maw's force field: two hexagons (OBJmawShieldCore, vtable 0x7FDD1CD0; a list
// from 0x80096054 = r13-0x4D4C, next +0x104), each six triangular panels: centre +0xA8,
// generator i, generator i+1 (count +0xE0, their level records +0xE4, position at record +0x10).
// MawShieldCoreUpdate (0x7FD02AAC) flags generator i at +0x1F8 + i while its OBJmawShieldGen's
// +0x104 is above 0 (ion cannons set it: disabled) and the hexagon at +0xFC (down) once fewer
// than 3 of its generators run. MawShieldCoreDraw (0x7FD02BE8) draws a panel only if neither of
// its generators is flagged, but MawShieldCollide (0x7FD02EC0: the ray test for craft and shots)
// tests every panel of a hexagon that is not down: a panel next to a disabled generator vanishes
// and stays solid (the user flew into the gap and crashed). The game's own code does that on
// hardware too; as the user asked, the panel test (MawShieldPanelHit 0x7FD02CC0, called only from
// there: ray r3/r4, centre r5, generator positions r6/r7) now misses the panels the draw leaves
// out.
void hle_MawShieldPanelHit(Ctx& c) {
    const u32 core = c.r[5] - 0xA8;
    const u32 n = rd32(core + 0xE0);
    if (rd32(core + 0x80) == GA(0x7FDD1CD0u) && n >= 3 && n <= 6) {
        u32 open = 0, panel = n;  // open: panels with a disabled generator (bit i: generators i, i+1)
        for (u32 i = 0; i < n; i++) {
            const u32 next = (i + 1) % n;
            if (rd8(core + 0x1F8 + i) || rd8(core + 0x1F8 + next)) open |= 1u << i;
            if (rd32(core + 0xE4 + i * 4) + 0x10 == c.r[6] && rd32(core + 0xE4 + next * 4) + 0x10 == c.r[7])
                panel = i;
        }
        static u32 s_core[4], s_open[4];
        for (u32 k = 0; k < 4; k++) {
            if (s_core[k] && s_core[k] != core) continue;
            if (s_core[k] != core || s_open[k] != open) {
                s_core[k] = core;
                s_open[k] = open;
                logf("game", "Prisons of the Maw: force field hexagon %08X: panels open (generator disabled, no collision): mask %02X",
                     core, open);
            }
            break;
        }
        if (panel < n && (open >> panel & 1)) {
            c.r[3] = 0;  // no hit
            return;
        }
    }
    ORIG(MawShieldPanelHit)(c);
}

// Perfect mission stats (settings). The mission's running stats live at 0x7FDF04F0 (StatsReset
// 0x7FC464B0 at a mission's start): +0x00/+0x04 shots fired (lasers / other), +0x0C hits, +0x10
// enemies that appeared, +0x14 enemies the player destroyed, +0x18 friendlies, +0x1C friendlies
// lost (StatsObjectDestroyed 0x7FC46840), +0x20 lives lost, +0x24 mission time (seconds; weapons
// and respawns read it, so it is left alone during play), +0x28/+0x2C targeting computer uses
// and seconds. At the end MissionResults (0x7FD76514) turns them into the record the results
// screen shows and MedalRank (0x7FD765F4) compares with the mission's requirements: +0x00 time
// (minutes, float), +0x04 enemies destroyed, +0x06 accuracy %, +0x08 friendlies lost (u16 each),
// +0x0C lives lost (u32), +0x10 targeting computer efficiency % (float). With the cheat the
// record says 0:01, every enemy that appeared destroyed, 100%, 0, 0 and 100%. (Mission 15's
// +0x08 counts something where more is better: left as it is.)
// DitherStrength (0x7FD345CC): the alpha of the TEV color with which the frame setup (0x7FD34A78)
// blends a screen-space dither texture over the picture (25 at boot, 45 later; 0 = none). Its
// texture matrix (0x7FD2AB48) repeats every 4 pixels of a 640x480 screen, so at 4K a texel
// covers ~4.5 pixels: a zigzag grid over smooth areas such as Hoth's sky. Off by default, like
// Dolphin's "Disable Dithering" code (it zeroes this byte and the pattern's mode word). The
// pattern is not zero-mean: it also brightened the picture (~10/255 in Hoth's sky).
void hle_DitherStrength(Ctx& c) {
    ORIG(DitherStrength)(c);
    if (!settings::get().gameDither) c.r[3] = 0;
}

// Mission time without cutscenes (setting missionTimeNoCutscenes, issue #64). The game's clock
// (stats +0x24, StatsTick from the mission loop's world update) runs through in-engine cutscenes
// too, on the GameCube as here, so a watched ending counts and a skipped one less. With the option
// the time it counted while the picture was letterboxed (a cutscene) is noted each frame, and the
// results record (what the results screen shows and the medal is judged on) gets it taken off.
// The clock itself is left alone: weapons and respawns read it during play.
static double s_cutsceneSecs = 0.0;
static float s_lastMissionClock = -1.f;
static void cutsceneClockFrame() {
    const float clock = float(s2d(rd32(GA(0x7FDF04F0u) + 0x24)));
    if (!(clock >= 0.f && clock < 1e7f)) return;
    if (s_lastMissionClock < 0.f || clock < s_lastMissionClock - 0.5f) {  // a mission (re)starts, or a state loaded
        if (s_lastMissionClock >= 0.f) s_cutsceneSecs = 0.0;
        s_lastMissionClock = clock;
        return;
    }
    const float ran = clock - s_lastMissionClock;
    s_lastMissionClock = clock;
    if (ran > 0.f && ran < 1.f && viXfbLines() < 400) s_cutsceneSecs += ran;  // (a jump: a state loaded)
}

void hle_MissionResults(Ctx& c) {
    const u32 rec = c.r[4];
    ORIG(MissionResults)(c);
    if (settings::get().missionTimeNoCutscenes && !cheats::perfectStats() && s_cutsceneSecs > 0.0) {
        const float minutes = float(s2d(rd32(rec + 0x00)));
        const float without = std::max(0.f, minutes - float(s_cutsceneSecs / 60.0));
        wr32(rec + 0x00, fbits(without));
        logf("stats", "mission time %.1f s, of which %.1f s in cutscenes: %.1f s on the results screen", minutes * 60.f,
             s_cutsceneSecs, without * 60.f);
    }
    if (!cheats::perfectStats()) return;
    const u32 kStats = GA(0x7FDF04F0u);
    const u32 enemies = std::max(rd32(kStats + 0x10), rd32(kStats + 0x14));
    wr32(rec + 0x00, fbits(1.25f / 60.f));  // 1.25 s: shown as 0:01, compared in whole seconds
    wr16(rec + 0x04, std::min<u32>(enemies, 0xFFFF));
    wr16(rec + 0x06, 100);
    if (rd8(GA(0x800962ECu)) != 15) wr16(rec + 0x08, 0);  // the mission (r13-0x4AB4)
    wr32(rec + 0x0C, 0);
    wr32(rec + 0x10, fbits(100.f));
    logf("cheat", "perfect mission stats: 0:01, %u enemies destroyed, 100%% accuracy, nothing lost, 100%% targeting computer",
         enemies);
}

// R2_RESULTS_TEST=<seconds>: once, that long after the start, MissionResults into a scratch
// record below the guest stack, logged before and after the cheat (missions are long to finish
// in a test). Called from GameFrameDelta, an ordinary guest call.
static void resultsTest(Ctx& c) {
    static const double at = getenv("R2_RESULTS_TEST") ? atof(getenv("R2_RESULTS_TEST")) : -1.0;
    static bool done = false;
    if (at < 0 || done) return;
    static const u64 t0 = tbNow();
    if (double(tbNow() - t0) / double(kTbClock) < at) return;
    done = true;
    for (int pass = 0; pass < 2; pass++) {
        settings::Settings& s = settings::get();
        const bool keep = s.perfectStats;
        s.perfectStats = pass == 1;
        Ctx t = c;
        t.r[1] = c.r[1] - 0x200;
        const u32 rec = t.r[1] + 0x100;
        t.r[4] = rec;
        t.lr = 0;
        hle_MissionResults(t);
        s.perfectStats = keep;
        logf("cheat", "results test (%s): time %.3f min, enemies %u, accuracy %u%%, friendlies lost %u, lives lost %u, targeting computer %.1f%%",
             pass ? "cheat" : "game's", s2d(rd32(rec)), rd16(rec + 4), rd16(rec + 6), rd16(rec + 8), rd32(rec + 12),
             s2d(rd32(rec + 16)));
    }
}


// The targeting computer (cockpit view, Y). TargetingRect (0x7FCD5D08) projects the corners of
// its screen with the camera's projection (+0xA4) to 640x480 screen units, and TargetingPass
// (0x7FCD7D28, each frame pass) draws the orange screen there as a 2D quad and copies the EFB
// under it. In widescreen those
// are positions on the widened screen; Aurora laid the quad out like any 4:3 2D element and
// squeezed it a second time. The drawing is bracketed for the bridge (gfx/gx_bridge.cpp,
// screenSpace2D) by BP writes to an unused register, through the gather pipe so they stay in
// order with the game's commands.
static void gatherBp(u32 v) {
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, v);
}

void hle_TargetingPass(Ctx& c) {
    if (playmode::skipPlayerFrame()) return;  // (a custom level in edit mode: no craft, no HUD; play_mode.cpp)
    static bool logged = false;
    if (!logged) {
        logged = true;
        logf("wide", "targeting computer screen drawn in screen space");
    }
    gatherBp(0x7E5C5201);
    ORIG(TargetingPass)(c);
    gatherBp(0x7E5C5200);
}

// The flight reticle (issue #10: "the crosshair is not a circle when using widescreen").
// ReticleDraw (0x7FC6BFA8) draws its rings and side lines as 2D quads under an identity
// orthographic projection, at the aim point it projected with the camera, which widescreen
// already made wide - so the game's numbers are already right for the wide screen, and Aurora's
// 4:3 layout for 2D squeezed the rings toward the middle a second time (about 0.75 as wide at
// 16:9). Bracketed like the targeting computer, with another value: the bridge sends these as
// screen space, identity projection included.
// Free crosshair (setting mouseAim Crosshair, gyro.cpp; discussion #92). The crosshair's two rings
// sit 70 and 320 units ahead of the craft on its forward axis (its matrix at craft +0x84: rows
// left, up, forward, then the position; the method vt+0x108 returns it), and the shots leave along
// it too. With the mouse's crosshair away from the middle, the line goes from the craft to the
// point 320 units away that lies under the crosshair (the current camera [0x80095D80]: rows left,
// up, forward at +0x00, position +0x24, the projection shown +0xA4): ReticleDraw gets the craft's
// matrix turned that way for its call, and the player's lasers and torpedoes theirs. The turn is the
// smallest rotation from the craft's forward axis to that line, so guns that point slightly inward
// keep doing so. The craft itself is not touched: it turns by its controls (gyro.cpp).
namespace {
struct Turn {  // rotation by the angle between two directions: w = from x to, k = 1 / (1 + from . to)
    float w[3], k;
    void apply(const float* v, float* out) const {
        const float a[3] = {w[1] * v[2] - w[2] * v[1], w[2] * v[0] - w[0] * v[2], w[0] * v[1] - w[1] * v[0]};
        const float b[3] = {w[1] * a[2] - w[2] * a[1], w[2] * a[0] - w[0] * a[2], w[0] * a[1] - w[1] * a[0]};
        for (int i = 0; i < 3; i++) out[i] = v[i] + a[i] + b[i] * k;
    }
};
void readVec(u32 a, float* v) {
    for (u32 i = 0; i < 3; i++) v[i] = float(s2d(rd32(a + 4 * i)));
}
float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

bool crosshairTurn(u32 craft, Turn& t) {
    float x = 0.f, y = 0.f;
    if (!craft || !gyro::crosshair(x, y)) return false;
    const u32 cam = rd32(GA(0x80095D80u));
    if (cam < 0x7FC00000u || cam >= kGuestRamEnd) return false;  // (kGuestRamEnd: the heap extension too)
    const float p0 = float(s2d(rd32(cam + 0xA4))), p1 = float(s2d(rd32(cam + 0xA4 + 0x14)));
    if (!(p0 > 0.05f && p1 > 0.05f && p0 < 50.f && p1 < 50.f)) return false;
    float left[3], up[3], fwd[3], eye[3], at[3], ahead[3];
    readVec(cam, left), readVec(cam + 0x0C, up), readVec(cam + 0x18, fwd), readVec(cam + 0x24, eye);
    readVec(craft + 0x84 + 0x18, ahead), readVec(craft + 0xA8, at);
    // the ray under the crosshair (x and y in half screen heights: both by the vertical scale)
    float ray[3], len = 0.f;
    for (int i = 0; i < 3; i++) ray[i] = fwd[i] - left[i] * x / p1 + up[i] * y / p1;
    len = std::sqrt(dot3(ray, ray));
    if (!(len > 0.f)) return false;
    for (float& v : ray) v /= len;
    // where it is kAhead from the craft
    constexpr float kAhead = 320.f;
    const float m[3] = {eye[0] - at[0], eye[1] - at[1], eye[2] - at[2]};
    const float b = dot3(m, ray), d = b * b - dot3(m, m) + kAhead * kAhead;
    if (!(d > 0.f)) return false;
    const float s = -b + std::sqrt(d);
    float dir[3];
    for (int i = 0; i < 3; i++) dir[i] = (m[i] + ray[i] * s) / kAhead;
    const float n = std::sqrt(dot3(ahead, ahead));
    if (!(n > 0.5f && n < 2.f)) return false;
    for (float& v : ahead) v /= n;
    const float cosine = dot3(ahead, dir);
    if (!(cosine > 0.3f)) return false;  // (the camera is not behind the craft: a cutscene's, a look back)
    t.w[0] = ahead[1] * dir[2] - ahead[2] * dir[1];
    t.w[1] = ahead[2] * dir[0] - ahead[0] * dir[2];
    t.w[2] = ahead[0] * dir[1] - ahead[1] * dir[0];
    t.k = 1.f / (1.f + cosine);
    return true;
}
void turnMatrix(u32 rows, const Turn& t) {
    for (u32 r = 0; r < 3; r++) {
        float v[3], o[3];
        readVec(rows + r * 12, v);
        t.apply(v, o);
        for (u32 i = 0; i < 3; i++) wr32(rows + r * 12 + i * 4, fbits(o[i]));
    }
}
}  // namespace

// (r3 is the caller's own copy of the gun's matrix)
static void aimShot(u32 rows, const char* what) {
    Turn t;
    if (!crosshairTurn(playerCraft(), t)) return;
    turnMatrix(rows, t);
    static const bool log = envFlag("R2_GYRO_LOG");
    if (!log) return;
    float f[3], a[3];
    readVec(rows + 0x18, f), readVec(playerCraft() + 0x84 + 0x18, a);
    const u32 cam = rd32(GA(0x80095D80u));
    float l[3], u[3], v[3], e[3], g[3];
    readVec(cam, l), readVec(cam + 0x0C, u), readVec(cam + 0x18, v), readVec(cam + 0x24, e), readVec(rows + 0x24, g);
    // where the shot will be 320 units on, in half screen heights, against the crosshair
    const float p1 = float(s2d(rd32(cam + 0xA4 + 0x14)));
    for (int i = 0; i < 3; i++) g[i] += f[i] * 320.f - e[i];
    float x = 0.f, y = 0.f;
    gyro::crosshair(x, y);
    logf("gyro", "%s: %.1f degrees off the nose, 320 units on at %.2f, %.2f (crosshair %.2f, %.2f)", what,
         std::acos(std::clamp(dot3(f, a), -1.f, 1.f)) * 57.29578f, -dot3(g, l) / dot3(g, v) * p1, dot3(g, u) / dot3(g, v) * p1, x, y);
}


void hle_TorpedoFire(Ctx& c) {
    if (const u32 craft = playerCraft(); craft && c.r[5] == rd32(craft + 0x14)) aimShot(c.r[3], "torpedo");
    coop::torpedoFired(c);
    hardpoints::torpedoFire(c);  // (the craft's hardpoints and launch numbers: hardpoints.cpp)
}

void hle_ReticleDraw(Ctx& c) {
    static bool logged = false;
    if (!logged) {
        logged = true;
        logf("wide", "flight reticle drawn in screen space");
    }
    Turn t;
    u32 rows = 0, keep[9];
    if (const u32 craft = playerCraft(); crosshairTurn(craft, t)) {
        rows = craft + 0x84;
        for (u32 i = 0; i < 9; i++) keep[i] = rd32(rows + i * 4);
        turnMatrix(rows, t);
    }
    gatherBp(0x7E5C5221);
    ORIG(ReticleDraw)(c);
    if (rows)
        for (u32 i = 0; i < 9; i++) wr32(rows + i * 4, keep[i]);
    gatherBp(0x7E5C5220);
}

// Auto aim (settings auto_aim; the F1 menu's Gameplay page, Lua options "auto_aim"): every player
// craft's laser fire calls LaserAutoAim (0x7FC6D310) on the muzzle matrix before LaserBoltFire. It
// looks for an object within 2000 units and 3.6 degrees of the nose (flags 0x29), and turns the
// muzzle toward the nearest one's aim point by at most 1 degree. Off: no target, the matrix stays
// as it is (r3 = 0, the game's own "nothing found" result), so bolts fly straight down the nose.
// (Player bolts also get a hit radius that grows with distance in LaserBoltUpdate; that stays.)
// Mouse aim (mouse_flight.cpp) replaces it: the muzzle matrix is turned toward the mouse's aim
// point, up to 25 degrees, by the game's own MtxTurnToward (0x7FC0B39C: matrix r3, target matrix
// r4 - only its position, +0x24, is read - and the largest turn f1 in radians), given a target
// matrix built below the stack pointer.
// The parked player (camera_api.h): while the camera API has the view, the player's craft
// is frozen (its update skipped: PLAYERcraft*::Update, every player craft's vtable +0xC or called by
// the Shuttle's and two others' own updates), takes no damage (PLAYERcraft*::Damage, vtable +0x18:
// returns the health it has, +0xE4) and, if asked, is not drawn (PLAYERcraft*::Draw, vtable +0x14).
// A custom cutscene (cutscene.h) holds it the same way, frozen, hidden and with no damage, while it plays. A REC FLIGHT
// take (cutscene.h) freezes it through its countdown and keeps its damage off while it records.
void hle_PlayerCraftUpdate(Ctx& c) {
    if (cam::playerFrozen(c.r[3]) || cutscene::holdsPlayer(c.r[3]) || cutscene::recordHolds(c.r[3])) return;
    gfn::PlayerCraftUpdate_orig(c);
}
void hle_PlayerCraftDamage(Ctx& c) {
    if (cam::playerFrozen(c.r[3]) || cutscene::holdsPlayer(c.r[3]) || cutscene::recordShields(c.r[3])) {
        c.r[3] = rd32(c.r[3] + 0xE4);
        return;
    }
    if (lua::playerion::damage(c)) return;  // player.set_ion_stun: an ion hit drains the ion meter, not health (player_ion.cpp)
    cheats::playerCraftDamage(c);  // the game's own body, enemy_damage scaling the hit (cheats.cpp)
}
void hle_AiGunUpdate(Ctx& c) {
    if (ext::aiGunUpdate) ext::aiGunUpdate(c.r[3]);  // (a tool's logger: a gun updated twice in a frame)
    const wtune::GunToken tune = wtune::gunBefore(c.r[3], c.f[1]);  // wingman fire rate / range (wingman_tune.cpp)
    objects::aiGunUpdate(c.r[3], c.f[1]);  // the owner class's WeaponROFScale (objects.cpp object stat files)
    // A ground unit riding one of our paths has the cutscene flag (spline_path.cpp: it keeps its AI from walking it off the
    // curve), and with it the gun only finishes a burst (no target search, no new burst): AT-ATs and AT-STs on a path never
    // fired. Off for the gun's own update, in a cutscene too (2026-12-18): splinepath::walks is false for a rider the
    // cutscene holds (its ride waits), so a flag set while it walks is ours, not the cutscene's.
    const u32 owner = guestPtr(c.r[3]) ? pk32(c.r[3] + 0x68) : 0;
    const bool riding = guestPtr(owner) && (pk32(owner) & 0x20u) && splinepath::walks(owner);
    if (riding) wr32(owner, pk32(owner) & ~0x20u);
    cheats::aiGunUpdate(c);  // enemy fire rate cheats (cheats.cpp)
    if (riding) wr32(owner, pk32(owner) | 0x20u);
    wtune::gunAfter(tune);
}
// PlayerCraftCollide 0x7FC3C35C (PLAYERcraft::Collide?, vt +0x28C of every player craft: your craft hit the ground,
// water, a building or an object) and AiMoveCollide 0x7FCE3E0C (an AI craft's move ran into something): the game's
// own bodies, watched for the "player_collide" / "object_crash" events (collide_events.cpp, API 2.5)
void hle_PlayerCraftCollide(Ctx& c) { lua::collide::playerCollide(c); }
void hle_AiMoveCollide(Ctx& c) { lua::collide::aiMoveCollide(c); }
// CapitalShipKilled 0x7FD079B4 (OBJcapital::Killed?, vt +0x9C of every capital ship 0x64..0x6A, from their shared
// Damage at 0 health): the game's body explodes the ship and returns 0, so Damage removes it. With
// world.set_keep_on_death (lua_player.cpp, API 2.5) the ship is kept instead (returns 1, no explosion) and a Lua mod
// finishes it (mods\capital_crash: it goes down burning).
void hle_CapitalShipKilled(Ctx& c) {
    if (lua::player::keepOnDeath(c, c.r[3])) {
        c.r[3] = 1;
        return;
    }
    gfn::CapitalShipKilled_orig(c);
}
// TieWingDebrisUpdate 0x7FCF8214 (OBJtieWingDebris::Update: a TIE's wing / hull piece after it breaks apart). With
// debris on (space_debris.cpp, debris.set) a piece in space stays: its life never runs out, no gravity, a slow drift.
void hle_TieWingDebrisUpdate(Ctx& c) {
    const u32 piece = c.r[3];
    const bool kept = spacedebris::before(c, piece);
    c.r[3] = piece;
    gfn::TieWingDebrisUpdate_orig(c);
    if (kept) spacedebris::after(piece);
}
// Winged AI craft as custom cutscene puppets (2026-12-18: B-wings fly open, a cutscene shows them closed, its WINGS
// UP / DOWN does nothing, and their engine glows, placed for the open pose, hang off the ship). While the cutscene flag
// 0x20 is on, ObjectListUpdate runs vt +0x10 (CutsceneUpdate) instead of the Update. The generic winged craft's
// (WingedCraftCutsceneUpdate 0x7FCDF500) and the B-wing's own (BWingCutsceneUpdate 0x7FD06B9C) queue the model
// (ObjectAddModel) without the Update's wing step (AiGenericMovingFiringObjectWithWings+::Update 7FCE09A4) or an
// AnimPlayerApply, so it goes out in its rest pose: wings / S-foils folded. Our cutscene puppets (world.set_puppet,
// worldspawn::isPuppet) get that wing step first: the delay +0x1F0 counted down and its sound (vt +0x9C open / +0xA0
// close), +0x1EC eased to the target +0x1E8 at the game's own rates (its SDA2 constants), each wing slot's clip (anim
// player +0x1DC, slot bytes +0x1E4.., count +0x1E7) set there and the pose applied; then the game's body queues it.
// The game's own scenes (their actors aren't our puppets) and flight groups (same vt +0x10, never puppets) are as before.
namespace {
void puppetWings(Ctx& c, u32 obj) {
    constexpr gaddr::GameAddr kWingsOpen{0x7FCE0804u}, kWingsClose{0x7FCE08D4u};  // vt +0x6C / +0x70: a winged craft
    const u32 vt = guestPtr(obj) ? pk32(obj + 0x80) : 0;
    if (!guestPtr(vt) || pk32(vt + 0x6C) != kWingsOpen || pk32(vt + 0x70) != kWingsClose || !worldspawn::isPuppet(obj)) return;
    const u32 player = pk32(obj + 0x1DC);
    if (!guestPtr(player)) return;
    const auto sda2 = [&](u32 off) { return pkf(c.r[2] - off); };  // (the Update's float constants, r2 - off)
    const float dt = pkf(c.r[13] - 0x5028u), zero = sda2(0x5418u), half = sda2(0x53F0u);
    float delay = pkf(obj + 0x1F0), now = pkf(obj + 0x1EC);
    const float target = pkf(obj + 0x1E8);
    if (delay > zero) {  // (WingsOpen? / WingsClose? not instant: a 0..1 s wait, then the sound)
        delay -= dt;
        wrf(obj + 0x1F0, delay);
        if (delay <= zero)
            if (const GuestFn sound = lookupFn(pk32(vt + (target >= half ? 0x9C : 0xA0)))) ::rt::control::guestCall(c, sound, {obj});
    } else if (target != now && std::isfinite(target) && std::isfinite(now)) {
        const float rate = sda2(0x540Cu), least = sda2(0x538Cu), one = sda2(0x5414u);
        float step;
        if (now < sda2(0x5380u)) step = std::max(rate * now, least) * dt;  // (eases out of 0 ...
        else if (now < sda2(0x537Cu)) step = dt;
        else step = std::max(rate * (one - now), least) * dt;               //  ... and into 1)
        now = now < target ? std::min(now + step, target) : std::max(now - step, target);
        wrf(obj + 0x1EC, now);
    }
    if (!std::isfinite(now)) return;
    // (a hi-detail hangar model stands folded: with its wings moving or open the ship's own model is drawn, hi_detail.h)
    ::rt::hidetail::noteWings(pk32(obj + 0xC8), now);
    if (vt == 0x7FDD2EC0u) ::rt::hidetail::noteWings(pk32(obj + 0x558), now);  // (the B-wing's alt model, drawn in its place)
    const u32 slots = pk32(obj + 0x1E4);
    for (u32 i = 0, n = std::min(slots & 0xFFu, 3u); i < n; i++)
        ::rt::control::guestCall(c, gfn::AnimPlayerSetTime, {player, (slots >> (24 - 8 * i)) & 0xFFu}, {double(now)});
    ::rt::control::guestCall(c, gfn::AnimPlayerApply, {player});
}
}  // namespace
void hle_WingedCraftCutsceneUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    puppetWings(c, obj);
    c.r[3] = obj;
    ORIG(WingedCraftCutsceneUpdate)(c);
}
void hle_BWingCutsceneUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    puppetWings(c, obj);
    c.r[3] = obj;
    ORIG(BWingCutsceneUpdate)(c);
}
// CraftAtEdge 0x7FC40BC8 (craft r3): every frame, the level edge's autopilot turn back. The no_bounds cheat (cheats.cpp)
void chain::craftAtEdge(Ctx& c) { cheats::outOfBoundsCheck(c); }
// CraftAltitudeLimit 0x7FC4167C (craft r3) and the MaxAltitudes it asks (vt +0x1AC): the game's flight ceiling. A
// ceiling set by player.set_ceiling holds the player's craft under it too (flight_ceiling.cpp)
void hle_CraftAltitudeLimit(Ctx& c) { flightceil::altitudeLimit(c); }
void hle_CraftMaxAltitude(Ctx& c) {
    const u32 craft = c.r[3];
    gfn::CraftMaxAltitude_orig(c);
    flightceil::clampMax(c, craft);
}
void hle_SnowspeederMaxAltitude(Ctx& c) {
    const u32 craft = c.r[3];
    gfn::SnowspeederMaxAltitude_orig(c);
    flightceil::clampMax(c, craft);
}
// LaserBoltFire 0x7FC6F1D0: every player laser bolt. A sped-up craft's bolts get faster with it (cheats.cpp)
void hle_BoltFire(Ctx& c) {
    if ((c.r[7] & 0xFF) != 0 && !coop::replaying()) aimShot(c.r[3], "bolt");  // (the player's shots: the free crosshair, gyro.cpp)
    if ((c.r[7] & 0xFF) != 0) coop::boltFired(c);  // (online co-op: the partner's game shows it)
    if (const u32 craft = rd32(gaddr::kPlayer); rt::guestPtr(craft))
        lua::player::noteFire(rd32(craft + 0x14), 0, true);  // "weapon_fire" (lua_player.cpp, API 2.0 phase 2)
    objects::notePlayerShot(c.r[3]);  // (its muzzle blast next: MuzzleBlastLook / Size, objects.cpp)
    boltpool::Use bank(true);  // (a full pool: the bolt goes in an extra bank, bolt_pool.h)
    cheats::laserBoltFire(c);
}
// WorldHitEffect 0x7FCEF914 (from OBJWorldDummy::Damage): a shot into the ground or water picks its effect. Counted for
// the world_hits debug logger (ext.h worldHit; BUG-PLANS H: no laser sparks on the ground)
void hle_WorldHitEffect(Ctx& c) {
    if (ext::worldHit) ext::worldHit();
    gfn::WorldHitEffect_orig(c);
}
// HomingTargetTrack 0x7FC6CC08 (seeker block r3, the missile at +0x68): every frame of a homing missile / torpedo's
// flight, before its target search (TargetSearch 0x7FCDE398). An original bug (To DO 12-15 D, BUG-PLANS D): a missile
// homes on the handles its launch gave it (+0x34: 4 slots of {handle, x}, -1 ends the list; the player's lock) with no
// team check, so friendlies and neutral objects are chased too. Its tag list (+0x10) stays empty: TargetFind gets no
// target config from the missiles (r6 = 0), so AiTargetsFromConfig never runs for them. With the F1 GAMEPLAY option
// "Missiles chase enemies only" (settings fix_missile_targets) a handle whose object carries its own side's team tag
// (rebels 0x19..0x1B, imperials 0x1C..0x1E: AiTeamSetup 0x7FCDC3BC), the neutral tag 0x1F or the missile's team (+8)
// is dropped, and so is a
// current target (+8) like that: the missile flies straight on. Untagged objects (buildings, props) are kept, so
// mission targets still work.
static bool objectHasTagIn(u32 obj, u32 lo, u32 hi) {  // ObjectHasTag 0x7FC0D7E0: tags at +0x48, count byte +0x79
    const u32 n = rd8(obj + 0x79);
    for (u32 i = 0; i < n && i < 16; i++)
        if (const u32 t = rd32(obj + 0x48 + i * 4); t >= lo && t <= hi) return true;
    return false;
}
void hle_HomingTargetTrack(Ctx& c) {
    const u32 seeker = c.r[3];
    const u32 missile = rd32(seeker + 0x68);
    const u32 team = missile >= 0x7E000000u && missile < kGuestRamEnd ? rd32(missile + 8) : 0;
    if (team == 1 || team == 2) {
        const bool fix = settings::get().fixMissileTargets;
        const u32 ownLo = team == 1 ? 0x19 : 0x1C;
        // 0 = gone, 1 = keep, 2 = own side or neutral
        auto verdict = [&](u32 h, u32& obj) {
            obj = ::rt::control::guestCall(c, gfn::HandleToObject, h);
            if (!obj) return 0;
            // (or its team +8 is the missile's: the blockade runner in l09 is team 1 with no team tag, 2026-12-05)
            return objectHasTagIn(obj, ownLo, ownLo + 2) || objectHasTagIn(obj, 0x1F, 0x1F) || rd32(obj + 8) == team ? 2 : 1;
        };
        u32 keep = 0, i = 0;
        for (; i < 4; i++) {
            const u32 slot = seeker + 0x34 + i * 8;
            const u32 h = rd32(slot);
            if (h == ~0u) break;
            u32 obj = 0;
            const int v = verdict(h, obj);
            if (v == 2 && fix) continue;
            if (keep != i) {
                wr32(seeker + 0x34 + keep * 8, h);
                wr32(seeker + 0x38 + keep * 8, rd32(slot + 4));
            }
            keep++;
        }
        if (keep < i) wr32(seeker + 0x34 + keep * 8, ~0u);
        if (const u32 h = rd32(seeker + 8); h != ~0u) {
            u32 obj = 0;
            const int v = verdict(h, obj);
            if (v == 2 && fix) wr32(seeker + 8, ~0u);
        }
    }
    gfn::HomingTargetTrack_orig(c);
}
// The swappable sky (sky.cpp): OBJsky::Draw (SkyDraw 0x7FCEC230, object r3, pass r4) draws the game's sky,
// nothing ("none") or a sky added by the skybox code, as sky.set / level.json "sky" asked
void hle_SkyDraw(Ctx& c) {
    if (gamesky::owns(c.r[3])) return;  // (another level's sky: drawn in place of the level's own, game_sky.h)
    sky::draw(c);
}
// SprayParticlesDraw 0x7FC82774: once per world pass, after the models. The solid custom models first (placed models,
// projectiles' models, sprite trees: weapon_models.cpp), so a custom level's lighting falls on them too; then its
// lighting (lighting.cpp: dynamic lights and god rays on the solid models), then its weather (rain, snow, fog banks: weather.cpp), then the
// game's own spray particles (and the effect files' own drawn layers, effects.cpp E2a), then the effect files' screen
// warp (gfx/warp.cpp E2b: bends all of that; the hyperspace exit just before it, gfx/hyperspace.cpp), then the glow masks' bloom (gfx/bloom.cpp: before effects, cockpit and HUD)
void hle_SprayParticlesDraw(Ctx& c) {
    wmodels::draw(false);  // (custom models: lit by the lighting engine like the game's own, weapon_models.cpp)
    lighting::mark();
    weather::draw();
    effects::draw();  // (E2a: the effect files' drawn layers, effects.cpp)
    boltglow::draw();  // (the laser bolts' halos, mods\laser_glow: before the game draws its bolts)
    bigbolt::draw();   // (fx.bolt big laser bolts, big_bolt.cpp)
    wmodels::draw(true);  // (custom effect models, after the lighting: unlit, weapon_models.cpp)
    shield::draw();  // (placeable shields: domes / walls, shield_fx.cpp)
    gfn::SprayParticlesDraw_orig(c);
    gfx::hyper::mark();  // (the hyperspace exit's streaks, zoom blur and flash: gfx/hyperspace.cpp)
    gfx::warp::mark();
    gfx::bloom::mark();
}
// LevelSpawnUpdate 0x7FC1EC8C: once a frame, spawns the level's records whose conditions are met (LevelObjectSpawn,
// LevelWaveSpawn). Skipped while a custom level wants its host empty (custom_level.cpp emptyHost)
void hle_LevelSpawnUpdate(Ctx& c) {
    if (level::emptyHost()) return;
    gfn::LevelSpawnUpdate_orig(c);
}
// CraftDraw 0x7FC350A4 (PLAYERcraft*::Draw, object r3, pass r4): not drawn while the camera API hides the
// player or a player skin is on (weapon_models playerSkinned, outside the cockpit); the weather brackets the player's drawing to catch its hull (weather.cpp); the
// shader planet's entry / exit wobble turns the craft for its drawing only (terrain.cpp craftWobbleBegin); scorch marks
// (scorch.cpp drawBeginObject) are bracketed round it
void chain::craftDraw(Ctx& c) {
    if (cam::playerHidden(c.r[3]) || cutscene::holdsPlayer(c.r[3])) return;
    // a player skin (weapon_models attachPlayer, the rs1_crafts mod) draws instead, outside the cockpit view
    if (wmodels::playerSkinned(c.r[3]) && !playmode::cockpitView()) return;
    weather::craftDrawBegin(c.r[3]);
    terrain::craftWobbleBegin(c.r[3]);  // the shader planet's entry / exit shake, drawing only (terrain.cpp)
    // scorch marks on the craft (scorch.h: fx.scorch; it never draws through ModelDraw, where other objects get theirs);
    // not in the cockpit view (its draws there are the cockpit's)
    const auto scorchMarker = [](u32 v) {
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | v);
    };
    u32 scorchSlot = 0;
    const bool scorched = !playmode::cockpitView() && scorch::drawBeginObject(c.r[3], scorchSlot);
    if (scorched) scorchMarker(gfx::kScorchMagic | scorchSlot);
    gfn::CraftDraw_orig(c);
    if (scorched) scorchMarker(gfx::kScorchEnd);
    terrain::craftWobbleEnd();
    weather::craftDrawEnd();
}

// CraftAutoRollRate 0x7FC41E50 (craft r3 -> f1; vt +0x1D0, from CraftSteerUpdate? while CraftAutoRollCheck?
// says the craft rolls back to level): -(bank +0x448) * the craft's config +0xD4 (2). Mouse aim eases it in
// when it lets go of the stick to level the craft (mouse::levelEase; 2026-12-03: smoother levelling)
void hle_CraftAutoRollRate(Ctx& c) {
    const u32 craft = c.r[3];
    const float bank = float(s2d(rd32(craft + 0x448)));
    const float gain = float(s2d(rd32(rd32(craft + 0x37C) + 0xD4)));
    c.f[1] = c.ps1[1] = rsingle(-bank * gain * mouse::levelEase());
}

void hle_LaserAutoAim(Ctx& c) {
    float aim[3], maxTurn;
    if (mouse::gunTarget(aim, maxTurn)) {
        const u32 target = (c.r[1] - 0x200) & ~7u;  // (MtxTurnToward's own frame is 0x50 under r1)
        for (int i = 0; i < 3; i++) wr32(target + 0x24 + u32(i) * 4, d2s(aim[i]));
        c.r[4] = target;
        c.f[1] = c.ps1[1] = rsingle(maxTurn);
        gfn::MtxTurnToward(c);
        c.r[3] = 1;
        return;
    }
    if (!settings::get().autoAim) {
        c.r[3] = 0;
        return;
    }
    gfn::LaserAutoAim_orig(c);
}

// Cutscene movies: CutsceneVideoDraw (0x7FD68C54) draws a movie object's quad (the Death Star's
// explosion at the end of mission 1, the capital ship's in the Factor 5 intro), placed in the 3D
// scene to cover the game's own view with a margin. Widescreen showed the scene past its edges
// (7% at each side of the intro's at 2.12:1); the bridge (gfx/gx_bridge.cpp, fillScreen)
// stretches draws inside this bracket out to the screen's edges.
void hle_CutsceneVideoDraw(Ctx& c) {
    gatherBp(0x7E5C5211);
    ORIG(CutsceneVideoDraw)(c);
    gatherBp(0x7E5C5210);
}

// Infinite lives (settings): LoseLife (0x7FD7648C) decrements the lives byte at 0x800962EE
// (3 ships at a mission start; at 1 it ends the game instead: 0x800962EF = 0x21, mode 6) and
// returns 1. With the cheat it reports the life lost without taking it.
void hle_LoseLife(Ctx& c) {
    // (a custom level being played never loses one either: a death respawns at its player start; play_mode.cpp)
    if ((cheats::infiniteLives() || playmode::keepLives()) && rd8(gaddr::kScreenByte) != 0x21) {
        c.r[3] = 1;
        return;
    }
    if (coop::lifeLost()) {
        c.r[3] = 1;
        return;
    }
    ORIG(LoseLife)(c);
}

// --- Passcodes and unlocks --------------------------------------------------------------------
// The game's progress block (0x7FE1C4A0, bss in its VM; saved to the memory card: +0 = 1 asks for
// a save, +2 the current pilot, pilot records of 288 bytes after it) keeps two flag words that
// the Options > Passcodes screen sets (0x7FD6D4A0: the 8 characters, zero-padded to 1 KiB, go
// through SHA-1 1000 times - each digest written back into the buffer after the code - and the
// result is looked up in a table of 71 digests at 0x7FDE2350; verified with THATSME!, ?INSIDER,
// BLAHBLAH, EXHIBIT!, COMPOSER, LIONHEAD, U!?!VWZC + GIVEITUP, !??QWTTJ + CLASSIC, ...):
//   +0x658 unlocks (SetUnlockFlag 0x7FD588C0: progress r3, mask r4, on r5): 0x1 credits, 0x2 the
//     documentary ("making of"), 0x8 audio commentary, 0x10 art gallery, 0x20 music hall,
//     0x40 ace mode (Options > Special Features shows each, 0x7FD70188), 0x100 / 0x200
//     commentary / ace mode switched on there; 0x400..0x40000 and 0x200000 the craft codes
//     (read only by CraftMask, below). Indices 1-7 of the table set bits 0x1..0x40.
//   +0x654 cheats (SetCheatFlag 0x7FD58914): 0x1 every main mission open (0x7FD7F9C0 ORs
//     0x7FF into the pilot's mission masks), 0x10000..0x100000 the five bonus missions (each
//     once the main mission before it is open), 0x2 every tech upgrade at its best (UpgradeLevel
//     0x7FD57FF0 returns 3), 0x8 infinite lives (LoseLife), 0x8000 black and white (LIONHEAD,
//     a toggle; the renderer's frame setup 0x7FD34978), 0x10..0x4000 single upgrade levels,
//     0x200000 a developer test mode (test textures: left out).
// Both setters mark the block for saving unless the mask only holds bits the game does not
// keep (cheats 0x8 / 0x8000, unlock 0x200000). The menu's rows set and clear the same bits
// (applied from the per-frame update, an ordinary guest call: the block's VM page can fault in
// there), so they end up in the game's save as if the codes had been entered.
namespace {
// a menus\text text that stays where it is (for const char* fields read on another thread): one copy per language and key
const char* stableText(const char* key) {
    static std::mutex mu;
    static std::map<std::string, std::string> texts;  // "<language>\n<key>" -> text (never erased: pointers stay valid)
    const std::string id = lang::code() + "\n" + key;
    std::lock_guard lk(mu);
    auto it = texts.find(id);
    if (it == texts.end()) it = texts.emplace(id, lang::text(key)).first;
    return it->second.c_str();
}
#define kProgress GA(0x7FE1C4A0u)
#define kCheatFlags (kProgress + 0x654)
#define kUnlockFlags (kProgress + 0x658)
constexpr u32 kCraftCodeBits = 0x0007FC00u | 0x00200000u;  // the craft passcodes' unlock bits
struct Unlock {
    const char* name;
    const char* help;
    int word;  // 0 cheats (+0x654), 1 unlocks (+0x658)
    u32 mask;
    bool saved;
};
// name / help: menus\text keys (unlocks::name / help give the text)
const Unlock kUnlocks[unlocks::Count] = {
    {"CHEAT_UNLOCK_ALL_MISSIONS", "CHEAT_UNLOCK_ALL_MISSIONS_HELP", 0, 0x001F0001u, true},
    {"CHEAT_UNLOCK_ALL_TECH", "CHEAT_UNLOCK_ALL_TECH_HELP", 0, 0x2u, true},
    {"CHEAT_UNLOCK_ACE_MODE", "CHEAT_UNLOCK_ACE_MODE_HELP", 1, 0x40u, true},
    {"CHEAT_UNLOCK_ART_GALLERY", "CHEAT_UNLOCK_ART_GALLERY_HELP", 1, 0x10u, true},
    {"CHEAT_UNLOCK_MUSIC_HALL", "CHEAT_UNLOCK_MUSIC_HALL_HELP", 1, 0x20u, true},
    {"CHEAT_UNLOCK_DOCUMENTARY", "CHEAT_UNLOCK_DOCUMENTARY_HELP", 1, 0x2u, true},
    {"CHEAT_UNLOCK_COMMENTARY", "CHEAT_UNLOCK_COMMENTARY_HELP", 1, 0x8u, true},
    {"CHEAT_UNLOCK_CREDITS", "CHEAT_UNLOCK_CREDITS_HELP", 1, 0x1u, true},
    {"CHEAT_UNLOCK_BLACK_WHITE", "CHEAT_UNLOCK_BLACK_WHITE_HELP", 0, 0x8000u, false},
};
std::atomic<u32> s_flagsSeen[2];       // the words as last read by the game's frame update
std::atomic<bool> s_flagsKnown{false};
std::atomic<u32> s_setBits[2], s_clearBits[2];  // asked for by the menu, not applied yet
}  // namespace

// --- Retry mission (issue #68) ----------------------------------------------------------------
// The game offers REPLAY MISSION only on its failure screen (screen 29, set up by 0x7FD73DAC; the
// choice 0x7FD74C5C -> 0x7FD6BCF0(screen, 27, 1) -> 0x7FD73690): that puts mission mode next
// (game object 0x7FDE8000 +0x254 = 3) with the mission (+0x258) and its start point (+0x25C: a
// checkpoint, or the day or night of missions 0 and 7 from the console's clock, 0x7FD8057C). The
// pause menu's ABORT MISSION writes +0x254 = 2 (the menus), +0x270 = 1 (aborted: no results) and
// +0x21A = 1 (the mission ends). Mission mode (MissionStart 0x7FC002C0) then ends: +0x254 3 -> 7
// (the results screen, by +0x271, "won" unless the mission failed: as 3 it played the ending
// after Strike at the Core), 4 -> 3 with start point 0 (its own restart), anything else stays.
// Retry is ABORT with mode 4: MissionStart runs again, takes the mission from +0x258 and the start
// point from +0x25C (hle_MissionStart puts this attempt's back), clears +0x270 / +0x271 / +0x21A
// and gives 3 lives. The start point is the one the attempt began with, noted as MissionStart is
// entered (kRetryNote, in memory the save states keep): within a mission of several parts (the Maw,
// Ison Corridor) MissionStart raises +0x230 itself for each next part, and Retry with that one
// restarted the part, with the stats at zero (issue #108). Found with R2_LOGFN on 0x7FD6BCF0 and R2_WATCH on the game object while
// choosing REPLAY and ABORT (Strike at the Core), then reading MissionStart's generated code.
namespace {
std::atomic<bool> s_retryRequest{false};
std::atomic<bool> s_retryOffered{false};  // a mission is being played (mission::retryAvailable)
s64 s_retryStart = -1;  // the start point MissionStart gets back (hle_MissionStart), -1 none
std::atomic<u16> s_retryButtons{0};  // START for the pause screen (port 1, with mouseMenuPadButtons)
// the attempt being played: "RTRY", its mission, the start point it began with
constexpr u32 kRetryNote = kPortScratch + 0x7F0, kRetryMagic = 0x52545259;
}  // namespace

void hle_MissionStart(Ctx& c) {
    if (s_retryStart >= 0 && rd32(GA(0x7FDE8254u)) == 3) {
        wr32(GA(0x7FDE825Cu), u32(s_retryStart));
        logf("game", "retry mission: mission %u starts again (start point %u)", rd32(GA(0x7FDE8258u)), u32(s_retryStart));
    }
    s_retryStart = -1;
    coop::missionStart();
    wr32(kRetryNote, kRetryMagic);
    wr32(kRetryNote + 4, rd32(GA(0x7FDE8258u)));
    wr32(kRetryNote + 8, rd32(GA(0x7FDE825Cu)));
    if (cmission::missionStart(c)) return;  // (a custom mission: custom_mission.cpp)
    ORIG(MissionStart)(c);
}

// The start point this attempt began with. A state saved by a version without the note: the first
// one, but for missions 0 and 7 (their start points are the time of day, MissionStart never raises
// them) and 10 (2 is a checkpoint of the game's own).
static u32 attemptStart(u32 mission) {
    if (rd32(kRetryNote) == kRetryMagic && rd32(kRetryNote + 4) == mission) return rd32(kRetryNote + 8);
    const u32 now = rd32(GA(0x7FDE8230u));
    return mission == 0 || mission == 7 || (mission == 10 && now == 2) ? now : 0;
}

static void retryFrame(u32 craft, bool cinematic) {
    // mission mode (+0x254 = 3; 0x800962EF 5 is the attract demo), the player's craft in it, not
    // ending, not in a cutscene or the port's skip of one
    const bool inMission = rd32(GA(0x7FDE8254u)) == 3 && rd8(GA(0x800962EFu)) != 5 && craft && !cinematic && !s_sceneSkipArmed &&
                           rd8(GA(0x7FDE821Au)) == 0;
    s_retryOffered.store(inMission, std::memory_order_relaxed);
    static int pressFrames = 0;
    if (pressFrames > 0 && --pressFrames == 0) s_retryButtons.store(0, std::memory_order_relaxed);
    // R2_RETRY_TEST=<seconds> (tests): Retry mission once the mission has been flown that long (frames
    // at 60 Hz)
    if (static const char* t = getenv("R2_RETRY_TEST"); t && *t) {
        static int frames = 0;
        if (inMission && ++frames == int(atof(t) * 60.0)) {
            logf("test", "R2_RETRY_TEST: retry mission after %s s of flight", t);
            s_retryRequest.store(true);
        }
    }
    // The game's pause screen ends a mission only from its own ABORT (its fade timer, inside its
    // loop): paused, Retry first presses START for the player (the pause screen's resume), then ends
    // the mission once it plays again.
    static bool pending = false;
    static int waited = 0;
    if (s_retryRequest.exchange(false)) pending = true, waited = 0;
    if (!pending) return;
    const bool paused = rd32(GA(0x7FDE8668u)) == 2;  // GameState: 2 paused
    if (paused || (!inMission && waited > 0 && waited < 240)) {
        if (paused && waited % 40 == 0) {
            if (waited == 0) logf("game", "retry mission: the game is paused, START resumes it first");
            s_retryButtons.store(0x1000, std::memory_order_relaxed);  // PAD_BUTTON_START
            pressFrames = 3;
        }
        if (++waited >= 240) {
            logf("game", "retry mission: the pause screen did not close (a page of it open?), nothing done");
            pending = false;
        }
        return;
    }
    pending = false;
    if (!inMission) {
        logf("game", "retry mission: not in a mission now, nothing done");
        return;
    }
    const u32 mission = rd32(GA(0x7FDE822Cu)), start = attemptStart(mission);
    wr32(GA(0x7FDE8258u), mission);
    s_retryStart = start;
    wr32(GA(0x7FDE8254u), 4);  // mission mode's own restart (3 would show the results)
    wr8(GA(0x7FDE8270u), 1);   // aborted: no results, nothing recorded
    wr8(GA(0x7FDE821Au), 1);   // the mission ends
    logf("game", "retry mission: mission %u (began at start point %u, now at %u) ends as ABORT MISSION does", mission, start,
         rd32(GA(0x7FDE8230u)));
}

// --- Refund bonus missions (issue #66) ---------------------------------------------------------
// Points: the pilot record (progress block 0x7FE1C4A0 + [+2] * 288) +0x48, u16. The results
// (0x7FD73A20) add a medal's points when it improves (bronze 3, silver 6, gold 10; the medal byte
// at record +0x0C + mission: 0 never played, 1 completed, 2 bronze, 3 silver, 4 gold - recorded by
// 0x7FD57D50). SELECT MISSION (the briefing room, 0x7FD806C0) keeps a state table at 0x7FDE6990:
// two rows (main, bonus) of 13 entries {u32 state, u8 mission, u8 cost, u8 slot, u8}; the bonus
// row's purchasable missions cost 20 / 30 / 30 / 40 / 20. Buying (0x7FD81200): points -= cost,
// state 3, then 0x7FD7F870 turns the table into the record's masks (+0x40 bit: state 3, open;
// +0x44 bit: state 2, offered for purchase; bits 0-12 main row, 16-28 bonus row) and 0x7FD57F7C
// stores them; entering the screen, 0x7FD7F6F0 rebuilds the table from the masks. A refund gives
// each bought bonus mission back its cost, takes off what its own medal earned, erases that medal
// (as the issue asks: craft unlocked by medals follow the game's own rules from then on), and
// puts it back on sale (+0x40 bit cleared, +0x44 bit set, table state 3 -> 2). Bonus missions
// opened by passcode (cheat flags +0x654 0x10000-0x100000) cost nothing: then no refund. Found
// from the briefing room's generated code (the "Purchasing" path and the masks' helpers).
namespace {
std::atomic<bool> s_refundRequest{false};
std::mutex s_refundMutex;
std::string s_refundResult;  // shown by the menu (mission::refundResult)
}  // namespace

static void refundFrame() {
    // R2_REFUND_TEST=<seconds> (tests): the refund once, that long after the game's first frame (60 Hz frames)
    if (static const char* t = getenv("R2_REFUND_TEST"); t && *t) {
        static int frames = 0;
        if (++frames == int(atof(t) * 60.0)) {
            logf("test", "R2_REFUND_TEST: refund bonus missions");
            s_refundRequest.store(true);
        }
    }
    if (!s_refundRequest.exchange(false)) return;
    std::string result;
    const u32 prog = GA(0x7FE1C4A0u);
    if (rd32(GA(0x7FDE8254u)) == 3) {
        result = lang::text("ENG_REFUND_IN_MISSION");
    } else if (rd32(prog + 0x654) & 0x1F0000u) {
        result = lang::text("ENG_REFUND_BY_PASSCODE");
    } else {
        const u32 pilot = prog + rd8(prog + 2) * 288;
        u32 open = rd32(pilot + 0x40), offered = rd32(pilot + 0x44);
        int points = rd16(pilot + 0x48), refunded = 0, back = 0, medalPoints = 0;
        const u32 row = GA(0x7FDE6990u) + 104;  // the bonus row
        for (u32 col = 0; col < 13; col++) {
            const u32 e = row + col * 8;
            const u32 missionId = rd8(e + 4), cost = rd8(e + 5);
            const u32 bit = 1u << (16 + col);
            if (missionId == 0xFF || cost == 0 || !(open & bit)) continue;
            const u32 medal = rd8(pilot + 0x0C + missionId);
            const int earned = medal == 2 ? 3 : medal == 3 ? 6 : medal == 4 ? 10 : 0;
            back += int(cost);
            medalPoints += earned;
            refunded++;
            open &= ~bit;
            offered |= bit;
            wr8(pilot + 0x0C + missionId, 0);
            if (rd32(e) == 3) wr32(e, 2);
            logf("game", "refund: bonus mission %u (column %u): %u points back, medal %u (%d points) erased", missionId, col, cost,
                 medal, earned);
        }
        if (!refunded) {
            result = lang::text("ENG_REFUND_NONE");
        } else {
            points = std::max(points + back - medalPoints, 0);
            wr32(pilot + 0x40, open);
            wr32(pilot + 0x44, offered);
            wr16(pilot + 0x48, u16(points));
            wr8(prog, 1);  // (dirty: the game saves it to the memory card)
            result = lang::text(refunded == 1 ? "ENG_REFUND_DONE_ONE" : "ENG_REFUND_DONE",
                                {std::to_string(refunded), std::to_string(back), std::to_string(medalPoints), std::to_string(points)});
        }
    }
    logf("game", "refund bonus missions: %s", result.c_str());
    std::lock_guard lk(s_refundMutex);
    s_refundResult = result;
}

// --- Pull back to the objective (setting objectivePull; discussion #104) -------------------------
// Two script actions (ScriptRun 0x7FC94678 -> 0x7FC96968) give the player's craft a home: an object
// (craft +0x644) and a distance (+0x648; 0: the object's own size). Past it the craft's update
// (0x7FC36D38) has 0x7FC41FA4 (vtable +0x1D8) turn the craft toward that object a little every
// frame - in the missions that set one, Raid on Bespin with each new platform. The update does so
// only while the craft's byte +0x6FF is set; the game sets it when the craft is made (0x7FC2FC6C)
// and never clears it. The option off clears it, so the game's own code leaves the craft alone.
static void objectivePullFrame(u32 craft) {
    if (!craft) return;
    const u8 want = settings::get().objectivePull ? 1 : 0;
    if (rd8(craft + 0x6FF) != want) wr8(craft + 0x6FF, want);
    static u32 lastHome = 0, lastFar = 0;
    const u32 home = rd32(craft + 0x644), far = rd32(craft + 0x648);
    // R2_PULL_LOG=1 (tests): twice a second how far home is, how much of that ahead (negative: behind),
    // and whether the pull steers (craft +0x378 bit 0x400; +0x704 the wait after the last input)
    if (static const bool log = envFlag("R2_PULL_LOG"); log && home) {
        static u64 last = 0;
        if (const u64 tb = tbNow(); tb - last > kTbClock / 2) {
            last = tb;
            double d[3], len = 0, ahead = 0;
            for (u32 i = 0; i < 3; i++) {
                d[i] = s2d(rd32(home + 0xA8 + i * 4)) - s2d(rd32(craft + 0xA8 + i * 4));
                len += d[i] * d[i], ahead += d[i] * s2d(rd32(craft + 0x9C + i * 4));
            }
            logf("pull", "home %08X %.0f units away (%.0f ahead), limit %.0f, steering %d, wait %.1f s", home, std::sqrt(len), ahead,
                 s2d(far), (rd32(craft + 0x378) & 0x400) != 0, s2d(rd32(craft + 0x704)));
        }
    }
    if (home == lastHome && far == lastFar) return;
    lastHome = home, lastFar = far;
    if (home)
        logf("game", "the mission pulls the craft back to object %08X past %.0f units (0: its size)%s", home, s2d(far),
             want ? "" : ": switched off (objective_pull=0)");
}

namespace mission {
bool retryAvailable() { return s_retryOffered.load(std::memory_order_relaxed); }
void retry() { s_retryRequest.store(true); }
void refundBonusMissions() {
    {
        std::lock_guard lk(s_refundMutex);
        s_refundResult.clear();
    }
    s_refundRequest.store(true);
}
std::string refundResult() {
    std::lock_guard lk(s_refundMutex);
    return s_refundResult;
}
}  // namespace mission

namespace unlocks {
const char* name(int i) { return i >= 0 && i < Count ? stableText(kUnlocks[i].name) : ""; }
const char* help(int i) { return i >= 0 && i < Count ? stableText(kUnlocks[i].help) : ""; }
int state(int i) {
    if (i < 0 || i >= Count || !s_flagsKnown.load(std::memory_order_relaxed)) return -1;
    const Unlock& u = kUnlocks[i];
    return (s_flagsSeen[u.word].load(std::memory_order_relaxed) & u.mask) == u.mask;
}
void set(int i, bool on) {
    if (i < 0 || i >= Count) return;
    const Unlock& u = kUnlocks[i];
    (on ? s_setBits : s_clearBits)[u.word].fetch_or(u.mask);
    (on ? s_clearBits : s_setBits)[u.word].fetch_and(~u.mask);
    // shown at once (the game's frame update confirms it)
    s_flagsSeen[u.word].store(on ? s_flagsSeen[u.word].load() | u.mask : s_flagsSeen[u.word].load() & ~u.mask);
}
}  // namespace unlocks

// From GameFrameDelta (every mode loop's frame update): the menu's changes go in, the words come out.
static void unlocksFrame() {
    // R2_UNLOCKS=<seconds>:all or <seconds>:<item numbers> (unlocks::Item, comma-separated):
    // switched on that long after the start (tests of the menu's rows; the game loads its save
    // from the card at boot, over anything set before)
    static const char* env = getenv("R2_UNLOCKS");
    static const u64 envStart = tbNow();
    if (env && double(tbNow() - envStart) / double(kTbClock) >= atof(env)) {
        const char* list = strchr(env, ':') ? strchr(env, ':') + 1 : env;
        const std::string l = std::string(",") + list + ",";
        for (int i = 0; i < unlocks::Count; i++)
            if (!strcmp(list, "all") || l.find("," + std::to_string(i) + ",") != std::string::npos) unlocks::set(i, true);
        env = nullptr;
    }
    const u32 addr[2] = {kCheatFlags, kUnlockFlags};
    for (int w = 0; w < 2; w++) {
        const u32 on = s_setBits[w].exchange(0), off = s_clearBits[w].exchange(0);
        if (on | off) {
            const u32 v = rd32(addr[w]), nv = (v | on) & ~off;
            if (nv != v) {
                wr32(addr[w], nv);
                bool saved = false;
                for (const Unlock& u : kUnlocks)
                    if (u.word == w && ((v ^ nv) & u.mask) && u.saved) saved = true;
                if (saved) wr8(kProgress, 1);  // as the game's setters do: the front end saves it
                for (const Unlock& u : kUnlocks)
                    if (u.word == w && ((v ^ nv) & u.mask))
                        logf("unlock", "%s %s%s", u.name, (nv & u.mask) == u.mask ? "on" : "off",
                             u.saved ? " (kept in the game's save)" : "");
            }
        }
        s_flagsSeen[w].store(rd32(addr[w]), std::memory_order_relaxed);
    }
    s_flagsKnown.store(true, std::memory_order_relaxed);
}

// All craft (settings): CraftMask (0x7FCB9544; mission r3, game mode r4) builds the hangar's
// craft for a mission from the craft passcodes' unlock bits (+0x658: 0x400 .. 0x40000, 0x200000;
// copied to a mask at r13-19980) and the pilot's medals (AllMissionsMedal 0x7FCB9458: every
// main (r3 = 0) or every (r3 = 1) mission at medal level r4 or better; MissionMedal 0x7FCB94E4:
// mission r3 at level r4 - both only called by the craft code, 0x7FCB9458..0x7FCB9FB4). With the
// cheat both answer yes and the craft bits are set for the call only: every craft the game lets
// a mission have, nothing written to the save. Its per-mission rules (the snowspeeder only on
// Hoth's surface, ...) stay the game's.
void hle_CraftMask(Ctx& c) {
    const u32 mission = c.r[3];
    const bool all = cheats::allCraft();
    const u32 v = all ? rd32(kUnlockFlags) : 0, add = all ? kCraftCodeBits & ~v : 0;
    if (add) wr32(kUnlockFlags, v | add);
    ORIG(CraftMask)(c);
    if (add) wr32(kUnlockFlags, rd32(kUnlockFlags) & ~add);
    static u32 lastMission = ~0u, lastMask = ~0u;
    if (mission != lastMission || c.r[3] != lastMask) {
        lastMission = mission;
        lastMask = c.r[3];
        logf("craft", "mission %u: craft %04X%s", mission, c.r[3], all ? " (all craft)" : "");
    }
}
void hle_AllMissionsMedal(Ctx& c) {
    if (cheats::allCraft()) {
        c.r[3] = 1;
        return;
    }
    ORIG(AllMissionsMedal)(c);
}
void hle_MissionMedal(Ctx& c) {
    if (cheats::allCraft()) {
        c.r[3] = 1;
        return;
    }
    ORIG(MissionMedal)(c);
}

// Invincibility (settings): CraftDestroy (0x7FC3E528, a method every craft class shares) starts
// a craft's explosion - whatever destroyed it, shots or a crash. The player's craft
// (0x7FDEFE14) is spared.
void hle_CraftDestroy(Ctx& c) {
    if (cheats::invincible() && c.r[3] == rd32(gaddr::kPlayer)) return;
    if (coop::isPartner(c.r[3])) return;  // (online co-op: the partner's craft dies in their own game)
    track::noteCraftDestroy(c.r[3]);
    gfn::CraftDestroy_orig(c);
}

// Infinite bombs: WeaponInit (0x7FC396D4) sets up each weapon of a craft - count (+0) and
// maximum (+4) from the craft's data, the weapon slot at +0x520. Weapon objects sit at a
// different place in each craft class (inside it or behind a pointer), so they are recorded
// here as the game initializes them. The player's secondary weapons are given back what they
// fire right away (WeaponUpdate, below) and topped up every frame (missions can also restore a
// count from a checkpoint); unlimited weapons have a maximum of 0 and are left alone.
//
// Death Star Attack fails ("You have no proton torpedoes left to fire at the exhaust port")
// from its mission script once the torpedo count runs out; the count has to stay up in every
// state the craft flies in, the trench run included, not only in free flight (+0x370 = 0).
struct WeaponRec {
    u32 craft, weapon, slot, max;
};
static std::vector<WeaponRec> s_weapons;

void hle_WeaponInit(Ctx& c) {
    const u32 weapon = c.r[3], craft = c.r[4], slot = c.r[5];
    ORIG(WeaponInit)(c);
    track::noteCraft(craft, "WeaponInit");
    if (ext::weaponInit) ext::weaponInit(craft, weapon, slot);
    lua::player::noteWeapon(craft, weapon);  // player.get_ammo / set_ammo (lua_player.cpp)
    const u32 max = rd32(weapon + 4);
    for (WeaponRec& w : s_weapons)
        if (w.weapon == weapon) {  // re-initialized (respawn), or memory reused by another craft
            w = {craft, weapon, slot, max};
            return;
        }
    if (s_weapons.size() >= 1024) s_weapons.erase(s_weapons.begin(), s_weapons.begin() + 512);
    s_weapons.push_back({craft, weapon, slot, max});
}

// fill one of the player craft's recorded weapons (a mission may have set a new maximum)
static void refill(WeaponRec& w) {
    if (w.max == 0 || rd32(w.weapon + 0x520) != w.slot) return;  // unlimited, or no longer this weapon
    const u32 max = rd32(w.weapon + 4);
    if (max == 0 || max > 999) return;
    w.max = max;
    const s32 count = s32(rd32(w.weapon));
    if (count >= 0 && count < s32(max)) wr32(w.weapon, max);  // (-1: unlimited already)
}

static void keepAmmo() {
    if (!cheats::infiniteAmmo()) return;
    const u32 craft = playerCraft();
    if (!craft) return;
    for (WeaponRec& w : s_weapons)
        if (w.craft == craft) refill(w);
}

// locking_rocket.cpp (RS hold-to-lock missiles): the craft's secondary weapon (count +0, maximum +4, slot +0x520), the
// latest recorded one of it with a maximum of 1-999 still in its slot; 0 none
u32 playerSecondaryWeapon(u32 craft) {
    if (!craft) return 0;
    for (auto it = s_weapons.rbegin(); it != s_weapons.rend(); ++it) {
        if (it->craft != craft || rd32(it->weapon + 0x520) != it->slot) continue;
        const u32 max = rd32(it->weapon + 4);
        if (max > 0 && max < 1000) return it->weapon;
    }
    return 0;
}

// WeaponUpdate (0x7FC39F24, weapon r3, craft r4): a weapon's update, which fires it on the
// trigger and takes one from its count. The player's shot is given back before anything (HUD,
// mission script) reads the count.
void hle_WeaponUpdate(Ctx& c) {
    const u32 weapon = c.r[3], craft = c.r[4];
    ORIG(WeaponUpdate)(c);
    if (!cheats::infiniteAmmo() || !craft || craft != playerCraft()) return;
    for (WeaponRec& w : s_weapons)
        if (w.weapon == weapon && w.craft == craft) {
            refill(w);
            break;
        }
}

// ...and its health (craft +0x6F4, a float: 180 for the X-wing) is kept full, so the HUD ring
// stays green. Only for an object whose vtable (+0x80) has CraftDestroy: 0x7FDEFE14 points
// at other things outside missions.
// The full value is what the craft has when it starts flying (state +0x370 = 0: the game fills it
// at a spawn and a respawn); while the craft is being set up the field holds other things, and
// keeping one of those (more than full) made the HUD's health ring vanish.
static u32 s_healthCraft = 0;  // keepHealth's craft and its full health
static float s_healthFull = 0.f;
static bool s_healthFlying = false;
static void keepHealth() {
    u32& craft = s_healthCraft;
    float& full = s_healthFull;
    bool& flyingBefore = s_healthFlying;
    const u32 p = cheats::invincible() ? playerCraft() : 0;
    if (p != craft) {
        craft = p;
        full = 0.f;
        flyingBefore = false;
    }
    if (!craft) return;
    const bool flying = rd32(craft + 0x370) == 0;
    const float h = float(s2d(rd32(craft + 0x6F4)));
    if (!flying) {
        flyingBefore = false;
        return;
    }
    if (!flyingBefore || full <= 0.f) {
        flyingBefore = true;
        full = h > 0.f && h <= 100000.f ? h : 0.f;
        return;
    }
    if (h < full) wr32(craft + 0x6F4, d2s(full));
}

// Debugging: R2_CRAFT_DIFF=<len hex>[,<deref offset hex>...]: every frame, compare the player
// craft object's first <len> bytes (or those of objects it points to at the given offsets)
// with the previous frame and log bytes/halfwords/words that drop by exactly 1 from a small
// value (ammo counters); fields that keep changing are muted after 8 reports.
static void craftDiffProbe() {
    static const char* spec = getenv("R2_CRAFT_DIFF");
    if (!spec) return;
    static u32 len = 0;
    static std::vector<s32> derefs;
    if (!len) {
        char* end;
        len = u32(strtoul(spec, &end, 16)) & ~3u;
        while (*end == ',') derefs.push_back(s32(strtol(end + 1, &end, 16)));
        if (derefs.empty()) derefs.push_back(-1);
    }
    const u32 craft = playerCraft();
    static std::vector<std::vector<u8>> prev;
    static std::vector<u32> prevBase;
    static std::unordered_map<u64, int> reports;
    prev.resize(derefs.size());
    prevBase.resize(derefs.size());
    for (size_t d = 0; d < derefs.size(); d++) {
        u32 base = craft;
        if (craft && derefs[d] >= 0) {
            base = rd32(craft + u32(derefs[d]));
            if ((base >> 24) != 0x80 && (base >> 24) != 0x81 && (base >> 24) != 0x7F) base = 0;
        }
        std::vector<u8> cur;
        if (base) {
            cur.resize(len);
            for (u32 o = 0; o < len; o += 4) {
                const u32 w = rd32(base + o);
                cur[o] = u8(w >> 24), cur[o + 1] = u8(w >> 16), cur[o + 2] = u8(w >> 8), cur[o + 3] = u8(w);
            }
        }
        if (base && base == prevBase[d] && prev[d].size() == len) {
            for (u32 o = 0; o < len; o++) {
                for (u32 size : {1u, 2u, 4u}) {
                    if (o % size) continue;
                    u32 a = 0, b = 0;
                    for (u32 i = 0; i < size; i++) a = a << 8 | prev[d][o + i], b = b << 8 | cur[o + i];
                    if (a >= 1 && a <= 255 && b == a - 1) {
                        const u64 key = (u64(d) << 40) | (u64(o) << 8) | size;
                        if (reports[key]++ < 8)
                            logf("diff", "craft %08X (%s+%X) +%03X size %u: %u -> %u", base, derefs[d] < 0 ? "obj" : "ptr",
                                 derefs[d] < 0 ? 0 : derefs[d], o, size, a, b);
                    }
                }
            }
        }
        prev[d] = std::move(cur);
        prevBase[d] = base;
    }
}


}  // namespace rt

// --- save states ----------------------------------------------------------------------------
#include "savestate.h"
namespace rt {
void hleSaveState(state::Writer& w) {
    w.section("HLE ");
    w.vec(s_weapons);
    for (const auto& t : s_portTables) w.pod(t.block), w.pod(t.size);  // (their data: memory.cpp)
    w.pod(s_tileListRecords), w.pod(s_heightRowsExtra);
    // the heap extension's blocks (their data: memory.cpp, with MEM1)
    std::vector<ExtCell> cells;
    for (const auto* m : {&s_extFree, &s_extUsed}) {
        cells.clear();
        for (const auto& [cell, size] : *m) cells.push_back({cell, size});
        w.vec(cells);
    }
    w.pod(s_extInUse), w.pod(s_extPeak);
    soundmem::saveState(w);
}

void hleLoadState(state::Reader& r) {
    r.section("HLE ");
    r.vec(s_weapons);
    for (auto& t : s_portTables) r.pod(t.block), r.pod(t.size);
    r.pod(s_tileListRecords), r.pod(s_heightRowsExtra);
    std::vector<ExtCell> cells;
    for (auto* m : {&s_extFree, &s_extUsed}) {
        r.vec(cells);
        m->clear();
        for (const auto& e : cells) (*m)[e.cell] = e.size;
    }
    // (a state from before the reserved room: its free space ends where that starts)
    for (auto it = s_extFree.begin(); it != s_extFree.end();) {
        if (it->first >= kExtReserved) it = s_extFree.erase(it);
        else it->second = std::min(it->second, kExtReserved - it->first), ++it;
    }
    r.pod(s_extInUse), r.pod(s_extPeak);
    soundmem::loadState(r);
}

// ---- From ZeDctr's Red Two Plus fork (github.com/ZeDctr/red_two_plus) ---------------------------
// The documentary / teaser player's speed, seeking and pause menu, the memory card's first save,
// pausing the audio commentary and the mouse in the game's own menus. These hooks call the game's
// own text, sound and menu code.
namespace {
// A hook calling the game's functions gives them a frame of their own on the guest stack (a
// callee stores its LR at 4(r1)) and afterwards puts back the registers they may change (r0,
// r3-r12, f0-f13, CR, CTR, XER): a hook that goes on to the original function passes it its own
// arguments, and GameFrameDelta's result stays in f1.
struct GuestFrame {
    Ctx& c;
    u32 sp, lr, ctr, so, ov, ca;
    u32 gpr[13];
    double fpr[14], ps[14];
    u8 cr[8];
    explicit GuestFrame(Ctx& c) : c(c), sp(c.r[1]), lr(c.lr), ctr(c.ctr), so(c.so), ov(c.ov), ca(c.ca) {
        memcpy(gpr, c.r, sizeof gpr);
        memcpy(fpr, c.f, sizeof fpr);
        memcpy(ps, c.ps1, sizeof ps);
        memcpy(cr, c.cr, sizeof cr);
        wr32(sp - 0x20u, sp);  // back chain
        c.r[1] = sp - 0x20u;
    }
    ~GuestFrame() {
        const u32 r2 = c.r[2];
        memcpy(c.r, gpr, sizeof gpr);
        c.r[1] = sp, c.r[2] = r2;
        memcpy(c.f, fpr, sizeof fpr);
        memcpy(c.ps1, ps, sizeof ps);
        memcpy(c.cr, cr, sizeof cr);
        c.lr = lr, c.ctr = ctr, c.so = so, c.ov = ov, c.ca = ca;
    }
};

// strings the game's text code points at, and the rectangle its bounds function fills (runtime.h
// kPortScratch: the port arena's last 4 KiB, saved in states)
constexpr u32 kScratchBox = kPortScratch;  // 4 floats
constexpr u32 kStrPaused = kPortScratch + 0x100;
constexpr u32 kStrContinue = kPortScratch + 0x110;
constexpr u32 kStrBack = kPortScratch + 0x128;

void writeGuestString(u32 addr, const char* s, u32 cap) {  // (cap: the room, the terminator included)
    u32 k = 0;
    for (; k + 1 < cap && s[k] != '\0'; k++) wr8(addr + k, u8(s[k]));
    wr8(addr + k, 0);
}

// The front end's text: a menu object (r13-0x4AB8; byte +0 = 0x26) keeps 70 text slots of 108
// bytes per page (+0x3B80 the first, +0x3BA4 how many are used, +0x3BA5 + page per page, page
// +0x3E) and the selection (+0x23, items from +0x25 to +0x24, +0x02 = 1 a row of items). Slot
// functions (slot r3): 0x7FD3E418 its text (r4: ASCII), 0x7FD3E9B8 shown (r4), 0x7FD3E9C0
// alignment (r4: 2 centered), 0x7FD3EA1C scale (f1), 0x7FD3E9D4 shadow (r4 on, f1 f2 offset, f3
// opacity), 0x7FD3EA00 color (r5-r8 RGBA), 0x7FD3EB1C its bounds (r4-r7: min x, max x, min y, max
// y). 0x7FD58DD8 looks up a string id (r3) and 0x7FD58EF0 sets a slot up from it (r3 string, r4
// slot, f1 f2 position). 0x7FD5123C plays a menu sound (r3: 0x1E5 move, 0x1E1 select).
}  // namespace

// ---- The documentary / teaser player (Options > Special Features) ------------------------------
// MovieUpdate (0x7FD8300C; player r3, dt f1) advances a Factor 5 .movie. Cutscenes pass the frame
// delta; the documentary / teaser screen (its call at 0x7FD71564) passes a fixed 1/60 s
// (r2-0x3144), so above 60 fps the video ran fast (2.4x at 144) and left its sound behind: there
// it gets the frame's delta (0x7FDE8288). The player also gets seeking (left / right: 5 s, held:
// repeats), a pause menu instead of A / B / START ending it (CONTINUE / BACK in the game's own
// font, through the text layer pass the screen otherwise skips; MovieEndDraw) and a progress bar
// (gfx/menu.cpp) while paused and for 2 s after a seek. Seeking needs each frame's place in the
// file: a thread walks the frame headers (each frame starts with the next one's size).
namespace {
#define kDocUpdateRet GA(0x7FD71568u)  // MovieUpdate's call in the documentary screen
#define kDocDrawRet GA(0x7FD712A4u)    // MovieEndDraw's call after its full-screen frame

struct MovieIndex {
    std::mutex mu;
    u32 discStart = 0;
    bool building = false, ready = false;
    std::vector<std::pair<u32, u32>> frames;  // (offset in the file, size) per frame
} s_movieIdx;

struct MovieUiState {
    std::mutex mu;
    u64 lastActiveTb = 0;
    bool paused = false;
    int pauseSel = 0;
    double curSec = 0.0, totalSec = 0.0;
    u64 lastActionTb = 0;
} s_movieUi;

bool s_moviePausedFlag = false;
u32 s_movieMenuObj = 0;
std::atomic<int> s_movieMouseHover{-1};
std::atomic<bool> s_movieMouseClick{false};
std::atomic<u64> s_fullscreenMovieTb{0};

void ensureMovieIndex(u32 discStart, u32 totalFrames, u32 firstOff, u32 firstSize) {
    {
        std::lock_guard lk(s_movieIdx.mu);
        if (s_movieIdx.discStart == discStart && (s_movieIdx.ready || s_movieIdx.building)) return;
        s_movieIdx.discStart = discStart;
        s_movieIdx.building = true;
        s_movieIdx.ready = false;
        s_movieIdx.frames.clear();
    }
    std::thread([discStart, totalFrames, firstOff, firstSize] {
        std::vector<std::pair<u32, u32>> idx;
        if (totalFrames > 0 && totalFrames < 1000000) {
            idx.reserve(totalFrames);
            u32 off = firstOff, sz = firstSize;
            for (u32 i = 0; i < totalFrames && sz >= 32; i++) {
                idx.emplace_back(off, sz);
                u8 h[4];
                if (!discRead(u64(discStart) + u64(off), h, 4)) break;
                off += sz;
                sz = u32(h[0]) << 24 | u32(h[1]) << 16 | u32(h[2]) << 8 | h[3];
            }
        }
        std::lock_guard lk(s_movieIdx.mu);
        if (s_movieIdx.discStart == discStart) {
            s_movieIdx.frames = std::move(idx);
            s_movieIdx.ready = !s_movieIdx.frames.empty();
            s_movieIdx.building = false;
            logf("movie", "%zu frames indexed for seeking", s_movieIdx.frames.size());
        }
    }).detach();
}

// the pause menu in the game's own font: text slots 10-12 of the screen's menu object
void movieNativeUi(Ctx& c, u32 menuObj, bool paused, int pauseSel) {
    if (menuObj < 0x7FC00000u || menuObj >= kGuestRamEnd) return;
    static u32 s_initMenuObj = 0;
    static u8 s_initPage = 0xFF;
    static int s_lastSel = -1;
    static bool s_lastPaused = false;
    const u8 page = u8(rd8(menuObj + 0x3E));
    const u32 slotBase = rd32(menuObj + 0x3B80);
    if (slotBase < 0x7FC00000u) return;
    s_movieMenuObj = menuObj;
    GuestFrame frame(c);
    if (s_initMenuObj != menuObj || s_initPage != page || rd8(menuObj + 0x3BA4) < 13) {
        s_initMenuObj = menuObj;
        s_initPage = page;
        s_lastSel = -1;
        s_lastPaused = !paused;
        // (the game's font: accents folded)
        writeGuestString(kStrPaused, lang::fold(lang::text("PAUSE_TITLE")).c_str(), kStrContinue - kStrPaused);
        writeGuestString(kStrContinue, lang::fold(lang::text("PAUSE_CONTINUE")).c_str(), kStrBack - kStrContinue);
        writeGuestString(kStrBack, lang::fold(lang::text("BACK")).c_str(), 0x40);
        c.r[3] = GA(0x7FDE3428u);  // (a string id of the front end's: the slots' template)
        dispatch(c, GA(0x7FD58DD8u));
        const u32 tmpl = c.r[3];
        const auto initSlot = [&](u32 idx, double x, double y, double scale, u32 str, u8 r, u8 g, u8 b) {
            const u32 slot = slotBase + idx * 108u;
            c.r[3] = tmpl, c.r[4] = slot, c.r[5] = 0;
            c.f[1] = c.ps1[1] = rsingle(x);
            c.f[2] = c.ps1[2] = rsingle(y);
            dispatch(c, GA(0x7FD58EF0u));
            wr32(rd32(menuObj + 0x4508) + idx * 4u, 0xFFFFFFFFu);  // (no menu row)
            c.r[3] = slot, c.r[4] = str;
            dispatch(c, GA(0x7FD3E418u));
            c.r[3] = slot, c.r[4] = 2;  // centered
            dispatch(c, GA(0x7FD3E9C0u));
            c.r[3] = slot;
            c.f[1] = c.ps1[1] = rsingle(scale);
            dispatch(c, GA(0x7FD3EA1Cu));
            c.r[3] = slot, c.r[4] = 1;  // the drop shadow of the game's own pause menu
            c.f[1] = c.ps1[1] = rsingle(2.0);
            c.f[2] = c.ps1[2] = rsingle(2.0);
            c.f[3] = c.ps1[3] = rsingle(0.75);
            dispatch(c, GA(0x7FD3E9D4u));
            c.r[3] = slot, c.r[4] = 0, c.r[5] = r, c.r[6] = g, c.r[7] = b, c.r[8] = 0xFF;
            dispatch(c, GA(0x7FD3EA00u));
            c.r[3] = slot, c.r[4] = 0;
            dispatch(c, GA(0x7FD3E9B8u));
        };
        initSlot(10, 320.0, 178.0, 0.85, kStrPaused, 0xFF, 0xE0, 0x60);
        initSlot(11, 320.0, 230.0, 0.62, kStrContinue, 0xFF, 0xFF, 0xFF);
        initSlot(12, 320.0, 264.0, 0.62, kStrBack, 0xFF, 0xFF, 0xFF);
        if (rd8(menuObj + 0x3BA4) < 13) {
            wr8(menuObj + 0x3BA4, 13);
            wr8(menuObj + 0x3BA5 + page, 13);
        }
    }
    if (paused != s_lastPaused) {
        s_lastPaused = paused;
        s_lastSel = -1;
        for (u32 idx = 10; idx <= 12; idx++) {
            c.r[3] = slotBase + idx * 108u, c.r[4] = paused ? 1 : 0;
            dispatch(c, GA(0x7FD3E9B8u));
        }
    }
    if (paused) {
        // the selected row pulses yellow <-> red like the game's own pause menu
        const double t = 0.5 + 0.5 * std::sin(double(tbNow()) / double(kTbClock) * 5.2);
        for (int i = 0; i < 2; i++) {
            if (i != pauseSel && pauseSel == s_lastSel) continue;
            c.r[3] = slotBase + u32(11 + i) * 108u, c.r[4] = 0;
            if (i == pauseSel)
                c.r[5] = 0xFF, c.r[6] = u32(std::lround(42.0 + t * 190.0)), c.r[7] = u32(std::lround(20.0 + t * 28.0));
            else
                c.r[5] = c.r[6] = c.r[7] = 0xFF;
            c.r[8] = 0xFF;
            dispatch(c, GA(0x7FD3EA00u));
        }
        s_lastSel = pauseSel;
    }
}
}  // namespace

static bool moviePaused() { return s_moviePausedFlag; }

bool movieFullscreenActive() {
    const u64 t = s_fullscreenMovieTb.load(std::memory_order_relaxed);
    return t != 0 && tbNow() - t < kTbClock / 4;
}

MovieOverlay movieOverlay() {
    std::lock_guard lk(s_movieUi.mu);
    MovieOverlay out;
    if (s_movieUi.lastActiveTb && tbNow() - s_movieUi.lastActiveTb < kTbClock / 4) {
        out.active = true;
        out.paused = s_movieUi.paused;
        out.pauseSel = s_movieUi.pauseSel;
        out.curSec = s_movieUi.curSec;
        out.totalSec = s_movieUi.totalSec;
        out.lastActionTb = s_movieUi.lastActionTb;
    }
    return out;
}

void moviePauseMouse(int sel, bool click) {
    if (sel >= 0 && sel <= 1) s_movieMouseHover.store(sel, std::memory_order_relaxed);
    if (click) s_movieMouseClick.store(true, std::memory_order_relaxed);
}

void hle_MovieUpdate(Ctx& c) {
    if (c.lr != kDocUpdateRet) return ORIG(MovieUpdate)(c);  // cutscenes, SELECT MISSION's hologram
    const u32 p = c.r[3];
    const u32 hdr = p ? rd32(p + 0x70) : 0;
    const bool exiting = rd8(GA(0x80096330u)) != 0;
    static u32 lastPlayer = 0, logFrame = 0;
    static int pendingFrames = 0, lastDir = 0, pauseSel = 0, lastVert = 0;
    static u64 nextRepeatTb = 0, logTb = 0;
    static bool startWas = false;
    if (!hdr || rd8(p + 0xE9) != 0 || exiting) {
        if (s_moviePausedFlag) {
            s_moviePausedFlag = false;
            setAudioSpeed(1.0, false);
        }
        s_movieMenuObj = 0;
        return ORIG(MovieUpdate)(c);
    }
    const u64 now = tbNow();
    s_fullscreenMovieTb.store(now, std::memory_order_relaxed);
    const double fps = s2d(rd32(hdr + 0x04));
    const u32 totalFrames = rd32(hdr + 0x0C);
    const u32 curFrame = rd32(p + 0xE4);
    const u32 discStart = rd32(p + 0x38);
    const u32 firstSize = rd32(hdr + 0x14), firstOff = rd32(hdr + 0x18);
    const auto minSec = [](double s) {
        char b[16];
        const int t = int(s + 0.5);
        snprintf(b, sizeof b, "%d:%02d", t / 60, t % 60);
        return std::string(b);
    };
    if (p != lastPlayer) {
        lastPlayer = p;
        s_moviePausedFlag = false;
        pauseSel = pendingFrames = lastDir = lastVert = 0;
        logTb = now, logFrame = curFrame;
        std::lock_guard lk(s_movieUi.mu);
        s_movieUi.paused = false;
        s_movieUi.pauseSel = 0;
        s_movieUi.lastActionTb = 0;
        if (fps > 1.0) logf("movie", "documentary / teaser: %u frames at %.2f fps (%s)", totalFrames, fps, minSec(totalFrames / fps).c_str());
    }
    const auto moved = [&] { logTb = now, logFrame = rd32(p + 0xE4); };  // (the speed log starts over)
    if (discStart && totalFrames > 0 && fps > 1.0) {
        ensureMovieIndex(discStart, totalFrames, firstOff, firstSize);
        // the game's exit buttons (menu object r31 +0x6699: 0x10 A, 0x20 B) open the pause menu
        const u32 menuObj = c.r[31];
        const u8 rawBtn = menuObj ? u8(rd8(menuObj + 0x6699)) : 0;
        if (menuObj) wr8(menuObj + 0x6699, rawBtn & ~0x30u);
        const PadState pad = padState(0);
        const bool menuOpen = gfx::menuOpen();
        const bool startNow = !menuOpen && (pad.buttons & 0x1000) != 0;
        const bool startPressed = startNow && !startWas;
        startWas = startNow;
        const bool accept = !menuOpen && ((rawBtn & 0x10) || startPressed);
        const bool back = !menuOpen && (rawBtn & 0x20);
        const double curSec = double(curFrame) / fps, totalSec = double(totalFrames) / fps;
        if (!s_moviePausedFlag && (accept || back)) {
            s_moviePausedFlag = true;
            pauseSel = 0;  // CONTINUE
            setAudioSpeed(1.0, true);
            logf("movie", "paused at %s", minSec(curSec).c_str());
            {
                std::lock_guard lk(s_movieUi.mu);
                s_movieUi.lastActiveTb = s_movieUi.lastActionTb = now;
                s_movieUi.paused = true;
                s_movieUi.pauseSel = 0;
                s_movieUi.curSec = curSec;
                s_movieUi.totalSec = totalSec;
            }
            if (menuObj) movieNativeUi(c, menuObj, true, 0);
            return;
        }
        if (s_moviePausedFlag) {
            bool choose = accept, resume = back;
            if (!menuOpen) {
                const bool up = (pad.buttons & 0x0008) || pad.stickY > 188;
                const bool down = (pad.buttons & 0x0004) || pad.stickY < 68;
                const int vert = down ? 1 : up ? -1 : 0;
                if (vert != 0 && vert != lastVert) pauseSel = vert > 0 ? 1 : 0;
                lastVert = vert;
                if (const int hover = s_movieMouseHover.exchange(-1, std::memory_order_relaxed); hover >= 0) pauseSel = hover;
                if (s_movieMouseClick.exchange(false, std::memory_order_relaxed)) choose = true;
            }
            if (resume || (choose && pauseSel == 0)) {
                s_moviePausedFlag = false;
                setAudioSpeed(1.0, false);
                logf("movie", "continued at %s", minSec(curSec).c_str());
                moved();
                std::lock_guard lk(s_movieUi.mu);
                s_movieUi.paused = false;
                s_movieUi.lastActionTb = now;
            } else if (choose) {
                // BACK: the game's own exit (its B)
                s_moviePausedFlag = false;
                setAudioSpeed(1.0, false);
                logf("movie", "left at %s", minSec(curSec).c_str());
                if (menuObj) {
                    movieNativeUi(c, menuObj, false, 0);
                    wr8(menuObj + 0x6699, rawBtn | 0x20);
                }
                s_movieMenuObj = 0;
                {
                    std::lock_guard lk(s_movieUi.mu);
                    s_movieUi.paused = false;
                    s_movieUi.lastActiveTb = 0;
                }
                s_fullscreenMovieTb.store(0, std::memory_order_relaxed);
                return ORIG(MovieUpdate)(c);
            }
            if (s_moviePausedFlag) {
                setAudioSpeed(1.0, true);
                {
                    std::lock_guard lk(s_movieUi.mu);
                    s_movieUi.lastActiveTb = now;
                    s_movieUi.paused = true;
                    s_movieUi.pauseSel = pauseSel;
                    s_movieUi.curSec = curSec;
                    s_movieUi.totalSec = totalSec;
                }
                if (menuObj) movieNativeUi(c, menuObj, true, pauseSel);
                return;  // (the movie holds its frame)
            }
        }
        {
            std::lock_guard lk(s_movieUi.mu);
            s_movieUi.lastActiveTb = now;
            s_movieUi.paused = false;
            s_movieUi.curSec = curSec;
            s_movieUi.totalSec = totalSec;
        }
        if (menuObj) movieNativeUi(c, menuObj, false, pauseSel);
        // left / right (d-pad, stick, arrow keys): 5 s, repeating while held
        if (!menuOpen) {
            const bool left = (pad.buttons & 0x0001) || pad.stickX < 68;
            const bool right = (pad.buttons & 0x0002) || pad.stickX > 188;
            const int dir = right ? 1 : left ? -1 : 0;
            if (dir != 0) {
                if (dir != lastDir || now >= nextRepeatTb) {
                    pendingFrames += dir * std::max(1, int(std::lround(5.0 * fps)));
                    nextRepeatTb = now + (dir != lastDir ? kTbClock * 40 / 100 : kTbClock * 25 / 100);
                    std::lock_guard lk(s_movieUi.mu);
                    s_movieUi.lastActionTb = now;
                }
            } else {
                nextRepeatTb = 0;
            }
            lastDir = dir;
        }
        if (pendingFrames != 0) {
            std::pair<u32, u32> at{0, 0};
            u32 target = 0;
            bool have = false;
            {
                std::lock_guard lk(s_movieIdx.mu);
                if (s_movieIdx.discStart == discStart && s_movieIdx.ready) {
                    target = u32(std::clamp(int(curFrame) + pendingFrames, 0, int(s_movieIdx.frames.size()) - 1));
                    at = s_movieIdx.frames[target];
                    have = true;
                }
            }
            if (have) {
                if (rd8(p + 0x44) != 0) {
                    wr8(p + 0x45, 0);  // a read in flight: stop streaming, seek next frame
                } else {
                    wr32(p + 0x48, at.first);   // next read: offset
                    wr32(p + 0x4C, at.second);  // size
                    wr32(p + 0x50, target);     // its frame
                    wr32(p + 0xE4, target);     // the current frame
                    wr32(p + 0x5C, 0);          // video, audio read and write indices
                    wr32(p + 0x60, 0);
                    wr32(p + 0x64, 0);
                    wr32(p + 0xDC, 0);  // time toward the next frame
                    wr8(p + 0x45, 1);   // streaming again
                    pendingFrames = 0;
                    logf("movie", "seek to %s", minSec(double(target) / fps).c_str());
                    logTb = now, logFrame = target;
                    std::lock_guard lk(s_movieUi.mu);
                    s_movieUi.curSec = double(target) / fps;
                    s_movieUi.lastActionTb = now;
                }
            }
        }
        // the frame rate it plays at, every 10 s (the speed fix's evidence in the log)
        if (now - logTb >= 10 * kTbClock) {
            const double secs = double(now - logTb) / double(kTbClock);
            logf("movie", "frame %u of %u: %.1f frames a second over %.0f s (the movie's own %.2f)", curFrame, totalFrames,
                 double(int(curFrame) - int(logFrame)) / secs, secs, fps);
            logTb = now, logFrame = curFrame;
        }
    }
    // above 59.94 Hz: the frame's real time instead of the screen's fixed 1/60 s
    if (viRate() > 60.5) c.f[1] = c.ps1[1] = s2d(rd32(GA(0x7FDE8288u)));
    ORIG(MovieUpdate)(c);
}

// MovieEndDraw (0x7FD839A0): the documentary screen (0x13) calls it after its full-screen frame
// and skips the front end's text layer pass (0x7FD6B46C -> 0x7FD3F324): while paused, that pass
// runs here over the video for the pause menu, with the other page's slots hidden meanwhile.
void hle_MovieEndDraw(Ctx& c) {
    const u32 callerLr = c.lr;
    ORIG(MovieEndDraw)(c);
    if (callerLr != kDocDrawRet || !s_moviePausedFlag) return;
    const u32 menuObj = s_movieMenuObj;
    if (menuObj < 0x7FC00000u || menuObj >= kGuestRamEnd) return;
    if (rd32(gaddr::kTextLayerA) == 0 || rd32(gaddr::kTextLayerB) == 0) return;
    GuestFrame frame(c);
    const u8 page = u8(rd8(menuObj + 0x3E) & 1);
    const u32 otherBase = menuObj + 0x70 + u32(page ^ 1) * 7560u;
    u8 shown[70];
    for (int i = 0; i < 70; i++) {
        const u32 slot = otherBase + u32(i) * 108u;
        c.r[3] = slot;
        dispatch(c, GA(0x7FD3EA50u));
        shown[i] = u8(c.r[3]);
        if (shown[i]) {
            c.r[3] = slot, c.r[4] = 0;
            dispatch(c, GA(0x7FD3E9B8u));
        }
    }
    c.f[1] = c.ps1[1] = s2d(rd32(GA(0x7FDE8288u)));
    c.r[3] = c.r[4] = 0;
    dispatch(c, GA(0x7FD3F324u));
    for (int i = 0; i < 70; i++)
        if (shown[i]) {
            c.r[3] = otherBase + u32(i) * 108u, c.r[4] = shown[i];
            dispatch(c, GA(0x7FD3E9B8u));
        }
}

// CardCheckSlot (0x7FC06CA8; slot r3, create r4): mounts the card and opens the game's save; with
// r4 set it creates a missing save itself. On slot A that is always asked, so a new card (hw.cpp
// formats a blank one) gets its save at the first start without the game's questions.
void hle_CardCheckSlot(Ctx& c) {
    if (c.r[3] == 0 && c.r[4] == 0) {
        static bool logged = false;
        if (!logged) logf("card", "slot A: the game creates its save by itself if there is none");
        logged = true;
        c.r[4] = 1;
    }
    ORIG(CardCheckSlot)(c);
}

// ---- Pausing the audio commentary ---------------------------------------------------------------
// Special Features > AUDIO COMMENTARY ON (unlock word +0x658 bit 0x100) plays the developers'
// commentary in missions as MusyX streams through the voice manager (0x7FE1C1D8: two 0x70-byte
// slots, +0 = 3 playing, +0x08 its r2voice.vdy entry, +0x0B pan, +0x50 the stream id) while the
// music and effects are ducked (mixer 0x7FE19510 +0xD58 / +0xD7C, set through 0x7FD4B524). The
// hotkey (settings HkCommentary: L3 / C) holds the stream where it is (sndStreamFrq 0x80013AC0
// at frequency 0, its volume 0 through 0x8001386C), lifts the ducking meanwhile, and puts all of
// it back on the next press.
namespace {
std::atomic<bool> s_commentaryToggle{false};
std::atomic<u8> s_commentaryUi{0};  // 0 none, 1 playing, 2 paused
std::atomic<u64> s_commentaryStartTb{0};
struct PausedVoice {
    u32 stid = 0, frq = 0;
    u8 pan = 64;
    bool active = false;
};
PausedVoice s_pausedVoice[2];
bool s_commentaryPaused = false;
double s_duckVol1 = 0.35, s_duckVol2 = 0.35;
}  // namespace

void commentaryToggle() { s_commentaryToggle.store(true, std::memory_order_relaxed); }

CommentaryOverlay commentaryOverlay() {
    const u8 st = s_commentaryUi.load(std::memory_order_relaxed);
    const u64 t0 = s_commentaryStartTb.load(std::memory_order_relaxed);
    return {st != 0, st == 2, t0 ? double(tbNow() - t0) / double(kTbClock) : 0.0};
}

static void commentaryUpdate(Ctx& c) {
    const u32 kVoiceMgr = GA(0x7FE1C1D8u), kUnlockWord = GA(0x7FE1C4A0u) + 0x658u, kMixer = GA(0x7FE19510u);
    const auto streamFrq = [&](u32 stid, u32 frq) {
        GuestFrame gf(c);
        c.r[3] = stid, c.r[4] = frq;
        dispatch(c, GA(0x80013AC0u));
    };
    const auto streamMix = [&](u32 stid, u32 vol, u8 pan) {
        GuestFrame gf(c);
        c.r[3] = stid, c.r[4] = vol, c.r[5] = pan, c.r[6] = c.r[7] = c.r[8] = 0;
        dispatch(c, GA(0x8001386Cu));
    };
    const auto duck = [&](double v1, double v2, double fade) {
        GuestFrame gf(c);
        c.f[1] = c.ps1[1] = rsingle(v1);
        c.f[2] = c.ps1[2] = rsingle(v2);
        c.f[3] = c.ps1[3] = rsingle(fade);
        dispatch(c, GA(0x7FD4B524u));
    };
    const bool toggle = s_commentaryToggle.exchange(false, std::memory_order_relaxed);
    if (s_commentaryPaused) {
        bool any = false;
        for (int i = 0; i < 2; i++) {
            if (!s_pausedVoice[i].active) continue;
            const u32 slot = kVoiceMgr + u32(i) * 0x70u;
            if (rd8(slot) == 3 && rd32(slot + 0x50) == s_pausedVoice[i].stid) any = true;
            else s_pausedVoice[i].active = false;
        }
        if (!any) {
            s_commentaryPaused = false;
            logf("commentary", "the paused commentary ended (mission over?)");
        } else if (s2d(rd32(kMixer + 0xD58)) < 0.99 || s2d(rd32(kMixer + 0xD7C)) < 0.99) {
            duck(1.0, 1.0, 0.2);  // the game ducked again (its pause menu closed): not while paused
        }
    }
    const bool enabled = (rd32(kUnlockWord) & 0x100) != 0;
    const bool flag = rd8(GA(0x80096282u)) != 0;  // a commentary line runs
    bool playing = false;
    for (int i = 0; i < 2; i++) playing |= rd8(kVoiceMgr + u32(i) * 0x70u) == 3;
    if (toggle) {
        if (s_commentaryPaused) {
            for (int i = 0; i < 2; i++) {
                if (!s_pausedVoice[i].active) continue;
                streamFrq(s_pausedVoice[i].stid, s_pausedVoice[i].frq);
                streamMix(s_pausedVoice[i].stid, 127, s_pausedVoice[i].pan);
                s_pausedVoice[i].active = false;
            }
            s_commentaryPaused = false;
            duck(s_duckVol1, s_duckVol2, 0.25);
            logf("commentary", "resumed");
        } else if (enabled && playing) {
            const u32 vdyMgr = rd32(GA(0x80096290u));
            const u32 vdyTbl = vdyMgr ? rd32(vdyMgr + 4) : 0;
            int n = 0;
            for (int i = 0; i < 2; i++) {
                const u32 slot = kVoiceMgr + u32(i) * 0x70u;
                if (rd8(slot) != 3) continue;
                const u32 stid = rd32(slot + 0x50);
                const u8 pan = u8(rd8(slot + 0x0B));
                const u32 entry = rd16(slot + 0x08);
                const u32 frq = vdyTbl ? rd16(vdyTbl + entry * 56u + 2u) : 22050u;
                s_pausedVoice[i] = {stid, frq ? frq : 22050u, pan, true};
                streamFrq(stid, 0);
                streamMix(stid, 0, pan);
                n++;
            }
            if (n > 0) {
                const double d1 = s2d(rd32(kMixer + 0xD58)), d2 = s2d(rd32(kMixer + 0xD7C));
                s_duckVol1 = d1 > 0.01 && d1 < 0.99 ? d1 : 0.35;
                s_duckVol2 = d2 > 0.01 && d2 < 0.99 ? d2 : 0.35;
                duck(1.0, 1.0, 0.25);
                s_commentaryPaused = true;
                logf("commentary", "paused (%d stream%s)", n, n == 1 ? "" : "s");
            }
        } else {
            logf("commentary", "hotkey: no commentary playing");
        }
    }
    const u8 st = s_commentaryPaused ? 2 : enabled && flag && playing ? 1 : 0;
    if (st != 0 && s_commentaryUi.load(std::memory_order_relaxed) == 0) s_commentaryStartTb.store(tbNow(), std::memory_order_relaxed);
    s_commentaryUi.store(st, std::memory_order_relaxed);
}

// ---- The mouse in the game's own menus ----------------------------------------------------------
// gfx/menu.cpp gives the pointer in the menus' 640x480 layout (gfx::takeGameMouse). In the front
// end (mode 6) pointing at an item of a list selects it (the game's selection and its sound); in
// the art gallery (screen 0x14 with the gallery showing) a click or the wheel turns the picture;
// there, in the other front-end screens and on the pause screen a left click is A, a right click
// B and the wheel up / down, given to port 1 for 3 frames (hw.cpp siPollResponse).
// On the Passcodes screen (8) the wheel turns the letter wheel instead (left / right). On the
// volume slider (screen 16, from Sound Settings) holding the left button and dragging sideways
// sets the volume (lua_menu.cpp applies it, in the slider's own frame: volumeSliderDragTarget);
// a click without dragging is A (keep it), a right click B (put it back), the wheel left / right.
namespace {
std::atomic<u16> s_mouseButtons{0};
std::atomic<int> s_sliderTarget{-1};  // the volume being dragged to (0-127), -1 = none
}  // namespace

u16 mouseMenuPadButtons() {  // (and Retry mission's START on the pause screen)
    return u16(s_mouseButtons.load(std::memory_order_relaxed) | s_retryButtons.load(std::memory_order_relaxed));
}
int volumeSliderDragTarget() { return s_sliderTarget.load(std::memory_order_relaxed); }

// The front end's texts (on its 3D panels) are laid out on the frame's own lines plus 16 (640 x 448 from
// y 16), while the 4:3 pointer is in a 480-line layout (gfx/menu.cpp windowToGame): measured on the
// maximized video of the main menu (2026-11-30): pointer on OPTIONS still hit START, rows 0.93 apart
// and 16 down = exactly lines / 480 and + 16. The other aspects already give lines + 16. The pause
// menu's texts are on the same layout (its rows were hit a little low, more so further down).
static float frontEndY(float gy) {
    if (settings::get().aspect != settings::Aspect::R4_3) return gy;
    const float lines = float(std::clamp(viXfbLines(), 200u, 528u));
    const float frac = (gy + (480.f - lines) * 0.5f - 16.f) / 480.f;  // (windowToGame's, undone)
    return frac * lines + 16.f;
}

static void mouseMenuUpdate(Ctx& c) {
    static u16 held = 0;
    static int heldFrames = 0;
    if (heldFrames > 0 && --heldFrames == 0) held = 0;
    const gfx::GameMouse m = gfx::takeGameMouse();
    // the front end: mode 6, and 7 after a mission ends by itself (Mission Complete / Failed, Game Over, the results:
    // 2026-12-11, "the mission failed doesn't support mouse")
    const u32 mainMode = rd32(gaddr::kMainMode);
    const bool inFrontEnd = mainMode == 6 || mainMode == 7;
    // the game's mission select and its craft select (mode 2; not the Custom Missions room or a mod window over it,
    // which take the mouse themselves)
    // (nor for a moment after a mod window there closes: the click or right click that closed the play-mode window went
    // on to the grid as A / B too, reopening the window or leaving the mission select, 2026-12-11)
    static int windowRest = 0;
    if (mainMode == 2 && (modui::windowOpen() || missionsel::prompting())) windowRest = 12;
    else if (windowRest > 0) windowRest--;
    const bool inSelect = mainMode == 2 && !missionsel::inRoom() && windowRest == 0;
    // (not while a screen covers the pause (ext::pauseCovered): its rows are hidden and a Lua window has the mouse)
    const bool inPause = rd32(gaddr::kGameState) == 2 && !ext::pauseCovered();
    static const bool log = envFlag("R2_MOUSE_LOG");
    if (log && (m.moved || m.left || m.right || m.wheel)) {
        const u32 obj = rd32(GA(0x800962E8u));
        logf("mouse", "at %.0f, %.0f%s (mode %u, screen %02X, state %u, menu object %08X tag %02X items %d-%d)", m.x, m.y,
             m.inside ? "" : " outside", rd32(gaddr::kMainMode), rd8(GA(0x800962EFu)), rd32(gaddr::kGameState), obj,
             obj >= 0x7FC00000u && obj < kGuestRamEnd ? rd8(obj) : 0u, obj >= 0x7FC00000u && obj < kGuestRamEnd ? int(s8(rd8(obj + 0x25))) : -1,
             obj >= 0x7FC00000u && obj < kGuestRamEnd ? int(s8(rd8(obj + 0x24))) - 1 : -1);
    }
    // the volume slider's drag (see the top); it ends when the screen changes
    static bool sliderDrag = false, sliderMoved = false;
    static float sliderX0 = 0.f;
    static int sliderV0 = 0;
    if (!inFrontEnd || u8(rd8(GA(0x800962EFu))) != 0x10 || gfx::menuOpen()) sliderDrag = false, s_sliderTarget.store(-1);
    if (gfx::menuOpen() || s_moviePausedFlag || !(inFrontEnd || inPause || inSelect) || !m.inside) {
        if (!(inFrontEnd || inPause || inSelect) || gfx::menuOpen()) held = 0, heldFrames = 0;
        s_mouseButtons.store(held, std::memory_order_relaxed);
        return;
    }
    const auto pulse = [&](u16 b) { held = b, heldFrames = 3; };
    if (inSelect) {
        // the mission grid / craft select: a click is A, a right click B, the wheel left / right (the mission or the
        // craft before / after). (No pointing at a mission picture: the game's 3D panels are not hit-tested; the
        // remade mission select will have it, 2026-12-11.)
        if (m.left) pulse(0x0100);
        else if (m.right) pulse(0x0200);
        else if (m.wheel > 0) pulse(0x0001);
        else if (m.wheel < 0) pulse(0x0002);
        s_mouseButtons.store(held, std::memory_order_relaxed);
        return;
    }
    if (inFrontEnd) {
        const u32 menuObj = rd32(GA(0x800962E8u));
        const u8 screen = u8(rd8(GA(0x800962EFu)));
        const bool objOk = menuObj >= 0x7FC00000u && menuObj < kGuestRamEnd;
        const bool gallery = objOk && screen == 0x14 && rd8(menuObj + 0x6794 + 0x3E7) == 1;
        if (gallery) {
            if (m.left || m.wheel < 0) pulse(0x0002);       // right: the next picture
            else if (m.wheel > 0) pulse(0x0001);            // left: the one before
            else if (m.right) pulse(0x0200);                // B: back
        } else if (screen == 0x10 && objOk) {
            // the volume slider: the bar is 173 wide in the menus' layout for the volume's 0-127
            // (its drawing, 0x7FD6B944), so dragging that far goes from silent to full
            if (m.left) sliderDrag = true, sliderMoved = false, sliderX0 = m.x, sliderV0 = int(rd32(menuObj + 8));
            if (sliderDrag) {
                if (std::fabs(m.x - sliderX0) >= 3.f) sliderMoved = true;
                if (sliderMoved) {
                    const int v = sliderV0 + int(std::lround((m.x - sliderX0) * 127.f / 173.f));
                    s_sliderTarget.store(std::clamp(v, 0, 127));
                }
                if (!m.leftHeld || m.leftUp) {
                    sliderDrag = false;
                    s_sliderTarget.store(-1);
                    if (!sliderMoved) pulse(0x0100);  // a click: A, the volume kept
                }
            } else if (m.right) {
                pulse(0x0200);                                // B: the volume put back
            } else if (m.wheel > 0) {
                pulse(0x0002);                                // right: louder
            } else if (m.wheel < 0) {
                pulse(0x0001);                                // left: quieter
            }
        } else {
            // the highlight follows the pointer only while it is over a row (2026-12-06): off the rows it
            // goes (MenuSelectionChanged 7FD6AF54 with the selection +0x23 at -1 paints every row white and
            // starts no glow), the selection itself kept for the game; the pad, the keys or the wheel bring it back
            static u32 unlitObj = 0;
            static u8 unlitScreen = 0xFF, unlitSel = 0;
            static bool unlit = false;
            const bool listMenu = objOk && rd8(menuObj) == 0x26;
            if (unlit && (!listMenu || menuObj != unlitObj || screen != unlitScreen)) unlit = false;
            if (unlit && rd8(menuObj + 0x23) != unlitSel) unlit = false;  // (the game moved it: it lit the new row)
            const auto relight = [&] {
                GuestFrame gf(c);
                c.r[3] = menuObj;
                gfn::MenuSelectionChanged(c);
                unlit = false;
            };
            if (unlit && ((padState(0).buttons & 0x1F0F) != 0 || m.wheel != 0)) relight();
            if (listMenu && (m.moved || m.left)) {
                const int first = int(s8(rd8(menuObj + 0x25)));
                const int count = int(s8(rd8(menuObj + 0x24)));
                const bool row = rd8(menuObj + 0x02) == 1;  // items side by side
                const u32 slotBase = rd32(menuObj + 0x3B80);
                if (first >= 0 && count > first && count <= 16 && slotBase >= 0x7FC00000u) {
                    GuestFrame gf(c);
                    const float my = frontEndY(m.y);  // (the texts' layout)
                    int best = -1;
                    float bestDist = 1e9f;
                    for (int i = first; i < count; i++) {
                        const u32 slot = slotBase + u32(i) * 108u;
                        // (not by the shown flag: ON / OFF rows hide one slot and show another there)
                        if (rd32(slot + 4) == 0 || s32(rd32(slot + 0x60)) <= 0) continue;
                        c.r[3] = slot, c.r[4] = kScratchBox, c.r[5] = kScratchBox + 4, c.r[6] = kScratchBox + 8, c.r[7] = kScratchBox + 12;
                        dispatch(c, GA(0x7FD3EB1Cu));
                        const float bx0 = float(s2d(rd32(kScratchBox))), bx1 = float(s2d(rd32(kScratchBox + 4)));
                        const float by0 = float(s2d(rd32(kScratchBox + 8))), by1 = float(s2d(rd32(kScratchBox + 12)));
                        float x0 = std::min(bx0, bx1), x1 = std::max(bx0, bx1), y0 = std::min(by0, by1), y1 = std::max(by0, by1);
                        if (const u32 mat = rd32(slot + 0x68); mat >= 0x7FC00000u && mat < kGuestRamEnd) {
                            // the slot's matrix at the text layer's depth (-500 / 32, as 0x7FD3F54C)
                            float mm[8];
                            for (int k = 0; k < 8; k++) mm[k] = float(s2d(rd32(mat + u32(k) * 4)));
                            constexpr float z = -15.625f;
                            const float ax = mm[0] * bx0 + mm[1] * by0 + mm[2] * z + mm[3], bx = mm[0] * bx1 + mm[1] * by1 + mm[2] * z + mm[3];
                            const float ay = mm[4] * bx0 + mm[5] * by0 + mm[6] * z + mm[7], by = mm[4] * bx1 + mm[5] * by1 + mm[6] * z + mm[7];
                            x0 = std::min(ax, bx), x1 = std::max(ax, bx), y0 = std::min(ay, by), y1 = std::max(ay, by);
                        }
                        if (!row) {
                            if (m.x < std::min(x0 - 24.f, 110.f) || m.x > std::max(x1 + 24.f, 530.f)) continue;
                            const float d = std::fabs(my - 0.5f * (y0 + y1));
                            if (d <= std::max(0.5f * (y1 - y0) + 3.5f, 10.f) && d < bestDist) bestDist = d, best = i;
                        } else {
                            if (my < y0 - 8.f || my > y1 + 8.f) continue;
                            const float d = std::fabs(m.x - 0.5f * (x0 + x1));
                            if (d <= std::max(0.5f * (x1 - x0) + 12.f, 24.f) && d < bestDist) bestDist = d, best = i;
                        }
                    }
                    if (best >= 0 && unlit && u32(best) == rd8(menuObj + 0x23)) {  // (back on the selected row)
                        c.r[3] = menuObj;
                        gfn::MenuSelectionChanged(c);
                        unlit = false;
                    }
                    if (best < 0 && !unlit && m.moved) {
                        const u8 sel = u8(rd8(menuObj + 0x23));
                        wr8(menuObj + 0x23, 0xFF);
                        c.r[3] = menuObj;
                        gfn::MenuSelectionChanged(c);
                        wr8(menuObj + 0x23, sel);
                        unlit = true, unlitObj = menuObj, unlitScreen = screen, unlitSel = sel;
                    }
                    if (best >= 0 && u32(best) != rd8(menuObj + 0x23)) {
                        wr8(menuObj + 0x23, u8(best));
                        c.r[3] = 0x1E5, c.r[4] = 0x40;  // the move sound
                        dispatch(c, GA(0x7FD5123Cu));
                        c.r[3] = menuObj;  // the game's own update of the selection
                        dispatch(c, GA(0x7FD6AF54u));
                        logf("mouse", "screen %02X: item %d of %d-%d", screen, best, first, count - 1);
                    }
                }
            }
            if (m.left) {
                // A anywhere, as before the hover change (2026-12-07: the save select's profile picture is
                // clickable too, and a click there did nothing until the pointer had been over the name); an unlit
                // selection lights up again first, so the row A acts on is the one shown
                if (unlit) relight();
                pulse(0x0100);
            } else if (m.right) pulse(0x0200);  // B
            else if ((screen == 0x07 || lua::menu::boardShown()) && m.wheel != 0) {
                pulse(m.wheel > 0 ? 0x0001 : 0x0002);  // a board (Rogue Leaders, Rogue Elites): the wheel turns its page
            } else if (screen == 0x08 && m.wheel != 0) {
                // Passcodes: the wheel turns the letter wheel (its row selected first)
                if (objOk && rd8(menuObj) == 0x26 && rd8(menuObj + 0x23) != 0) {
                    GuestFrame gf(c);
                    wr8(menuObj + 0x23, 0);
                    c.r[3] = 0x1E5, c.r[4] = 0x40;  // the move sound
                    gfn::SfxPlay(c);
                    c.r[3] = menuObj;
                    gfn::MenuSelectionChanged(c);
                }
                pulse(m.wheel > 0 ? 0x0001 : 0x0002);  // left / right
            } else if (m.wheel > 0) pulse(0x0008);  // up
            else if (m.wheel < 0) pulse(0x0004);  // down
        }
    } else {
        // the pause menu (lua_pause.cpp): pointing at a row selects it, a click on a row is A (a
        // click beside the rows does nothing), right click B, the wheel up / down (a volume being
        // set: dragging sideways or the wheel changes it)
        // (a click on a row is A from lua_pause.cpp once the cursor is there; a volume being set follows
        // a drag and the wheel there, and letting go of a drag ends it: pm.pressA)
        gfx::GameMouse pmouse = m;
        pmouse.y = frontEndY(m.y);  // (the pause texts share the front end's layout: 2026-11-30)
        const lua::pause::MouseResult pm = lua::pause::mouse(c, pmouse);
        if (pm.pressA) pulse(0x0100);
        else if (m.right) pulse(0x0200);
        else if (pm.editing) {
        } else if (m.wheel > 0) pulse(0x0008);
        else if (m.wheel < 0) pulse(0x0004);
    }
    s_mouseButtons.store(held, std::memory_order_relaxed);
}

// after a state load: the paused documentary or commentary of the session before is gone
static void portUiAfterLoad() {
    s_moviePausedFlag = false;
    s_movieMenuObj = 0;
    s_commentaryPaused = false;
    for (PausedVoice& v : s_pausedVoice) v.active = false;
    s_mouseButtons.store(0, std::memory_order_relaxed);
}

// After a load (on the guest's fiber): caches of guest objects start over, a skip in progress
// ends, and the camera aspect constants hold what the saved session wrote (a stale aspect for
// the camera objects of the state if the window has another shape now).
void hleAfterLoad() {
    track::afterStateLoad();
    ext::stateLoaded();
    worldspawn::stateLoaded();  // the mod systems' object lists: only what is live in the loaded game stays
    cutscene::stateLoaded();    // a playing custom cutscene ends (next frame)
    lua::play::stateLoaded();   // events.on("state_loaded") for the mods (next frame)
    s_craftLast = 0;
    s_craftLastIsCraft = false;
    s_healthCraft = 0;
    s_healthFull = 0.f;
    s_healthFlying = false;
    if (s_bootSkipping) {
        s_bootSkipping = false;
        s_skipDraws.store(false, std::memory_order_relaxed);
        viSetRateHz(frameRateHz());
        presentPaced(true);
        setDvdBoost(1.0);
        setAudioSpeed(1.0, false);
    }
    s_sceneSkipArmed = false;
    portUiAfterLoad();
    coopmenu::afterLoad();
    const u32 bits = rd32(GA(0x80099548u));  // the world camera's (see setGameAspect)
    s_aspectWritten = bits;
    float f;
    memcpy(&f, &bits, 4);
    const float display = s_displayAspect.load(std::memory_order_relaxed);
    if (!cameraOwnAspect(f) && f > 0.5f && f < 8.f && std::abs(f - display) >= 0.0005f && !oldGameAspect(f)) {
        const u32 i = s_oldAspectCount.fetch_add(1, std::memory_order_relaxed);
        s_oldAspects[i % 8].store(f, std::memory_order_relaxed);
    }
}

// --- Let voice lines finish (setting finishVoices; feature request, discussion #95) -------------
// A scene starting (SceneStart 0x7FD52A58) stops the voice lines playing, on the GameCube too: Lando's
// "Only the fighters are attacking. I wonder what those Star Destroyers are waiting for" and Ackbar's
// "We can't repel firepower of that magnitude" end in the middle. The game leaves the voices alone
// there while its audio commentary runs, so its sound code copes with a line reaching into the next
// scene; with the option every line does: the scene's own first line waits for it in the queue. Lines
// still waiting in the queue are dropped as before. A scene the player skips takes its line along.
// Ackbar's line needs two things more. The scenes queue each line for the moment the one before
// ends, but VoiceUpdate waits for the stream, which runs out only one or two half buffers (0.75 s
// each) after the sound: seven lines into the scene his never got its turn. So during a scene a
// line whose sound is over lets the next one start, in the other stream. And his line ends with
// the scene, where the game shuts the voices down to load the mission's next part
// (VoiceShutdown 0x7FD52520, on a black screen): that waits for it, a few seconds at most.
namespace {
bool s_sceneChange = false;  // inside SceneStart / SceneEnd, letting the line finish
u64 s_sceneEndTb = 0;        // a scene ended by itself, its line allowed to finish
u32 s_line = ~0u;            // the line being spoken (its stream's handle), since when, how long
u64 s_lineTb = 0;
double s_lineSecs = 0.0;

// the voice entry of a line being spoken (manager 0x7FE1C1D8: two streams of 112 bytes), -1 none
s32 linePlaying() {
    for (u32 i = 0; i < 2; i++) {
        const u32 stream = GA(0x7FE1C1D8u) + i * 112;
        if (rd8(stream)) return s32(rd32(stream + 4));
    }
    return -1;
}
// the line the queue waits for ([manager + 0x110]); its stream's index, -1 none
int trackLine() {
    const u32 mgr = GA(0x7FE1C1D8u), cur = rd32(mgr + 0x110);
    if (cur == ~0u) return -1;
    for (int i = 0; i < 2; i++) {
        const u32 stream = mgr + u32(i) * 112;
        if (!rd8(stream) || rd32(stream + 4) != cur) continue;
        if (cur != s_line) s_line = cur, s_lineTb = 0;
        if (!s_lineTb && rd8(stream) == 3) {  // (2 while its first half buffers are read)
            s_lineTb = tbNow();
            // the voice directory: 56 bytes a line, the rate in the first word's low half; the
            // stream's size in bytes of DSP ADPCM (8 bytes, 14 samples)
            const u32 rate = rd32(rd32(rd32(GA(0x80096290u)) + 4) + rd16(stream + 8) * 56u) & 0xFFFF;
            s_lineSecs = rate ? double(rd32(stream + 0x58)) / 8.0 * 14.0 / double(rate) : 0.0;
        }
        return i;
    }
    return -1;
}
bool lineOver() { return s_lineTb && double(tbNow() - s_lineTb) / double(kTbClock) > s_lineSecs + 0.05; }

bool letLinesFinish() {
    const bool skipped = s_sceneSkipArmed || s_bootIntroSkip || (s_sceneSkipTb && tbNow() - s_sceneSkipTb < 2 * kTbClock);
    return settings::get().finishVoices && !skipped;
}
}  // namespace

void hle_SceneStart(Ctx& c) {
    const s32 line = linePlaying();
    s_sceneChange = letLinesFinish();
    if (line >= 0) logf("voice", "scene %u starts during line %d: %s", c.r[3], line + 1, s_sceneChange ? "it finishes" : "cut off");
    ORIG(SceneStart)(c);
    s_sceneChange = false;
}

void hle_SceneEnd(Ctx& c) {
    s_sceneChange = letLinesFinish();
    s_sceneEndTb = s_sceneChange ? tbNow() : 0;
    ORIG(SceneEnd)(c);
    s_sceneChange = false;
}

void hle_VoiceUpdate(Ctx& c) {
    if (settings::get().finishVoices && rd8(GA(0x7FE1C370u) + 0x59)) {  // a scene runs
        const u32 mgr = GA(0x7FE1C1D8u);
        // (with lines waiting, and the other stream free to take the next: a line that finds none is lost)
        if (const int i = trackLine(); i >= 0 && lineOver() && rd8(mgr + 0xEC) != rd8(mgr + 0xED) && !rd8(mgr + u32(1 - i) * 112))
            wr32(mgr + 0x110, ~0u);
    }
    ORIG(VoiceUpdate)(c);
}

void hle_VoiceShutdown(Ctx& c) {
    if (s_sceneEndTb && tbNow() - s_sceneEndTb < kTbClock && letLinesFinish() && trackLine() >= 0 && !lineOver()) {
        const u64 from = tbNow();
        {
            GuestFrame frame(c);
            // a retrace at a time (VIWaitForRetrace), as the function itself waits further on
            while (trackLine() >= 0 && !lineOver() && tbNow() - from < 5 * kTbClock) dispatch(c, GA(0x8003C448u));
        }
        logf("voice", "the scene's last line finishes first: %.2f s", double(tbNow() - from) / double(kTbClock));
    }
    s_sceneEndTb = 0;
    ORIG(VoiceShutdown)(c);
}

void hle_VoiceStopAll(Ctx& c) {
    if (!s_sceneChange) ORIG(VoiceStopAll)(c);
}

void hle_VoiceStopCategory(Ctx& c) {
    if (!s_sceneChange) ORIG(VoiceStopCategory)(c);
}

// --- Medal progress (setting medalProgress; feature request, discussion #99) -------------------
// The mission's numbers so far against what the best medal still within reach asks for, in flight
// or on the pause screen. The numbers are the ones MissionResults would put in its record now (the
// running stats 0x7FDF04F0; see hle_MissionResults), compared as MedalRank (0x7FD765F4) does: time
// in whole seconds, friendlies lost and lives lost at most, enemies destroyed, accuracy and
// targeting computer efficiency at least; in mission 15 (Endurance) the friendlies field counts
// the waves destroyed (stats +0x54), at least. Time, friendlies, lives and the targeting computer
// only get worse, so a medal they miss is out of reach; kills and accuracy can still come.
// What the medals ask for is the resource "medalreqs", which the front end loads each time it
// starts (FrontEndInit, object +0x40): kept in the port's scratch memory, so save states made in a
// mission have it too. 54 records: the last mission's three (17) keep their times unconverted, as
// the game itself reads them.
namespace {
constexpr u32 kMedalReqs = kPortScratch + 0x800, kMedalMagic = 0x4D524551;  // "MREQ", then the records (to +0xC3C)
constexpr u32 kMedalMissions = 18, kMedalRecord = 20, kWavesMission = 15;

struct MedalNumbers {
    u32 secs = 0, destroyed = 0, accuracy = 0, friendlies = 0, lives = 0;  // (mission 15: friendlies = waves)
    float targeting = 0.f;
};
std::mutex s_medalMu;
MedalOverlay s_medal;

u32 medalSecs(float minutes) {  // MedalRank's whole seconds
    const s32 m = s32(minutes);
    return u32(m * 60 + s32((minutes - float(m)) * 60.f));
}

MedalNumbers medalGoal(u32 mission, int tier) {
    const u32 rec = kMedalReqs + 4 + (mission * 3 + u32(tier) - 2) * kMedalRecord;
    MedalNumbers g;
    g.secs = medalSecs(float(s2d(rd32(rec))));
    g.destroyed = rd16(rec + 4), g.accuracy = rd16(rec + 6), g.friendlies = rd16(rec + 8);
    g.lives = rd32(rec + 12);
    g.targeting = float(s2d(rd32(rec + 16)));
    return g;
}

MedalNumbers medalNow(Ctx& c, u32 mission) {
    const u32 stats = GA(0x7FDF04F0u);
    const auto percent = [&](u32 fn) {
        GuestFrame frame(c);
        c.r[3] = stats, c.r[4] = 0, c.r[5] = 0;
        dispatch(c, fn);
        return float(c.f[1]);
    };
    MedalNumbers n;
    float minutes = float(s2d(rd32(stats + 0x24))) / 60.f;
    if (settings::get().missionTimeNoCutscenes) minutes = std::max(0.f, minutes - float(s_cutsceneSecs / 60.0));
    n.secs = medalSecs(minutes);
    n.destroyed = rd32(stats + 0x14);
    n.accuracy = u32(std::clamp(s32(percent(GA(0x7FC46644u))), 0, 0xFFFF));  // StatsAccuracy
    n.friendlies = rd32(stats + (mission == kWavesMission ? 0x54 : 0x1C));
    n.lives = rd32(stats + 0x20);
    n.targeting = percent(GA(0x7FC467C0u));  // StatsTargeting
    if (settings::get().perfectStats) {  // what hle_MissionResults will report
        n.secs = 1;
        n.destroyed = std::max(rd32(stats + 0x10), n.destroyed);
        n.accuracy = 100, n.lives = 0, n.targeting = 100.f;
        if (mission != kWavesMission) n.friendlies = 0;
    }
    return n;
}

const char* medalName(int tier) { return tier == 4 ? "gold" : tier == 3 ? "silver" : tier == 2 ? "bronze" : "none"; }
}  // namespace

void hle_FrontEndInit(Ctx& c) {
    const u32 frontEnd = c.r[3];
    ORIG(FrontEndInit)(c);
    const u32 reqs = rd32(frontEnd + 0x40);
    if (reqs < 0x7FC00000u || reqs >= kGuestRamEnd) return;
    for (u32 i = 0; i < kMedalMissions * 3 * kMedalRecord; i += 4) wr32(kMedalReqs + 4 + i, rd32(reqs + i));
    static bool logged = false;
    if (!logged) logf("medal", "the medals' requirements read (%08X)", reqs);
    if (!logged && envFlag("R2_MEDAL_LOG"))
        for (u32 m = 0; m < kMedalMissions; m++)
            for (int t = 4; t >= 2; t--) {
                const MedalNumbers g = medalGoal(m, t);
                logf("medal", "mission %2u %-6s: %u:%02u, %u destroyed, %u%%, %u %s, %u lives lost, targeting %.0f%%", m, medalName(t),
                     g.secs / 60, g.secs % 60, g.destroyed, g.accuracy, g.friendlies, m == kWavesMission ? "waves" : "friendlies lost",
                     g.lives, g.targeting);
            }
    logged = true;
    wr32(kMedalReqs, kMedalMagic);
}

static void medalFrame(Ctx& c, u32 craft, bool cinematic) {
    static int lastTier = 0;
    static u32 lastMission = ~0u;
    static float lastClock = 0.f;
    static u64 droppedTb = 0;
    static int dropped = 0;
    const settings::MedalProgress want = settings::get().medalProgress;
    const bool paused = rd32(GA(0x7FDE8668u)) == 2;
    // a mission (game mode 3, not the attract demo) with the player's craft in it, not ending
    const bool inMission = craft && !s_sceneSkipArmed && rd32(GA(0x7FDE8254u)) == 3 && rd8(GA(0x800962EFu)) != 5 && rd8(GA(0x7FDE821Au)) == 0;
    const u32 mission = rd32(GA(0x7FDE822Cu));
    MedalOverlay o;
    if (want != settings::MedalProgress::Off && inMission && mission < kMedalMissions && rd32(kMedalReqs) == kMedalMagic) {
        const MedalNumbers n = medalNow(c, mission);
        const bool waves = mission == kWavesMission;
        const auto lost = [&](const MedalNumbers& g) {
            return n.secs > g.secs || (!waves && n.friendlies > g.friendlies) || n.lives > g.lives || n.targeting < g.targeting;
        };
        int tier = 4;
        while (tier > 2 && lost(medalGoal(mission, tier))) tier--;
        const MedalNumbers g = medalGoal(mission, tier);
        // (a mission without medals has empty records)
        if (g.secs) {
            const float ran = float(s2d(rd32(GA(0x7FDF04F0u) + 0x24)));
            // (from the mission clock's first tick: not over the loading before the crawl)
            o.active = ran > 0.f && (paused || (want == settings::MedalProgress::Always && !cinematic));
            o.paused = paused;
            o.tier = tier;
            o.gone = lost(g);
            const u32 progress = GA(0x7FE1C4A0u);
            o.held = int(rd8(progress + rd8(progress + 2) * 288u + 0x0C + mission)) >= tier;
            using R = MedalOverlay;
            const auto row = [&](int i, const char* label, R::State st, const char* fmt, auto now, auto goal) {
                o.rows[i].label = label;
                o.rows[i].state = st;
                snprintf(o.rows[i].now, sizeof o.rows[i].now, fmt, now);
                snprintf(o.rows[i].goal, sizeof o.rows[i].goal, fmt, goal);
            };
            const auto clock = [](char* b, size_t len, u32 s) { snprintf(b, len, "%u:%02u", s / 60, s % 60); };
            const auto atMost = [](bool ok) { return ok ? R::Met : R::Lost; };
            const auto atLeast = [](bool ok) { return ok ? R::Met : R::Open; };
            o.rows[0].label = stableText("ENG_MEDAL_TIME");
            o.rows[0].state = n.secs > g.secs ? R::Lost : n.secs + 30 >= g.secs ? R::Close : R::Met;
            clock(o.rows[0].now, sizeof o.rows[0].now, n.secs);
            clock(o.rows[0].goal, sizeof o.rows[0].goal, g.secs);
            row(1, stableText("ENG_MEDAL_ENEMIES"), atLeast(n.destroyed >= g.destroyed), "%u", n.destroyed, g.destroyed);
            row(2, stableText("ENG_MEDAL_ACCURACY"), atLeast(n.accuracy >= g.accuracy), "%u%%", n.accuracy, g.accuracy);
            if (waves) row(3, stableText("ENG_MEDAL_WAVES"), atLeast(n.friendlies >= g.friendlies), "%u", n.friendlies, g.friendlies);
            else row(3, stableText("ENG_MEDAL_FRIENDLIES_LOST"), atMost(n.friendlies <= g.friendlies), "%u", n.friendlies, g.friendlies);
            row(4, stableText("ENG_MEDAL_LIVES_LOST"), atMost(n.lives <= g.lives), "%u", n.lives, g.lives);
            row(5, stableText("ENG_MEDAL_TARGETING"), atMost(n.targeting >= g.targeting), "%.0f%%", n.targeting, g.targeting);
            // a medal just went out of reach: said for 5 s (not at a mission's start, a retry, a state load)
            const int rank = o.gone ? 1 : tier;
            if (mission != lastMission || ran < lastClock || ran > lastClock + 1.f) droppedTb = 0;
            else if (rank < lastTier) {
                droppedTb = tbNow();
                dropped = lastTier;
                logf("medal", "%s out of reach at %u:%02u (friendlies lost %u, lives lost %u, targeting %.0f%%)", medalName(lastTier),
                     n.secs / 60, n.secs % 60, waves ? 0 : n.friendlies, n.lives, n.targeting);
            }
            lastTier = rank, lastMission = mission, lastClock = ran;
            o.dropped = droppedTb && tbNow() - droppedTb < 5 * kTbClock ? dropped : 0;
            static const bool log = envFlag("R2_MEDAL_LOG");
            static u64 logTb = 0;
            if (log && tbNow() - logTb > 5 * kTbClock) {
                logTb = tbNow();
                logf("medal", "mission %u, %s%s%s: %u s, %u destroyed, %u%%, %u, %u lives, %.1f%%%s", mission, medalName(tier),
                     o.gone ? " gone" : "", o.held ? " held" : "", n.secs, n.destroyed, n.accuracy, n.friendlies, n.lives, n.targeting,
                     o.active ? "" : " (not shown)");
            }
        }
    }
    std::lock_guard lk(s_medalMu);
    s_medal = o;
}

MedalOverlay medalOverlay() {
    std::lock_guard lk(s_medalMu);
    return s_medal;
}

// Every disc but the USA one (config/<ID>/hooks.txt): one build with all seven text sets, which
// TextLoad (config/<ID>/symbols.txt; GSWP64 0x7FD59058) picks by the game object's language (+0x22C,
// a constant the top-level loop sets first: 1 Japanese, 2 French, 3 German, 4 Italian, 5 Spanish,
// 6 British - the European disc; ~45 places
// read it, from the layout of menus to the textures). The language setting (lang.h: settings.ini language) replaces it
// before the text loads at boot, so everything after reads the same: es / fr / de / it their own set, en English (the
// European disc keeps its British English), and a language no disc has (pt) the disc's own.
void hle_TextLoad(Ctx& c) {
    const std::string code = lang::code();
    const u32 field = regionGameObject() + 0x22C;
    const u32 disc = rd32(field);
    int want = code == "es" ? 5 : code == "fr" ? 2 : code == "de" ? 3 : code == "it" ? 4 : code == "en" ? 0 : -1;
    if (want == 0 && disc == 6) want = -1;  // (British English: already English)
    if (want >= 0 && disc != u32(want)) {
        logf("lang", "text: language %s instead of the disc's (%u)", code.c_str(), disc);
        wr32(field, u32(want));
    }
    ORIG(TextLoad)(c);
}
}  // namespace rt
