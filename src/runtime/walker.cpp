// Walkers under engine control: see walker.h (how) and control.h (the owner, inputs, camera).
#include "walker.h"

#include "control.h"
#include "guns.h"
#include "objects.h"
#include "ship_lights.h"
#include "spline_path.h"
#include "weapon_models.h"
#include "wingman_cmd.h"
#include "world_spawn.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"
#include "tunables.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rt::walker {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr u32 kCutsceneFlag = 0x20;          // object +0: ObjectListUpdate's cutscene mode (no path step, no head AI)
constexpr u32 kCollisionMask = 0xC;          // as WalkerState1?'s ground ray
constexpr double kProbeHeight = 8.0;         // the collision ray ahead starts this far up (above the knees)
constexpr auto& JointAngleSet = gfn::JointAngleSet;  // (anim r3, joint r4, angle f1 radians)
constexpr auto& AtstGunFire = gfn::AtstGunFire;    // (atst r3, gun r4): one bolt from gun node 0x26 / 0x27
constexpr auto& AtptGunFire = gfn::AtptGunFire;    // (atpt r3, gun r4): one bolt from gun node 8 / 9
// The joint animator (AnimCreate? 7FC972BC: walkers make theirs with 3 clip instances of 0x88 bytes in 1 slot):
// +0 instances, +0x28 slots (0x38 each: +0 instance pointers, +4 weight tween, +0x30 weight sum, +0x34 layer,
// +0x36 room, +0x37 playing). Each frame AnimAdvance? mixes every playing instance by its weight (tween +0x60, value
// +0x68) and drops one whose weight has reached 0 (AnimInstanceStep? 7FC97C5C), so clips can crossfade; the game's
// AnimPlayClip? just never does (it stops the slot's clips first).
constexpr auto& AnimSlotPlay = gfn::AnimSlotPlay;     // (slot r3, instance r4, find clip r5, clip r6, r7 (+0x4C), index r8 (-1: a
                                               //  free one), callback r9, weight from f1, to f2, over f3 s, fade out the same
                                               //  clip already playing over f4 s, start phase f5): instance r3 (0: slot full)
constexpr auto& AnimFreeInstance = gfn::AnimFreeInstance; // (animator r3, layer r4): a free instance's index, < 0 none
constexpr auto& AnimInstanceFade = gfn::AnimInstanceFade; // (instance r3, 0 r4, weight f1, over f2 s)
constexpr gaddr::GameAddr kAtstClips{0x7FDF8230u};         // WalkerState1?'s AT-ST clips: [+0] walk, [+4] stand
constexpr gaddr::GameAddr kAtstWalkCallback{0x7FD149F4u};  // the walk clip's callback (AnimPlayClip?'s r7 there)

struct Kind {
    gaddr::GameAddr vtable;
    const char* name;
    u32 animOff;      // the joint anim (head joints 0 yaw, 4 pitch)
    u32 clipOff;      // the playing body clip (AnimPlayClip?'s instance: +8 start, +0xC end, +0x24 time into it)
    u32 clipIdOff;    // which clip that is (WalkerState1? compares it with the walk / stand clip); 0: no crossfade
    gaddr::GameAddr clipTable;    // [+0] walk, [+4] stand
    gaddr::GameAddr walkCallback;
    u32 headNode;     // the camera's mount node
    void (*gunFire)(Ctx&);
    u32 gunOff;       // the gun block the fire function takes (0: the first of guns::list)
    double speed;     // top speed when the class has none (objects::walkSpeed)
    double radius;    // the collision ray reaches this far past the step
    u32 targetOff;    // its head AI's target handle
    void (*headAim)(Ctx&);  // its head AI (walker r3): head joints toward the target; Update skips it under flag 0x20
    u32 headSkipOff;  // a byte that, when set, makes Update skip the head AI too
};
constexpr Kind kKinds[] = {
    // OBJatst: Update 7FD165D0, head node 0x28 (AtstHeadAim? 7FD15A20); confirmed 2026-12-01
    {0x7FDD59ECu, "AT-ST", 0x1A0, 0x1A4, 0x1B0, kAtstClips, kAtstWalkCallback, 0x28, AtstGunFire, 0, 22.0, 6.0, 0x1C8, gfn::AtstHeadAim, 0x336},
    // OBJatpt: Update 7FD049E8, AtptHeadAim? 7FD0409C node 0x0A; gun block +0x1D0 (its fire callback +0x260 = 7FD0375C)
    // (AT-PT: clip +0x1BC a guess, anim + 4 as the AT-ST; its clip table not decoded: no crossfade, the game's switch)
    {0x7FDD2294u, "AT-PT", 0x1B8, 0x1BC, 0, 0, 0, 0x0A, AtptGunFire, 0x1D0, 16.0, 4.0, 0x1D8, gfn::AtptHeadAim, 0x345},
};

