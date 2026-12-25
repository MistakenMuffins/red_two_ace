// The camera API (camera_api.h).
#include "camera_api.h"

#include "camera_rig.h"
#include "ext.h"
#include "game_addrs.h"
#include "lang.h"
#include "mod_ui.h"
#include "model_nodes.h"
#include "object_track.h"
#include "play_mode.h"
#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>

namespace rt::gfx {
void toast(const std::string& text);  // gfx/menu.cpp
}

namespace rt::cam {
namespace {

// the world paused: 2% speed (as the cheats' freeze), not the hold's 1e-5 s frame: with that, the debris stopped but
// ships and AI kept going (2026-11-30, l02)
constexpr double kPausedSpeed = 0.02;
constexpr double kMinOrbitDist = 5.0;
// the far clip is 15000-40000 (VALUES.md 6.2) and the terrain draws to ~8000: framing stays inside it
constexpr double kMaxViewDist = 7000.0;
// top view over the pointer: the ground must be this close along its ray; higher over the ground is space, where the
// top view stays where the camera is
constexpr double kTopRayMax = 12000.0;
constexpr double kTopSpaceHeight = 8000.0;
constexpr const char* kRigName = "editor";  // (camera.owner() reports it: mods compare it)

enum class Seek { Off, Seeking, Active };
enum class Cmd { Toggle, FrameCraft, TopView, MapCenter, FrameObject, LockObject };
struct Command {
    Cmd cmd;
    u32 a = 0;
};

std::mutex s_mu;  // everything below that is not atomic
bool s_enabled = false;
Seek s_seek = Seek::Off;
double s_leftSign = -1.0;           // +0x00 = s_leftSign * right (checked when taken)
u32 s_camSeen = 0;                  // the game's camera object when the pose was taken (another: a new level)
bool s_havePose = false;
bool s_keepPose = false;            // setView before turning it on: start there
bool s_setEarly = false;            // setView while on but before the rig has the camera: start there (any camera object)
Cam s_target, s_shown;              // where the input puts it / where it is drawn (smoothed)
Cam s_gameCam;                      // where the game's camera was (home)
double s_gameFov = 60.0;
double s_smooth = 0.0;
bool s_paused = false;
std::vector<Cam> s_shots;
int s_activeShot = -1;              // index, -1 none
bool s_lookThrough = false;
bool s_lookPoseOn = false;
Cam s_lookPose;
bool s_lock = false;                // lock-to-view
std::vector<Command> s_cmds;
std::vector<Mark> s_marks;
u32 s_sel = 0;
V3 s_selPrev;
bool s_selPrevOk = false;
int s_basisVotes = 0;
u32 s_lockObj = 0;
double s_lockYaw = 0, s_lockPitch = -12.0 * kDeg, s_lockDist = 60.0;
bool s_lockTurn = true;
// orbit mode: where the input puts it / as shown (eased)
bool s_orbitOn = false;
V3 s_orbPivot;
double s_orbYawT = 0, s_orbPitchT = -15.0 * kDeg, s_orbDistT = 60.0;
double s_orbYaw = 0, s_orbPitch = -15.0 * kDeg, s_orbDist = 60.0;
double s_orbMin = 2.0, s_orbMax = 5000.0, s_orbSmooth = 0.35;
struct FloorProbe {
    double x = 0, y = 0, z = 0;
    int state = 0;  // 0 asked, 1 hit, 2 nothing below
    double hit = 0;
};
std::vector<FloorProbe> s_probes;
bool s_gridOn = false;
double s_gridY = 0;
V3 s_pointerEye, s_pointerDir;
int s_leftClicks = 0, s_rightClicks = 0;
float s_rightFx = 0, s_rightFy = 0;
bool s_topHit = false;
V3 s_topAt;

std::atomic<bool> s_activeFlag{false}, s_inMission{false};
std::atomic<u32> s_session{0};
std::atomic<int> s_basis{-1};          // -1 not known yet (rows assumed)
std::atomic<double> s_fwdSign{1.0};
std::atomic<bool> s_freezePlayer{true}, s_hidePlayer{false};
std::atomic<bool> s_gameKeys{false};
std::atomic<bool> s_toggleKey{false};
std::atomic<u32> s_playerCraft{0};
std::atomic<unsigned> s_busyBits{0}, s_movingBits{0};

double rdf(u32 a) { return s2d(rd32(a)); }
V3 vecAt(const float* m, int i) { return {m[i], m[i + 1], m[i + 2]}; }
// the game's camera (left, up, forward, eye) as a pose
Cam poseFrom(const float* m, V3 aim) {
    Cam c;
    c.eye = vecAt(m, 9);
    setFromForward(c, vecAt(m, 6));
    c.dist = std::clamp(len(aim - c.eye), 5.0, 5000.0);
    c.fov = 0.0;
    return c;
}
camrig::Pose rigPose(const Cam& c) {
    const Axes a = axes(c);
    const V3 v[4] = {a.right * s_leftSign, a.up, a.back * -1.0, c.eye};
    camrig::Pose p;
    for (int k = 0; k < 4; k++) p.m[k * 3] = float(v[k].x), p.m[k * 3 + 1] = float(v[k].y), p.m[k * 3 + 2] = float(v[k].z);
    p.fov = c.fov;
    return p;
}

// (s_mu held below)
Cam& edited() {
    if (s_lookThrough && s_lock && s_activeShot >= 0 && s_activeShot < int(s_shots.size())) return s_shots[size_t(s_activeShot)];
    return s_target;
}
// navigating while looking through (not locked) leaves the camera view, starting from the shot (Blender)
void leaveLook() {
    if (s_lookThrough && !s_lock) {
        if (s_activeShot >= 0 && s_activeShot < int(s_shots.size())) {
            const double dist = s_target.dist;
            s_target = s_shots[size_t(s_activeShot)];
            s_target.dist = dist;
            s_target.fov = 0.0;
        }
        s_lookThrough = false;
    }
}
void letGoLock() {
    if (s_lockObj) s_lockObj = 0, gfx::toast(lang::text("CAM_TOAST_LOCK_OFF"));
}
void setActive(int i) { s_activeShot = s_shots.empty() ? -1 : std::clamp(i, 0, int(s_shots.size()) - 1); }
void push(Cmd c, u32 a = 0) {
    if (s_cmds.size() < 64) s_cmds.push_back({c, a});
}

void setEnabledLocked(bool on, const char* who) {
    if (on == s_enabled) return;
    s_enabled = on;
    if (on) {
        s_session++;
    } else {
        s_paused = false;
        s_lookThrough = false;
        s_seek = Seek::Off;
        s_orbitOn = false;  // (orbit mode ends with the view)
        s_busyBits = s_movingBits = 0;
        camrig::release(kRigName);  // (the game's camera comes back at its next update)
        gfx::toast(lang::text("CAM_TOAST_FREE_CAMERA_OFF"));
    }
    logf("camera", "free camera %s (%s)", on ? "on" : "off", who);
}

// The map's middle and size: from where the tracked objects are and the craft, leaving out the farthest tenth on each
// side (strays parked far away, the Death Star). No level tells its own bounds; an empty custom level is a small area
// around the craft.
struct MapBox {
    V3 center;
    double half = 500.0;
    double top = 0.0;
};
MapBox mapBox(u32 craft) {
    std::vector<double> xs, ys, zs;
    auto add = [&](V3 p) {
        if (!finiteV(p) || std::fabs(p.x) > 1e6 || std::fabs(p.y) > 1e6 || std::fabs(p.z) > 1e6) return;
        xs.push_back(p.x), ys.push_back(p.y), zs.push_back(p.z);
    };
    if (craft) add(objPos(craft));
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        if (xs.size() >= 4096) break;
        if (o.ptr != craft) add(objPos(o.ptr));
    }
    MapBox b;
    if (xs.empty()) return b;
    auto at = [](std::vector<double>& v, double q) {
        std::sort(v.begin(), v.end());
        return v[size_t(std::clamp(q, 0.0, 1.0) * double(v.size() - 1) + 0.5)];
    };
    const double q = xs.size() >= 10 ? 0.1 : 0.0;
    const double x0 = at(xs, q), x1 = at(xs, 1.0 - q), z0 = at(zs, q), z1 = at(zs, 1.0 - q);
    const double ymid = at(ys, 0.5), ytop = at(ys, 1.0 - q);
    b.center = {(x0 + x1) * 0.5, ymid, (z0 + z1) * 0.5};
    b.half = std::clamp(std::max(x1 - x0, z1 - z0) * 0.5 * 1.1, 300.0, 12000.0);
    b.top = std::max(ytop, ymid);
    return b;
}
double fovOf(const Cam& c) { return (c.fov > 0 ? c.fov : s_gameFov) * kDeg; }
// how far back to see a ball of this radius whole
double fitDist(const Cam& c, double radius) { return radius / std::sin(std::clamp(fovOf(c), 10 * kDeg, 150 * kDeg) * 0.5); }

void runCommand(const Command& c, u32 craft) {
    switch (c.cmd) {
    case Cmd::Toggle: setEnabledLocked(!s_enabled, "toggle key"); break;
    case Cmd::FrameCraft:  // (a = 1: the selected object first, as Blender's Numpad .)
        letGoLock();
        if (c.a == 1 && s_sel && s_sel != craft) {
            runCommand({Cmd::FrameObject, s_sel}, craft);
            break;
        }
        if (craft) {
            leaveLook();
            Cam& e = edited();
            e.dist = 60.0;
            e.eye = objPos(craft) - forward(e.yaw, e.pitch) * e.dist;
        }
        break;
    case Cmd::TopView: {  // straight down from where the camera is, at its height (space has a top view too)
        letGoLock();
        leaveLook();
        Cam& e = edited();
        e.yaw = kPi, e.pitch = -kMaxPitch;  // (up on screen is -z; the eye stays put, its orbit point below)
        if (s_topHit) {  // (over the ground spot under the pointer, at the camera's height, at least 300 over it)
            e.eye = V3{s_topAt.x, std::max(e.eye.y, s_topAt.y + 300.0), s_topAt.z};
            e.dist = std::clamp(e.eye.y - s_topAt.y, kMinOrbitDist, 200000.0);
            logf("camera", "top view over the pointer's ground spot (%.0f, %.0f, %.0f)", s_topAt.x, s_topAt.y, s_topAt.z);
        }
        gfx::toast(lang::text("CAM_TOAST_TOP_VIEW"));
        break;
    }
    case Cmd::MapCenter: {  // orbiting the map's middle from a raised angle (keeps the view's direction)
        letGoLock();
        leaveLook();
        Cam& e = edited();
        const MapBox b = mapBox(craft);
        e.pitch = -35.0 * kDeg;
        e.dist = std::clamp(fitDist(e, b.half) * 0.8, 150.0, kMaxViewDist);
        e.eye = b.center - forward(e.yaw, e.pitch) * e.dist;
        gfx::toast(lang::text("CAM_TOAST_MAP_MIDDLE"));
        break;
    }
    case Cmd::LockObject:
        if (s_lockObj && (c.a == 0 || c.a == s_lockObj)) {
            s_lockObj = 0;
            gfx::toast(lang::text("CAM_TOAST_LOCK_OFF"));
        } else if (c.a) {
            leaveLook();
            s_lockObj = c.a;
            s_lockYaw = 0.0, s_lockPitch = -12.0 * kDeg;
            s_lockDist = std::clamp(len(lookPos(s_lockObj) - edited().eye), 20.0, 150.0);
            s_basisVotes = 0;
            gfx::toast(lang::text("CAM_TOAST_LOCKED"));
        }
        break;
    case Cmd::FrameObject:
        if (c.a) {
            s_lockObj = 0;
            leaveLook();
            Cam& e = edited();
            const V3 op = objPos(c.a), look = lookPos(c.a);
            V3 center = op;
            double radius = 0.0;  // (big ships: back off to see all of it)
            if (!objBound(c.a, op, center, radius) || !finiteV(center) || len(center - op) > 5000.0) center = op, radius = 0.0;
            if (len(look - op) > 0.5) center = look;  // (a B-wing folded: its body, model_nodes.h)
            // a flight group: its invisible leader has no size, so it is framed with all its fighters in view
            const std::vector<u32> members = worldspawn::flockMembers(c.a);
            for (const u32 m : members) {
                const V3 mp = objPos(m);
                if (finiteV(mp) && len(mp - op) < 5000.0) radius = std::max(radius, len(mp - op) + 30.0);
            }
            if (!members.empty()) center = op, radius = std::max(radius * 1.4, 120.0);
            e.dist = std::clamp(fitDist(e, radius) * 1.2, 60.0, kMaxViewDist);
            e.eye = center - forward(e.yaw, e.pitch) * e.dist;
        }
        break;
    }
}

// the shown pose eases toward the target (time constant s_smooth / 3)
void smoothToward(Cam& shown, const Cam& target, double real) {
    if (s_smooth <= 0.0) {
        shown = target;
        return;
    }
    const double k = 1.0 - std::exp(-real * 3.0 / s_smooth);
    shown.eye = shown.eye + (target.eye - shown.eye) * k;
    shown.yaw = wrapAngle(shown.yaw + wrapAngle(target.yaw - shown.yaw) * k);
    shown.pitch += (target.pitch - shown.pitch) * k;
    shown.dist += (target.dist - shown.dist) * k;
    const double f0 = shown.fov > 0 ? shown.fov : s_gameFov, f1 = target.fov > 0 ? target.fov : s_gameFov;
    shown.fov = f0 + (f1 - f0) * k;
    if (target.fov <= 0.0 && std::abs(shown.fov - s_gameFov) < 0.05) shown.fov = 0.0;  // (the game's own again)
}

// the ground under the pointer for the top view (game thread: it needs the Ctx)
void topViewSpot(Ctx& c) {
    s_topHit = false;
    const V3 eye = s_pointerEye, dir = s_pointerDir;
    double gy = 0;
    if (!(dot(dir, dir) > 0.5 && worldspawn::groundHeight(c, eye.x, eye.z, gy) && eye.y - gy < kTopSpaceHeight)) return;
    double prev = 0;
    for (double t = 25; t <= kTopRayMax; t += 25) {
        const V3 p = eye + dir * t;
        if (!worldspawn::groundHeight(c, p.x, p.z, gy)) break;
        if (p.y <= gy) {
            double lo = prev, hi = t;  // (a few halvings for the exact spot)
            for (int i = 0; i < 12; i++) {
                const double m = (lo + hi) * 0.5;
                const V3 q = eye + dir * m;
                double qy = 0;
                if (worldspawn::groundHeight(c, q.x, q.z, qy) && q.y <= qy) hi = m;
                else lo = m;
            }
            s_topAt = eye + dir * hi;
            s_topHit = true;
            return;
        }
        prev = t;
    }
}

bool tracked(u32 obj, const std::vector<track::ObjectInfo>& list) {
    return std::any_of(list.begin(), list.end(), [obj](const track::ObjectInfo& o) { return o.ptr == obj; });
}

}  // namespace

