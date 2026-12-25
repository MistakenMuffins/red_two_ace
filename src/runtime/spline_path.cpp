// Spline paths: see spline_path.h. Lua: `path.*` (API\LUA-API.md "Spline paths").
//
// The curve: centripetal Catmull-Rom (alpha 0.5, Barry-Goldman) through every point; an open path's ends get a
// mirrored phantom point, a closed one wraps. Each segment is cut into kSteps straight pieces; the running length
// of those pieces (the arc-length table) turns a distance along the path into a place, so a follower moves at the
// same speed on long and short segments.
//
// A follower writes the object's place (+0xA8) and, facing along the curve, its rotation rows (+0x84 right, +0x90
// up, +0x9C nose; the scale it was drawn at is kept) every frame, then worldspawn::repin so a held / pinned object is
// held there (held objects are pinned: hle ObjectListUpdate puts them back after the game's update, at our spot).
// Banking: the turn rate round the world's up tips the wings into the turn (flyers), smoothed.
// The camera follower takes the camera rig as "path" (on top of the free camera) and gives it back when it stops.
#include "spline_path.h"
#include "control.h"
#include "lua_atat.h"
#include "lua_core.h"

#include "camera_rig.h"
#include "cutscene.h"
#include "camera_api.h"
#include "effects.h"
#include "game_funcs.h"
#include "lua_player.h"
#include "objects.h"
#include "play_mode.h"
#include "world_spawn.h"
#include "runtime.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace rt::splinepath {
namespace detail {
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr size_t kMaxPaths = 64;
constexpr size_t kMaxFollowers = 128;
constexpr const char* kRig = "path";

struct Follower {
    bool camera = false;
    u32 handle = 0;
    std::string path;
    double dist = 0, speed = 200;
    bool loop = true, face = true;
    double bank = 1.0;     // how much it banks into turns (0: never)
    double bankNow = 0.0;  // degrees, smoothed
    double prevYaw = 0.0;
    bool havePrev = false;
    double fov = 0.0;      // camera: 0 = the game's
    bool waiting = false;  // the playing cutscene uses its object: it waits (not moved, its distance kept)
    lua::Callback done;
    int gen = 0;
    u32 slept = 0;         // the object we put asleep for the ride (its own update would steer it off the curve:
                           // the blockade runner 2026-12-03); woken again when stopped, kept still at an open end
    u32 driven = 0;        // a capital ship riding awake: its update runs (guns, turrets, think) but not its move
                           // (AiMoveStep skips it: drives())
    // ground units (objects::classGroup "ground": walkers, tanks, speeders on the ground; 2026-12-05: they slid
    // along the path at the nodes' heights and at the path's speed): they walk it in the game's cutscene mode instead
    // (as walker.cpp's puppets): on the ground, level, at their own speed, the velocity set so the walk clip plays
    // walk = false (path.follow's ground = false: a train on its rails) rides the curve's heights at the asked speed,
    // as a flyer does
    bool walk = true;
    bool groundChecked = false;
    u32 puppet = 0;        // the ground unit we set the cutscene flag on (cleared again when the ride ends)
    double waitT = -1.0;   // a "wait" node reached: seconds left standing there (-1: riding)
    bool waitLeft = false; // the wait just ended: the node it stands on doesn't stop it again
    double mul = 1.0;      // the node actions' speed times now (eased)
    double roll = 0.0;     // the node actions' barrel roll now (degrees round the nose)
    // a "hyperspace" node reached: the jump's clock (-1: none), its speed times, the stretch along the nose now
    double hyperT = -1.0, hyperMul = 80.0, stretch = 1.0;
    bool hyperFlash = false;
    bool straight = false;   // off the path: flying straight from hyperPos along hyperDir
    V3 hyperPos, hyperDir, hyperStart;
    // a flight group's fighters on the jump (2026-12-07: only the invisible leader jumped, the TIEs kept flying
    // their formation): each kept asleep at its place off the leader (at the jump's start, in the leader's frame) and
    // jumps with it
    struct JumpMember {
        u32 obj, vt;   // (vt: still that fighter, not a new object made in its freed memory)
        double at[3];  // along the leader's right, up, nose
        bool alive() const { return guestPtr(obj) && peekGuest32(obj + 0x80) == vt && !(peekGuest32(obj) & 2u); }
    };
    std::vector<JumpMember> jumpers;
    // ion stun (API 2.0 G14, 2026-12-12: "drift like the game", as the Maw's AI-flown shuttles do): while the
    // rider's stun timer (+0x104) runs it leaves the path, drifting on from where it was hit; recovered, it flies
    // back: nose turned toward its place on the path (which rides on as usual), a little faster, until it is there
    // (sliding straight back to the path "didn't fly back normally")
    // The place it flies back to is the path point nearest it plus a lead ahead (not its old spot, which kept
    // riding on and made it snap onto the path elsewhere: 2026-12-12); once beside the path its small
    // leftover offset fades out over kRejoinBlend s instead of snapping
    bool drifting = false;
    V3 driftPos, driftVel, rejoinPos, rejoinDir, rejoinOff;
    double rejoinT = -1.0;  // (s flying back; -1 none)
    double offT = -1.0;     // (s fading the leftover offset; -1 none)
};
constexpr double kRejoinTurn = 50.0 * 3.14159265358979 / 180.0;  // rad/s it turns while flying back
constexpr double kRejoinCatchUp = 1.3;                             // x its path speed while flying back
constexpr double kRejoinMaxTime = 12.0;                            // s: then it blends onto the path anyway
constexpr double kRejoinBlend = 0.6;                               // s the leftover offset fades over
constexpr double kHyperCharge = 0.7;      // s slowing down before the jump
constexpr double kHyperFlashAt = 1.0;     // s: the flash (hyperspace.json)
constexpr double kHyperStretched = 1.2;   // s: fully stretched
constexpr double kHyperGoneDist = 30000;  // this far from where it jumped: hidden, the ride ends (out of view)
constexpr double kHyperMaxTime = 6.0;     // s: gone anyway (a slow rider)

constexpr u32 kPuppetFlag = 0x20;  // object +0: the game's cutscene mode (ObjectListUpdate runs vt +0x10; walker.cpp)
bool isGround(u32 obj) {
    const int cls = obj ? worldspawn::spawnedClass(obj) : 0;
    return cls > 0 && objects::classGroup(u32(cls)) == "ground";
}
// the ride is over (or stopped): the AI has it again, standing
void endPuppet(const Follower& f) {
    if (!f.puppet || worldspawn::spawnedObject(f.handle) != f.puppet) return;
    wr32(f.puppet, peekGuest32(f.puppet) & ~kPuppetFlag);
    for (u32 o : {0xB4u, 0xB8u, 0xBCu}) wrf(f.puppet + o, 0.0);
    atat::standAtPathEnd(f.handle);  // (an AT-AT: its walk clip went on, walking on the spot; lua_atat.cpp)
}

// a rider's own update (AI, capital ship moves) runs after nothing of ours and moves it off the curve: it rides asleep
// A flight group (class 0x87, OBJflock) rides awake: with no path of its own its mover stays put, and its update is
// what steers its fighters after it (2026-12-03)
// A rebel capital ship (frigate, blockade runner, transport, ...) rides awake too, its own move left out (AiMoveStep
// skips what drives() names): asleep, its think never picked targets, so a runner's guns and turrets only fired
// straight ahead (2026-12-11: "why can't they be put awake"; the official missions' runners aim)
bool drivenClass(int cls) { return cls >= 0x65 && cls <= 0x6A; }
std::vector<u32> s_driven;  // (game thread: frame() fills it, AiMoveStep reads it)
void sleepRider(Follower& f, u32 obj) {
    if (f.camera || !obj || isGround(obj) || worldspawn::spawnedClass(obj) == 0x87) return;
    if (drivenClass(worldspawn::spawnedClass(obj))) {
        if (worldspawn::asleep(obj)) worldspawn::setAsleep(obj, false);
        f.driven = obj;
        if (std::find(s_driven.begin(), s_driven.end(), obj) == s_driven.end()) s_driven.push_back(obj);
        return;
    }
    if (worldspawn::asleep(obj)) return;
    worldspawn::setAsleep(obj, true);
    f.slept = obj;
}
// path.stop: give back what sleepRider took (only if it is still that handle's object)
void wakeRider(const Follower& f) {
    endPuppet(f);
    if (f.slept && worldspawn::spawnedObject(f.handle) == f.slept) worldspawn::setAsleep(f.slept, false);
}

std::mutex s_mu;  // everything below (edit reads and moves points on the render thread)
std::map<std::string, Path> s_paths;
std::vector<Follower> s_followers;
bool s_rigTaken = false;
bool s_inMission = false;
std::string s_viewGroup;  // path.set_view: only this group's paths are drawn and picked ("" all; 2026-12-03: the level
                          // editor's paths and the cutscene editor's stay apart)
// editing (path.set_edit; render thread: edit)
bool s_editing = false;
std::string s_dropPath;        // click drop mode: each click adds a point to this path ("" off)
double s_dropHeight = 30.0;    // a dropped point sits this high over the ground
std::vector<Drop> s_drops;     // edit -> frame (the ground's height is read on the game thread)
std::string s_selPath;         // the selection: a point or a segment of this path ("" none)
int s_selPoint = -1, s_selSeg = -1;
bool s_selWhole = false;       // the whole path is selected (the PATHS list, path.set_selected(name)): drag its curve or G moves it all
bool s_pendingWhole = false;   // path.grab: the selected whole path starts moving from the pointer's next spot
Grab s_grab;
std::atomic<bool> s_pointSel{false};  // edit -> pointSelected (the free camera's event thread)
int s_picked = 0;             // clicks that picked a path with editing off (path.get_picked: the editor opens PATHS on it)
Hover s_hover;                // the path under the pointer (edit)
Arm s_arm;
// objects attached to paths (world_spawn.cpp keeps the path's name; 2026-12-03: drag an object onto a path's start)
u32 s_dragObj = 0;                   // the object the free camera moves now (edit)
std::string s_attachHover;           // its pointer is on this path's start node: letting go attaches it (edit)
std::vector<AttachReq> s_attachReqs; // objectDropped -> frame (world_spawn is the game thread's)
std::map<std::string, int> s_attachedCount;  // frame -> edit: objects on each path
std::vector<u32> s_rideStarted;      // handles that started riding their path (once: an open path ends)

// how far along the path its point nearest to at lies (0: at the start, or within 50 of it)
double nearestDist(const Path& p, V3 at) {
    const V3 off = at - p.samples.front();
    if (!std::isfinite(off.x + off.y + off.z) || dot(off, off) <= 50.0 * 50.0) return 0.0;
    double best = dot(off, off), dist = 0.0;
    for (size_t i = 1; i < p.samples.size() && i < p.cum.size(); i++)
        if (const V3 d = at - p.samples[i]; dot(d, d) < best) best = dot(d, d), dist = p.cum[i];
    return dist;
}
// nearestDist refined between samples (projected onto the two sample steps beside the nearest sample): the ion
// rejoin steers by it each frame, where the sample spacing alone made its target jump
double nearestDistFine(const Path& p, V3 at) {
    const size_t n = std::min(p.samples.size(), p.cum.size());
    if (n < 2) return 0.0;
    size_t bi = 0;
    double best = 1e300;
    for (size_t i = 0; i < n; i++)
        if (const V3 d = at - p.samples[i]; dot(d, d) < best) best = dot(d, d), bi = i;
    double dist = p.cum[bi];
    for (const size_t a : {bi > 0 ? bi - 1 : bi, bi}) {
        if (a + 1 >= n) continue;
        const V3 seg = p.samples[a + 1] - p.samples[a];
        const double sl = dot(seg, seg);
        if (sl < 1e-9) continue;
        const double t = std::clamp(dot(at - p.samples[a], seg) / sl, 0.0, 1.0);
        const V3 d = at - (p.samples[a] + seg * t);
        if (dot(d, d) < best) best = dot(d, d), dist = p.cum[a] + (p.cum[a + 1] - p.cum[a]) * t;
    }
    return dist;
}
// The game's stunned tumble (2026-12-12: "how does the real game have it tumble?", the Maw's shuttles): while
// +0x104 > 0 AiGenericMovingFiringObject::Update 7FCE0550 runs the object's vt+0x84 (7FCE0248 for every AI craft)
// instead of its AI: the matrix turns about its own nose axis (row 2: a roll) and then its own right axis (row 0: a
// pitch), each by [r2-0x53B4] x dt x [r2-0x5388] (MtxRotateLocalAxis? 7FC0B2A0), MtxOrthonormalize? 7FC0ACE4, then it
// moves on its velocity (vt+0x1C). A path rider drifting here is held (no Update of its own), so the same turns are
// done for it here, with the game's own constants.
void stunTumble(Ctx& c, u32 obj, double dt) {
    if (!(dt > 0.0) || !guestPtr(obj)) return;
    const float rate = pkf(GA(0x8009966Cu) /* r2-0x53B4 */), k = pkf(GA(0x80099698u) /* r2-0x5388 */);
    static bool logged = false;
    if (!logged) logged = true, logf("path", "ion stun tumble: the game's rate %g x %g (r2 %08X)", rate, k, c.r[2]);
    if (!std::isfinite(rate) || !std::isfinite(k)) return;
    const double angle = double(rate) * dt * double(k);
    for (const u32 axis : {2u, 0u})
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = obj + 0x84, t.r[4] = axis, t.f[1] = angle; }, gfn::MtxRotateLocalAxis);
    ::rt::control::guestCall(c, gfn::MtxOrthonormalize, obj + 0x84);
}
// the playing cutscene uses this rider's object (itself or its flight group): the cutscene moves it, the ride waits
bool cutsceneHolds(const Follower& f) {
    return !f.camera && cutscene::playing() && cutscene::uses(worldspawn::placedId(double(f.handle)));
}