double wrapDeg(double a) {
    a = std::fmod(a + 180.0, 360.0);
    return (a < 0 ? a + 360.0 : a) - 180.0;
}
double approach(double v, double target, double step) { return v < target ? std::min(target, v + step) : std::max(target, v - step); }
const Kind* kindOf(u32 obj) {
    const u32 vt = pk32(obj + 0x80);
    for (const Kind& k : kKinds)
        if (k.vtable == vt) return &k;
    return nullptr;
}
const Kind& kindOf(const control::Entry& e) { return *static_cast<const Kind*>(e.profile); }

// Stopping: the game swaps the walk clip for the stand clip the frame the speed reaches 0, with no blend
// (WalkerState1? -> AnimPlayClip? 7FC9718C stops the old clip), so stopping mid-stride snapped the legs. Let go, a
// walker keeps a slow pace until its walk clip reaches a stance (where the walk starts from standing: its start, or
// half way, the other foot), then stops there.
RT_TUNE(kSettleSpeed, "walker_control", "settle_speed", 0.35f, 0.05f, 1.f, 1.f,
        "fraction of top speed the walk keeps while it finishes its step before stopping");
RT_TUNE(kSettleMax, "walker_control", "settle_max", 2.5f, 0.f, 5.f, 1.f,
        "longest time a walker finishes its step before it stops anyway (0 = stops at once, as the game)");
// (2026-12-06: stopping at 0.5 still snapped; 0 is where the game starts the walk from standing)
RT_TUNE(kStancePhaseA, "walker_control", "stance_phase", 0.f, 0.f, 0.999f, 1.f,
        "walk clip phase (0..1) the walker stops at (0 = where the game starts its walk from standing)");
RT_TUNE(kStancePhaseB, "walker_control", "second_stance_phase", -1.f, -1.f, 0.999f, 1.f,
        "a second phase it may stop at instead (the other foot, e.g. 0.5); -1 = none");

RT_TUNE(kBlendToStand, "walker_control", "blend_to_stand", 0.4f, 0.f, 3.f, 1.f,
        "seconds the walk fades into the standing pose when it stops (0 = the game's snap)");
RT_TUNE(kBlendToWalk, "walker_control", "blend_to_walk", 0.2f, 0.f, 3.f, 1.f,
        "seconds the standing pose fades into the walk when it sets off (0 = the game's snap)");

// where the walk clip is, 0..1 (-1: none)
double clipPhase(u32 obj, const Kind& k) {
    const u32 inst = pk32(obj + k.clipOff);
    if (!guestPtr(inst)) return -1;
    const double len = pkf(inst + 0xC) - pkf(inst + 8), tm = pkf(inst + 0x24);
    if (!std::isfinite(len) || !std::isfinite(tm) || len <= 1e-4) return -1;
    double p = std::fmod(tm / len, 1.0);
    return p < 0 ? p + 1.0 : p;
}
// the phase passed a stance point between last and now (it only runs forward)
bool passedStance(double last, double now) {
    auto passed = [&](double s) { return last <= now ? (last < s && s <= now) : (last < s || s <= now); };
    return passed(kStancePhaseA) || (kStancePhaseB >= 0 && passed(kStancePhaseB));
}

// scratch room for the game's calls: above the frame control::guestCall makes (r1 - 0x200) and below our caller's
u32 scratch(const Ctx& c, u32 off) { return ((c.r[1] - 0x1C0u) & ~0xFu) + off; }
void wrVec(u32 a, const double v[3]) {
    for (u32 i = 0; i < 3; i++) wrf(a + 4 * i, v[i]);
}