// ---- geometry -----------------------------------------------------------------------------------------------------
bool finiteV(V3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.x) + std::abs(v.y) + std::abs(v.z) < 3e6; }
Axes axes(const Cam& c) {
    const V3 f = forward(c.yaw, c.pitch);
    Axes a;
    a.back = f * -1.0;
    a.right = norm(cross({0, 1, 0}, a.back));
    a.up = cross(a.back, a.right);
    return a;
}
void setFromForward(Cam& c, V3 f) {
    f = norm(f);
    c.pitch = std::clamp(std::asin(std::clamp(f.y, -1.0, 1.0)), -kMaxPitch, kMaxPitch);
    c.yaw = std::atan2(f.x, f.z);
}
bool View::project(V3 p, float& x, float& y) const {
    const V3 d = p - eye;
    const double z = dot(d, fwd);
    if (z < 1.0) return false;
    x = float(w * 0.5 + dot(d, right) / (z * th * aspect) * w * 0.5);
    y = float(h * 0.5 - dot(d, up) / (z * th) * h * 0.5);
    return x > -200 && x < w + 200 && y > -200 && y < h + 200;
}
void View::screen(V3 p, float& x, float& y) const {
    const V3 d = p - eye;
    const double z = std::max(1.0, dot(d, fwd));
    x = float(w * 0.5 + dot(d, right) / (z * th * aspect) * w * 0.5);
    y = float(h * 0.5 - dot(d, up) / (z * th) * h * 0.5);
}
V3 View::ray(float x, float y) const {
    const double nx = (double(x) / std::max(1.f, w)) * 2.0 - 1.0, ny = 1.0 - (double(y) / std::max(1.f, h)) * 2.0;
    return norm(fwd + right * (nx * th * aspect) + up * (ny * th));
}
View viewOf(const Cam& c, float w, float h) {
    View v;
    const Axes a = axes(c);
    v.eye = c.eye, v.right = a.right, v.up = a.up, v.fwd = a.back * -1.0;
    v.th = std::tan((c.fov > 0 ? c.fov : gameFov()) * kDeg * 0.5);
    v.aspect = h > 0 ? double(w) / h : 16.0 / 9.0;
    v.w = w, v.h = h;
    return v;
}
View shownView(float w, float h) { return viewOf(shown(), w, h); }

