// The Custom Missions room: the game's mission select room without the mission grid (custom_missions_room.h).
// Each step below names the game's own instruction it copies (MissionSelectInit 7FD7F9AC, MissionSelectUpdate
// 7FD806C0, MissionSelectExit 7FD80300; static read of main.dol, 2026-12-02).
#include "custom_missions_room.h"
#include "control.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "mod_ui.h"
#include "runtime.h"

#include <algorithm>

namespace rt::customroom {
namespace {

// ---- the room's pieces in the game (named in debug\functionNames.txt with this file) -----------------------
constexpr auto& RoomRenderTargetSet = gfn::RoomRenderTargetSet;     // (w, h, 1, 0): the room is drawn into a 640 x 264 target
constexpr auto& CameraSetFov = gfn::CameraSetAspect;            // (f1)
constexpr auto& RoomModelsAnimFind = gfn::RoomModelsAnimFind;      // "briefing_room/rbr_quat_an" -> r13-0x4968
constexpr auto& RoomPilotAnimsFind = gfn::RoomPilotAnimsFind;      // the pilots' 4 animation sets (0x7FE1E9A0)
constexpr auto& RoomCameraAnimFind = gfn::RoomCameraAnimFind;      // "briefing_room/_rbr_cam0_su" / "_an"
constexpr auto& RoomModelsCreate = gfn::RoomModelsCreate;        // the room's models (rbr_quat), objects at 0x7FE1EB50
constexpr auto& RoomPilotsCreate = gfn::RoomPilotsCreate;        // the pilots, random animations, objects at 0x7FE1EAB0
constexpr auto& RoomCameraAnimSetup = gfn::RoomCameraAnimSetup;     // the camera flight's buffers (0x7FE1E140)
constexpr auto& RoomCameraAnimStart = gfn::RoomCameraAnimStart;     // -> f1 its start time (s)
constexpr auto& RoomCameraAnimEnd = gfn::RoomCameraAnimEnd;       // -> f1 its end time (s)
constexpr auto& RoomCameraAnimApply = gfn::RoomCameraAnimApply;     // (time f1): puts the camera on the flight
constexpr auto& RoomCameraAnimFree = gfn::RoomCameraAnimFree;
constexpr auto& RoomLightLerp = gfn::RoomLightLerp;           // (dst, from, to, t f1): the room's light colours
constexpr auto& RoomModelsTimer = gfn::RoomModelsTimer;         // per frame: the room models' timer (r13-0x4960)
constexpr auto& RoomPilotsDelete = gfn::RoomPilotsDelete;
constexpr auto& RoomModelsDelete = gfn::RoomModelsDelete;
constexpr auto& SfxLoopStop = gfn::SfxLoopStop;             // (handle) stops a looping sound SfxPlay returned
constexpr auto& RoomLeaveVideo = gfn::RoomLeaveVideo;          // the last call before the room loop ends
constexpr auto& AssetPreloadStart = gfn::AssetPreloadStart;      // (kind) 0 the front end, 3 the mission
constexpr auto& ResourceUnload = gfn::ResourceUnload;         // (name) unloads a pack

// ---- the room's data (r13 = 0x8009ADA0) ------------------------------------------------------------------
constexpr gaddr::GameAddr kTexBuf{0x80096364u};      // r13-0x4A3C: the room's picture (MissionSelectDraw copies the target here)
constexpr gaddr::GameAddr kTexObj{0x7FE1E410u};      // ... and draws it to the screen with this texture object
constexpr gaddr::GameAddr kDim{0x800963A0u};         // r13-0x4A00: screen brightness, MissionSelectDraw dims when not 1
constexpr gaddr::GameAddr kNoCursorSave{0x8009640Du};  // r13-0x4993: set = the game never writes the save's last mission
constexpr gaddr::GameAddr kLight{0x7FE1E430u};       // the room's light colours, lerped between the two below
constexpr gaddr::GameAddr kLightFrom{0x7FDE6650u}, kLightTo{0x7FDE6660u};
constexpr gaddr::GameAddr kRoomLoopEnd{0x7FDE8219u};  // set: MissionSelectMode's frame loop ends
constexpr gaddr::GameAddr kChosenCraft{0x7FDE826Cu};
constexpr gaddr::GameAddr kCraftTable{0x8006151Cu};  // craft index -> craft id (the game's L+R+A path)
constexpr gaddr::GameAddr kBriefingName{0x7FDE6B44u};  // "briefing": the room's resources
constexpr u32 kW = 0x280, kH = 0x108;
constexpr u32 kAmbientSfx1 = 0x1DD, kAmbientSfx2 = 0x1DE, kSelectSfx = 0x1E1, kBackSfx = 0x1E2;
constexpr u32 kPadB = 0x200;
// MissionSelectInit's float constants (r2 = 0x8009EA20)
constexpr float kFov = 2.1052632f;       // r2-0x2E64
constexpr float kLightDelay = 1.0f;      // the lights hold, then dim
constexpr float kLightRate = 0.5f;       // r2-0x2DFC, per second
constexpr float kLeaveRate = 1.3f;       // r2-0x2DE8, per second
constexpr float kCameraLoopTo = 2.0f;    // r2-0x2DD0: the camera flight loops back to 2 s

struct State {
    bool built = false;
    bool leaving = false, launch = false, ended = false;
    float lightT = 0, lightDelay = 0, leaveT = 0, camTime = 0, dim = 1;
    u32 sfx1 = 0, sfx2 = 0;
};
State s;

// A guest call (control::guestCall); returns r3 and f1
struct Ret {
    u32 r3;
    float f1;
};
template <class F>
Ret call(Ctx& c, void (*fn)(Ctx&), F&& setup) {
    Ctx after;
    ::rt::control::guestCall(c, setup, fn, &after);
    return Ret{after.r[3], float(after.f[1])};
}
Ret call(Ctx& c, void (*fn)(Ctx&)) {
    return call(c, fn, [](Ctx&) {});
}
void setF1(Ctx& c, float v) { c.f[1] = c.ps1[1] = double(v); }

}  // namespace

// ---- MissionSelectInit 7FD7F9AC, room only -----------------------------------------------------------------
void init(Ctx& c) {
    s = State{};
    wr8(kNoCursorSave, 1);  // (7FD7F9F4: nothing here is a mission of the save's)
    // 7FD7FAB8..7FD7FB1C: the render target, the field of view, the picture buffer and its texture object
    call(c, RoomRenderTargetSet, [](Ctx& t) { t.r[3] = kW, t.r[4] = kH, t.r[5] = 1, t.r[6] = 0; });
    call(c, CameraSetFov, [](Ctx& t) { setF1(t, kFov); });
    const u32 size = call(c, gfn::GXGetTexBufferSize, [](Ctx& t) {
                         t.r[3] = kW, t.r[4] = kH, t.r[5] = 4, t.r[6] = 0, t.r[7] = 1;
                     }).r3;
    const u32 buf = call(c, gfn::HeapAlloc, [&](Ctx& t) { t.r[3] = size, t.r[4] = 0x20000; }).r3;
    wr32(kTexBuf, buf);
    call(c, gfn::GXInitTexObj, [&](Ctx& t) {
        t.r[3] = kTexObj, t.r[4] = buf, t.r[5] = kW, t.r[6] = kH, t.r[7] = 4, t.r[8] = 0, t.r[9] = 0, t.r[10] = 0;
    });
    // 7FD7FB20 / 7FD7FB24: the room models' and the pilots' animations
    // (7FD7FB28 "noise" for the panels, 7FD7FB2C.. the fonts, 7FD7FBA8.. the 8 button / medal sprites, 7FD7FC64 the
    // craft wireframes, 7FD7FC68..7FD80184 the 9 texts: grid, not copied)
    call(c, RoomModelsAnimFind);
    call(c, RoomPilotAnimsFind);
    // 7FD80188: the camera flight's files (7FD8018C..7FD801C8 the cursor from the save, the cost text: grid)
    call(c, RoomCameraAnimFind);
    // 7FD801D4 / 7FD801D8: the room's models and the pilots (7FD80220 MissionPanelsCreate: grid)
    call(c, RoomModelsCreate);
    call(c, RoomPilotsCreate);
    // 7FD80224 / 7FD80228: the camera flight, from its start
    call(c, RoomCameraAnimSetup);
    s.camTime = call(c, RoomCameraAnimStart).f1;
    // 7FD8027C..7FD802B4: lights bright for 1 s, then dimming; screen at full brightness; the leave fade full
    s.lightT = 0, s.lightDelay = kLightDelay, s.leaveT = 1, s.dim = 1;
    wr32(kDim, d2s(1.0));
    // 7FD802C0..7FD802E0: the music and the two ambient loops
    call(c, gfn::MusicPlay, [](Ctx& t) {
        t.r[3] = 0x58, t.r[4] = 0x27, t.r[5] = 0x63, t.r[6] = 0, t.r[7] = 0xFFFFFFFFu;
        setF1(t, 0.0f);
    });
    s.sfx1 = call(c, gfn::SfxPlay, [](Ctx& t) { t.r[3] = kAmbientSfx1, t.r[4] = 0x40; }).r3;
    s.sfx2 = call(c, gfn::SfxPlay, [](Ctx& t) { t.r[3] = kAmbientSfx2, t.r[4] = 0x40; }).r3;
    s.built = true;
    logf("missions", "custom missions room built");
}

// The game's B path (7FD80CD8) and L+R+A launch (7FD80BD0..7FD80CF4): the exit kind, the sound, the preload of
// what comes next (AssetPreloadStart 0 the front end, 3 the mission); update() then fades out.
void leave(Ctx& c, bool launch, int host) {
    if (!s.built || s.leaving) return;
    call(c, gfn::VoiceQueueClear);
    call(c, gfn::VoiceStopAll);
    if (launch) {
        wr32(gaddr::kMainMode, 3);  // straight into the level (no hangar)
        wr32(gaddr::kMission, u32(host));
        wr32(gaddr::kMissionPart, 0);
        const u32 idx = call(c, gfn::MissionDefaultCraft, [&](Ctx& t) { t.r[3] = u32(host); }).r3;
        if (idx < 16) wr32(kChosenCraft, rd32(kCraftTable + idx * 4));
    }
    call(c, gfn::SfxPlay, [&](Ctx& t) { t.r[3] = launch ? kSelectSfx : kBackSfx, t.r[4] = 0x40; });
    call(c, AssetPreloadStart, [&](Ctx& t) { t.r[3] = launch ? 3u : 0u; });
    s.leaving = true, s.launch = launch;
    if (launch) logf("missions", "custom missions room: launching host l%02d", host);
    else logf("missions", "custom missions room: back to the main menu");
}
bool leaving() { return s.built && s.leaving; }

// ---- MissionSelectUpdate 7FD806C0, room only ---------------------------------------------------------------
void update(Ctx& c) {
    if (!s.built) return;
    const float dt = float(c.f[1]);
    // (7FD80700..7FD81400 the controller, the cursor, the cell / craft choice and the texts: grid. The mod's
    // window has the controller; with no mod window open, B still leaves, so the room can't trap anyone.)
    if (!s.leaving && !modui::windowOpen() && (call(c, gfn::PadPressed, [](Ctx& t) { t.r[3] = kPadB; }).r3 & 0xFF))
        leave(c, false, -1);
    // 7FD81400..7FD81594 leaving: back fades the screen out (a launch keeps it, as the game's), then the loop ends
    if (s.leaving && !s.ended) {
        const float step = kLeaveRate * dt;
        if (!s.launch) {
            s.dim = std::clamp(s.dim - step, 0.0f, 1.0f);
            wr32(kDim, d2s(double(s.dim)));
        }
        s.leaveT -= step;
        if (s.leaveT <= 0) {  // (the game waits for its panels here too: there are none)
            if (!s.launch) wr32(gaddr::kMainMode, 0);  // 7FD81590: the front end comes next
            call(c, RoomLeaveVideo);
            wr8(kRoomLoopEnd, 1);
            s.ended = true;
        }
    }
    // 7FD819DC..7FD81A40: the light colours, bright, then dimming
    call(c, RoomLightLerp, [&](Ctx& t) {
        t.r[3] = kLight, t.r[4] = kLightFrom, t.r[5] = kLightTo;
        setF1(t, s.lightT);
    });
    if (s.lightDelay <= 0) s.lightT = std::min(s.lightT + kLightRate * dt, 1.0f);
    else s.lightDelay -= dt;
    // 7FD81A44: the room models
    call(c, RoomModelsTimer);
    // 7FD81A48..7FD81A84: the camera flight, looping back to 2 s at its end
    call(c, RoomCameraAnimApply, [&](Ctx& t) { setF1(t, s.camTime); });
    s.camTime += dt;
    const float end = call(c, RoomCameraAnimEnd).f1;
    if (s.camTime >= end) s.camTime = kCameraLoopTo + (s.camTime - end);
}

// ---- MissionSelectExit 7FD80300, room only -----------------------------------------------------------------
void exit(Ctx& c) {
    if (!s.built) return;
    // 7FD80314..7FD80324: the ambient loops, the camera flight
    call(c, SfxLoopStop, [&](Ctx& t) { t.r[3] = s.sfx1; });
    call(c, SfxLoopStop, [&](Ctx& t) { t.r[3] = s.sfx2; });
    call(c, RoomCameraAnimFree);
    // (7FD80328..7FD803A8 texts, crafts, wireframes, fonts; 7FD803AC.. the sprites; 7FD80410 the panels: grid)
    // 7FD8040C / 7FD80414: the pilots and the room's models
    call(c, RoomPilotsDelete);
    call(c, RoomModelsDelete);
    // 7FD80418..7FD80428: the room's resources and its picture buffer
    call(c, ResourceUnload, [](Ctx& t) { t.r[3] = kBriefingName; });
    call(c, gfn::HeapFree, [](Ctx& t) { t.r[3] = rd32(kTexBuf); });
    wr32(kTexBuf, 0);
    s = State{};
    logf("missions", "custom missions room deleted");
}

}  // namespace rt::customroom