// one segment's point at t in [0, 1] (centripetal Catmull-Rom, Barry-Goldman)
V3 catmull(V3 p0, V3 p1, V3 p2, V3 p3, double t) {
    auto knot = [](V3 a, V3 b) { return std::max(1e-4, std::sqrt(len(b - a))); };
    const double t0 = 0, t1 = t0 + knot(p0, p1), t2 = t1 + knot(p1, p2), t3 = t2 + knot(p2, p3);
    const double u = t1 + (t2 - t1) * t;
    auto lerp = [](V3 a, V3 b, double ta, double tb, double tt) { return a * ((tb - tt) / (tb - ta)) + b * ((tt - ta) / (tb - ta)); };
    const V3 a1 = lerp(p0, p1, t0, t1, u), a2 = lerp(p1, p2, t1, t2, u), a3 = lerp(p2, p3, t2, t3, u);
    const V3 b1 = lerp(a1, a2, t0, t2, u), b2 = lerp(a2, a3, t1, t3, u);
    return lerp(b1, b2, t1, t2, u);
}

void build(Path& p) {
    p.acts.resize(p.pts.size());
    p.samples.clear();
    p.cum.clear();
    const size_t n = p.pts.size();
    if (n == 0) return;
    if (n == 1) {
        p.samples = {p.pts[0]};
        p.cum = {0.0};
        return;
    }
    const bool closed = p.closed && n >= 3;
    const size_t segs = closed ? n : n - 1;
    auto at = [&](long i) -> V3 {
        if (closed) return p.pts[size_t(((i % long(n)) + long(n)) % long(n))];
        if (i < 0) return p.pts[0] * 2.0 - p.pts[1];                       // (mirrored phantom ends)
        if (i >= long(n)) return p.pts[n - 1] * 2.0 - p.pts[n - 2];
        return p.pts[size_t(i)];
    };
    for (size_t s = 0; s < segs; s++) {
        const long i = long(s);
        const V3 p0 = at(i - 1), p1 = at(i), p2 = at(i + 1), p3 = at(i + 2);
        for (int k = 0; k < kSteps; k++) {
            V3 v = catmull(p0, p1, p2, p3, double(k) / kSteps);
            if (!finite(v)) v = p1 + (p2 - p1) * (double(k) / kSteps);
            p.samples.push_back(v);
        }
    }
    p.samples.push_back(closed ? p.pts[0] : p.pts[n - 1]);
    p.cum.resize(p.samples.size());
    p.cum[0] = 0;
    for (size_t i = 1; i < p.samples.size(); i++) p.cum[i] = p.cum[i - 1] + len(p.samples[i] - p.samples[i - 1]);
}

double length(const Path& p) { return p.cum.empty() ? 0.0 : p.cum.back(); }
bool isClosed(const Path& p) { return p.closed && p.pts.size() >= 3; }
int segments(const Path& p) {
    const int n = int(p.pts.size());
    return n < 2 ? 0 : (isClosed(p) ? n : n - 1);
}
// (s_mu held) the selection still names a point / segment (Lua may have removed some)
void checkSel() {
    const auto it = s_selPath.empty() ? s_paths.end() : s_paths.find(s_selPath);
    if (it == s_paths.end()) {
        s_selPath.clear(), s_selPoint = s_selSeg = -1, s_selWhole = false;
        return;
    }
    const int n = int(it->second.pts.size()), segs = segments(it->second);
    if (s_selPoint >= n) s_selPoint = -1;
    if (s_selSeg >= segs) s_selSeg = -1;
    if (s_selPoint < 0 && s_selSeg < 0 && !s_selWhole) s_selPath.clear();
}

// the place and direction `d` along the path (wrapped on a closed path, else clamped)
bool sample(const Path& p, double d, V3& pos, V3& dir) {
    if (p.samples.empty()) return false;
    if (p.samples.size() == 1) {
        pos = p.samples[0], dir = {0, 0, 1};
        return true;
    }
    const double L = length(p);
    if (L <= 1e-9) {
        pos = p.samples[0], dir = {0, 0, 1};
        return true;
    }
    d = isClosed(p) ? std::fmod(std::fmod(d, L) + L, L) : std::clamp(d, 0.0, L);
    size_t k = size_t(std::upper_bound(p.cum.begin(), p.cum.end(), d) - p.cum.begin());
    k = std::clamp<size_t>(k, 1, p.cum.size() - 1) - 1;  // piece k: samples k .. k+1
    const double seg = p.cum[k + 1] - p.cum[k];
    const double f = seg > 1e-9 ? (d - p.cum[k]) / seg : 0.0;
    pos = p.samples[k] + (p.samples[k + 1] - p.samples[k]) * f;
    // the direction: blended between this piece's and the next one's, so turns are smooth
    const size_t last = p.samples.size() - 1;
    auto pieceDir = [&](size_t i) -> V3 {
        if (i >= last) i = isClosed(p) ? 0 : last - 1;
        return norm(p.samples[i + 1] - p.samples[i]);
    };
    const V3 d0 = pieceDir(k), d1 = pieceDir(k + 1);
    dir = norm(d0 * (1.0 - f) + d1 * f, d0);
    return true;
}

// rows right / up / nose for a nose direction, banked `bankDeg` (positive: right wing down)
void axesFor(V3 nose, double bankDeg, V3& right, V3& up) {
    V3 r = cross(V3{0, 1, 0}, nose);  // (identity: nose +z, up +y -> right +x)
    if (len(r) < 1e-4) r = {1, 0, 0};  // (straight up or down)
    r = norm(r);
    V3 u = norm(cross(nose, r));
    const double b = bankDeg * kDeg, cb = std::cos(b), sb = std::sin(b);
    right = norm(r * cb - u * sb);
    up = norm(u * cb + r * sb);
}

double yawOf(V3 d) { return std::atan2(d.x, d.z) / kDeg; }
double wrap180(double a) {
    a = std::fmod(a + 180.0, 360.0);
    if (a < 0) a += 360.0;
    return a - 180.0;
}

void releaseRig() {
    if (s_rigTaken) camrig::release(kRig);
    s_rigTaken = false;
}

// (s_mu held) one follower one frame; false: it is finished (and its done callback is returned in `done`)
// an object at pos, rows right / up / nose (face; its drawn size kept), held there
void placeObj(u32 obj, V3 pos, V3 right, V3 up, V3 dir, bool face, double stretch = 1.0) {
    wrf(obj + 0xA8, pos.x), wrf(obj + 0xAC, pos.y), wrf(obj + 0xB0, pos.z);
    if (face) {
        // keep the size it is drawn at (world.scale / the editor's S scale the rows)
        const double sc = std::clamp(std::sqrt(double(pkf(obj + 0x84)) * pkf(obj + 0x84) + double(pkf(obj + 0x88)) * pkf(obj + 0x88) +
                                               double(pkf(obj + 0x8C)) * pkf(obj + 0x8C)), 0.01, 10.0);
        const V3 rows[3] = {right, up, dir * stretch};  // (stretch: the hyperspace jump draws it long)
        for (int r = 0; r < 3; r++) {
            wrf(obj + 0x84 + 12 * u32(r), rows[r].x * sc);
            wrf(obj + 0x88 + 12 * u32(r), rows[r].y * sc);
            wrf(obj + 0x8C + 12 * u32(r), rows[r].z * sc);
        }
    }
    worldspawn::repin(obj);  // (held / pinned: held here, not put back)
}