// ---- objects ------------------------------------------------------------------------------------------------------
V3 objPos(u32 p) { return {rdf(p + 0xA8), rdf(p + 0xAC), rdf(p + 0xB0)}; }
V3 lookPos(u32 p) {
    double q[3];
    return modelnodes::lookPoint(p, q) && finiteV(V3{q[0], q[1], q[2]}) ? V3{q[0], q[1], q[2]} : objPos(p);
}
int basis() { return std::max(s_basis.load(), 0); }
double fwdSign() { return s_fwdSign.load(); }
void objAxes(u32 p, int basis, double sign, V3& right, V3& up, V3& fwd) {
    double m[9];
    for (int i = 0; i < 9; i++) m[i] = rdf(p + 0x84 + u32(i) * 4);
    if (basis == 1) up = {m[1], m[4], m[7]}, fwd = {m[2], m[5], m[8]};
    else up = {m[3], m[4], m[5]}, fwd = {m[6], m[7], m[8]};
    fwd = norm(fwd) * sign;
    up = norm(up);
    right = norm(cross(up, fwd));
    up = cross(fwd, right);
}
// the lengths of its rotation's rows (or columns): the level editor's scale grows them
void objScale(u32 p, double s[3]) {
    double m[9];
    for (int i = 0; i < 9; i++) m[i] = rdf(p + 0x84 + u32(i) * 4);
    const int b = basis();
    for (int a = 0; a < 3; a++) {
        const V3 v = b == 1 ? V3{m[a], m[a + 3], m[a + 6]} : V3{m[a * 3], m[a * 3 + 1], m[a * 3 + 2]};
        const double l = len(v);
        s[a] = std::isfinite(l) && l > 0.001 && l < 1000.0 ? l : 1.0;
    }
}
// An object's model bounding sphere (2026-12-01: big objects were almost impossible to pick). Its model instance:
// handle obj+0xC8 (WObject+::GetBoundSphere 7FC0E194), index = low 12 bits into [0x7FDE9AD0+0x3424], serial
// (handle >> 12) checked against [0x7FDE9AD0+0x3428] (ModelBoundSphere? 7FC12848). The instance caches the world
// sphere at +0x1B8 (center) / +0x1C4 (radius) once flag +0x211 is set (ModelInstBoundSphere? 7FC12734); else the
// model's own radius (+0x60, center +0x54) around the object. An asleep object's instance is never updated, so its
// cached sphere stays where it was made: those use the model's radius around the object.
bool objBound(u32 obj, V3 pos, V3& center, double& radius) {
    constexpr gaddr::GameAddr kModelInsts{0x7FDE9AD0u};
    const u32 h = rd32(obj + 0xC8);
    if (!h) return false;
    const u32 serials = rd32(kModelInsts + 0x3428), ptrs = rd32(kModelInsts + 0x3424), idx = (h & 0xFFFu) * 4u;
    if (!guestPtr(serials) || !guestPtr(ptrs) || rd32(serials + idx) != (h >> 12)) return false;
    const u32 inst = rd32(ptrs + idx);
    if (!guestPtr(inst)) return false;
    const u32 model = rd32(inst);
    if (!guestPtr(model)) return false;
    const double mr = rdf(model + 0x60);
    if (!std::isfinite(mr) || mr <= 0.0 || mr > 50000.0) return false;
    if (rd8(inst + 0x211) && !(rd32(obj) & 0x10u) && !worldspawn::asleep(obj)) {
        const V3 c{rdf(inst + 0x1B8), rdf(inst + 0x1BC), rdf(inst + 0x1C0)};
        const double r = rdf(inst + 0x1C4);
        if (finiteV(c) && std::isfinite(r) && r > 0.0 && len(c - pos) < mr * 3.0 + 50.0) {
            center = c, radius = r;
            return true;
        }
    }
    const V3 lc{rdf(model + 0x54), rdf(model + 0x58), rdf(model + 0x5C)};
    double s[3];
    objScale(obj, s);
    center = pos, radius = (mr + (finiteV(lc) ? len(lc) : 0.0)) * std::max({s[0], s[1], s[2]});  // (scaled)
    return true;
}