// 3b. before the game's update: walk <-> stand as a crossfade. WalkerState1? plays the walk or stand clip by speed
// (+0xC0, 0 = stand) whenever its clip (+0x1B0) isn't the one wanted, with no blend. We start the wanted one first
// fading in and fade the old one out, then mark it as the game's clip, so the game finds nothing to change.
void blendClips(Ctx& c, u32 obj, bool stand, const Kind& k) {
    if (!k.clipIdOff) return;
    const double secs = stand ? kBlendToStand : kBlendToWalk;
    const u32 want = pk32(k.clipTable + (stand ? 4 : 0));
    const u32 cur = pk32(obj + k.clipIdOff);
    if (secs <= 0 || !want || cur == want) return;
    const u32 anim = pk32(obj + k.animOff), slot = guestPtr(anim) ? pk32(anim + 0x28) : 0;
    if (!guestPtr(slot) || !guestPtr(pk32(anim))) return;
    const s32 idx = s32(control::guestCall(c, AnimFreeInstance, anim, rd8(slot + 0x34)));
    if (idx < 0) return;  // (none free: the game switches as before)
    // AnimFreeInstance 7FC98794 CLAIMS the lowest free bit of the 8 in +0xD (and counts it in +0xE) without looking at
    // how many instances the anim has (+0xC). A claim we can't use must be given back: a bit left set past the count
    // made JointAngleSet 7FC98BD4 (it sets the head joints in every claimed layer) write through a layer the model
    // instance doesn't have (crash 2026-12-13, challenge wave: script-walked AT-STs stopping and starting, guest write
    // to 5B376115 in ModelAnimSetTime? layer 3)
    auto giveBack = [&] {
        wr8(anim + 0xD, rd8(anim + 0xD) & ~(1u << idx));
        if (const u32 n = rd8(anim + 0xE)) wr8(anim + 0xE, n - 1);
    };
    if (idx >= s32(s8(rd8(anim + 0xC)))) return giveBack();
    const u32 inst = pk32(anim) + u32(idx) * 0x88;
    const u32 got = control::guestCall(c, AnimSlotPlay, {slot, inst, want, want, want, 0xFFFFFFFFu, stand ? 0u : u32(k.walkCallback)},
                                       {0.0, 1.0, secs, 0.0, 0.0});
    if (!got) return giveBack();
    const u32 old = pk32(obj + k.clipOff);
    if (guestPtr(old) && old != got) control::guestCall(c, AnimInstanceFade, {old, 0}, {0.0, secs});
    wr32(obj + k.clipIdOff, want);
    wr32(obj + k.clipOff, got);
}