// "wait" nodes (NodeAct): an advance `adv` from f.dist that would carry the rider onto or over a wait node is cut to
// end on it and the wait starts (the nearest such node ahead, either way round). A closed path, or an open one ridden
// round and round (loop), also looks one lap on. Returns the advance to make.
double waitCut(Follower& f, const Path& p, double L, double adv) {
    if (adv == 0.0 || L <= 1e-9) return adv;
    const bool wraps = isClosed(p) || f.loop;
    double best = adv;
    int at = -1;
    for (size_t i = 0; i < p.acts.size(); i++) {
        const size_t k = i * size_t(kSteps);
        if (p.acts[i].type != "wait" || k >= p.cum.size()) continue;
        for (int lap = -1; lap <= 1; lap++) {
            if (lap != 0 && !wraps) continue;
            const double rel = p.cum[k] + lap * L - f.dist;  // (how far ahead along adv's way)
            if (f.waitLeft && std::fabs(rel) < 1e-6) continue;  // (the node it has just waited on)
            if (adv > 0 ? (rel >= 0 && rel < best) : (rel <= 0 && rel > best)) best = rel, at = int(i);
        }
    }
    if (at < 0) return adv;
    f.waitT = std::clamp(p.acts[size_t(at)].value, 0.1, 600.0);
    logf("path", "%s: waits %.1f s at point %d", f.path.c_str(), f.waitT, at + 1);
    return best;
}

bool step(Ctx& c, Follower& f, double dt, lua::Callback& done, int hops = 0) {
    const auto it = s_paths.find(f.path);
    if (it == s_paths.end() || it->second.samples.empty()) return false;
    const Path& p = it->second;
    const u32 rider = f.camera ? 0 : worldspawn::spawnedObject(f.handle);
    if (!f.groundChecked && guestPtr(rider)) {
        f.groundChecked = true;
        if (f.walk && isGround(rider)) {
            const double own = objects::walkSpeed(rider);
            logf("path", "object %08X (ground, class %02X) walks %s at its own speed %.0f (asked %.0f; its AI +0xC0 %.1f)", rider,
                 worldspawn::spawnedClass(rider), f.path.c_str(), own, f.speed, pkf(rider + 0xC0));
            f.speed = f.speed < 0 ? -own : own;
            f.puppet = rider;
            f.bank = 0.0;
        }
    }
    // ion stun (see Follower::drifting): not for the camera, ground puppets, a flight group's leader (its fighters are
    // the ones hit) or a hyperspace jump
    if (!f.camera && guestPtr(rider) && !f.puppet && f.hyperT < 0 && worldspawn::spawnedClass(rider) != 0x87) {
        float stun = pkf(rider + 0x104);
        // a capital ship stays on its path, only its guns stop (2026-12-22, John: "they flip like crazy ... then jerk
        // back straight on the path"); a held one's stun still counts down here
        if (std::isfinite(stun) && stun > 0 && objects::isCapital(rider)) {
            if (worldspawn::asleep(rider) && stun < 1e7f) wrf(rider + 0x104, float(std::max(0.0, double(stun) - dt)));
        } else if (std::isfinite(stun) && stun > 0) {
            if (!f.drifting) {
                f.drifting = true, f.rejoinT = -1.0;
                f.driftPos = {pkf(rider + 0xA8), pkf(rider + 0xAC), pkf(rider + 0xB0)};
                V3 at, dir;
                const double sp = std::fabs(f.speed) * f.mul * double(lua::player::speedScale(rider));
                f.driftVel = sample(p, f.dist, at, dir) ? dir * (f.speed < 0 ? -sp : sp) : V3{};
                logf("path", "object %08X on %s: ion stunned (%.1f s), drifting off the path", rider, f.path.c_str(), stun);
            }
            // asleep riders (path.follow's hold) run no update of their own: their stun counts down here ("forever",
            // 1e8, stays); the recovery's record script / vt+0x64 then don't run (custom levels have no record scripts)
            if (worldspawn::asleep(rider) && stun < 1e7f) {
                stun = float(std::max(0.0, double(stun) - dt));
                wrf(rider + 0x104, stun);
            }
            if (dt > 0) f.driftVel = f.driftVel * std::exp(-dt * 0.15), f.driftPos = f.driftPos + f.driftVel * dt;
            wrf(rider + 0xA8, f.driftPos.x), wrf(rider + 0xAC, f.driftPos.y), wrf(rider + 0xB0, f.driftPos.z);
            if (worldspawn::asleep(rider)) stunTumble(c, rider, dt);  // (awake: its own Update already tumbles it)
            worldspawn::repin(rider);
            return true;
        }
        if (f.drifting) {  // (recovered: it flies back onto the path, from its nearest point on)
            f.drifting = false, f.rejoinT = 0.0, f.offT = -1.0, f.rejoinPos = f.driftPos;
            f.rejoinDir = norm(V3{pkf(rider + 0x9C), pkf(rider + 0xA0), pkf(rider + 0xA4)}, norm(f.driftVel));
            f.dist = nearestDist(p, f.driftPos);
            logf("path", "object %08X on %s: recovered, rejoining the path", rider, f.path.c_str());
        }
    }
    const double L = length(p);
    // node actions (NodeAct): the stretch it is on now, from node s to the next
    if (!f.puppet && !p.acts.empty() && p.cum.size() > size_t(kSteps)) {
        const size_t segs = (p.samples.size() - 1) / size_t(kSteps);
        const double d = isClosed(p) && L > 1e-9 ? std::fmod(std::fmod(f.dist, L) + L, L) : std::clamp(f.dist, 0.0, L);
        size_t k = size_t(std::upper_bound(p.cum.begin(), p.cum.end(), d) - p.cum.begin());
        k = std::clamp<size_t>(k, 1, p.cum.size() - 1) - 1;
        const size_t s = std::min(k / size_t(kSteps), segs - 1);
        const double a = p.cum[s * size_t(kSteps)], b = p.cum[std::min((s + 1) * size_t(kSteps), p.cum.size() - 1)];
        const double frac = b - a > 1e-9 ? std::clamp((d - a) / (b - a), 0.0, 1.0) : 0.0;
        double want = 1.0;  // the last "speed" node it has passed
        for (size_t i = 0; i <= s && i < p.acts.size(); i++)
            if (p.acts[i].type == "speed" && p.acts[i].value > 0) want = p.acts[i].value;
        if (dt > 0) f.mul += (want - f.mul) * (1.0 - std::exp(-dt * 3.0));
        const NodeAct& here = s < p.acts.size() ? p.acts[s] : NodeAct{};
        const double e = frac * frac * (3.0 - 2.0 * frac);  // (eased in and out)
        f.roll = here.type == "roll" ? 360.0 * std::round(std::clamp(here.value, 1.0, 10.0)) * e : 0.0;
        // a hyperspace node passed: the jump starts (once)
        if (f.hyperT < 0)
            for (size_t i = 0; i <= s && i < p.acts.size(); i++)
                if (p.acts[i].type == "hyperspace") {
                    f.hyperT = 0.0, f.hyperMul = std::clamp(p.acts[i].value, 5.0, 500.0), f.hyperFlash = false;
                    logf("path", "%s: hyperspace jump at point %zu (x%.0f)", f.path.c_str(), i + 1, f.hyperMul);
                    break;
                }
    } else {
        f.mul = 1.0, f.roll = 0.0;
    }
    if (f.hyperT >= 0) {
        f.hyperT += dt;
        const bool charging = f.hyperT < kHyperCharge;
        const double want = charging ? 0.3 : f.hyperMul, rate = charging ? 4.0 : 10.0;
        if (dt > 0) f.mul += (want - f.mul) * (1.0 - std::exp(-dt * rate));
        f.stretch = charging ? 1.0 : 1.0 + 3.0 * std::clamp((f.hyperT - kHyperCharge) / (kHyperStretched - kHyperCharge), 0.0, 1.0);
    }
    // (world.set_speed_scale, API 2.0 G8: a rider's speed times its scale)
    double adv = f.speed * f.mul * dt * (guestPtr(rider) ? double(lua::player::speedScale(rider)) : 1.0);
    if (f.waitT >= 0) {  // (standing on a "wait" node)
        f.waitT -= dt;
        if (f.waitT > 0) adv = 0.0;
        else f.waitT = -1.0, f.waitLeft = true;
    }
    if (f.waitT < 0 && f.hyperT < 0 && f.rejoinT < 0) adv = waitCut(f, p, L, adv);
    if (adv != 0.0) f.waitLeft = false;
    f.dist += adv;
    bool finished = false;
    // NEXT PATH: the end of an open path reached going forwards hands the rider on (instead of starting over or
    // stopping), from the next path's point nearest this end
    if (!isClosed(p) && !p.next.empty() && f.speed > 0 && f.dist >= L && f.hyperT < 0 && f.waitT < 0 && hops < 4 && !f.camera) {
        const auto nx = s_paths.find(p.next);
        V3 endPos, endDir;
        if (nx != s_paths.end() && !nx->second.samples.empty() && sample(p, L, endPos, endDir)) {
            const double over = f.dist - L;
            logf("path", "%s: end reached, on along %s", f.path.c_str(), p.next.c_str());
            f.path = p.next;  // (p is still the old path: not used past here)
            f.dist = nearestDist(nx->second, endPos) + over;
            return step(c, f, 0.0, done, hops + 1);
        }
    }
    if (!isClosed(p)) {
        if (f.loop && L > 1e-6) {
            if (f.dist > L) f.dist = std::fmod(f.dist, L);
            if (f.dist < 0) f.dist = L + std::fmod(f.dist, L);
        } else if (f.dist >= L || f.dist <= 0.0) {
            f.dist = std::clamp(f.dist, 0.0, L);
            finished = f.waitT < 0 && ((f.speed > 0 && f.dist >= L) || (f.speed < 0 && f.dist <= 0));  // (a wait at the end first)
        }
    } else if (L > 1e-6) {
        f.dist = std::fmod(std::fmod(f.dist, L) + L, L);
    }
    V3 pos, dir;
    if (!sample(p, f.dist, pos, dir)) return false;
    if (f.speed < 0) dir = dir * -1.0;  // (riding backwards faces backwards)
    if (f.hyperT >= 0) {  // (the jump: off the path, straight on the way it faced at the node; the path's end no longer ends it)
        if (!f.straight) {
            f.straight = true, f.hyperPos = f.hyperStart = pos, f.hyperDir = dir;
            if (rider && worldspawn::spawnedClass(rider) == 0x87) {
                V3 r0, u0;
                axesFor(dir, f.bankNow + f.roll, r0, u0);
                for (const u32 m : worldspawn::flockMembers(rider)) {
                    const V3 d = V3{pkf(m + 0xA8), pkf(m + 0xAC), pkf(m + 0xB0)} - pos;
                    if (!std::isfinite(d.x + d.y + d.z)) continue;
                    f.jumpers.push_back({m, peekGuest32(m + 0x80), {dot(d, r0), dot(d, u0), dot(d, dir)}});
                    worldspawn::setAsleep(m, true);  // (its AI would steer it back after the leader's old spot)
                }
                logf("path", "%s: hyperspace: the flight group's %zu fighter(s) jump with it", f.path.c_str(), f.jumpers.size());
            }
        }
        f.hyperPos = f.hyperPos + f.hyperDir * (std::fabs(f.speed) * f.mul * dt);
        pos = f.hyperPos, dir = f.hyperDir;
        finished = false;
    }
    if (f.puppet && f.puppet == rider) {
        // its WALK SPEED (EDIT STATS) may change while it walks
        f.speed = f.speed < 0 ? -objects::walkSpeed(rider) : objects::walkSpeed(rider);
        // on the ground under the curve (not at the nodes' heights), level, facing along it
        double gy = 0;
        if (worldspawn::groundHeight(c, pos.x, pos.z, gy)) pos.y = gy;
        dir = norm(V3{dir.x, 0.0, dir.z}, norm(V3{pkf(rider + 0x9C), 0.0, pkf(rider + 0xA4)}));
    }
    if (f.rejoinT >= 0) {  // (ion stun over: it flies back onto the path, see Follower::rejoinOff)
        f.rejoinT += dt;
        const double sp = std::max(30.0, std::fabs(f.speed) * f.mul * kRejoinCatchUp *
                                             (guestPtr(rider) ? double(lua::player::speedScale(rider)) : 1.0));
        // its place on the path: the point nearest it (the path's own advance is not used while flying back)
        const double nearD = nearestDistFine(p, f.rejoinPos);
        V3 nearPos, nearDir;
        const bool haveNear = sample(p, nearD, nearPos, nearDir);
        const double side = haveNear ? len(nearPos - f.rejoinPos) : 0.0;
        if (!haveNear || side < std::max(6.0, sp * 0.05) || f.rejoinT > kRejoinMaxTime) {
            logf("path", "object %08X on %s: back on the path (%.1f off, %.1f s)", rider, f.path.c_str(), side, f.rejoinT);
            f.rejoinT = -1.0;  // (beside the path: on it again from the nearest point, the leftover fading out)
            if (haveNear) {
                f.dist = nearD;
                f.rejoinOff = f.rejoinPos - nearPos, f.offT = 0.0;
                sample(p, f.dist, pos, dir);
                if (f.speed < 0) dir = dir * -1.0;
            }
        } else {
            // aim at a point ahead along the path: far ahead while still far off (a gentle merge), closer as it nears
            const double lead = std::clamp(side * 2.0, sp * 0.25, sp * 1.5) * (f.speed < 0 ? -1.0 : 1.0);
            const double L2 = length(p);
            double at = nearD + lead;
            if (isClosed(p) && L2 > 1e-6) at = std::fmod(std::fmod(at, L2) + L2, L2);
            else at = std::clamp(at, 0.0, L2);
            V3 aim, aimDir;
            if (!sample(p, at, aim, aimDir)) aim = nearPos;
            const V3 to = aim - f.rejoinPos;
            const double d = std::max(1e-6, len(to));
            const V3 want = to * (1.0 / d);
            const double ang = std::acos(std::clamp(dot(f.rejoinDir, want), -1.0, 1.0));
            const double t = ang > 1e-6 ? std::min(1.0, kRejoinTurn * dt / ang) : 1.0;
            f.rejoinDir = norm(f.rejoinDir * (1.0 - t) + want * t, want);
            f.rejoinPos = f.rejoinPos + f.rejoinDir * (sp * dt);
            f.dist = nearD;  // (riding on from here once back)
            pos = f.rejoinPos, dir = f.rejoinDir;  // (banks into its turn below, as on the path)
        }
    }
    if (f.offT >= 0) {  // (just back on the path: what was left of the gap fades out)
        f.offT += dt;
        const double k = std::clamp(f.offT / kRejoinBlend, 0.0, 1.0);
        const double w = 1.0 - k * k * (3.0 - 2.0 * k);
        pos = pos + f.rejoinOff * w;
        if (k >= 1.0) f.offT = -1.0;
    }
    // banking from the turn rate round the world's up
    const double yaw = yawOf(dir);
    double target = 0.0;
    if (f.havePrev && dt > 1e-6 && f.bank != 0.0) target = std::clamp(wrap180(yaw - f.prevYaw) / dt * 0.35 * f.bank, -70.0, 70.0);
    f.prevYaw = yaw, f.havePrev = true;
    if (dt > 0) f.bankNow += (target - f.bankNow) * (1.0 - std::exp(-dt * 4.0));
    V3 right, up;
    axesFor(dir, f.bankNow + f.roll, right, up);

    if (f.camera) {
        if (!s_rigTaken) {
            camrig::take(kRig);
            s_rigTaken = true;
        }
        camrig::Pose ps;
        const double ls = camrig::leftSign();
        const V3 v[4] = {right * ls, up, dir, pos};
        for (int k = 0; k < 4; k++) ps.m[k * 3] = float(v[k].x), ps.m[k * 3 + 1] = float(v[k].y), ps.m[k * 3 + 2] = float(v[k].z);
        ps.fov = f.fov;
        camrig::setPose(kRig, ps);
    } else {
        const u32 obj = worldspawn::spawnedObject(f.handle);
        if (!guestPtr(obj)) return false;  // (it is gone)
        placeObj(obj, pos, right, up, dir, f.face, f.stretch);
        if (f.jumpers.empty()) worldspawn::flockSteerAt(obj, pos.x, pos.y, pos.z);  // (a flight group: its fighters follow)
        for (const Follower::JumpMember& j : f.jumpers)  // (in formation round the leader, stretched like it)
            if (j.alive())
                placeObj(j.obj, pos + right * j.at[0] + up * j.at[1] + dir * j.at[2], right, up, dir, true, f.stretch);
        if (f.puppet && f.puppet == obj) {
            // its velocity: the class's CutsceneUpdate makes its speed (+0xC0) from it and plays the walk / drive clip
            // at that pace (walker.cpp); the flag keeps its AI from walking it off the curve (awake, not asleep)
            const double v = finished || f.waitT >= 0 ? 0.0 : std::fabs(f.speed);  // (a wait: it stands, its guns live)
            wrf(obj + 0xB4, dir.x * v), wrf(obj + 0xB8, 0.0), wrf(obj + 0xBC, dir.z * v);
            if (worldspawn::asleep(obj)) worldspawn::setAsleep(obj, false);
            if (!(peekGuest32(obj) & kPuppetFlag)) atat::leaveStand(obj);  // (standing at an earlier ride's end: it steps out)
            wr32(obj, peekGuest32(obj) | kPuppetFlag);
        }
    }
    if (f.hyperT >= kHyperFlashAt && !f.hyperFlash) {
        f.hyperFlash = true;
        const double at[3] = {pos.x, pos.y, pos.z};
        if (!effects::play("hyperspace", at)) logf("path", "hyperspace: no effect file objects\\effects\\hyperspace.json");
        for (const Follower::JumpMember& j : f.jumpers)  // (each fighter flashes too)
            if (j.alive()) {
                const double mat[3] = {pkf(j.obj + 0xA8), pkf(j.obj + 0xAC), pkf(j.obj + 0xB0)};
                effects::play("hyperspace", mat);
            }
    }
    if (f.hyperT >= 0 && (len(f.hyperPos - f.hyperStart) >= kHyperGoneDist || f.hyperT >= kHyperMaxTime)) {
        if (!f.camera)
            if (const u32 obj = worldspawn::spawnedObject(f.handle); guestPtr(obj)) worldspawn::setHidden(obj, true);
        for (const Follower::JumpMember& j : f.jumpers)
            if (j.alive()) worldspawn::setHidden(j.obj, true);
        finished = true;
    }
    if (finished) {
        done = f.done;
        return false;
    }
    return true;
}
}  // namespace detail
using namespace detail;