// ---- frame --------------------------------------------------------------------------------------------------------
void frame(Ctx& c, double real, u32 craft) {
    // (a mod window that takes only the mouse keeps the view and the player parked: the window has the mouse while it
    // shows, the camera keeps the keyboard)
    const bool inMission = camrig::available();  // (no craft needed: the rig works with the camera alone)
    const bool ready = inMission && !gfx::menuOpen() && peekGuest32(gaddr::kGameState) != 2 &&
                       (!modui::windowOpen() || modui::windowMouseOnly()) && camrig::owner() == kRigName;
    s_inMission = inMission;
    s_playerCraft = craft;
    {
        std::lock_guard lk(s_mu);
        std::vector<Command> cmds;
        cmds.swap(s_cmds);
        for (FloorProbe& p : s_probes) {  // (camera.floor: the ground and the collision ray down from the point)
            if (p.state != 0) continue;
            double best = -1e30, gy = 0, hy = 0;
            if (worldspawn::groundHeight(c, p.x, p.z, gy) && gy <= p.y) best = gy;
            if (worldspawn::rayDown(c, p.x, p.y, p.z, 5000.0, hy) && hy <= p.y + 1e-3) best = std::max(best, hy);
            p.state = best > -1e29 ? 1 : 2;
            p.hit = best;
            if (p.state == 1) logf("camera", "floor under (%.1f, %.1f, %.1f): y %.2f", p.x, p.y, p.z, best);
            else logf("camera", "floor under (%.1f, %.1f, %.1f): nothing below", p.x, p.y, p.z);
        }
        if (std::any_of(cmds.begin(), cmds.end(), [](const Command& k) { return k.cmd == Cmd::TopView; })) topViewSpot(c);
        for (const Command& k : cmds)
            if (k.cmd == Cmd::Toggle || s_seek == Seek::Active) runCommand(k, craft);
        if (!s_enabled || !inMission) {
            if (camrig::holds(kRigName)) camrig::release(kRigName);
            s_seek = Seek::Off;  // (out of the mission: the rig is taken again in the next)
            if (!inMission) s_paused = false;
            s_activeFlag = false;
            return;
        }
        if (s_seek == Seek::Off) {  // ask the rig for the camera; it takes it at the game's next camera update
            camrig::take(kRigName);
            s_seek = Seek::Seeking;
            return;
        }
        if (s_seek == Seek::Seeking) {
            if (!camrig::active() || camrig::owner() != kRigName) return;
            camrig::Pose start;
            if (!camrig::pose(kRigName, start)) return;
            float m[12];
            for (int i = 0; i < 12; i++) m[i] = start.m[i];
            s_gameFov = camrig::gameFov();
            s_leftSign = camrig::leftSign();
            // (the orbit point: the craft when there is one, else 50 ahead)
            s_gameCam = poseFrom(m, craft ? objPos(craft) : vecAt(m, 9) + norm(vecAt(m, 6)) * 50.0);
            // where it starts: at what the screen shows now. Kept instead: a pose set before (setView), or, with no
            // craft (a custom level's edit mode), the last spot in this same level
            const u32 camObj = peekGuest32(gaddr::kCameraPtr);
            const bool keep = s_havePose && (s_setEarly || (camObj == s_camSeen && (s_keepPose || !craft)));
            if (keep) {
                s_shown = s_target;
            } else {
                // a custom level just opened, with no craft: behind its player start, where the level's own view
                // starts (play_mode.cpp). Not the camera's view: a level loads before its first frame
                bool haveStart = false;
                if (camrig::Pose sp; !craft && playmode::startView(sp)) {
                    for (int i = 0; i < 12; i++) m[i] = sp.m[i];
                    s_gameCam = poseFrom(m, vecAt(m, 9) + norm(vecAt(m, 6)) * 50.0);
                    haveStart = true;
                }
                s_target = s_shown = s_gameCam;
                // (no craft and no player start: the camera's eye is the game's default (0, 30, 60), under most maps
                // -> the map's middle from above)
                if (!craft && (!haveStart || len(s_gameCam.eye) < 1.0)) runCommand({Cmd::MapCenter}, craft);
                s_shown = s_target;
            }
            s_havePose = true, s_keepPose = s_setEarly = false;
            s_camSeen = camObj;
            s_seek = Seek::Active;
            logf("camera", "free camera on (rig): eye (%.0f, %.0f, %.0f), orbit %.0f, fov %.1f", s_gameCam.eye.x, s_gameCam.eye.y,
                 s_gameCam.eye.z, s_gameCam.dist, s_gameFov);
            return;
        }
        // Active (the rig keeps the camera through cutscenes and deaths; a Lua mod taking it pauses this one)
        if (!camrig::holds(kRigName)) camrig::take(kRigName);
        s_activeFlag = ready;
    }
    if (!ready) return;
    ext::camInput(real, craft);           // the controller moves the view (free_cam.cpp)
    ext::camToolFrame(c, real, craft);    // the tools' own work (picking, moving objects)
    // the selected and the locked object: still there? (a camera lock only follows what lives)
    u32 sel, lockObj;
    {
        std::lock_guard lk(s_mu);
        sel = s_sel, lockObj = s_lockObj;
    }
    if (sel || lockObj) {
        const std::vector<track::ObjectInfo> live = track::trackedObjects();
        std::lock_guard lk(s_mu);
        if (s_sel && !tracked(s_sel, live)) s_sel = 0;
        if (s_lockObj && !tracked(s_lockObj, live)) s_lockObj = 0, gfx::toast(lang::text("CAM_TOAST_LOCKED_GONE"));
    }
    std::lock_guard lk(s_mu);
    // which of the selected object's rotation axes is forward: the one it moves along (once it moves)
    if (!s_sel) {
        s_selPrevOk = false;
    } else {
        const V3 pos = objPos(s_sel);
        if (s_selPrevOk) {
            const V3 v = (pos - s_selPrev) * (1.0 / std::max(real, 1e-4));
            if (len(v) > 5.0 && s_basisVotes < 30) {
                V3 r, u, fr, fc;
                objAxes(s_sel, 0, 1.0, r, u, fr);
                objAxes(s_sel, 1, 1.0, r, u, fc);
                const V3 vn = norm(v);
                const double dr = dot(vn, fr), dc = dot(vn, fc);
                const int b = std::abs(dc) > std::abs(dr) + 0.05 ? 1 : 0;
                const double sign = (b ? dc : dr) >= 0 ? 1.0 : -1.0;
                if (++s_basisVotes == 30 || s_basis < 0) {
                    if (s_basis != b || s_fwdSign != sign)
                        logf("camera", "object %08X moves along its rotation's %s 3 (%s): dot rows %.2f, columns %.2f", s_sel,
                             b ? "column" : "row", sign > 0 ? "+" : "-", dr, dc);
                    s_basis = b, s_fwdSign = sign;
                }
            }
        }
        s_selPrev = pos, s_selPrevOk = true;
    }
    // camera lock: behind the object, at the circle's angles relative to it (turning with it)
    if (s_lockObj) {
        const V3 p = lookPos(s_lockObj);  // (a B-wing folded: round its body, model_nodes.h)
        if (finiteV(p)) {
            V3 r{1, 0, 0}, u{0, 1, 0}, f{0, 0, 1};
            if (s_lockTurn) objAxes(s_lockObj, r, u, f);
            const V3 d = forward(s_lockYaw, s_lockPitch);
            const V3 w = norm(r * d.x + u * d.y + f * d.z);
            Cam& e = edited();
            setFromForward(e, w);
            e.dist = s_lockDist;
            e.eye = p - forward(e.yaw, e.pitch) * e.dist;
        }
    }
    if (!s_lookThrough) s_lookPoseOn = false;  // (looking through ended: the scrub's pose is gone)
    const Cam& want = s_lookThrough && s_lookPoseOn                                            ? s_lookPose
                      : s_lookThrough && s_activeShot >= 0 && s_activeShot < int(s_shots.size()) ? s_shots[size_t(s_activeShot)]
                                                                                               : s_target;
    if (s_orbitOn && !s_lookThrough) {
        // the orbit's own easing: angles and distance (the distance in steps of its size, so far and near zoom alike)
        const double k = s_orbSmooth > 0.0 ? 1.0 - std::exp(-real * 3.0 / s_orbSmooth) : 1.0;
        s_orbYaw += (s_orbYawT - s_orbYaw) * k;
        s_orbPitch += (s_orbPitchT - s_orbPitch) * k;
        s_orbDist = std::exp(std::log(s_orbDist) + (std::log(s_orbDistT) - std::log(s_orbDist)) * k);
        Cam& e = s_target;
        e.yaw = wrapAngle(s_orbYaw), e.pitch = s_orbPitch, e.dist = s_orbDist;
        e.eye = s_orbPivot - forward(e.yaw, e.pitch) * e.dist;
        s_shown = s_target;
    } else {
        smoothToward(s_shown, want, real);
    }
    camrig::setPose(kRigName, rigPose(s_shown));  // (the game's next camera update shows it)
}