// 1. body: speed, heading, the ray ahead, then rows, place, velocity and speed as the path follower writes them
void stepBody(Ctx& c, control::Entry& e, double dt) {
    const Kind& k = kindOf(e);
    const control::Tuning& t = e.t;
    double move = e.in.move, turnDeg = e.in.turn * t.turnRate * t.turnSign;
    double top = t.maxSpeed;
    if (e.walkTo) {  // walk_to: turn toward the point at the turn rate, walk once roughly facing it
        const double dx = e.walkPoint[0] - pkf(e.obj + 0xA8), dz = e.walkPoint[2] - pkf(e.obj + 0xB0);
        const double dist = std::sqrt(dx * dx + dz * dz);
        if (dist < std::max(2.0, k.radius * 0.5)) {
            e.walkTo = false, move = 0, turnDeg = 0;
        } else {
            const double diff = wrapDeg(std::atan2(dx, dz) / kDeg - e.heading);
            turnDeg = dt > 0 ? std::clamp(diff / dt, -t.turnRate, t.turnRate) : 0.0;
            move = std::fabs(diff) < 45.0 ? 1.0 : 0.0;
            if (e.walkSpeed > 0) top = e.walkSpeed;
            if (dist < top) top = std::max(2.0, dist);  // (slows into the point)
        }
    }
    const double target = move >= 0 ? move * top : move * top * t.backSpeed;
    const double before = e.speed;
    e.speed = approach(e.speed, target, t.accel * dt);
    // let go: finish the step (kSettle*), then stop on a stance
    const double phase = clipPhase(e.obj, k);
    if (target == 0 && before != 0 && phase >= 0 && e.settleT < kSettleMax && dt > 0) {
        e.settleT += dt;
        const double crawl = kSettleSpeed * top;
        if (e.lastPhase >= 0 && std::fabs(before) <= crawl * 1.01 && passedStance(e.lastPhase, phase)) {
            e.speed = 0;
            logf("control", "%s %08X stopped on its step (phase %.2f after %.2f s)", k.name, e.obj, phase, e.settleT);
        } else if (std::fabs(e.speed) < crawl) {
            e.speed = before > 0 ? crawl : -crawl;
        }
    } else if (target != 0 || before == 0) {
        e.settleT = 0;
    }
    e.lastPhase = phase;
    if (std::fabs(e.speed) < 0.01) e.speed = 0;  // (the game's stand test: a speed of 0 exactly, as blendClips reads it)
    e.heading = wrapDeg(e.heading + turnDeg * dt);
    const double h = e.heading * kDeg;
    const double f[3] = {std::sin(h), 0.0, std::cos(h)};
    const double r[3] = {e.rightSign * std::cos(h), 0.0, -e.rightSign * std::sin(h)};

    const bool wasBlocked = e.blocked;
    e.blocked = false;
    if (t.collide && std::fabs(e.speed) > 1e-3 && dt > 0) {
        const double sgn = e.speed > 0 ? 1.0 : -1.0;
        const double from[3] = {pkf(e.obj + 0xA8), pkf(e.obj + 0xAC) + kProbeHeight, pkf(e.obj + 0xB0)};
        const double dir[3] = {f[0] * sgn, 0.0, f[2] * sgn};
        const u32 a = scratch(c, 0), d = scratch(c, 0x10), out = scratch(c, 0x80);  // (out: room for 0x70 bytes)
        wrVec(a, from), wrVec(d, dir);
        const u32 hit = control::guestCall(c, gfn::CollisionRay, a, d, kCollisionMask, out, std::fabs(e.speed) * dt + k.radius);
        if (hit & 0xFF) {
            e.blocked = true;
            e.speed = 0;
            if (!wasBlocked)
                logf("control", "%s %08X stopped: collision ray hit at (%.1f, %.1f, %.1f)", k.name, e.obj, pkf(out), pkf(out + 4), pkf(out + 8));
        }
    }
    for (u32 i = 0; i < 3; i++) {
        wrf(e.obj + 0x84 + i * 4, r[i]);
        wrf(e.obj + 0x90 + i * 4, i == 1 ? 1.0 : 0.0);
        wrf(e.obj + 0x9C + i * 4, f[i]);
    }
    wrf(e.obj + 0xA8, pkf(e.obj + 0xA8) + f[0] * e.speed * dt);
    wrf(e.obj + 0xB0, pkf(e.obj + 0xB0) + f[2] * e.speed * dt);
    wrf(e.obj + 0xB4, f[0] * e.speed), wrf(e.obj + 0xB8, 0.0), wrf(e.obj + 0xBC, f[2] * e.speed);
    wrf(e.obj + 0xC0, std::fabs(e.speed));  // (the walk / stand clip and the walk's pace come from it)
}

// 2. head: toward the input / angles / point, within its limits, onto the joints before the update poses the model
void stepHead(Ctx& c, control::Entry& e, double dt) {
    const control::Tuning& t = e.t;
    if (e.look == control::Look::Object) {
        if (guestPtr(e.lookObj) && pk32(e.lookObj + 0x80) == e.lookObjVt)
            for (u32 i = 0; i < 3; i++) e.lookPoint[i] = pkf(e.lookObj + 0xA8 + 4 * i);
        else
            e.look = control::Look::Input, e.in.lookYaw = e.in.lookPitch = 0;
    }
    if (e.look == control::Look::Point || e.look == control::Look::Object) {
        const double from[3] = {e.haveMount ? e.mount[9] : pkf(e.obj + 0xA8), e.haveMount ? e.mount[10] : pkf(e.obj + 0xAC) + 14.0,
                                e.haveMount ? e.mount[11] : pkf(e.obj + 0xB0)};
        const double dx = e.lookPoint[0] - from[0], dy = e.lookPoint[1] - from[1], dz = e.lookPoint[2] - from[2];
        e.wantYaw = wrapDeg(std::atan2(dx, dz) / kDeg - e.heading);
        e.wantPitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz)) / kDeg;
    }
    // smooth: the sticks' turn speed eases in and out; toward a target (mouse, angles, a point) the head eases out
    // as it arrives (look_smoothing), no faster than head_rate (the mouse: 3 x, so a quick flick keeps up)
    const double ease = t.lookSmoothing > 0 ? 1.0 - std::exp(-dt / t.lookSmoothing) : 1.0;
    if (e.look == control::Look::Input) {
        e.lookVelYaw += (e.in.lookYaw * t.headRate - e.lookVelYaw) * ease;
        e.lookVelPitch += (e.in.lookPitch * t.headRate - e.lookVelPitch) * ease;
        e.headYaw += e.lookVelYaw * dt;
        e.headPitch += e.lookVelPitch * dt;
    } else {
        const double cap = t.headRate * (e.look == control::Look::Mouse ? 3.0 : 1.0) * dt;
        double dy = control::headYawIn(t, e.wantYaw) - e.headYaw;
        if (t.turnAll == 1) dy = wrapDeg(dy);  // (the short way round)
        const double dp = std::clamp(e.wantPitch, -t.pitchDown, t.pitchUp) - e.headPitch;
        e.headYaw += std::clamp(dy * ease, -cap, cap);
        e.headPitch += std::clamp(dp * ease, -cap, cap);
        e.lookVelYaw = e.lookVelPitch = 0;
    }
    e.headYaw = control::headYawIn(t, e.headYaw);
    e.headPitch = std::clamp(e.headPitch, -t.pitchDown, t.pitchUp);
    const u32 anim = pk32(e.obj + kindOf(e).animOff);
    if (!guestPtr(anim)) return;
    control::guestCall(c, JointAngleSet, anim, 0, 0, 0, e.headYaw * kDeg * t.yawSign);
    control::guestCall(c, JointAngleSet, anim, 4, 0, 0, -e.headPitch * kDeg * t.pitchSign);
}