void frame(Ctx& c, bool inMission, double dt) {
    std::vector<lua::Callback> finished;
    {
        std::lock_guard lk(s_mu);
        if (!inMission) {
            if (s_inMission) {
                if (!s_paths.empty() || !s_followers.empty()) logf("path", "mission ended: %zu path(s), %zu follower(s) dropped", s_paths.size(), s_followers.size());
                s_paths.clear();
                s_followers.clear(), s_driven.clear();
                releaseRig();
            }
            s_rideStarted.clear();  // (the next level's objects get the same handles: they must ride again)
            s_inMission = false;
            s_viewGroup.clear();
            s_editing = false, s_dropPath.clear(), s_drops.clear(), s_selPath.clear(), s_selPoint = s_selSeg = -1, s_selWhole = false;
            s_grab = Grab{}, s_arm = Arm{};
            return;
        }
        s_inMission = true;
        // click drop: where the pointer's ray meets the ground (GroundHeightAt), s_dropHeight over it; no ground there
        // (space, too far): as far off as the path's last point, else 250
        for (const Drop& d : s_drops) {
            const auto it = s_paths.find(d.path);
            if (it == s_paths.end() || it->second.pts.size() >= kMaxPoints) continue;
            Path& p = it->second;
            V3 at;
            bool hit = false;
            // the height grid on (2026-12-08): the point goes where the pointer's ray meets the grid, as objects do
            if (double gy = 0; ::rt::cam::grid(gy) && std::abs(d.dir.y) > 1e-6) {
                const double t = (gy - d.eye.y) / d.dir.y;
                if (t > 1.0 && t < 60000.0) at = d.eye + d.dir * t, hit = true;
            }
            double prevT = 0;
            for (double t = 10.0; !hit && t < 12000.0; t += std::max(10.0, t * 0.02)) {
                const V3 q = d.eye + d.dir * t;
                double gy = 0;
                if (worldspawn::groundHeight(c, q.x, q.z, gy) && q.y <= gy) {
                    double lo = prevT, hi = t;  // (the crossing, between the last two steps)
                    for (int k = 0; k < 12; k++) {
                        const double mid = (lo + hi) * 0.5;
                        const V3 m = d.eye + d.dir * mid;
                        double my = 0;
                        if (worldspawn::groundHeight(c, m.x, m.z, my) && m.y <= my) hi = mid;
                        else lo = mid;
                    }
                    at = d.eye + d.dir * hi;
                    double gy2 = at.y;
                    worldspawn::groundHeight(c, at.x, at.z, gy2);
                    at.y = gy2 + s_dropHeight;
                    hit = true;
                    break;
                }
                prevT = t;
            }
            if (!hit) {
                const double reach = p.pts.empty() ? 250.0 : std::clamp(dot(p.pts.back() - d.eye, d.dir), 100.0, 5000.0);
                at = d.eye + d.dir * reach;
            }
            if (!finite(at)) continue;
            p.pts.push_back(at);
            build(p);
            s_selPath = d.path, s_selPoint = int(p.pts.size()) - 1, s_selSeg = -1, s_selWhole = false;
            logf("path", "%s: point %zu dropped at (%.0f, %.0f, %.0f)%s", d.path.c_str(), p.pts.size(), at.x, at.y, at.z, hit ? "" : " (no ground)");
        }
        s_drops.clear();
        const int gen = lua::generation();
        // attached objects: the editor's drops first; then in a custom level's edit mode each sits on its path's start
        // facing along it, and once the level plays it rides the path (once; a loop goes round)
        for (const AttachReq& a : s_attachReqs) {
            if (!a.path.empty()) {
                if (worldspawn::setFollowPath(a.obj, a.path)) logf("path", "object %08X attached to %s (it rides it at Play)", a.obj, a.path.c_str());
            } else {
                for (const worldspawn::FollowPath& f : worldspawn::followPaths())
                    if (f.obj == a.obj) {
                        worldspawn::setFollowPath(a.obj, "");
                        logf("path", "object %08X let go of %s", a.obj, f.path.c_str());
                        break;
                    }
            }
        }
        s_attachReqs.clear();
        // edit mode: attached objects wait on their path's start. PLAY SCENE has no craft either, but its objects run
        // and ride (2026-12-03: an Imperial tank stayed put on PLAY SCENE)
        const bool editMode = playmode::craftless() && !worldspawn::scenePlaying();
        if (editMode) s_rideStarted.clear();
        s_attachedCount.clear();
        for (const worldspawn::FollowPath& f : worldspawn::followPaths()) {
            const auto it = s_paths.find(f.path);
            if (it == s_paths.end() || it->second.samples.empty()) continue;
            const Path& p = it->second;
            s_attachedCount[f.path]++;
            if (editMode) {
                V3 pos, dir, right, up;
                if (f.obj == s_dragObj || !sample(p, 0.0, pos, dir)) continue;
                if (isGround(f.obj)) {  // (on the ground at the start, level: as it walks it)
                    double gy = 0;
                    if (worldspawn::groundHeight(c, pos.x, pos.z, gy)) pos.y = gy;
                    dir = norm(V3{dir.x, 0.0, dir.z});
                }
                axesFor(dir, 0.0, right, up);
                // (a flight group: its fighters go along by the same step, or a group dropped from afar left them
                //  behind, 2026-12-05)
                const V3 was{pkf(f.obj + 0xA8), pkf(f.obj + 0xAC), pkf(f.obj + 0xB0)};
                placeObj(f.obj, pos, right, up, dir, p.pts.size() >= 2);  // (one point: no direction yet, it keeps its own)
                const V3 move = pos - was;
                if (std::isfinite(move.x + move.y + move.z) && dot(move, move) > 0.01)
                    for (const u32 m : worldspawn::flockMembers(f.obj)) {
                        wrf(m + 0xA8, pkf(m + 0xA8) + move.x), wrf(m + 0xAC, pkf(m + 0xAC) + move.y), wrf(m + 0xB0, pkf(m + 0xB0) + move.z);
                        worldspawn::repin(m);
                    }
            } else if (p.pts.size() >= 2 && std::find(s_rideStarted.begin(), s_rideStarted.end(), f.handle) == s_rideStarted.end()) {
                s_rideStarted.push_back(f.handle);
                if (std::any_of(s_followers.begin(), s_followers.end(), [&](const Follower& o) { return !o.camera && o.handle == f.handle; }))
                    continue;  // (a script set it riding already)
                if (s_followers.size() >= kMaxFollowers) continue;
                Follower fl;
                // its own path speed, else its class's (an X-wing flies at the X-wing's speed), else 200
                const double own = objects::cruiseSpeed(f.cls);
                fl.handle = f.handle, fl.path = f.path, fl.speed = f.speed > 0 ? f.speed : own > 0 ? own : 200.0, fl.loop = false, fl.gen = gen;
                // (moved off its path's start, by a cutscene: it joins the path where it is nearest, not back at the start)
                fl.dist = nearestDist(p, V3{pkf(f.obj + 0xA8), pkf(f.obj + 0xAC), pkf(f.obj + 0xB0)});
                sleepRider(fl, f.obj);
                logf("path", "object %08X rides %s at %.0f", f.obj, f.path.c_str(), fl.speed);
                s_followers.push_back(std::move(fl));
            }
        }
        if (s_rideStarted.size() > 1024) s_rideStarted.erase(s_rideStarted.begin(), s_rideStarted.begin() + 512);
        bool camLeft = false;
        for (size_t i = 0; i < s_followers.size();) {
            Follower& f = s_followers[i];
            // (the playing cutscene uses it: the cutscene moves it and its ride waits; after the cutscene it goes on
            //  from where it was on its path, as if the cutscene had not been: 2026-12-10, after the intro the
            //  convoy must fly round the rocks as in PLAY, wherever the intro's group MOVE took it)
            if (f.gen == gen && cutsceneHolds(f)) {
                f.waiting = true;
                i++;
                continue;
            }
            if (f.waiting) {
                f.waiting = false, f.havePrev = false;
                logf("path", "object %08X rides %s on from %.0f (the cutscene let go of it)", worldspawn::spawnedObject(f.handle), f.path.c_str(), f.dist);
            }
            // (it rides asleep: the group that held it in the cutscene woke it and let it go, and its own update then
            //  steered it off the curve; 2026-12-10, the convoy's paths "cut off" after the intro)
            if (f.slept && f.gen == gen)
                if (const u32 obj = worldspawn::spawnedObject(f.handle); obj == f.slept && !worldspawn::asleep(obj)) worldspawn::setAsleep(obj, true);
            lua::Callback done;
            const bool keep = f.gen == gen && step(c, f, dt, done);
            if (keep) {
                camLeft = camLeft || f.camera;
                i++;
                continue;
            }
            if (done && f.gen == gen) finished.push_back(done);
            endPuppet(f);  // (a ground unit stands at the end; its AI has it again)
            s_followers.erase(s_followers.begin() + long(i));
        }
        if (!camLeft) releaseRig();
        s_driven.clear();  // (the capital ships riding now, still theirs)
        for (const Follower& f : s_followers)
            if (f.driven && worldspawn::spawnedObject(f.handle) == f.driven) s_driven.push_back(f.driven);
    }
    for (const lua::Callback& cb : finished) lua::call(cb);  // (outside the lock: it may call path.*)
}