bool enabled() {
    std::lock_guard lk(s_mu);
    return s_enabled;
}
void setEnabled(bool on) {
    std::lock_guard lk(s_mu);
    setEnabledLocked(on, "Lua");
}
void toggle() {
    std::lock_guard lk(s_mu);
    push(Cmd::Toggle);
}
bool inMission() { return s_inMission; }
bool active() { return s_activeFlag; }
u32 session() { return s_session; }
void levelUnloaded() {
    std::lock_guard lk(s_mu);
    if (!s_enabled) return;
    setEnabledLocked(false, "the level was unloaded");
}
// (the "same level" check compares the game's camera object, and a reload puts the new one at the same address: the
// creator's template level opened again came back to the spot of the visit before. 2026-12-06)
void forgetPose() {
    std::lock_guard lk(s_mu);
    s_havePose = s_keepPose = s_setEarly = false;
    s_camSeen = 0;
}
u32 playerCraft() { return s_playerCraft; }
bool cockpitView() {
    const u32 cam = pk32(gaddr::kCameraPtr);
    return guestPtr(cam) && pk8(cam + 0xE04) != 0 && pk32(cam + 0xA7C) == 1;
}

// ---- the pose ------------------------------------------------------------------------------------------------------
Pose toPose(const Cam& c) {
    Pose p;
    p.pos[0] = c.eye.x, p.pos[1] = c.eye.y, p.pos[2] = c.eye.z;
    p.yaw = c.yaw / kDeg, p.pitch = c.pitch / kDeg, p.fov = c.fov;
    return p;
}
Cam fromPose(const Pose& p, double dist) {
    Cam c;
    c.eye = {p.pos[0], p.pos[1], p.pos[2]};
    c.yaw = wrapAngle(p.yaw * kDeg);
    c.pitch = std::clamp(p.pitch * kDeg, -kMaxPitch, kMaxPitch);
    c.fov = p.fov > 0 ? std::clamp(p.fov, 5.0, 120.0) : 0.0;
    c.dist = dist;
    return c;
}
Pose view() {
    std::lock_guard lk(s_mu);
    return toPose(s_shown);
}
void setView(const Pose& p) {
    std::lock_guard lk(s_mu);
    s_lookThrough = false;
    s_target = fromPose(p, s_target.dist);
    s_havePose = true;
    if (!s_enabled) s_keepPose = true, s_camSeen = peekGuest32(gaddr::kCameraPtr);  // (start there when it turns on)
    // (on, but the rig has not taken the game's camera yet: a level just opened. Without this it started at the player
    // start a moment later, over the level editor's saved view, 2026-12-17)
    else if (s_seek != Seek::Active) s_setEarly = true;
}
Cam shown() {
    std::lock_guard lk(s_mu);
    return s_shown;
}
Cam target() {
    std::lock_guard lk(s_mu);
    return s_target;
}
double gameFov() {
    std::lock_guard lk(s_mu);
    return s_gameFov;
}
void navigate(unsigned how, const std::function<void(Cam&)>& fn) {
    std::lock_guard lk(s_mu);
    if (how & kLetGoLock) letGoLock();
    if (how & kLeaveLook) leaveLook();
    fn(edited());
}
void home() {
    std::lock_guard lk(s_mu);
    letGoLock();
    leaveLook();
    edited() = s_gameCam;
}
void topView() {
    std::lock_guard lk(s_mu);
    push(Cmd::TopView);
}
void mapCenter() {
    std::lock_guard lk(s_mu);
    push(Cmd::MapCenter);
}
void frame(u32 obj) {
    std::lock_guard lk(s_mu);
    if (obj) push(Cmd::FrameObject, obj);
    else push(Cmd::FrameCraft, 0);
}
void frameSelected() {
    std::lock_guard lk(s_mu);
    push(Cmd::FrameCraft, 1);
}
double smoothing() {
    std::lock_guard lk(s_mu);
    return s_smooth;
}
void setSmoothing(double s) {
    std::lock_guard lk(s_mu);
    s_smooth = std::isfinite(s) ? std::clamp(s, 0.0, 5.0) : 0.0;
}
MapBounds mapBounds() {
    const MapBox b = mapBox(s_playerCraft);
    MapBounds m;
    m.center[0] = b.center.x, m.center[1] = b.center.y, m.center[2] = b.center.z;
    m.half = b.half, m.top = b.top;
    return m;
}