// 4. after the update: the head node (camera mount, control.head), then shots
void afterUpdate(Ctx& c, control::Entry& e, double dt) {
    const Kind& k = kindOf(e);
    e.haveMount = false;
    if (const u32 model = pk32(e.obj + 0xC8)) {  // (a model instance handle, passed as the game passes it)
        const u32 out = scratch(c, 0x40);
        control::guestCall(c, gfn::ModelNodeMatrix, out, model, e.obj + 0x84, k.headNode);
        for (u32 i = 0; i < 12; i++) e.mount[i] = pkf(out + i * 4);
        e.haveMount = std::isfinite(e.mount[9]) && std::isfinite(e.mount[10]) && std::isfinite(e.mount[11]);
    }
    e.fireTimer = std::max(0.0, e.fireTimer - dt);
    if ((e.in.fire || e.fireQueued > 0) && e.fireTimer <= 0) {
        u32 gun = k.gunOff ? e.obj + k.gunOff : 0;
        if (!gun) {
            const std::vector<guns::Gun> gl = guns::list(e.obj);
            if (!gl.empty()) gun = gl.front().addr;
        }
        if (gun) {
            worldspawn::firingOnPurpose(true);  // (a bolt we asked for: never held)
            control::guestCall(c, k.gunFire, e.obj, gun);
            worldspawn::firingOnPurpose(false);
        }
        e.fireTimer = e.t.fireInterval;
        if (e.fireQueued > 0) e.fireQueued--;
    }
    control::updated(c, e);
}

// cutscene playback (walker::script): walkers moved along a recorded track this frame, at this ground speed
struct Scripted {
    u32 obj;
    double speed;
    bool head;            // a recorded head: yaw / pitch (degrees, body-relative) onto its joints
    double yaw, pitch;
};
std::vector<Scripted> s_scripted;
// a scripted walker's walk between frames: the pace its legs walk at and its stop, as a driven one's (stepBody)
struct Settle {
    u32 obj;
    double anim = 0;        // the speed its legs walked at last frame
    double settleT = 0;     // seconds finishing its step since the track stopped
    double lastPhase = -1;
};
std::vector<Settle> s_settle;
Settle& settleOf(u32 obj) {
    for (Settle& st : s_settle)
        if (st.obj == obj) return st;
    if (s_settle.size() >= 64) s_settle.clear();
    s_settle.push_back(Settle{obj});
    return s_settle.back();
}