std::vector<PathData> allPaths() {
    std::lock_guard lk(s_mu);
    std::vector<PathData> out;
    for (const auto& [name, p] : s_paths) {
        PathData d{name, {}, p.closed, p.group};
        d.next = p.next;
        for (const V3& q : p.pts) d.pts.push_back({q.x, q.y, q.z});
        for (size_t i = 0; i < p.acts.size() && i < p.pts.size(); i++)
            if (!p.acts[i].type.empty()) d.acts.push_back({int(i + 1), p.acts[i].type, p.acts[i].value});
        out.push_back(std::move(d));
    }
    return out;
}
std::string addPath(const std::string& base, const std::vector<std::array<double, 3>>& pts, const std::string& group) {
    std::lock_guard lk(s_mu);
    if (pts.size() < 2 || s_paths.size() >= kMaxPaths) return "";
    std::string name;
    for (int n = 1; n < 1000 && name.empty(); n++)
        if (const std::string s = base + "_" + std::to_string(n); s.size() <= 64 && !s_paths.count(s)) name = s;
    if (name.empty()) return "";
    Path p;
    if (!group.empty()) p.group = group;
    for (const auto& a : pts) {
        const V3 v{a[0], a[1], a[2]};
        if (finite(v) && p.pts.size() < kMaxPoints) p.pts.push_back(v);
    }
    if (p.pts.size() < 2) return "";
    build(p);
    s_paths[name] = std::move(p);
    return name;
}
double pathLength(const std::string& name, bool* closed) {
    std::lock_guard lk(s_mu);
    const auto it = s_paths.find(name);
    if (it == s_paths.end() || it->second.samples.empty()) return -1.0;
    if (closed) *closed = isClosed(it->second);
    return length(it->second);
}
bool pointAt(const std::string& name, double d, double pos[3], double dir[3]) {
    std::lock_guard lk(s_mu);
    const auto it = s_paths.find(name);
    V3 p, v;
    if (it == s_paths.end() || !std::isfinite(d) || !sample(it->second, d, p, v)) return false;
    pos[0] = p.x, pos[1] = p.y, pos[2] = p.z;
    dir[0] = v.x, dir[1] = v.y, dir[2] = v.z;
    return true;
}
void loadPaths(const std::vector<PathData>& paths) {
    std::lock_guard lk(s_mu);
    // (a new level: the last one's paths and riders go)
    s_paths.clear();
    s_followers.clear(), s_driven.clear();
    // (a played level's objects are numbered 1, 2, ... each time: the last play's handles marked "started" kept the
    //  same objects off their paths when it was played again, 2026-12-10)
    s_rideStarted.clear();
    releaseRig();
    s_dropPath.clear(), s_drops.clear(), s_selPath.clear(), s_selPoint = s_selSeg = -1, s_selWhole = false, s_pendingWhole = false;
    s_grab = Grab{}, s_arm = Arm{};
    for (const PathData& d : paths) {
        if (d.name.empty() || d.name.size() > 64 || s_paths.size() >= kMaxPaths) continue;
        Path p;
        p.closed = d.closed;
        if (!d.group.empty()) p.group = d.group;
        if (d.next.size() <= 64 && d.next != d.name) p.next = d.next;
        for (const auto& a : d.pts) {
            const V3 v{a[0], a[1], a[2]};
            if (finite(v) && p.pts.size() < kMaxPoints) p.pts.push_back(v);
        }
        build(p);
        for (const PathData::Act& a : d.acts)
            if (a.node >= 1 && a.node <= int(p.acts.size()) && (a.type == "roll" || a.type == "speed" || a.type == "hyperspace" || a.type == "wait") &&
                std::isfinite(a.value))
                p.acts[size_t(a.node - 1)] = NodeAct{a.type, a.value};
        s_paths[d.name] = std::move(p);
    }
    if (!paths.empty()) logf("path", "%zu path(s) loaded from the level", paths.size());
}
// a capital ship riding a path awake: AiMoveStep leaves it (game thread)
bool drives(u32 obj) { return obj && std::find(s_driven.begin(), s_driven.end(), obj) != s_driven.end(); }
// an object riding a path now (one ridden asleep isn't a frozen one)
bool rides(u32 obj) {
    return obj && std::any_of(s_followers.begin(), s_followers.end(),
                              [&](const Follower& f) { return !f.camera && worldspawn::spawnedObject(f.handle) == obj; });
}
// a ground unit riding a path in the cutscene mode (its puppet still the spawned object: not a dead one's reused memory)
bool walks(u32 obj) {
    // (not one the playing cutscene holds: its ride waits, the flag is the cutscene's then)
    return obj && std::any_of(s_followers.begin(), s_followers.end(), [&](const Follower& f) {
               return f.puppet == obj && !f.waiting && worldspawn::spawnedObject(f.handle) == obj;
           });
}
void stopRide(u32 obj) {
    if (!obj) return;
    std::lock_guard lk(s_mu);
    const auto rider = [&](const Follower& f) { return !f.camera && worldspawn::spawnedObject(f.handle) == obj; };
    for (const Follower& f : s_followers)
        if (rider(f)) wakeRider(f);
    if (std::erase_if(s_followers, rider)) logf("path", "object %08X: its ride ended (it fell)", obj);
}
}  // namespace rt::splinepath