void orbit(const Orbit& o) {
    std::lock_guard lk(s_mu);
    if (!o.on) {
        if (s_orbitOn) logf("camera", "orbit off");
        s_orbitOn = false;
        return;
    }
    const V3 pv{o.pos[0], o.pos[1], o.pos[2]};
    if (!finiteV(pv)) return;
    if (std::isfinite(o.minDist) && o.minDist > 0) s_orbMin = std::clamp(o.minDist, 0.5, 100000.0);
    if (std::isfinite(o.maxDist) && o.maxDist > 0) s_orbMax = std::clamp(o.maxDist, s_orbMin, 200000.0);
    if (std::isfinite(o.smooth) && o.smooth >= 0) s_orbSmooth = std::min(o.smooth, 5.0);
    if (!s_orbitOn) {  // (it starts from the camera as it is: glides there)
        const V3 to = pv - s_shown.eye;
        const double d = len(to);
        s_orbDist = std::clamp(d > 1e-3 ? d : 60.0, s_orbMin, s_orbMax);
        if (d > 1e-3) {
            s_orbYaw = std::atan2(to.x, to.z);
            s_orbPitch = std::clamp(std::asin(std::clamp(to.y / d, -1.0, 1.0)), -kMaxPitch, kMaxPitch);
        } else {
            s_orbYaw = s_shown.yaw, s_orbPitch = s_shown.pitch;
        }
        s_orbYawT = s_orbYaw, s_orbPitchT = s_orbPitch, s_orbDistT = s_orbDist;
        s_lockObj = 0, s_lookThrough = false;
        logf("camera", "orbit on: round (%.1f, %.1f, %.1f), distance %.1f (%.1f - %.1f), smoothing %.2f s", pv.x, pv.y, pv.z,
             s_orbDist, s_orbMin, s_orbMax, s_orbSmooth);
    }
    s_orbitOn = true;
    s_orbPivot = pv;
    if (std::isfinite(o.dist) && o.dist > 0) s_orbDistT = std::clamp(o.dist, s_orbMin, s_orbMax);
    s_orbDistT = std::clamp(s_orbDistT, s_orbMin, s_orbMax);
    if (std::isfinite(o.yaw)) {  // (the nearest turn to it, so it doesn't spin the long way round)
        const double y = o.yaw * kDeg;
        s_orbYawT = s_orbYaw + wrapAngle(y - wrapAngle(s_orbYaw));
    }
    if (std::isfinite(o.pitch)) s_orbPitchT = std::clamp(o.pitch * kDeg, -kMaxPitch, kMaxPitch);
}
bool orbiting() {
    std::lock_guard lk(s_mu);
    return s_orbitOn;
}
void orbitMove(double dyaw, double dpitch, double distFactor) {
    std::lock_guard lk(s_mu);
    s_orbYawT += dyaw;
    s_orbPitchT = std::clamp(s_orbPitchT + dpitch, -kMaxPitch, kMaxPitch);
    if (std::isfinite(distFactor) && distFactor > 0) s_orbDistT = std::clamp(s_orbDistT * distFactor, s_orbMin, s_orbMax);
}