// a scripted walker's update: the cutscene has put it where its track has it (rows, place); its velocity and speed
// (+0xB4..+0xC0) follow, then the game's own Update with the cutscene flag on for the call, as for a controlled walker
// (no path step, no head AI; the ground snap, and the walk / stand clip and its pace from the speed, run)
void scriptedUpdate(Ctx& c, const Scripted& s, void (*orig)(Ctx&)) {
    const u32 obj = s.obj;
    const Kind* k = kindOf(obj);
    if (k && s.head)  // (as stepHead: before the update poses the model; AT-ST signs)
        if (const u32 anim = pk32(obj + k->animOff); guestPtr(anim)) {
            control::guestCall(c, JointAngleSet, anim, 0, 0, 0, s.yaw * kDeg);
            control::guestCall(c, JointAngleSet, anim, 4, 0, 0, -s.pitch * kDeg);
        }
    // 2026-12-07 (playback snapped from walk to the stand pose): as when DRIVE lets go, a track that stops lets
    // the legs finish their step at the settle pace (the place stays the track's: only the legs move) until the walk
    // clip reaches a stance (settle_max at most), and walk <-> stand crossfade (blend_to_stand / blend_to_walk)
    double speed = s.speed;
    if (k) {
        Settle& st = settleOf(obj);
        const double dt = std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25);
        const double phase = clipPhase(obj, *k);
        if (speed == 0 && st.anim > 0 && phase >= 0 && st.settleT < kSettleMax && dt > 0) {
            st.settleT += dt;
            const double top = objects::walkSpeed(obj) > 0 ? objects::walkSpeed(obj) : k->speed;
            if (!(st.lastPhase >= 0 && passedStance(st.lastPhase, phase))) speed = kSettleSpeed * top;
        } else if (speed > 0) {
            st.settleT = 0;
        }
        st.lastPhase = phase;
        st.anim = speed;
        blendClips(c, obj, speed == 0, *k);
    }
    double f[3] = {pkf(obj + 0x9C), 0.0, pkf(obj + 0xA4)};
    const double len = std::sqrt(f[0] * f[0] + f[2] * f[2]);
    if (len > 1e-6) f[0] /= len, f[2] /= len;
    wrf(obj + 0xB4, f[0] * speed), wrf(obj + 0xB8, 0.0), wrf(obj + 0xBC, f[2] * speed);
    wrf(obj + 0xC0, speed);
    const u32 vt = pk32(obj + 0x80), flags = pk32(obj);
    const bool setFlag = !(flags & kCutsceneFlag);
    if (setFlag) wr32(obj, flags | kCutsceneFlag);
    {
        const Ctx saved = c;
        orig(c);
        c = saved;
    }
    if (setFlag && guestPtr(obj) && pk32(obj + 0x80) == vt) wr32(obj, pk32(obj) & ~kCutsceneFlag);
}