// ---- Lua ----------------------------------------------------------------------------------------------------------
namespace rt::lua::splinepath {
namespace sp = rt::splinepath;
namespace {
bool readPoint(const sol::table& t, sp::V3& out) {
    const sol::optional<double> x = t["x"], y = t["y"], z = t["z"];
    const sol::optional<double> x1 = t[1], y1 = t[2], z1 = t[3];  // ({x, y, z} as a list works too)
    out = {x ? *x : x1.value_or(NAN), y ? *y : y1.value_or(NAN), z ? *z : z1.value_or(NAN)};
    return sp::finite(out);
}
sol::table pointTable(sol::state_view lua, sp::V3 v) {
    sol::table t = lua.create_table();
    t["x"] = v.x, t["y"] = v.y, t["z"] = v.z;
    return t;
}
// the follower's key: a world.spawn handle, or "camera"
bool readTarget(const sol::object& o, bool& camera, u32& handle, std::string& why) {
    camera = false, handle = 0;
    if (o.is<std::string>()) {
        if (o.as<std::string>() == "camera") return camera = true;
        why = "the target is a world.spawn handle or \"camera\"";
        return false;
    }
    if (o.is<double>()) {
        handle = u32(int64_t(o.as<double>()));
        if (!::rt::worldspawn::spawnedObject(handle)) {
            why = "not an object world.spawn made (or it is gone)";
            return false;
        }
        return true;
    }
    why = "the target is a world.spawn handle or \"camera\"";
    return false;
}
sp::Path* find(const std::string& name) {
    const auto it = sp::s_paths.find(name);
    return it == sp::s_paths.end() ? nullptr : &it->second;
}
using Res = std::tuple<bool, std::string>;
}  // namespace

void bind(sol::state& lua) {
    sol::table path = lua.create_named_table("path");
    // REC PATH (2026-12-20, the editor's PATHS panel; cutscene.cpp recordPath): path.record{ id = placed id | object =
    // handle (optional: fly from that placed ship's pose as its craft; none: from the editor view), craft = "awing" |
    // "tie_bomber" | ... (optional; default the ship's own, else the level's craft), group = "level" | "cutscene"
    // (optional, default "level"), stop_key = "End" (optional: the key the REC line names) } -> true, or false and why. Only in a custom level's edit mode: a test flight, 3-2-1
    // with the world held, then you fly (no scene plays) until path.stop_recording() (the editor's End), the test flight
    // stopping or a crash; the flight becomes a new path rec_<ship>_N / rec_flight_N in that group (only its line: a
    // node every 500 units on straights, more in hard turns), path.last_recorded()
    path["record"] = [](sol::optional<sol::table> a) -> Res {
        u32 id = 0;
        std::string craft, group = "level", stopKey;
        if (a) {
            if (const sol::optional<double> v = (*a)["id"]) id = rt::worldspawn::objectOfId(u32(*v)) ? u32(*v) : rt::worldspawn::placedId(*v);
            else if (const sol::optional<double> o = (*a)["object"]) id = rt::worldspawn::placedId(*o);
            if (((*a)["id"].valid() || (*a)["object"].valid()) && !id) return {false, "not a placed object"};
            if (const sol::object o = (*a)["craft"]; o.is<std::string>()) craft = o.as<std::string>();
            else if (o.is<double>()) craft = std::to_string(int(o.as<double>()));
            if (const sol::optional<std::string> g = (*a)["group"]) group = *g;
            if (const sol::optional<std::string> sk = (*a)["stop_key"]) stopKey = *sk;
        }
        const std::string why = rt::cutscene::recordPath(id, craft, group, stopKey);
        return {why.empty(), why};
    };
    // path.stop_recording() -> true if a REC PATH take ran: it ends on the next frame (what it flew is kept)
    path["stop_recording"] = [] { return rt::cutscene::recordingPath() && rt::cutscene::stopRecording(); };
    // path.is_recording() -> true from path.record until its take ends (start, countdown, flying)
    path["is_recording"] = [] { return rt::cutscene::recordingPath(); };
    // path.last_recorded() -> the name of the path the last REC PATH made, or nil (none yet, or it is gone)
    path["last_recorded"] = [](sol::this_state ts) -> sol::object {
        const std::string n = rt::cutscene::lastRecordedPath();
        return n.empty() ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, n);
    };
    // path.new(name [, points]) -> true, or false and why: a new (or emptied) path
    path["new"] = [](const std::string& name, sol::optional<sol::table> pts) -> Res {
        std::lock_guard lk(sp::s_mu);
        if (name.empty() || name.size() > 64) return {false, "a name of 1 - 64 characters"};
        if (!find(name) && sp::s_paths.size() >= sp::kMaxPaths) return {false, "too many paths (64)"};
        sp::Path p;
        if (pts)
            for (const auto& kv : *pts) {
                sp::V3 v;
                if (kv.second.is<sol::table>() && readPoint(kv.second.as<sol::table>(), v) && p.pts.size() < sp::kMaxPoints) p.pts.push_back(v);
            }
        sp::build(p);
        sp::s_paths[name] = std::move(p);
        return {true, ""};
    };
    // path.add(name, {x, y, z} [, at]) -> its number, or nil and why (a new path is made when there is none)
    path["add"] = [](const std::string& name, const sol::table& t, sol::optional<int> at, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::lock_guard lk(sp::s_mu);
        auto no = [&](const char* why) { return std::make_tuple(sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string(why))); };
        sp::V3 v;
        if (!readPoint(t, v)) return no("a point is {x, y, z}");
        sp::Path* p = find(name);
        if (!p) {
            if (name.empty() || name.size() > 64) return no("a name of 1 - 64 characters");
            if (sp::s_paths.size() >= sp::kMaxPaths) return no("too many paths (64)");
            p = &sp::s_paths[name];
        }
        if (p->pts.size() >= sp::kMaxPoints) return no("a path has at most 256 points");
        const int n = int(p->pts.size());
        const int i = std::clamp(at.value_or(n + 1), 1, n + 1);
        p->pts.insert(p->pts.begin() + (i - 1), v);
        p->acts.insert(p->acts.begin() + std::min<size_t>(size_t(i - 1), p->acts.size()), sp::NodeAct{});
        sp::build(*p);
        return {sol::make_object(ts, i), sol::make_object(ts, sol::lua_nil)};
    };
    // path.set_point(name, i, {x, y, z}) / path.remove_point(name, i)
    path["set_point"] = [](const std::string& name, int i, const sol::table& t) -> Res {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        if (i < 1 || i > int(p->pts.size())) return {false, "no such point"};
        sp::V3 v;
        if (!readPoint(t, v)) return {false, "a point is {x, y, z}"};
        p->pts[size_t(i - 1)] = v;
        sp::build(*p);
        return {true, ""};
    };
    path["remove_point"] = [](const std::string& name, sol::optional<int> i) -> Res {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        if (p->pts.empty()) return {false, "it has no points"};
        const int n = int(p->pts.size()), k = i.value_or(n);
        if (k < 1 || k > n) return {false, "no such point"};
        p->pts.erase(p->pts.begin() + (k - 1));
        if (size_t(k - 1) < p->acts.size()) p->acts.erase(p->acts.begin() + (k - 1));
        sp::build(*p);
        return {true, ""};
    };
    // path.set_action(name, i, type | nil [, value]) -> true, or false and why: what riders do from point i to the next
    // (2026-12-07): "roll" (value full barrel rolls, 1 - 10, default 1), "speed" (value times their speed from here
    // on, 0.1 - 100, default 2; 1 = normal again), "hyperspace" (5 - 500, default 80), "wait" (seconds stopped at the
    // point, 0.1 - 600, default 3; 2026-12-23), nil none. Ground units (walkers) ignore all but "wait"
    path["set_action"] = [](const std::string& name, int i, sol::optional<std::string> type, sol::optional<double> value) -> Res {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        if (i < 1 || i > int(p->acts.size())) return {false, "no such point"};
        const std::string t = type.value_or("");
        if (!t.empty() && t != "roll" && t != "speed" && t != "hyperspace" && t != "wait")
            return {false, "the type is \"roll\", \"speed\", \"hyperspace\", \"wait\" or nil"};
        double v = value.value_or(t == "roll" ? 1.0 : t == "hyperspace" ? 80.0 : t == "wait" ? 3.0 : 2.0);
        if (!std::isfinite(v)) return {false, "not a number"};
        v = t == "roll"         ? std::clamp(std::round(v), 1.0, 10.0)
            : t == "hyperspace" ? std::clamp(v, 5.0, 500.0)
            : t == "wait"       ? std::clamp(v, 0.1, 600.0)
                                : std::clamp(v, 0.1, 100.0);
        p->acts[size_t(i - 1)] = t.empty() ? sp::NodeAct{} : sp::NodeAct{t, v};
        return {true, ""};
    };
    // path.actions(name) -> { [i] = {type, value}, ... } (only the points that have one; nil: no such path)
    path["actions"] = [](const std::string& name, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        const sp::Path* p = find(name);
        if (!p) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        for (size_t i = 0; i < p->acts.size(); i++)
            if (!p->acts[i].type.empty()) out[i + 1] = lua.create_table_with("type", p->acts[i].type, "value", p->acts[i].value);
        return out;
    };
    // path.points(name) -> { {x, y, z}, ... } (nil: no such path)
    path["points"] = [](const std::string& name, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        const sp::Path* p = find(name);
        if (!p) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        for (size_t i = 0; i < p->pts.size(); i++) out[i + 1] = pointTable(lua, p->pts[i]);
        return out;
    };
    path["clear"] = [](const std::string& name) -> Res {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        p->pts.clear();
        sp::build(*p);
        return {true, ""};
    };
    // path.delete(name): the path goes, and everything riding it stops
    path["delete"] = [](const std::string& name) -> Res {
        std::lock_guard lk(sp::s_mu);
        if (!sp::s_paths.erase(name)) return {false, "no such path"};
        for (auto& kv : sp::s_paths)
            if (kv.second.next == name) kv.second.next.clear();  // (NEXT PATH links to it go)
        std::erase_if(sp::s_followers, [&](const sp::Follower& f) { return f.path == name; });
        ::rt::worldspawn::renameFollowPath(name, "");  // (objects attached to it let go)
        return {true, ""};
    };
    path["list"] = [](sol::this_state ts) {
        std::lock_guard lk(sp::s_mu);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const auto& [name, p] : sp::s_paths) {
            sol::table t = lua.create_table();
            t["name"] = name, t["points"] = int(p.pts.size()), t["length"] = sp::length(p), t["closed"] = p.closed, t["shown"] = p.show;
            t["group"] = p.group;
            if (!p.next.empty()) t["next"] = p.next;
            out[i++] = t;
        }
        return out;
    };
    // path.closed(name [, on]): the curve comes back round from the last point to the first (3 points or more)
    path["closed"] = [](const std::string& name, sol::optional<bool> on) -> sol::optional<bool> {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return sol::nullopt;
        if (on) {
            p->closed = *on;
            sp::build(*p);
        }
        return p->closed;
    };
    // path.next(name [, next | ""]) -> the path a rider goes on along when it reaches this open path's end (
    // 2026-12-11), or nil: none. "" takes it off. Not itself; a loop path never ends, so its own NEXT is never used
    path["next"] = [](const std::string& name, sol::optional<std::string> next, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return sol::make_object(ts, sol::lua_nil);
        if (next) {
            if (next->empty()) p->next.clear();
            else if (*next != name && find(*next)) p->next = *next;
            else return sol::make_object(ts, false);
        }
        if (p->next.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, p->next);
    };
    // path.group(name [, group]) -> its group: the editor mode it belongs to ("level" default, "cutscene"; any word)
    path["group"] = [](const std::string& name, sol::optional<std::string> g) -> sol::optional<std::string> {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return sol::nullopt;
        if (g && !g->empty() && g->size() <= 32) p->group = *g;
        return p->group;
    };
    // path.set_view([group | false]) -> the group shown: only its paths are drawn and picked in the editor (false: all)
    ::rt::lua::getSet(path, "view", [](sol::optional<sol::object> g, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        if (g) {
            if (g->is<std::string>() && g->as<std::string>().size() <= 32) sp::s_viewGroup = g->as<std::string>();
            else if (!g->is<std::string>()) sp::s_viewGroup.clear();
            // (a selection or click drop on a path that is now hidden ends)
            const auto it = sp::s_paths.find(sp::s_selPath);
            if (!sp::s_viewGroup.empty() && it != sp::s_paths.end() && it->second.group != sp::s_viewGroup)
                sp::s_selPath.clear(), sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = false;
            const auto dt = sp::s_paths.find(sp::s_dropPath);
            if (!sp::s_viewGroup.empty() && dt != sp::s_paths.end() && dt->second.group != sp::s_viewGroup) sp::s_dropPath.clear();
        }
        if (sp::s_viewGroup.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, sp::s_viewGroup);
    });
    // path.show(name [, on]): drawn while the free camera is on (default on)
    path["show"] = [](const std::string& name, sol::optional<bool> on) -> sol::optional<bool> {
        std::lock_guard lk(sp::s_mu);
        sp::Path* p = find(name);
        if (!p) return sol::nullopt;
        if (on) p->show = *on;
        return p->show;
    };
    path["length"] = [](const std::string& name) -> sol::optional<double> {
        std::lock_guard lk(sp::s_mu);
        const sp::Path* p = find(name);
        if (!p) return sol::nullopt;
        return sp::length(*p);
    };
    // path.at(name, distance) -> {x, y, z, yaw, pitch, dx, dy, dz}: the place that far along it (wrapped on a closed
    // path, else clamped), and its direction
    path["at"] = [](const std::string& name, double d, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        const sp::Path* p = find(name);
        sp::V3 pos, dir;
        if (!p || !std::isfinite(d) || !sp::sample(*p, d, pos, dir)) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table t = pointTable(lua, pos);
        t["yaw"] = sp::yawOf(dir);
        t["pitch"] = std::asin(std::clamp(dir.y, -1.0, 1.0)) / sp::kDeg;
        t["dx"] = dir.x, t["dy"] = dir.y, t["dz"] = dir.z;
        return t;
    };
    // path.follow(target, name [, opts]) -> true, or false and why. target: a world.spawn handle or "camera".
    // opts: speed (units a second, default 200; negative rides backwards), start (distance, default 0), loop (default
    // true: an open path starts over, a closed one goes round), face (default true: nose along the curve; false keeps
    // its turn, rocks), bank (default 1 for objects, 0 for the camera: tips into turns), fov (camera, 0 = the game's),
    // done (called when an open path without loop is ridden to its end), hold (default true: an object rides asleep so
    // its own AI or moves can't steer it off the curve; path.stop wakes it, an open path's end leaves it still).
    path["follow"] = [](const sol::object& target, const std::string& name, sol::optional<sol::table> opts) -> Res {
        sp::Follower f;
        std::string why;
        if (!readTarget(target, f.camera, f.handle, why)) return {false, why};
        std::lock_guard lk(sp::s_mu);
        if (!sp::s_inMission) return {false, "not in a mission"};
        const sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        if (p->pts.size() < 2) return {false, "the path needs 2 points or more"};
        f.path = name;
        f.bank = f.camera ? 0.0 : 1.0;
        bool hold = true;
        if (opts) {
            const sol::table& o = *opts;
            f.speed = o.get_or("speed", f.speed);
            f.dist = o.get_or("start", 0.0);
            f.loop = o.get_or("loop", true);
            f.face = o.get_or("face", true);
            f.bank = o.get_or("bank", f.bank);
            f.fov = o.get_or("fov", 0.0);
            hold = o.get_or("hold", true);
            f.walk = o.get_or("ground", true);
            const sol::optional<sol::protected_function> done = o["done"];
            if (done) f.done = makeCallback(*done);
        }
        if (!std::isfinite(f.speed) || !std::isfinite(f.dist) || !std::isfinite(f.bank) || !std::isfinite(f.fov)) return {false, "not a number"};
        f.speed = std::clamp(f.speed, -20000.0, 20000.0);
        f.bank = std::clamp(f.bank, -4.0, 4.0);
        f.fov = std::clamp(f.fov, 0.0, 150.0);
        f.gen = generation();
        for (const sp::Follower& o : sp::s_followers)
            if (o.camera == f.camera && o.handle == f.handle) f.slept = o.slept, f.driven = o.driven;  // (replaced: still ours)
        std::erase_if(sp::s_followers, [&](const sp::Follower& o) { return o.camera == f.camera && o.handle == f.handle; });
        if (sp::s_followers.size() >= sp::kMaxFollowers) return {false, "too many followers (128)"};
        if (!f.camera) {
            if (hold && !f.slept && !f.driven) sp::sleepRider(f, ::rt::worldspawn::spawnedObject(f.handle));
            else if (!hold && (f.slept || f.driven)) sp::wakeRider(f), f.slept = 0, f.driven = 0;
        }
        sp::s_followers.push_back(std::move(f));
        return {true, ""};
    };
    // path.stop([target]): that one stops where it is (the camera goes back to whoever had it); no target: all
    path["stop"] = [](sol::optional<sol::object> target) -> Res {
        std::lock_guard lk(sp::s_mu);
        if (!target || target->is<sol::lua_nil_t>()) {
            for (const sp::Follower& f : sp::s_followers) sp::wakeRider(f);
            sp::s_followers.clear(), sp::s_driven.clear();
            sp::releaseRig();
            return {true, ""};
        }
        bool camera;
        u32 handle;
        std::string why;
        if (target->is<double>()) camera = false, handle = u32(int64_t(target->as<double>()));
        else if (!readTarget(*target, camera, handle, why)) return {false, why};
        const size_t before = sp::s_followers.size();
        for (const sp::Follower& f : sp::s_followers)
            if (f.camera == camera && f.handle == handle) sp::wakeRider(f);
        std::erase_if(sp::s_followers, [&](const sp::Follower& f) { return f.camera == camera && f.handle == handle; });
        if (camera) sp::releaseRig();
        return {before != sp::s_followers.size(), before != sp::s_followers.size() ? "" : "it isn't following a path"};
    };
    // ---- editing (the level editor's PATHS mode) ----
    // path.set_edit([on]) -> on: the free camera's clicks, drags and G go to path points and segments first
    ::rt::lua::getSet(path, "edit", [](sol::optional<bool> on) {
        std::lock_guard lk(sp::s_mu);
        if (on) {
            sp::s_editing = *on;
            if (!*on) sp::s_dropPath.clear(), sp::s_grab = sp::Grab{}, sp::s_arm = sp::Arm{}, sp::s_selPath.clear(), sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = false;
        }
        return sp::s_editing;
    });
    // path.set_drop(name | false) / path.get_drop() -> the click drop path or nil: each click (not on a point or the curve)
    // adds a point to it where the pointer meets the ground (the path is made when there is none)
    ::rt::lua::getSet(path, "drop", [](sol::optional<sol::object> which, sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        if (which) {
            if (which->is<std::string>()) {
                const std::string name = which->as<std::string>();
                if (!name.empty() && name.size() <= 64 && (find(name) || sp::s_paths.size() < sp::kMaxPaths)) {
                    sp::s_paths[name];
                    sp::s_dropPath = name;
                }
            } else {
                sp::s_dropPath.clear();
            }
        }
        if (sp::s_dropPath.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, sp::s_dropPath);
    });
    // path.set_drop_height([h]) -> how high over the ground a dropped point sits (default 30)
    ::rt::lua::getSet(path, "drop_height", [](sol::optional<double> h) {
        std::lock_guard lk(sp::s_mu);
        if (h && std::isfinite(*h)) sp::s_dropHeight = std::clamp(*h, -1000.0, 20000.0);
        return sp::s_dropHeight;
    });
    // path.get_selected() -> {path, point} or {path, segment} (1-based; segment n runs from point n to n + 1), or nil
    // path.get_picked() -> a count that grows each time a click picks a path with path editing off (the level editor opens
    // PATHS on path.get_selected() when it changes)
    path["get_picked"] = [] {
        std::lock_guard lk(sp::s_mu);
        return sp::s_picked;
    };
    // path.get_hovered() -> {path, point} or {path, segment} (1-based) under the pointer now (a shown path, the free camera
    // on), or nil. The level editor's right-click menu: ADD TRAIN on the path it is on (2026-12-15)
    path["get_hovered"] = [](sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        if (sp::s_hover.path.empty() || !sp::s_paths.count(sp::s_hover.path)) return sol::make_object(ts, sol::lua_nil);
        sol::state_view l(ts);
        sol::table t = l.create_table();
        t["path"] = sp::s_hover.path;
        if (sp::s_hover.point >= 0) t["point"] = sp::s_hover.point + 1;
        else if (sp::s_hover.seg >= 0) t["segment"] = sp::s_hover.seg + 1;
        return t;
    };
    path["get_selected"] = [](sol::this_state ts) -> sol::object {
        std::lock_guard lk(sp::s_mu);
        sp::checkSel();
        if (sp::s_selPath.empty()) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        t["path"] = sp::s_selPath;
        if (sp::s_selPoint >= 0) t["point"] = sp::s_selPoint + 1;
        if (sp::s_selSeg >= 0) t["segment"] = sp::s_selSeg + 1;
        if (sp::s_selWhole) t["whole"] = true;
        return t;
    };
    // path.set_selected(name [, point]) selects a point, or with no point the whole path (drag its curve or G moves it all);
    // nil / no name: nothing
    path["set_selected"] = [](sol::optional<std::string> name, sol::optional<int> point) -> Res {
        std::lock_guard lk(sp::s_mu);
        if (!name) {
            sp::s_selPath.clear(), sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = false;
            return {true, ""};
        }
        const sp::Path* p = find(*name);
        if (!p) return {false, "no such path"};
        if (!point) {
            sp::s_selPath = *name, sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = true;
            return {true, ""};
        }
        const int i = *point;
        if (i < 1 || i > int(p->pts.size())) return {false, "no such point"};
        sp::s_selPath = *name, sp::s_selPoint = i - 1, sp::s_selSeg = -1, sp::s_selWhole = false;
        return {true, ""};
    };
    // path.grab(name) -> true, or false and why: selects the whole path and moves it with the pointer, as G does
    // (left click / Enter keeps, right click / Esc puts it back; X / Y / Z axis); path editing must be on
    path["grab"] = [](const std::string& name) -> Res {
        std::lock_guard lk(sp::s_mu);
        const sp::Path* p = find(name);
        if (!p) return {false, "no such path"};
        if (p->pts.empty()) return {false, "it has no points"};
        if (!sp::s_editing) return {false, "path editing is off (path.set_edit(true))"};
        sp::s_grab = sp::Grab{}, sp::s_arm = sp::Arm{};
        sp::s_selPath = name, sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = true, sp::s_pendingWhole = true;
        return {true, ""};
    };
    // path.rename(old, new) -> true, or false and why: riders, click drop and the selection follow it
    path["rename"] = [](const std::string& from, const std::string& to) -> Res {
        std::lock_guard lk(sp::s_mu);
        if (to.empty() || to.size() > 64) return {false, "a name of 1 - 64 characters"};
        const auto it = sp::s_paths.find(from);
        if (it == sp::s_paths.end()) return {false, "no such path"};
        if (from == to) return {true, ""};
        if (sp::s_paths.count(to)) return {false, "a path has that name already"};
        auto node = sp::s_paths.extract(it);
        node.key() = to;
        sp::s_paths.insert(std::move(node));
        for (sp::Follower& f : sp::s_followers)
            if (f.path == from) f.path = to;
        if (sp::s_dropPath == from) sp::s_dropPath = to;
        if (sp::s_selPath == from) sp::s_selPath = to;
        if (sp::s_grab.path == from) sp::s_grab.path = to;
        if (sp::s_arm.path == from) sp::s_arm.path = to;
        for (auto& kv : sp::s_paths)
            if (kv.second.next == from) kv.second.next = to;  // (NEXT PATH links follow the new name)
        ::rt::worldspawn::renameFollowPath(from, to);  // (attached objects keep following it)
        return {true, ""};
    };
    // path.attach(target, name | nil [, speed]) -> true, or false and why: a world.spawn object (its handle, or its
    // address as camera.get_selected gives it) follows that path (nil: none). In a custom level's edit mode it sits on the
    // path's start until Play; otherwise it rides it at once (once; a loop goes round). speed: its own speed on the
    // path (0 / none: its class's, objects::cruiseSpeed). The editor attaches by dropping an object on a path's start
    // node. Kept through Play / Stop.
    path["attach"] = [](double target, sol::optional<std::string> name, sol::optional<double> speed) -> Res {
        const u32 obj = ::rt::worldspawn::spawnedFrom(target);
        if (!obj) return {false, "not an object world.spawn made (or it is gone)"};
        {
            std::lock_guard lk(sp::s_mu);
            if (name && !find(*name)) return {false, "no such path"};
        }
        ::rt::worldspawn::setFollowPath(obj, name.value_or(""));
        if (speed) ::rt::worldspawn::setFollowSpeed(obj, *speed);
        return {true, ""};
    };
    // path.attach_speed(target [, speed]): its own speed on its path; none / 0: its class's again
    path["attach_speed"] = [](double target, sol::optional<double> speed) -> Res {
        const u32 obj = ::rt::worldspawn::spawnedFrom(target);
        if (!obj) return {false, "not an object world.spawn made (or it is gone)"};
        ::rt::worldspawn::setFollowSpeed(obj, speed.value_or(0.0));
        return {true, ""};
    };
    // path.attached(target) -> {path, speed, own_speed} or nil: the path it follows, its own speed on it (nil: its
    // class's), and its class's speed (nil: it doesn't fly; 200 is used)
    path["attached"] = [](double target, sol::this_state ts) -> sol::object {
        ::rt::worldspawn::FollowPath f;
        const u32 obj = ::rt::worldspawn::spawnedFrom(target);
        if (!obj || !::rt::worldspawn::followOf(obj, f) || f.path.empty()) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        t["path"] = f.path;
        if (f.speed > 0) t["speed"] = f.speed;
        if (const double own = ::rt::objects::cruiseSpeed(f.cls); own > 0) t["own_speed"] = own;
        return t;
    };
    // path.add_mid(name, segment) -> the new point's number, or nil and why: a point on the curve half way along
    // segment n (points n .. n + 1), selected, so the curve can be bent there
    path["add_mid"] = [](const std::string& name, int seg, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::lock_guard lk(sp::s_mu);
        auto no = [&](const char* why) { return std::make_tuple(sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string(why))); };
        sp::Path* p = find(name);
        if (!p) return no("no such path");
        if (seg < 1 || seg > sp::segments(*p)) return no("no such segment");
        if (p->pts.size() >= sp::kMaxPoints) return no("a path has at most 256 points");
        const size_t a = size_t(seg - 1) * sp::kSteps, b = std::min(a + sp::kSteps, p->cum.size() - 1);
        sp::V3 pos, dir;
        if (!sp::sample(*p, (p->cum[a] + p->cum[b]) * 0.5, pos, dir)) return no("the path has no curve");
        p->pts.insert(p->pts.begin() + seg, pos);
        p->acts.insert(p->acts.begin() + std::min<size_t>(size_t(seg), p->acts.size()), sp::NodeAct{});
        sp::build(*p);
        sp::s_selPath = name, sp::s_selPoint = seg, sp::s_selSeg = -1, sp::s_selWhole = false;
        return {sol::make_object(ts, seg + 1), sol::make_object(ts, sol::lua_nil)};
    };
    // path.followers() -> { {target, path, distance, speed, waiting}, ... } (target: the handle or "camera"; waiting: s left on a "wait" point)
    path["followers"] = [](sol::this_state ts) {
        std::lock_guard lk(sp::s_mu);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const sp::Follower& f : sp::s_followers) {
            sol::table t = lua.create_table();
            if (f.camera) t["target"] = "camera";
            else t["target"] = double(f.handle);
            t["path"] = f.path, t["distance"] = f.dist, t["speed"] = f.speed;
            if (f.waitT >= 0) t["waiting"] = f.waitT;  // (seconds left on a "wait" point)
            out[i++] = t;
        }
        return out;
    };
    // path.set_speed(target, speed): change a rider's speed on the fly
    path["set_speed"] = [](const sol::object& target, double speed) -> Res {
        bool camera;
        u32 handle;
        std::string why;
        if (target.is<double>()) camera = false, handle = u32(int64_t(target.as<double>()));
        else if (!readTarget(target, camera, handle, why)) return {false, why};
        if (!std::isfinite(speed)) return {false, "not a number"};
        std::lock_guard lk(sp::s_mu);
        for (sp::Follower& f : sp::s_followers)
            if (f.camera == camera && f.handle == handle) {
                f.speed = std::clamp(speed, -20000.0, 20000.0);
                return {true, ""};
            }
        return {false, "it isn't following a path"};
    };
}

void reset() {
    std::lock_guard lk(sp::s_mu);
    sp::s_paths.clear();
    sp::s_followers.clear(), sp::s_driven.clear();
    sp::releaseRig();
    sp::s_viewGroup.clear();
    sp::s_editing = false, sp::s_dropPath.clear(), sp::s_drops.clear(), sp::s_selPath.clear(), sp::s_selPoint = sp::s_selSeg = -1, sp::s_selWhole = false;
    sp::s_grab = sp::Grab{}, sp::s_arm = sp::Arm{};
}
}  // namespace rt::lua::splinepath