// ---- objects ------------------------------------------------------------------------------------------------------
u32 selected() {
    std::lock_guard lk(s_mu);
    return s_sel;
}
void select(u32 obj) {
    std::lock_guard lk(s_mu);
    if (s_lockObj && s_lockObj != obj) s_lockObj = 0;
    s_sel = obj;
}
u32 lockedObject() {
    std::lock_guard lk(s_mu);
    return s_lockObj;
}
void lockObject(u32 obj) {
    std::lock_guard lk(s_mu);
    if (!obj) {
        s_lockObj = 0;
        return;
    }
    s_sel = obj;
    if (s_lockObj != obj) push(Cmd::LockObject, obj);
}
void lockMove(double dyaw, double dpitch, double ddist) {
    std::lock_guard lk(s_mu);
    s_lockYaw = wrapAngle(s_lockYaw + dyaw);
    s_lockPitch = std::clamp(s_lockPitch + dpitch, -kMaxPitch, kMaxPitch);
    s_lockDist = std::clamp(s_lockDist + ddist, 3.0, 50000.0);
}
double lockDistance() {
    std::lock_guard lk(s_mu);
    return s_lockDist;
}
void setLockDistance(double d) {
    std::lock_guard lk(s_mu);
    if (std::isfinite(d)) s_lockDist = std::clamp(d, 3.0, 50000.0);
}
bool lockTurns() {
    std::lock_guard lk(s_mu);
    return s_lockTurn;
}
void setLockTurns(bool on) {
    std::lock_guard lk(s_mu);
    s_lockTurn = on;
}

// ---- the world and the player --------------------------------------------------------------------------------------
bool worldPaused() {
    std::lock_guard lk(s_mu);
    return s_enabled && s_paused && s_seek == Seek::Active && camrig::owner() == kRigName;
}
double pausedSpeed() { return kPausedSpeed; }
bool pauseWorld() {
    std::lock_guard lk(s_mu);
    return s_paused;
}
void setWorldPaused(bool on) {
    std::lock_guard lk(s_mu);
    s_paused = on;
}
bool playerFrozen(u32 craft) { return craft && s_activeFlag && s_freezePlayer && craft == s_playerCraft; }
bool playerHidden(u32 craft) { return craft && s_activeFlag && s_hidePlayer && craft == s_playerCraft; }
bool freezePlayer() { return s_freezePlayer; }
void setFreezePlayer(bool on) { s_freezePlayer = on; }
bool hidePlayer() { return s_hidePlayer; }
void setHidePlayer(bool on) { s_hidePlayer = on; }

// ---- input sharing -------------------------------------------------------------------------------------------------
bool gameKeys() { return s_gameKeys; }
void setGameKeys(bool on) {
    if (s_gameKeys.exchange(on) != on) logf("camera", "game keys %s", on ? "on: the keyboard flies the craft" : "off");
}
bool ownsKeyboard() { return s_activeFlag && !s_gameKeys; }
bool toggleKey() { return s_toggleKey; }
void setToggleKey(bool on) {
    if (s_toggleKey.exchange(on) != on) logf("camera", "toggle key %s", on ? "on (a mod)" : "off");
}
void holdPointer(int who, bool busy, bool moving) {
    if (who < 0 || who > 7) return;
    const unsigned bit = 1u << who;
    if (busy) s_busyBits |= bit;
    else s_busyBits &= ~bit;
    if (moving) s_movingBits |= bit;
    else s_movingBits &= ~bit;
}
bool pointerBusy() { return s_activeFlag && s_busyBits != 0; }
bool moving() { return s_activeFlag && s_movingBits != 0; }
bool toolMoving() { return (s_movingBits & (1u << kHoldTool)) != 0; }
bool pointerRay(double eye[3], double dir[3]) {
    if (!s_activeFlag) return false;
    std::lock_guard lk(s_mu);
    if (dot(s_pointerDir, s_pointerDir) < 0.5) return false;  // (not drawn yet)
    eye[0] = s_pointerEye.x, eye[1] = s_pointerEye.y, eye[2] = s_pointerEye.z;
    dir[0] = s_pointerDir.x, dir[1] = s_pointerDir.y, dir[2] = s_pointerDir.z;
    return true;
}
void setPointerRay(V3 eye, V3 dir) {
    std::lock_guard lk(s_mu);
    s_pointerEye = eye, s_pointerDir = dir;
}
void clicks(int& left, int& right, float& fx, float& fy) {
    std::lock_guard lk(s_mu);
    left = s_leftClicks, right = s_rightClicks, fx = s_rightFx, fy = s_rightFy;
}
void countClick(bool right, float fx, float fy) {
    std::lock_guard lk(s_mu);
    if (right) s_rightClicks++, s_rightFx = fx, s_rightFy = fy;
    else s_leftClicks++;
}
int floorAt(double x, double y, double z, double& out) {
    std::lock_guard lk(s_mu);
    for (const FloorProbe& p : s_probes)
        if (p.x == x && p.y == y && p.z == z) {
            if (p.state == 1) out = p.hit;
            return p.state == 0 ? 0 : p.state == 1 ? 1 : -1;
        }
    if (s_probes.size() >= 32) s_probes.erase(s_probes.begin());
    s_probes.push_back({x, y, z});
    return 0;
}

// ---- the height grid -----------------------------------------------------------------------------------------------
void setGrid(bool on, double y) {
    std::lock_guard lk(s_mu);
    s_gridOn = on;
    if (on) s_gridY = std::isfinite(y) ? y : s_shown.eye.y;
    logf("camera", on ? "height grid on at %.0f" : "height grid off", s_gridY);
}
bool grid(double& y) {
    std::lock_guard lk(s_mu);
    y = s_gridY;
    return s_gridOn;
}
bool gridPoint(double out[3]) {
    if (!s_activeFlag) return false;
    std::lock_guard lk(s_mu);
    if (!s_gridOn || dot(s_pointerDir, s_pointerDir) < 0.5 || std::abs(s_pointerDir.y) < 1e-4) return false;
    const double t = (s_gridY - s_pointerEye.y) / s_pointerDir.y;
    if (!(t > 0.5 && t < 200000.0)) return false;
    const V3 p = s_pointerEye + s_pointerDir * t;
    out[0] = p.x, out[1] = p.y, out[2] = p.z;
    return true;
}