// the walker whose Update runs now, while it wears a skin (hle JointAngleSet: its head joints pose the skin's head)
u32 s_skinned = 0;
// skinned walkers' aim while their head AI aims (setSkinAim): all = the head turns all the way round; yaw / pitch = where
// its skin's head and barrel point (radians, body-relative); rate = how fast they turn (deg / s); tilt = its barrel's
// limits (degrees)
struct SkinAim {
    u32 obj, vt;
    bool all;
    double rate, tiltMin, tiltMax, yaw = 0, pitch = 0;
};
std::vector<SkinAim> s_aims;
SkinAim* aimOf(u32 obj) {
    for (SkinAim& t : s_aims)
        if (t.obj == obj) return guestPtr(obj) && pk32(obj + 0x80) == t.vt ? &t : nullptr;
    return nullptr;
}
// its head AI's live target, 0 none
u32 aiTarget(const SkinAim& t, const Kind& k) {
    const u32 target = lua::wingcmd::objectOfHandle(pk32(t.obj + k.targetOff));
    return target && !(pk32(target) & 2u) ? target : 0;
}
double frameStep(double rate) { return rate * kDeg * std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25); }
// its head AI's yaw (radians, joint 0) for a walker turning all the way round: toward its target the short way round at
// its rate, from where it looks now (no target: the game's own)
double aiYawAll(SkinAim& t, const Kind& k, double gameYaw) {
    const u32 target = aiTarget(t, k);
    if (!target) return t.yaw = gameYaw;
    const double dx = pkf(target + 0xA8) - pkf(t.obj + 0xA8), dz = pkf(target + 0xB0) - pkf(t.obj + 0xB0);
    if (dx * dx + dz * dz < 1e-6) return t.yaw;
    const double want = wrapDeg((std::atan2(dx, dz) - std::atan2(pkf(t.obj + 0x9C), pkf(t.obj + 0xA4))) / kDeg) * kDeg;
    const double cap = frameStep(t.rate);
    t.yaw = wrapDeg((t.yaw + std::clamp(wrapDeg((want - t.yaw) / kDeg) * kDeg, -cap, cap)) / kDeg) * kDeg;
    return t.yaw;
}
// its skin's barrel pitch (radians, +: up, body-relative) while its head AI aims: from its first muzzle up / down to the
// target, within its tilt limits, at its rate (the AT-PT's own head pitch is measured from its own head, far above a
// low skin's barrel, and the game holds it within +-30 deg); no target or no muzzle: toward the game's own (gamePitch)
double aiPitch(SkinAim& t, const Kind& k, double gamePitch) {
    const u32 target = aiTarget(t, k);
    float m[12];
    double want = gamePitch;
    if (target && wmodels::skinMuzzleAt(t.obj, 0, m)) {
        double d[3], b[3] = {0, 0, 0};  // (the target from the muzzle; in the body's axes: right, up, forward)
        for (int i = 0; i < 3; i++) d[i] = pkf(target + 0xA8 + i * 4) - m[9 + i];
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 3; i++) b[r] += d[i] * pkf(t.obj + 0x84 + r * 12 + i * 4);
        const double flat = std::sqrt(b[0] * b[0] + b[2] * b[2]);
        if (std::isfinite(flat) && flat + std::fabs(b[1]) > 1e-3) want = std::atan2(b[1], flat);
    }
    if (!std::isfinite(want)) return t.pitch;
    want = std::clamp(want, t.tiltMin * kDeg, t.tiltMax * kDeg);
    const double cap = frameStep(t.rate);
    return t.pitch += std::clamp(want - t.pitch, -cap, cap);
}
// A walker riding one of our paths has the cutscene flag (spline_path.cpp: so its AI doesn't walk it off the curve), and
// Update skips its head AI under it: the head stayed forward and the gun (its bolts leave from the head's gun nodes) fired
// straight ahead. Its gun still finds a target (hle_AiGunUpdate lifts the flag for it), so the head AI runs here, before
// the update poses the model (as stepHead); in a cutscene too, unless the cutscene holds it (its ride then waits).
void pathHeadAim(Ctx& c, u32 obj) {
    const Kind* k = kindOf(obj);
    if (!k || !(pk32(obj) & kCutsceneFlag) || rd8(obj + k->headSkipOff) || !splinepath::walks(obj)) return;
    if (!guestPtr(pk32(obj + k->animOff))) return;
    control::guestCall(c, k->headAim, obj);
}
struct SkinnedUpdate {
    explicit SkinnedUpdate(u32 obj) { s_skinned = wmodels::skinned(obj) ? obj : 0; }
    ~SkinnedUpdate() { s_skinned = 0; }
};

// OBJatst / OBJatpt::Update (hle): see walker.h
void update(Ctx& c, void (*orig)(Ctx&)) {
    const u32 obj = c.r[3];
    const SkinnedUpdate skinned(obj);
    control::Entry* e = control::find(obj);
    if (!e || e->kind != control::Kind::Walker || pk32(obj + 0x80) != e->vt) {
        const auto it = std::find_if(s_scripted.begin(), s_scripted.end(), [&](const Scripted& s) { return s.obj == obj; });
        if (it == s_scripted.end()) {
            pathHeadAim(c, obj);
            return orig(c);
        }
        const Scripted s = *it;
        s_scripted.erase(it);  // (this frame's: the cutscene asks again each frame)
        return scriptedUpdate(c, s, orig);
    }
    const double dt = std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25);
    stepBody(c, *e, dt);
    stepHead(c, *e, dt);
    blendClips(c, obj, e->speed == 0, kindOf(*e));
    const u32 flags = pk32(obj);
    const bool setFlag = !(flags & kCutsceneFlag);
    if (setFlag) wr32(obj, flags | kCutsceneFlag);
    {
        const Ctx saved = c;
        orig(c);
        c = saved;
    }
    if (setFlag && guestPtr(obj) && pk32(obj + 0x80) == e->vt) wr32(obj, pk32(obj) & ~kCutsceneFlag);
    e = control::find(obj);  // (the update may have destroyed it: the entry goes next frame)
    if (e && pk32(obj + 0x80) == e->vt && !(pk32(obj) & 2u)) afterUpdate(c, *e, dt);
}
}  // namespace