// ---- marks ---------------------------------------------------------------------------------------------------------
void setMarks(std::vector<Mark> marks) {
    std::lock_guard lk(s_mu);
    s_marks = std::move(marks);
}
std::vector<Mark> marks() {
    std::lock_guard lk(s_mu);
    return s_marks;
}

// a keyed card under the pointer / clicked (2026-12-19)
namespace {
std::mutex s_markMu;
std::string s_markHover, s_markClick, s_markHeld, s_markWheelKey;
bool s_markClickRight = false, s_markHoverWheel = false;
double s_markWheel = 0;
}  // namespace
void setMarkHover(const std::string& key, bool wheel) {
    std::lock_guard lk(s_markMu);
    s_markHover = key;
    s_markHoverWheel = wheel;
}
bool wheelOnMark(double notches) {
    std::lock_guard lk(s_markMu);
    if (s_markHover.empty() || !s_markHoverWheel) return false;
    if (s_markWheelKey != s_markHover) s_markWheelKey = s_markHover, s_markWheel = 0;
    s_markWheel += notches;
    return true;
}
int takeMarkWheel(std::string& key) {
    std::lock_guard lk(s_markMu);
    const int n = int(s_markWheel);  // (a fine-scrolling wheel sends parts of a notch: the rest stays)
    s_markWheel -= n;
    key = n != 0 ? s_markWheelKey : "";
    return n;
}
std::string markHover() {
    std::lock_guard lk(s_markMu);
    return s_markHover;
}
void setMarkClick(const std::string& key, bool right) {
    std::lock_guard lk(s_markMu);
    s_markClick = key;
    s_markClickRight = right;
}
void setMarkHeld(const std::string& key) {
    std::lock_guard lk(s_markMu);
    s_markHeld = key;
}
std::string markHeld() {
    std::lock_guard lk(s_markMu);
    return s_markHeld;
}
std::string takeMarkClick(bool* right) {
    std::lock_guard lk(s_markMu);
    std::string k;
    k.swap(s_markClick);
    if (right) *right = s_markClickRight;
    s_markClickRight = false;
    return k;
}

// the object under the pointer, Lua's hover boxes (2026-12-20)
namespace {
std::atomic<u32> s_hoverObj{0};
std::mutex s_hoverMu;
std::vector<u32> s_hoverBoxes;
}  // namespace
void setHoverObj(u32 obj) { s_hoverObj = obj; }
u32 hoverObj() { return s_hoverObj.load(); }
void setHoverBoxes(std::vector<u32> objs) {
    std::lock_guard lk(s_hoverMu);
    s_hoverBoxes = std::move(objs);
}
std::vector<u32> hoverBoxes() {
    std::lock_guard lk(s_hoverMu);
    return s_hoverBoxes;
}

// ---- pick at a point ---------------------------------------------------------------------------------------------
namespace {
std::mutex s_pickMu;
int s_pickState = -1;  // -1 never asked, 0 waiting, 1 done
bool s_pickTaken = false;
float s_pickFx = 0, s_pickFy = 0;
u32 s_pickObj = 0;
}  // namespace
void requestPick(float fx, float fy) {
    std::lock_guard lk(s_pickMu);
    s_pickState = 0, s_pickTaken = false, s_pickFx = fx, s_pickFy = fy, s_pickObj = 0;
}
bool takePickRequest(float& fx, float& fy) {
    std::lock_guard lk(s_pickMu);
    if (s_pickState != 0 || s_pickTaken) return false;
    s_pickTaken = true;
    fx = s_pickFx, fy = s_pickFy;
    return true;
}
void setPickResult(u32 obj) {
    std::lock_guard lk(s_pickMu);
    if (s_pickState != 0) return;
    s_pickObj = obj, s_pickState = 1;
}
int pickResult(u32& obj) {
    std::lock_guard lk(s_pickMu);
    obj = s_pickObj;
    return s_pickState;
}

// ---- scene cameras -------------------------------------------------------------------------------------------------
std::vector<Pose> shots() {
    std::lock_guard lk(s_mu);
    std::vector<Pose> out;
    for (const Cam& c : s_shots) out.push_back(toPose(c));
    return out;
}
int addShot(const Pose& p) {
    std::lock_guard lk(s_mu);
    s_shots.push_back(fromPose(p, 50.0));
    if (s_activeShot < 0) s_activeShot = 0;
    return int(s_shots.size());
}
bool setShot(int n, const Pose& p) {
    std::lock_guard lk(s_mu);
    if (n < 1 || n > int(s_shots.size())) return false;
    s_shots[size_t(n - 1)] = fromPose(p, s_shots[size_t(n - 1)].dist);
    if (n - 1 == s_activeShot) s_lookPoseOn = false;  // (the shot moved: it shows)
    return true;
}
bool removeShot(int n) {
    std::lock_guard lk(s_mu);
    if (n < 1 || n > int(s_shots.size())) return false;
    s_shots.erase(s_shots.begin() + (n - 1));
    if (s_shots.empty()) s_activeShot = -1, s_lookThrough = false;
    else setActive(std::min(s_activeShot, int(s_shots.size()) - 1));
    return true;
}
int activeShot() {
    std::lock_guard lk(s_mu);
    return s_activeShot + 1;
}
bool setActiveShot(int n) {
    std::lock_guard lk(s_mu);
    if (n < 1 || n > int(s_shots.size())) return false;
    if (s_activeShot != n - 1) s_lookPoseOn = false;
    s_activeShot = n - 1;
    return true;
}
bool lookingThrough() {
    std::lock_guard lk(s_mu);
    return s_lookThrough;
}
void lookThrough(bool on) {
    std::lock_guard lk(s_mu);
    s_lookThrough = on && s_activeShot >= 0;
    if (!s_lookThrough) s_lookPoseOn = false;
}
void setLookPose(const Pose* p) {
    std::lock_guard lk(s_mu);
    s_lookPoseOn = p != nullptr;
    if (p) s_lookPose = fromPose(*p, 50.0);
}
bool lockToView() {
    std::lock_guard lk(s_mu);
    return s_lock;
}
void setLockToView(bool on) {
    std::lock_guard lk(s_mu);
    s_lock = on;
}

}  // namespace rt::cam