bool accept(Ctx&, control::Entry& e, std::string& why) {
    const Kind* k = kindOf(e.obj);
    if (!k) return why.clear(), false;
    e.kind = control::Kind::Walker;
    e.profile = k;
    const double f[3] = {pkf(e.obj + 0x9C), pkf(e.obj + 0xA0), pkf(e.obj + 0xA4)};
    e.heading = std::atan2(f[0], f[2]) / kDeg;
    const double r0 = pkf(e.obj + 0x84), r2 = pkf(e.obj + 0x8C);
    e.rightSign = (r0 * std::cos(e.heading * kDeg) - r2 * std::sin(e.heading * kDeg)) < 0 ? -1.0 : 1.0;
    e.speed = 0;
    return true;
}

void tune(control::Entry& e) {
    if (e.t.turnAll < 0) {
        const SkinAim* a = aimOf(e.obj);
        e.t.turnAll = a && a->all ? 1 : 0;
    }
    if (e.t.maxSpeed < 0) {
        const double s = objects::walkSpeed(e.obj);
        e.t.maxSpeed = s > 0 ? s : kindOf(e).speed;
    }
}

void released(Ctx&, control::Entry& e) {
    for (u32 o : {0xB4u, 0xB8u, 0xBCu, 0xC0u}) wrf(e.obj + o, 0.0);
}

const char* kindName(const control::Entry& e) { return e.profile ? kindOf(e).name : ""; }

bool isWalker(u32 obj) { return guestPtr(obj) && kindOf(obj) != nullptr; }
void jointAngle(u32 anim, u32 joint, double angle) {
    if (!s_skinned || (joint != 0 && joint != 4)) return;
    const Kind* k = kindOf(s_skinned);
    if (!k || pk32(s_skinned + k->animOff) != anim || !std::isfinite(angle)) return;
    SkinAim* t = control::find(s_skinned) ? nullptr : aimOf(s_skinned);  // (its head AI's: control aims it itself)
    if (t && joint == 0 && t->all) angle = aiYawAll(*t, *k, angle);
    if (t && joint == 4) angle = -aiPitch(*t, *k, -angle);
    wmodels::setHostAim(s_skinned, joint == 0 ? 0 : 1, float(joint == 0 ? angle : -angle));
}
void setSkinAim(u32 obj, bool all, double rate, double tiltMin, double tiltMax) {
    std::erase_if(s_aims, [&](const SkinAim& t) { return t.obj == obj || !guestPtr(t.obj) || pk32(t.obj + 0x80) != t.vt; });
    if (!isWalker(obj)) return;
    if (tiltMin == 0 && tiltMax == 0) tiltMin = kSkinTiltMin, tiltMax = kSkinTiltMax;
    if (tiltMin > tiltMax) std::swap(tiltMin, tiltMax);
    if (s_aims.size() >= 64) s_aims.erase(s_aims.begin());
    s_aims.push_back({obj, pk32(obj + 0x80), all, rate > 0 ? rate : 120.0, std::clamp(tiltMin, -89.0, 89.0), std::clamp(tiltMax, -89.0, 89.0)});
}
void script(u32 obj, double speed, const double* head) {
    if (!isWalker(obj) || control::find(obj)) return;
    const Scripted s{obj, speed < 0.5 ? 0.0 : speed, head != nullptr, head ? head[0] : 0.0, head ? head[1] : 0.0};
    for (Scripted& o : s_scripted)
        if (o.obj == obj) return void(o = s);
    if (s_scripted.size() >= 64) s_scripted.clear();  // (stale ones: objects whose update never ran)
    s_scripted.push_back(s);
}
}  // namespace rt::walker

namespace rt {
// OBJatst::Update 7FD165D0 / OBJatpt::Update 7FD049E8 (hooks.txt): controlled walkers, see walker.h
// JointAngleSet? 7FC98BD4 (hle; anim r3, joint r4, angle f1 radians): a skinned walker's head yaw (joint 0) and pitch
// (joint 4, -pitch) as its head AI (AtstHeadAim? / AtptHeadAim?) or control (stepHead) sets them, for its skin's
// "_head" / "_barrel" (weapon_models setHostAim). Reads only its own arguments.
void hle_JointAngleSet(Ctx& c) {
    walker::jointAngle(c.r[3], c.r[4], c.f[1]);
    gfn::JointAngleSet_orig(c);
}
void hle_AtstUpdate(Ctx& c) { walker::update(c, gfn::AtstUpdate_orig); }
void hle_AtptUpdate(Ctx& c) {
    const u32 atpt = c.r[3];
    walker::update(c, gfn::AtptUpdate_orig);
    shiplights::walkerLights(c, atpt);  // (its lamps in a custom level)
}
}  // namespace rt
