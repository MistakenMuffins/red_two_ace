// Shuttles, landers and the cargo drop for Lua: see shuttle.h (and API\research\shuttle\SHUTTLE.md).
#include "shuttle.h"
#include "control.h"

#include "ai_brain.h"
#include "custom_level.h"
#include "play_mode.h"
#include "world_spawn.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "hi_detail.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::shuttle {
namespace {

// OBJimperialLander (0xA1) / OBJimperialATSTLander (0xA2), see SHUTTLE.md
constexpr u32 kState = 0x1FC;     // its landing script's state 0..3 (-1: never runs, OBJimperialLander::Update skips it)
constexpr u32 kGear = 0x214;      // f32 gear / legs anim time: 1 flight pose, 0 landed
constexpr u32 kGearClip = 0x218;  // the clip AnimPlayerSetTime? gets (r4)
constexpr u32 kGearAnim = 0x21C;  // its anim player
constexpr u32 kBox = 0x488;       // the AT-ST lander's box handle (-1 none)
constexpr float kGearRate = 0.5f; // a second (the game's)
// AiGenericMovingFiringObjectWithWings: vt +0x6C WingsOpen? / +0x70 WingsClose? (obj, instant r4); +0x1E8 target, +0x1EC now
constexpr gaddr::GameAddr kWingsOpen{0x7FCE0804u}, kWingsClose{0x7FCE08D4u};
constexpr u32 kWingTarget = 0x1E8, kWingNow = 0x1EC;
constexpr gaddr::GameAddr kDropCargo{0x7FD224FCu};  // OBJimperialATSTLander vt +0x9C
constexpr float kParkHeight = 8.f;      // a parked craft's middle over the ground (default ai.park height)

bool winged(u32 obj) {
    const u32 vt = pk32(obj + 0x80);
    return guestPtr(vt) && pk32(vt + 0x6C) == kWingsOpen && pk32(vt + 0x70) == kWingsClose;
}

struct Lander {
    u32 obj = 0, handle = 0, cls = 0;
    float target = 1;       // lander.gear
    bool instant = false;
    bool applied = false;   // seen once (hasGear found out)
    bool hasGear = false;   // its gear clip is loaded
    bool hovering = false;  // nobody flies it: kept where it is (block below)
    bool adopted = false;   // the game's own lander taken on (adopt), not a _custom copy
    u32 block[0x3C / 4] = {};  // +0x84..+0xBF: matrix, position, velocity
    // its carried box's place in the lander's own axes (right, up, nose) and its rows' lengths: while the lander sleeps
    // (a path rider rides asleep, the editor's frozen objects) its Update doesn't carry the box, so we do (
    // 2026-12-06: the box stayed on the path's start node and jumped back on at the zone)
    bool boxKnown = false;
    float boxLocal[3] = {}, boxLen[3] = {1, 1, 1};
};
std::vector<Lander> s_landers;
struct Parked {
    u32 obj = 0, handle = 0;
    float height = kParkHeight;
    float y = NAN;  // a landing's: where it set down (on a platform: the ground under it isn't where it stands)
    bool placed = false, asleep = false;
    u32 block[0x3C / 4] = {};
};
std::vector<Parked> s_parked;
struct Box {
    u32 handle = 0, obj = 0, lander = 0;  // lander: the handle of the lander it came with
    bool fell = false, dusted = false;    // seen falling (dropped, not landed); its touchdown dust made (groundDust)
};
std::vector<Box> s_boxes;  // the boxes of our landers, also after they were dropped
// Ground dust where something heavy sets down (2026-12-18: "smoke particles on dropping for the at-st lander /
// at-at when they hit the ground. The at-at falling down has particles when it falls over, so maybe re-use those"):
// the AT-AT fall's own impact effect, AtatFallImpactFx? 7FD13444 (atat, point a, segment a -> b, water 0, f1): the
// ground decal plus the ground-coloured spray (SprayParticleAdd? 7FC82EF8, kind 12, its count grows with the
// segment's length) along a segment; it reads only the atat's +0x3EC (the fall style: an extra push to the spray),
// so it is given a zero there. Here: a ring of kDustSides segments round the spot at `size`. Made in frame() (Lua
// fx.ground_dust queues; dropped cargo boxes on their own touchdown)
struct Dust { float x, z, size; };
constexpr double kBoxDust = 30;  // the cargo box's dust ring (the box is 24.5 x 26 x 35)
std::vector<Dust> s_dust;
constexpr int kDustSides = 8;
void groundDust(Ctx& c, double x, double z, double size) {
    double gy = 0;
    if (!rt::worldspawn::groundHeight(c, x, z, gy)) return;
    size = std::clamp(size, 5.0, 2000.0);
    const u32 sc = ::rt::control::guestScratch(c);  // a 0x40 (point a), +0x10 (segment), +0x20 (zero: the fake atat's +0x3EC)
    const u32 fakeAtat = sc + 0x20 - 0x3EC;
    for (int k = 0; k < kDustSides; k++) {
        const double a0 = 6.283185307179586 * k / kDustSides, a1 = 6.283185307179586 * (k + 1) / kDustSides;
        const double ax = x + std::cos(a0) * size, az = z + std::sin(a0) * size;
        const double bx = x + std::cos(a1) * size, bz = z + std::sin(a1) * size;
        wrf(sc, float(ax)), wrf(sc + 4, float(gy)), wrf(sc + 8, float(az));
        wrf(sc + 0x10, float(bx - ax)), wrf(sc + 0x14, 0.f), wrf(sc + 0x18, float(bz - az));
        wr32(sc + 0x20, 0);
        ::rt::control::guestCall(c, gfn::AtatFallImpactFx, {fakeAtat, sc, sc + 0x10, 0u}, {gy});
    }
}
struct Req {
    enum Kind { Gear, Drop, Wings, Park, Unpark, Land, TakeOff, FlyBy } kind;
    u32 obj, handle;
    float v = 0;
    bool b = false;
    float spot[14] = {};  // Land: x, z, yaw (degrees), time, hover (approach end over the landing spot), approach speed
                          // (0: its own), within (all of it in this many s, 0: no limit), surface (the height it sets
                          // down on; NaN: found there); TakeOff: height, time,
                          // forward, turn (degrees, + right; b: wings to the flight pose); Drop (b set): the lander's velocity at the
                          // release (x, y, z: the box keeps half); FlyBy: see FlyByArg
};
// ai._flyby's numbers in Req::spot
enum FlyByArg { kFbX, kFbZ, kFbYaw, kFbHeight, kFbSpeed, kFbSlow, kFbLead, kFbFlare, kFbLeave, kFbLeaveTime, kFbReturnTime,
                kFbClimb, kFbExit, kFbDive, kFbCount };
std::vector<Req> s_reqs;
// ai.land / ai.takeoff: the ship-swap pickup's motion (LandUpdate? 7FC430E8, SHUTTLE.md "The ship-swap pickup
// landing"): position lerp + rotation slerp by e = sin(t / time * pi / 2), then (landing) 0.5 s held and parked
constexpr float kLandHold = 0.9f;  // (0.5 s in the game; ours also settles on its gear: below)
struct Move {
    u32 obj = 0, handle = 0;
    bool land = true;
    float t = 0, time = 3, height = kParkHeight;
    float p0[3] = {}, p1[3] = {};
    float q0[4] = {}, q1[4] = {};  // x y z w
    float len[3] = {1, 1, 1};
    bool wings = true;  // landing pose (gear down / wings folded) as it starts down
    // the approach (2026-12-06: a smooth spline from where it is down to a spot just over the landing spot, then
    // the gear and the spin down onto it): a cubic Bezier ridden at its speed, slowing to 35% over its last 1.5 s
    bool approach = false;
    float b[4][3] = {};
    float cum[33] = {};  // the curve's length at u = i / 32
    float s = 0, speed = 120;
    float ta = 0;        // a timed approach (ai.land within: a cutscene's LAND bar): its length in s; 0: at its speed
    float qs[4] = {};    // its turn when the approach began
    float head[2] = {0, 1};  // its last heading on the approach (x, z)
    // ai.flyby_drop (Rebel Strike's on-foot Hoth L_06/01 dropships, API\research\shuttle\RS-FLYBY-DROP.md): it never
    // stops. One U-shaped track: the curve (s 0..A) to the brake start `dive` over the drop height, down onto the drop
    // point bottoming out level (A..A+L) braking to `slow` x cruise, the release there, then on climbing (..A+L+X) while
    // it speeds back up
    bool flyby = false, released = false;
    int stage = 0;  // 0 curve, 1 brake, 2 leave
    float A = 0, L = 0, X = 0;
    float D[3] = {}, dir[2] = {0, 1};
    float own = 0, cruise = 500, slow = 0.3f, flare = 0, leave = 0, leaveTime = 3, returnTime = 5, climb = 0, dive = 0;
    float tr = 0;  // time since the release
    float yaw = 0, roll = 0;
};
std::vector<Move> s_moves;
Move* moving(u32 obj) {
    for (Move& m : s_moves)
        if (m.obj == obj) return &m;
    return nullptr;
}

Lander* lander(u32 obj) {
    for (Lander& l : s_landers)
        if (l.obj == obj) return &l;
    return nullptr;
}
// ai.land / ai.park's default height of its middle over the ground: a _custom lander hovers 32 (kLanderHover), anything
// else (the game's own landers too, as before) kParkHeight. The game's own AT-ST lander (0xA2) while it still carries
// its box (+0x488, the box's handle) hovers 32 as well: its box hangs 30 under its middle, so at 8 the box sank into
// the ground (2026-12-16: DROP AT-ST SLOW, ai.drop_cargo with no height)
float parkHeightOf(u32 obj) {
    const Lander* l = lander(obj);
    if (!l) return kParkHeight;
    if (!l->adopted || (l->cls == 0xA2 && pk32(obj + 0x488) != 0xFFFFFFFFu)) return 32.f;
    return kParkHeight;
}
// A lander of the game's own (0xA1 / 0xA2 placed as it is, not a _custom copy) that a landing, a take-off or the
// cutscene scrub works on: taken on as ours, as madeCustom does (its landing script off: state -1; an unset gear clip
// index 0), so its gear goes down with the descent (2026-12-08 19:55: the lander's LAND "wings never fold up":
// only _custom landers' gear was moved). nullptr: not a lander
constexpr gaddr::GameAddr kLanderVt{0x7FDD81D8u}, kAtstLanderVt{0x7FDD800Cu};
Lander* adopt(u32 obj) {
    if (Lander* l = lander(obj)) return l;
    const u32 vt = pk32(obj + 0x80);
    const u32 cls = vt == kLanderVt ? 0xA1 : vt == kAtstLanderVt ? 0xA2 : 0;
    if (!cls) return nullptr;
    wr32(obj + kState, 0xFFFFFFFFu);
    if (pk32(obj + kGearClip) > 64) wr32(obj + kGearClip, 0);  // (left unset with no path: junk, see madeCustom)
    Lander l;
    l.obj = obj, l.handle = pk32(obj + 0x14), l.cls = cls, l.adopted = true;
    l.hasGear = guestPtr(pk32(obj + kGearAnim + 8)) && pk32(obj + kGearAnim) != 0;
    const float now = pkf(obj + kGear);
    l.target = std::isfinite(now) ? std::clamp(now, 0.f, 1.f) : 1.f;  // (as it is: nothing moves yet)
    s_landers.push_back(l);
    lua::log("shuttle: %08X (class 0x%02X, the game's lander) taken on: its landing script off, our gear%s", l.handle, cls,
             l.hasGear ? "" : " (no gear clip loaded: none to move)");
    return &s_landers.back();
}
Parked* parked(u32 obj) {
    for (Parked& p : s_parked)
        if (p.obj == obj) return &p;
    return nullptr;
}

void keepBlock(u32 obj, u32* block) {
    for (u32 i = 0; i < 0x3C; i += 4) block[i / 4] = pk32(obj + 0x84 + i);
}
// puts its matrix and position back, stopped (velocity +0xB4 and speed +0xC0 0)
void putBlock(u32 obj, const u32* block) {
    for (u32 i = 0; i < 0x30; i += 4) wr32(obj + 0x84 + i, block[i / 4]);
    for (u32 i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * i, 0.f);
    wrf(obj + 0xC0, 0.f);
}

void showGear(Ctx& c, u32 obj, float t) {
    wrf(obj + kGear, t);
    ::rt::control::guestCall(c, gfn::AnimPlayerSetTime, {obj + kGearAnim, pk32(obj + kGearClip)}, {double(t)});
    ::rt::control::guestCall(c, gfn::AnimPlayerApply, {obj + kGearAnim});
    ::rt::control::guestCall(c, gfn::ObjectAddModel, {obj, pk32(obj + 0xC8)});
}

// on the ground at its spot, level (its heading kept), stopped
void place(Ctx& c, Parked& p) {
    const u32 obj = p.obj;
    float F[3] = {pkf(obj + 0x9C), 0.f, pkf(obj + 0xA4)};
    float fl = std::sqrt(F[0] * F[0] + F[2] * F[2]);
    if (fl < 0.01f) F[0] = 0, F[2] = 1, fl = 1;
    F[0] /= fl, F[2] /= fl;
    const float R[3] = {F[2], 0.f, -F[0]};  // up x nose
    const float U[3] = {0.f, 1.f, 0.f};
    float len[3];  // (each row keeps its length: an object the editor scaled stays that size)
    for (u32 r = 0; r < 3; r++) {
        const u32 a = obj + 0x84 + 0xC * r;
        len[r] = std::sqrt(pkf(a) * pkf(a) + pkf(a + 4) * pkf(a + 4) + pkf(a + 8) * pkf(a + 8));
        if (!(len[r] > 0.001f) || !std::isfinite(len[r])) len[r] = 1.f;
    }
    for (u32 i = 0; i < 3; i++)
        wrf(obj + 0x84 + 4 * i, R[i] * len[0]), wrf(obj + 0x90 + 4 * i, U[i] * len[1]), wrf(obj + 0x9C + 4 * i, F[i] * len[2]);
    double y = 0;
    if (std::isfinite(p.y)) wrf(obj + 0xAC, p.y);
    else if (worldspawn::groundHeight(c, pkf(obj + 0xA8), pkf(obj + 0xB0), y)) wrf(obj + 0xAC, float(y) + p.height);
    for (u32 i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * i, 0.f);
    wrf(obj + 0xC0, 0.f);
    ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, {obj, pk32(obj + 0xF4)});
    // (a held / pinned object is put back on its pinned spot every frame: 16:25, PARK LAMBDA did nothing; in a
    //  play test it snapped back up, 16:36. Its pin moves to the parked spot)
    worldspawn::repin(obj);  // (only changes a pinned one)
    keepBlock(obj, p.block);
    p.placed = true;
    lua::log("shuttle: %08X parked at %.0f %.0f %.0f (%.0f over the ground)", pk32(obj + 0x14), double(pkf(obj + 0xA8)),
             double(pkf(obj + 0xAC)), double(pkf(obj + 0xB0)), double(p.height));
}

// rows R (+0x84), U (+0x90), F (+0x9C) are the object's axes in the world: the columns of its rotation
void matToQuat(const float R[3], const float U[3], const float F[3], float q[4]) {
    const float m00 = R[0], m01 = U[0], m02 = F[0], m10 = R[1], m11 = U[1], m12 = F[1], m20 = R[2], m21 = U[2], m22 = F[2];
    const float tr = m00 + m11 + m22;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.f) * 2;
        q[3] = 0.25f * s, q[0] = (m21 - m12) / s, q[1] = (m02 - m20) / s, q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.f + m00 - m11 - m22) * 2;
        q[3] = (m21 - m12) / s, q[0] = 0.25f * s, q[1] = (m01 + m10) / s, q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.f + m11 - m00 - m22) * 2;
        q[3] = (m02 - m20) / s, q[0] = (m01 + m10) / s, q[1] = 0.25f * s, q[2] = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.f + m22 - m00 - m11) * 2;
        q[3] = (m10 - m01) / s, q[0] = (m02 + m20) / s, q[1] = (m12 + m21) / s, q[2] = 0.25f * s;
    }
}
void quatToMat(const float q[4], float R[3], float U[3], float F[3]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    R[0] = 1 - 2 * (y * y + z * z), R[1] = 2 * (x * y + z * w), R[2] = 2 * (x * z - y * w);
    U[0] = 2 * (x * y - z * w), U[1] = 1 - 2 * (x * x + z * z), U[2] = 2 * (y * z + x * w);
    F[0] = 2 * (x * z + y * w), F[1] = 2 * (y * z - x * w), F[2] = 1 - 2 * (x * x + y * y);
}
void slerp(const float a[4], const float b0[4], float e, float out[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) d = -d, b[0] = -b[0], b[1] = -b[1], b[2] = -b[2], b[3] = -b[3];
    float wa = 1 - e, wb = e;
    if (d < 0.9995f) {
        const float th = std::acos(std::min(d, 1.f)), sn = std::sin(th);
        wa = std::sin((1 - e) * th) / sn, wb = std::sin(e * th) / sn;
    }
    float n = 0;
    for (int i = 0; i < 4; i++) out[i] = wa * a[i] + wb * b[i], n += out[i] * out[i];
    n = std::sqrt(n);
    if (n > 0) for (int i = 0; i < 4; i++) out[i] /= n;
}
void readAxes(u32 obj, float R[3], float U[3], float F[3], float len[3]) {
    float* rows[3] = {R, U, F};
    for (u32 r = 0; r < 3; r++) {
        for (u32 i = 0; i < 3; i++) rows[r][i] = pkf(obj + 0x84 + 0xC * r + 4 * i);
        len[r] = std::sqrt(rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2]);
        if (!(len[r] > 0.001f) || !std::isfinite(len[r])) len[r] = 1.f;
        for (u32 i = 0; i < 3; i++) rows[r][i] /= len[r];
    }
}
void bez(const float b[4][3], float u, float out[3]) {
    const float v = 1 - u, w0 = v * v * v, w1 = 3 * v * v * u, w2 = 3 * v * u * u, w3 = u * u * u;
    for (u32 i = 0; i < 3; i++) out[i] = w0 * b[0][i] + w1 * b[1][i] + w2 * b[2][i] + w3 * b[3][i];
}
// the curve's length table (cum[k]: length up to u = k / 32)
void measure(Move& m) {
    float prev[3] = {m.b[0][0], m.b[0][1], m.b[0][2]};
    for (int k = 1; k <= 32; k++) {
        float pt[3];
        bez(m.b, float(k) / 32.f, pt);
        m.cum[k] = m.cum[k - 1] + std::sqrt((pt[0] - prev[0]) * (pt[0] - prev[0]) + (pt[1] - prev[1]) * (pt[1] - prev[1]) +
                                            (pt[2] - prev[2]) * (pt[2] - prev[2]));
        for (u32 i = 0; i < 3; i++) prev[i] = pt[i];
    }
}
// the curve's u at length s along it
float curveU(const Move& m, float s) {
    int k = 1;
    while (k < 32 && m.cum[k] < s) k++;
    const float seg = m.cum[k] - m.cum[k - 1];
    return std::clamp((float(k - 1) + (seg > 0 ? (s - m.cum[k - 1]) / seg : 1.f)) / 32.f, 0.f, 1.f);
}
// the last part of a landing starts: gear down / wings folded (ai.land wings), then the spin down onto the spot
void beginDescent(Move& m) {
    if (!m.wings) return;
    if (Lander* l = lander(m.obj)) l->target = 0, l->instant = false;
    if (winged(m.obj)) s_reqs.push_back({Req::Wings, m.obj, m.handle, 0.f, false});
}
void addTurns(float R[3], float U[3], float F[3], float extraPitch, float extraRoll);  // (below)
// one frame of the approach; true: it reached the spot over the landing spot (the descent starts from there)
bool stepApproach(Move& m, double dt) {
    const float total = m.cum[32];
    if (m.ta > 0) {  // (timed: slowing to a stop over the spot at ta)
        m.t += float(dt);
        const float x = std::min(m.t / m.ta, 1.f);
        m.s = total * x * (2 - x);
    } else {
        const float rem = total - m.s;
        const float slow = std::clamp(rem / (2.f * m.speed), 0.15f, 1.f);  // (eases into the hover: 2026-12-06, smoother)
        m.s = std::min(total, m.s + m.speed * slow * float(dt));
    }
    const float u = curveU(m, m.s);
    float P[3], A[3], B[3];
    bez(m.b, u, P);
    bez(m.b, std::max(0.f, u - 0.01f), A), bez(m.b, std::min(1.f, u + 0.01f), B);
    float F[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]};
    float fl = std::sqrt(F[0] * F[0] + F[1] * F[1] + F[2] * F[2]);
    float q[4];
    if (fl > 0.001f) {
        // it flies along the curve's heading, its nose at most 20 degrees up or down (2026-12-06: the Lambda dove
        // nose first onto its spot, then flipped round); a steep bit keeps the last heading
        const float hl = std::sqrt(F[0] * F[0] + F[2] * F[2]);
        if (hl > 0.2f * fl) m.head[0] = F[0] / hl, m.head[1] = F[2] / hl;
        const float pitch = std::clamp(std::atan2(F[1], hl), -0.35f, 0.35f);
        F[0] = std::cos(pitch) * m.head[0], F[1] = std::sin(pitch), F[2] = std::cos(pitch) * m.head[1];
        float R[3] = {F[2], 0.f, -F[0]};  // (world up x nose)
        float rl = std::sqrt(R[0] * R[0] + R[2] * R[2]);
        if (rl < 0.001f) R[0] = 1, R[2] = 0, rl = 1;
        R[0] /= rl, R[2] /= rl;
        float U[3] = {F[1] * R[2] - F[2] * R[1], F[2] * R[0] - F[0] * R[2], F[0] * R[1] - F[1] * R[0]};  // nose x right
        // (banks into its turn, 2026-12-09: "spin around / bank towards" the pad: roll follows the heading's turn
        //  rate, eased, at most ~30 degrees; right turn = right wing down = + roll)
        const float yawNow = std::atan2(m.head[0], m.head[1]);
        float dy = yawNow - m.yaw;
        while (dy > 3.14159265f) dy -= 6.2831853f;
        while (dy < -3.14159265f) dy += 6.2831853f;
        m.yaw = yawNow;
        const float want = dt > 1e-6 ? std::clamp(dy / float(dt) * 0.8f, -0.55f, 0.55f) : m.roll;
        m.roll += (want - m.roll) * std::min(1.f, float(dt) * 3.f);
        addTurns(R, U, F, 0.f, m.roll);
        float qt[4];
        matToQuat(R, U, F, qt);
        slerp(m.qs, qt, std::min(1.f, u / 0.2f), q);  // (eases out of its own turn and bank over the first 20%)
    } else {
        for (int i = 0; i < 4; i++) q[i] = m.q0[i];
    }
    for (int i = 0; i < 4; i++) m.q0[i] = q[i];
    for (u32 i = 0; i < 3; i++) m.p0[i] = P[i];
    return m.ta > 0 ? m.t >= m.ta : m.s >= total;
}
// the Move of a landing / take-off from where obj is now; nothing else changes (the cutscene scrub makes one too).
// say: its log lines
void buildMove(Ctx& c, const Req& r, Move& m, bool say) {
    const u32 obj = r.obj;
    m.obj = obj, m.handle = r.handle, m.land = r.kind == Req::Land;
    float R[3], U[3], F[3];
    readAxes(obj, R, U, F, m.len);
    matToQuat(R, U, F, m.q0);
    for (u32 i = 0; i < 3; i++) m.p0[i] = pkf(obj + 0xA8 + 4 * i), m.p1[i] = m.p0[i];
    if (m.land) {
        const float within = r.spot[6];
        m.height = r.v, m.time = within > 0 ? within : r.spot[3];
        m.p1[0] = r.spot[0], m.p1[2] = r.spot[1];
        // (onto what stands there: a landing platform, a roof, not the ground under it; 2026-12-08 19:30: "its
        //  ignoring the platform and maybe looking at the ground instead")
        double y = 0, ground = NAN;
        bool onObject = false;
        const bool set = std::isfinite(r.spot[7]);  // (a height given: a cutscene LAND's SET HEIGHT, ai.land surface)
        if (set) m.p1[1] = r.spot[7] + m.height;
        else m.p1[1] = worldspawn::surfaceHeight(c, m.p1[0], m.p1[2], y, obj, &onObject) ? float(y) + m.height : m.p0[1];
        if (say) worldspawn::groundHeight(c, m.p1[0], m.p1[2], ground);
        float yawDeg = r.spot[2];  // (none: it keeps its heading)
        if (!std::isfinite(yawDeg)) yawDeg = (std::fabs(F[0]) + std::fabs(F[2]) > 0.001f ? std::atan2(F[0], F[2]) : 0.f) * 180.f / 3.14159265f;
        const float yaw = yawDeg * 3.14159265f / 180.f;
        const float F1[3] = {std::sin(yaw), 0.f, std::cos(yaw)}, U1[3] = {0.f, 1.f, 0.f};
        const float R1[3] = {F1[2], 0.f, -F1[0]};  // (up x nose, as place())
        matToQuat(R1, U1, F1, m.q1);
        m.wings = r.b;
        const float hover = std::clamp(r.spot[4], 0.f, 2000.f);
        const float H[3] = {m.p1[0], m.p1[1] + hover, m.p1[2]};
        const float D[3] = {H[0] - m.p0[0], H[1] - m.p0[1], H[2] - m.p0[2]};
        const float d = std::sqrt(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
        const float hd = std::sqrt(D[0] * D[0] + D[2] * D[2]);
        if (hd < 150.f) {
            // (right over its spot already: straight down, turning onto the spot's heading on the way, no curve; the
            //  descent takes longer the higher it is: 100 a second at most)
            if (!(within > 0)) m.time = std::max(m.time, std::fabs(m.p0[1] - m.p1[1]) / 100.f);
        } else if (d > 40.f) {
            float dh[3] = {D[0], 0.f, D[2]};
            float hl = std::sqrt(dh[0] * dh[0] + dh[2] * dh[2]);
            if (hl < 1.f) dh[0] = F1[0], dh[2] = F1[2], hl = 1.f;
            else dh[0] /= hl, dh[2] /= hl;
            for (u32 i = 0; i < 3; i++) {
                m.b[0][i] = m.p0[i];
                m.b[1][i] = m.p0[i] + F[i] * d / 3.f;   // (leaves along its nose)
                m.b[2][i] = H[i] - dh[i] * d / 3.f;     // (comes in level, straight at the spot)
                m.b[3][i] = H[i];
            }
            measure(m);
            const float own = pkf(obj + 0xC0);
            m.speed = r.spot[5] > 0 ? r.spot[5] : std::clamp(std::isfinite(own) ? own : 0.f, 60.f, 400.f);
            if (within > 0) {
                // (a cutscene's LAND: all of it inside its bar, the descent (gear / wings folding) its last 35%, 1.5 to
                //  4 s; 2026-12-08 19:30: in PLAY THIS "it still didn't turn up its wings": the approach ran on
                //  past the bar and the scene)
                m.time = std::clamp(within * 0.35f, 1.5f, 4.f);
                m.ta = std::max(within - m.time, 0.5f);
            }
            m.approach = true;
            for (int i = 0; i < 4; i++) m.qs[i] = m.q0[i];
            if (const float fh = std::sqrt(F[0] * F[0] + F[2] * F[2]); fh > 0.01f) m.head[0] = F[0] / fh, m.head[1] = F[2] / fh;
            m.yaw = std::atan2(m.head[0], m.head[1]), m.roll = 0;  // (the approach's bank: stepApproach)
            if (say && m.ta > 0)
                lua::log("shuttle: %08X approach %.0f long in %.1f s, to %.0f over the spot", r.handle, double(m.cum[32]), double(m.ta),
                         double(hover));
            else if (say)
                lua::log("shuttle: %08X approach %.0f long at %.0f a second, to %.0f over the spot", r.handle, double(m.cum[32]),
                         double(m.speed), double(hover));
        }
        if (say)
            lua::log("shuttle: %08X lands at %.0f %.0f %.0f (yaw %.0f; %s, the ground %.0f) in %.1f s, from %.0f %.0f %.0f",
                     r.handle, double(m.p1[0]), double(m.p1[1]), double(m.p1[2]), double(yawDeg),
                     set ? "onto the height given" : onObject ? "on an object over the ground" : "nothing over the ground there", ground, double(m.time),
                     double(m.p0[0]), double(m.p0[1]), double(m.p0[2]));
    } else {
        m.time = r.spot[1];
        m.p1[1] = m.p0[1] + r.spot[0];
        if (const float fh = std::sqrt(F[0] * F[0] + F[2] * F[2]); fh > 0.01f)  // (and on along its heading: it leaves moving)
            m.p1[0] += F[0] / fh * r.spot[2], m.p1[2] += F[2] / fh * r.spot[2];
        for (int i = 0; i < 4; i++) m.q1[i] = m.q0[i];
        if (const float turn = r.spot[3]; std::isfinite(turn) && turn != 0.f) {
            // (2026-12-09: "have it rotate a bit when landing or taking off": ends level, `turn` degrees round)
            const float yaw = (std::fabs(F[0]) + std::fabs(F[2]) > 0.001f ? std::atan2(F[0], F[2]) : 0.f) + turn * 3.14159265f / 180.f;
            const float F1[3] = {std::sin(yaw), 0.f, std::cos(yaw)}, U1[3] = {0.f, 1.f, 0.f};
            const float R1[3] = {F1[2], 0.f, -F1[0]};
            matToQuat(R1, U1, F1, m.q1);
        }
        m.wings = r.b;
        if (say) lua::log("shuttle: %08X takes off, up %.0f in %.1f s, turning %.0f", r.handle, double(r.spot[0]), double(m.time),
                          double(std::isfinite(r.spot[3]) ? r.spot[3] : 0.f));
    }
}
// a landing / take-off from where it is now
void startMove(Ctx& c, const Req& r) {
    const u32 obj = r.obj;
    aibrain::release(r.handle);
    if (Parked* p = parked(obj)) {  // (taking off: awake, no longer parked)
        if (p->asleep) worldspawn::setAsleep(obj, false);
        std::erase_if(s_parked, [&](const Parked& q) { return q.obj == obj; });
    }
    std::erase_if(s_moves, [&](const Move& m) { return m.obj == obj; });
    adopt(obj);
    Move m;
    buildMove(c, r, m, true);
    if (Lander* l = lander(obj)) l->hovering = false;
    s_moves.push_back(m);
    if (m.land && !m.approach) beginDescent(s_moves.back());
    if (!m.land && m.wings) {  // (flight pose as it lifts: gear up / wings open)
        if (Lander* l = lander(obj)) l->target = 1, l->instant = false;
        if (winged(obj)) s_reqs.push_back({Req::Wings, obj, m.handle, 0.f, true});
    }
}
// R / U / F (unit rows) turned a little round its own left axis (pitch: + nose up) and nose (roll: + its left side up)
void addTurns(float R[3], float U[3], float F[3], float extraPitch, float extraRoll) {
    if (extraPitch == 0 && extraRoll == 0) return;
    auto turn = [](float v[3], const float ax[3], float a) {  // Rodrigues, ax unit
        const float c = std::cos(a), sn = std::sin(a), d = ax[0] * v[0] + ax[1] * v[1] + ax[2] * v[2];
        const float x[3] = {ax[1] * v[2] - ax[2] * v[1], ax[2] * v[0] - ax[0] * v[2], ax[0] * v[1] - ax[1] * v[0]};
        for (int i = 0; i < 3; i++) v[i] = v[i] * c + x[i] * sn + ax[i] * d * (1 - c);
    };
    const float r0[3] = {R[0], R[1], R[2]};
    turn(U, r0, -extraPitch), turn(F, r0, -extraPitch);
    const float f0[3] = {F[0], F[1], F[2]};
    turn(R, f0, extraRoll), turn(U, f0, extraRoll);
}
// puts it at P turned R / U / F (unit rows) plus addTurns', stopped (velocity / speed 0: nothing else moves it on)
void writePose(Ctx& c, const Move& m, const float P[3], float R[3], float U[3], float F[3], float extraPitch, float extraRoll) {
    addTurns(R, U, F, extraPitch, extraRoll);
    for (u32 i = 0; i < 3; i++) {
        wrf(m.obj + 0x84 + 4 * i, R[i] * m.len[0]), wrf(m.obj + 0x90 + 4 * i, U[i] * m.len[1]), wrf(m.obj + 0x9C + 4 * i, F[i] * m.len[2]);
        wrf(m.obj + 0xA8 + 4 * i, P[i]);
        wrf(m.obj + 0xB4 + 4 * i, 0.f);
    }
    wrf(m.obj + 0xC0, 0.f);
    ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, {m.obj, pk32(m.obj + 0xF4)});
    worldspawn::repin(m.obj);  // (a held one: its pin goes along)
}
// one step of it: its pose (unit rows, and the small turns writePose adds); descent: the landing's last part began
// in this step. Nothing but m changes (the cutscene scrub runs it too). true: finished
bool advance(Move& m, double dt, float P[3], float R[3], float U[3], float F[3], float& extraPitch, float& extraRoll, bool& descent) {
    float e = 0;
    descent = false;
    if (m.approach && stepApproach(m, dt))  // (p0 / q0 now: the spot over the landing spot and its turn there)
        m.approach = false, m.t = 0, descent = true;
    // the feel (2026-12-06: "add dampening/smoothness when landing/taking off so it's not so static"): position
    // eased in and out (smootherstep: no jolt at either end, where the game's sin ease starts at full speed), a slow
    // sway (roll / bob) that fades as it nears the ground, the nose flaring up a little while it comes down, a dip
    // on its gear at touchdown that settles (damped), and on take-off the nose dipping as it starts forward
    float k = 0, bob = 0;
    extraPitch = extraRoll = 0;
    if (!m.approach) {
        m.t += float(dt);
        k = std::min(m.t / std::max(m.time, 0.05f), 1.f);
        if (m.land) {
            e = k * k * k * (k * (k * 6 - 15) + 10);  // (turn and place together)
            const float fade = 1 - k;
            extraRoll = 0.035f * std::sin(m.t * 2.1f) * fade;
            extraPitch = 0.06f * std::sin(k * 3.14159265f);  // (flare: up to 3.5 degrees)
            bob = 1.5f * std::sin(m.t * 2.9f) * fade;
            if (m.t > m.time) {  // (touchdown: down on its gear, springing back)
                const float h = m.t - m.time;
                bob = -3.f * std::exp(-h * 6.f) * std::sin(h * 14.f);
                extraPitch = 0.02f * std::exp(-h * 6.f) * std::sin(h * 11.f);
            }
        } else {
            e = k * k * (3 - 2 * k);  // (lifts gently, levels out at the top)
            extraRoll = 0.025f * std::sin(m.t * 2.4f) * std::sin(k * 3.14159265f);
            extraPitch = -0.05f * k * k;  // (nose down as it starts forward)
        }
    }
    float q[4];
    slerp(m.q0, m.q1, e, q);
    quatToMat(q, R, U, F);
    for (u32 i = 0; i < 3; i++) P[i] = m.p0[i] + (m.p1[i] - m.p0[i]) * e + (i == 1 ? bob : 0.f);
    return !m.approach && m.t >= m.time + (m.land ? kLandHold : 0.f);
}
// one frame of it; true: finished (landing: then parked)
bool stepMove(Ctx& c, Move& m, double dt) {
    float P[3], R[3], U[3], F[3], pitch = 0, roll = 0;
    bool descent = false;
    const bool done = advance(m, dt, P, R, U, F, pitch, roll, descent);
    if (descent) {
        beginDescent(m);
        lua::log("shuttle: %08X over its landing spot: down", m.handle);
    }
    writePose(c, m, P, R, U, F, pitch, roll);
    return done;
}

// ---- ai.flyby_drop: Rebel Strike's fly-by drop (RS-FLYBY-DROP.md: AIMOVEaTSTLander::Update 7F2A63B8) ----
float smooth01(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3 - 2 * x); }
// the track's point at length s (see Move)
void flybyAt(const Move& m, float s, float out[3]) {
    if (s < m.A && m.A > 0) { bez(m.b, curveU(m, s), out); return; }
    const float d = s - m.A - m.L;  // (from the drop point; < 0 before it)
    out[0] = m.D[0] + m.dir[0] * d, out[2] = m.D[2] + m.dir[1] * d;
    const float u = d / std::max(m.L, 1.f);  // (-1 at the brake start: `dive` up, coming down, level at the drop)
    out[1] = m.D[1] + (d > 0 ? m.climb * smooth01(d / std::max(m.X, 1.f)) : m.dive * u * u);
}
void startFlyby(Ctx& c, const Req& r) {
    const u32 obj = r.obj;
    aibrain::release(r.handle);
    if (Parked* p = parked(obj)) {
        if (p->asleep) worldspawn::setAsleep(obj, false);
        std::erase_if(s_parked, [&](const Parked& q) { return q.obj == obj; });
    }
    std::erase_if(s_moves, [&](const Move& m) { return m.obj == obj; });
    Move m;
    m.obj = obj, m.handle = r.handle, m.land = false, m.flyby = true;
    const float* a = r.spot;
    float R[3], U[3], F[3], P[3];
    readAxes(obj, R, U, F, m.len);
    matToQuat(R, U, F, m.q0);
    for (int i = 0; i < 4; i++) m.qs[i] = m.q0[i];
    for (u32 i = 0; i < 3; i++) P[i] = pkf(obj + 0xA8 + 4 * i);
    // speeds: cruise = `speed`, else its own (a hovering one has none: RS co-op Hoth's 250)
    const float own = pkf(obj + 0xC0);
    m.own = std::isfinite(own) ? std::clamp(own, 0.f, 2000.f) : 0.f;
    m.cruise = a[kFbSpeed] > 0 ? a[kFbSpeed] : (m.own > 60.f ? m.own : 500.f);  // (RS L_06/01: ~500)
    m.slow = std::clamp(a[kFbSlow], 0.05f, 1.f);
    m.flare = a[kFbFlare] * 3.14159265f / 180.f, m.leave = a[kFbLeave] * 3.14159265f / 180.f;
    m.leaveTime = std::max(a[kFbLeaveTime], 0.1f), m.returnTime = std::max(a[kFbReturnTime], 0.1f);
    m.climb = a[kFbClimb], m.X = std::max(a[kFbExit], 100.f), m.dive = std::max(a[kFbDive], 0.f);
    // the drop point: `height` over the ground at the spot
    m.D[0] = a[kFbX], m.D[2] = a[kFbZ];
    double gy = 0;
    m.D[1] = (worldspawn::groundHeight(c, m.D[0], m.D[2], gy) ? float(gy) : P[1] - a[kFbHeight]) + a[kFbHeight];
    const float hx = m.D[0] - P[0], hz = m.D[2] - P[2], hd = std::sqrt(hx * hx + hz * hz);
    const float fh = std::sqrt(F[0] * F[0] + F[2] * F[2]);
    if (std::isfinite(a[kFbYaw])) {  // (the spot's facing: it crosses the spot that way)
        const float y = a[kFbYaw] * 3.14159265f / 180.f;
        m.dir[0] = std::sin(y), m.dir[1] = std::cos(y);
    } else if (hd > 1.f) {
        m.dir[0] = hx / hd, m.dir[1] = hz / hd;
    } else if (fh > 0.01f) {
        m.dir[0] = F[0] / fh, m.dir[1] = F[2] / fh;
    }
    // braking: `lead` s at cruise before the drop (RS: from lead * speed), shorter when it is already close
    m.L = std::clamp(std::min(a[kFbLead] * m.cruise, 0.7f * hd), 60.f, 5000.f);
    const float E[3] = {m.D[0] - m.dir[0] * m.L, m.D[1] + m.dive, m.D[2] - m.dir[1] * m.L};
    const float d = std::sqrt((E[0] - P[0]) * (E[0] - P[0]) + (E[1] - P[1]) * (E[1] - P[1]) + (E[2] - P[2]) * (E[2] - P[2]));
    if (d > 40.f) {  // (a curve from its nose onto the line through the spot)
        for (u32 i = 0; i < 3; i++) {
            m.b[0][i] = P[i];
            m.b[1][i] = P[i] + F[i] * d / 3.f;
            m.b[3][i] = E[i];
        }
        // (arrives along the dive's slope there: 2 dive / L down per unit)
        m.b[2][0] = E[0] - m.dir[0] * d / 3.f, m.b[2][1] = E[1] + 2.f * m.dive / m.L * d / 3.f, m.b[2][2] = E[2] - m.dir[1] * d / 3.f;
        measure(m);
        m.A = m.cum[32];
    } else {  // (already on it)
        m.L += d;
    }
    if (fh > 0.01f) m.head[0] = F[0] / fh, m.head[1] = F[2] / fh;
    m.yaw = std::atan2(m.head[0], m.head[1]);
    if (Lander* l = lander(obj)) l->hovering = false;
    lua::log("shuttle: %08X fly-by drop at %.0f %.0f %.0f heading %.0f: curve %.0f, brake %.0f (%.0f -> %.0f a second), "
             "then %.0f on climbing %.0f", r.handle, double(m.D[0]), double(m.D[1]), double(m.D[2]),
             double(std::atan2(m.dir[0], m.dir[1]) * 180.f / 3.14159265f), double(m.A), double(m.L), double(m.cruise),
             double(m.cruise * m.slow), double(m.X), double(m.climb));
    s_moves.push_back(m);
}
// one frame of the fly-by; true: at the end of its track (it's free then: hovering, a script flies it on)
bool stepFlyby(Ctx& c, Move& m, double dt) {
    const float fdt = float(dt);
    m.t += fdt;
    float v;
    if (m.released) {  // (speeding back up by time, as RS: 30% -> cruise over leave + return)
        m.tr += fdt;
        v = m.cruise * (m.slow + (1 - m.slow) * smooth01(m.tr / (m.leaveTime + m.returnTime)));
    } else if (m.s < m.A) {
        v = m.own + (m.cruise - m.own) * smooth01(m.t / 1.5f);
    } else {  // (braking linear in distance, as RS: `slow` x cruise right at the drop point)
        v = m.cruise * (1 - (1 - m.slow) * std::clamp((m.s - m.A) / m.L, 0.f, 1.f));
        if (m.stage == 0) {
            m.stage = 1;
            if (Lander* l = lander(m.obj)) l->target = 0, l->instant = false;  // (legs down as it brakes)
            lua::log("shuttle: %08X fly-by: braking", m.handle);
        }
    }
    const float total = m.A + m.L + m.X;
    m.s = std::min(total, m.s + v * fdt);
    float P[3], P0[3], P1[3];
    flybyAt(m, m.s, P);
    flybyAt(m, std::max(0.f, m.s - 2.f), P0), flybyAt(m, m.s + 2.f, P1);
    float T[3] = {P1[0] - P0[0], P1[1] - P0[1], P1[2] - P0[2]};
    const float tl = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
    if (!m.released && m.s >= m.A + m.L) {
        // the release, still moving: the game's DropCargo; LanderBoxRelease gives the box half the lander's velocity
        m.released = true, m.stage = 2;
        Req d{Req::Drop, m.obj, m.handle, 0.f, true};
        for (u32 i = 0; i < 3; i++) d.spot[i] = tl > 0.001f ? T[i] / tl * v : 0.f;
        s_reqs.push_back(d);
        lua::log("shuttle: %08X fly-by: release at %.0f %.0f %.0f, %.0f a second", m.handle, double(P[0]), double(P[1]),
                 double(P[2]), double(v));
    }
    if (m.released && m.tr > 0.5f)
        if (Lander* l = lander(m.obj)) l->target = 1, l->instant = false;  // (legs up as it goes)
    // its turn: along the track (nose at most 32 degrees up / down: RS dives and climbs at 25-30), banked into its turns
    if (tl > 0.001f) {
        const float hl = std::sqrt(T[0] * T[0] + T[2] * T[2]);
        if (hl > 0.2f * tl) m.head[0] = T[0] / hl, m.head[1] = T[2] / hl;
    }
    const float pitch = tl > 0.001f ? std::clamp(std::atan2(T[1], std::sqrt(T[0] * T[0] + T[2] * T[2])), -0.56f, 0.56f) : 0.f;
    const float yaw = std::atan2(m.head[0], m.head[1]);
    float dy = yaw - m.yaw;
    while (dy > 3.14159265f) dy -= 6.2831853f;
    while (dy < -3.14159265f) dy += 6.2831853f;
    m.yaw = yaw;
    const float rate = fdt > 0 ? dy / fdt : 0.f;
    m.roll += (std::clamp(-rate * 0.6f, -0.6f, 0.6f) - m.roll) * std::min(1.f, fdt * 3.f);  // (into a left turn: left side down)
    float F[3] = {std::cos(pitch) * m.head[0], std::sin(pitch), std::cos(pitch) * m.head[1]};
    float R[3] = {F[2], 0.f, -F[0]};
    const float rl = std::sqrt(R[0] * R[0] + R[2] * R[2]);
    R[0] /= rl, R[2] /= rl;
    float U[3] = {F[1] * R[2] - F[2] * R[1], F[2] * R[0] - F[0] * R[2], F[0] * R[1] - F[1] * R[0]};
    if (m.s < m.A && m.A > 0) {  // (eases out of its own turn over the curve's first 20%)
        float qt[4], q[4];
        matToQuat(R, U, F, qt);
        slerp(m.qs, qt, smooth01(curveU(m, m.s) / 0.2f), q);
        quatToMat(q, R, U, F);
    }
    // the flare: nose up by `flare` while it brakes, level again at the drop; then nose down by `leave` over
    // leave_time as it speeds off, back over return_time (RS: flare -20 over 3 s / leave +20 over 3 s, 5 s back)
    float extraPitch = 0;
    if (m.stage == 1) {
        const float u = (m.s - m.A) / m.L;
        extraPitch = m.flare * smooth01(u / 0.45f) * (1 - smooth01((u - 0.6f) / 0.4f));
    } else if (m.stage == 2) {
        extraPitch = -m.leave * (m.tr < m.leaveTime ? smooth01(m.tr / m.leaveTime) : 1 - smooth01((m.tr - m.leaveTime) / m.returnTime));
    }
    writePose(c, m, P, R, U, F, extraPitch, m.roll);
    return m.s >= total;
}

void doReq(Ctx& c, const Req& r) {
    const u32 obj = r.obj;
    switch (r.kind) {
    case Req::Gear:  // (a game lander placed as it is too: taken on first, 2026-12-09 "the other shuttle doesn't flip")
        if (Lander* l = adopt(obj)) l->target = r.v, l->instant = r.b;
        break;
    case Req::Drop:
        if (pk32(pk32(obj + 0x80) + 0x9C) == kDropCargo && pk32(obj + kBox) != 0xFFFFFFFFu) {
            lua::log("shuttle: %08X drops its box %08X", r.handle, pk32(obj + kBox));
            // (a fly-by: moving. Our moves keep its velocity 0, so it is set for the call: the box takes half)
            if (r.b) for (u32 i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * i, r.spot[i]);
            ::rt::control::guestCall(c, gfn::OBJimperialATSTLander_DropCargo, {obj});
            if (r.b) for (u32 i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * i, 0.f);
        }
        break;
    case Req::Wings:
        if (winged(obj)) ::rt::control::guestCall(c, r.b ? gfn::AiGenericMovingFiringObjectWithWings_WingsOpen : gfn::AiGenericMovingFiringObjectWithWings_WingsClose, {obj, r.v > 0 ? 1u : 0u});
        break;
    case Req::Park: {
        aibrain::release(r.handle);
        Parked* p = parked(obj);
        if (!p) s_parked.push_back({obj, r.handle}), p = &s_parked.back();
        p->height = r.v;
        p->placed = false;
        if (p->asleep) worldspawn::setAsleep(obj, false), p->asleep = false;
        place(c, *p);
        if (Lander* l = lander(obj)) l->hovering = false;
        break;
    }
    case Req::Land:
    case Req::TakeOff:
        startMove(c, r);
        break;
    case Req::FlyBy:
        startFlyby(c, r);
        break;
    case Req::Unpark:
        if (Parked* p = parked(obj)) {
            if (p->asleep) worldspawn::setAsleep(obj, false);
            std::erase_if(s_parked, [&](const Parked& q) { return q.obj == obj; });
            lua::log("shuttle: %08X unparked", r.handle);
        }
        break;
    }
}

}  // namespace

// the carried box goes with its lander, always at the game's carry offset kLanderBoxCarryOffset 0x7FDD7E3C (0, -30, 0:
// 30 under its middle, in the lander's own axes). (2026-12-16: a placed lander showed its box above it in level
// edit and left it behind at Play: the offset was learnt from where the box was on the first frame we saw, but a
// placed lander is held there (its Update never put the box under it) and the game's own lander is taken on only once
// a script asks, after a path had moved it.) Put there every frame, awake or not: the game's Update puts it on the same
// spot, so nothing changes while that runs
constexpr gaddr::GameAddr kBoxCarryOffset{0x7FDD7E3Cu};
void carryBox(Ctx& c, Lander& l) {
    const u32 bh = pk32(l.obj + kBox);
    if (bh == 0xFFFFFFFFu) return;
    const u32 box = ::rt::control::guestCall(c, gfn::HandleToObject, {bh});
    if (!guestPtr(box) || pk32(box + 0x10C) == 0xFFFFFFFFu) return;  // (not carried: dropped)
    float R[3][3], len[3];
    for (u32 r = 0; r < 3; r++) {
        for (u32 i = 0; i < 3; i++) R[r][i] = pkf(l.obj + 0x84 + 0xC * r + 4 * i);
        len[r] = std::sqrt(R[r][0] * R[r][0] + R[r][1] * R[r][1] + R[r][2] * R[r][2]);
        if (!(len[r] > 0.001f)) return;
        for (u32 i = 0; i < 3; i++) R[r][i] /= len[r];
    }
    if (!l.boxKnown) {
        for (u32 r = 0; r < 3; r++) {
            l.boxLocal[r] = pkf(kBoxCarryOffset + 4 * r);
            if (!std::isfinite(l.boxLocal[r])) l.boxLocal[r] = r == 1 ? -30.f : 0.f;
            const u32 a = box + 0x84 + 0xC * r;
            l.boxLen[r] = std::sqrt(pkf(a) * pkf(a) + pkf(a + 4) * pkf(a + 4) + pkf(a + 8) * pkf(a + 8));
            if (!(l.boxLen[r] > 0.001f)) l.boxLen[r] = 1.f;
        }
        l.boxKnown = true;
    }
    for (u32 i = 0; i < 3; i++) {
        float p = pkf(l.obj + 0xA8 + 4 * i);
        for (u32 r = 0; r < 3; r++) p += R[r][i] * l.boxLocal[r];
        wrf(box + 0xA8 + 4 * i, p);
        for (u32 r = 0; r < 3; r++) wrf(box + 0x84 + 0xC * r + 4 * i, R[r][i] * l.boxLen[r]);
    }
    ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, {box, pk32(box + 0xF4)});
}

// ---- the cutscene scrub's LAND / TAKE OFF (cutscene.cpp; 2026-12-08 19:30: scrubbing a LAND "doesn't move") ----
float wingsOf(u32 obj) {
    if (!guestPtr(obj)) return NAN;
    if (winged(obj)) return pkf(obj + kWingNow);
    if (const Lander* l = adopt(obj); l && l->hasGear) return pkf(obj + kGear);
    return NAN;
}
void setWings(Ctx& c, u32 obj, float v) {
    if (!guestPtr(obj) || !std::isfinite(v)) return;
    v = std::clamp(v, 0.f, 1.f);
    if (winged(obj)) {
        // (as WingsOpen?'s instant branch: target and now there, each wing slot's clip (anim player +0x1DC, slot bytes
        //  +0x1E4, count +0x1E7) at it, the model posed)
        wrf(obj + kWingTarget, v), wrf(obj + kWingNow, v);
        const u32 player = pk32(obj + 0x1DC), slots = pk32(obj + 0x1E4);
        if (!guestPtr(player)) return;
        for (u32 i = 0, n = std::min(slots & 0xFFu, 3u); i < n; i++)
            ::rt::control::guestCall(c, gfn::AnimPlayerSetTime, {player, (slots >> (24 - 8 * i)) & 0xFFu}, {double(v)});
        ::rt::control::guestCall(c, gfn::AnimPlayerApply, {player});
        ::rt::control::guestCall(c, gfn::ObjectAddModel, {obj, pk32(obj + 0xC8)});
        // (a hi-detail hangar model stands folded: open, the ship's own model is drawn; told each frame, as puppetWings)
        ::rt::hidetail::noteWings(pk32(obj + 0xC8), v);
        if (pk32(obj + 0x80) == GA(0x7FDD2EC0u)) ::rt::hidetail::noteWings(pk32(obj + 0x558), v);  // (the B-wing's alt model)
    } else if (Lander* l = adopt(obj); l && l->hasGear) {
        l->target = v, l->instant = false;
        showGear(c, obj, v);
    }
}
float wingsEase(float from, float to, double seconds) {
    // (hle_game.cpp puppetWings' step, the winged craft Update's: its rates are the game's SDA2 floats, r2 0x8009EA20)
    const auto sda2 = [](u32 off) { return pkf(GA(0x8009EA20u) - off); };
    const float rate = sda2(0x540Cu), least = sda2(0x538Cu), one = sda2(0x5414u), lo = sda2(0x5380u), hi = sda2(0x537Cu);
    if (!std::isfinite(from) || !std::isfinite(to)) return to;
    constexpr float dt = 1.f / 60.f;
    float now = std::clamp(from, 0.f, 1.f);
    for (int n = int(std::min(seconds, 30.0) * 60.0 + 0.5); n > 0 && now != to; n--) {
        float step;
        if (now < lo) step = std::max(rate * now, least) * dt;
        else if (now < hi) step = dt;
        else step = std::max(rate * (one - now), least) * dt;
        if (!(step > 0)) return to;
        now = now < to ? std::min(now + step, to) : std::max(now - step, to);
    }
    return now;
}
bool scrubPose(Ctx& c, u32 obj, bool land, double x, double z, double yaw, double within, double t, double pos[3], double rows[9],
               float& wings, double surface) {
    if (!guestPtr(obj) || !guestPtr(pk32(obj + 0x80))) return false;
    Req r{land ? Req::Land : Req::TakeOff, obj, pk32(obj + 0x14), parkHeightOf(obj), true};
    if (land) {  // (as cutscene.cpp startAction's ai.land: hover 60, its own speed, within the bar; 0: ai.land's 3 s)
        const float a[8] = {float(x), float(z), float(yaw), within > 0 ? float(within) : 3.f, 60.f, 0.f, float(std::max(within, 0.0)),
                            float(surface)};
        std::copy(a, a + 8, r.spot);
    } else {  // (ai.takeoff's defaults: up 150, on 80, in the bar)
        r.spot[0] = 150.f, r.spot[1] = float(std::clamp(within, 0.1, 60.0)), r.spot[2] = 80.f;
    }
    Move m;
    buildMove(c, r, m, false);
    const float rate = lander(obj) ? kGearRate : 1.f;  // (gear: the game's 0.5 a second; wings about 1 a second)
    float target = !land ? 1.f : m.approach ? wings : 0.f;  // (take-off: flight pose at once; landing: at the descent)
    float P[3], R[3], U[3], F[3], pitch = 0, roll = 0;
    bool descent = false;
    double left = std::clamp(t, 0.0, 120.0);
    for (bool first = true; first || left > 1e-9; first = false) {  // (the same 1/60 s steps as a frame: the same path)
        const double dt = std::min(1.0 / 60.0, left);
        left -= dt;
        const bool done = advance(m, dt, P, R, U, F, pitch, roll, descent);
        if (descent) target = 0.f;
        if (std::isfinite(wings)) {
            const float step = rate * float(dt);
            wings = target > wings ? std::min(target, wings + step) : std::max(target, wings - step);
        }
        if (done) break;
    }
    addTurns(R, U, F, pitch, roll);
    for (int i = 0; i < 3; i++) pos[i] = P[i], rows[i] = R[i], rows[3 + i] = U[i], rows[6 + i] = F[i];
    return std::isfinite(P[0] + P[1] + P[2]);
}

void madeCustom(u32 obj, u32 cls) {
    if ((cls != 0xA1 && cls != 0xA2) || !guestPtr(obj)) return;
    wr32(obj + kState, 0xFFFFFFFFu);  // (before its first Update: its landing script never runs)
    // ImperialLanderInit 7FD9C5C0 leaves the gear clip index unset when the lander has no path (a world.spawn one): it
    // sets it to 0 only on the way to its own AnimPlayerSetTime?. Unset, it was junk (14CE07A0) and the first gear
    // show wrote far outside memory in ModelAnimSetTime? (FATAL, 2026-12-06 16:25, log red_two_..._10-22-48)
    wr32(obj + kGearClip, 0);
    std::erase_if(s_landers, [&](const Lander& l) { return l.obj == obj; });
    Lander l;
    l.obj = obj, l.handle = pk32(obj + 0x14), l.cls = cls;
    s_landers.push_back(l);
}

// the landers' engine hum, louder in custom levels (2026-12-16: the lander was too quiet). The hum is a
// looping emitter (lander +0x128, sfx 0x1A2 on 0xA1 / 0x1A4 on 0xA2, set in ImperialLanderInit 7FD9C6BC / 7FD9C730).
// Its numbers come from the sound table 0x7FDDBF30 (12-byte rows by sfx id: u16 fx, u8 minVol, u8 maxVol, f32 maxDis,
// f32 comp) each time SoundEmitterFrame? 7FD4E088 (re)adds the loop (SndEmitterAddLoop?: f1 maxDis, f2 comp, r8 maxVol,
// r9 minVol): the game's rows say maxVol 93, heard up to 1000. In a custom level both rows get maxVol 127 and 2500;
// any other level (and the menus) has the game's own rows back. Original missions are never touched.
constexpr gaddr::GameAddr kSoundTable{0x7FDDBF30u};
constexpr u32 kHumIds[2] = {0x1A2, 0x1A4};
constexpr u32 kHumMaxVol = 127;
constexpr float kHumRange = 2500.f;
static bool s_humLoud = false;
static u32 s_humSaved[2][2] = {};  // each row's first two words (fx / volumes, maxDis) as the game had them

static void loudHum(bool on) {
    if (on == s_humLoud) return;
    for (int i = 0; i < 2; i++) {
        const u32 row = kSoundTable + 12 * kHumIds[i];
        if (on) {
            s_humSaved[i][0] = pk32(row), s_humSaved[i][1] = pk32(row + 4);
            wr32(row, (s_humSaved[i][0] & 0xFFFFFF00u) | kHumMaxVol);
            wrf(row + 4, kHumRange);
        } else {
            wr32(row, s_humSaved[i][0]), wr32(row + 4, s_humSaved[i][1]);
        }
    }
    s_humLoud = on;
    lua::log("shuttle: lander hum %s", on ? "louder (custom level: max volume 127, heard to 2500)" : "back to the game's");
}

void frame(Ctx& c, bool inMission, double dt) {
    loudHum(inMission && !rt::level::currentId().empty());
    if (!inMission) {
        if (!s_landers.empty() || !s_parked.empty()) lua::log("shuttle: mission over, %zu lander(s), %zu parked", s_landers.size(), s_parked.size());
        s_landers.clear(), s_parked.clear(), s_boxes.clear(), s_reqs.clear(), s_moves.clear(), s_dust.clear();
        return;
    }
    if (!s_dust.empty()) {
        const std::vector<Dust> dust = std::move(s_dust);
        s_dust.clear();
        for (const Dust& d : dust) groundDust(c, d.x, d.z, d.size);
    }
    if (s_landers.empty() && s_parked.empty() && s_boxes.empty() && s_reqs.empty() && s_moves.empty()) return;
    auto alive = [&](u32 h, u32 obj) { return guestPtr(obj) && ::rt::control::guestCall(c, gfn::HandleToObject, {h}) == obj; };
    const std::vector<Req> reqs = std::move(s_reqs);
    s_reqs.clear();
    for (const Req& r : reqs)
        if (alive(r.handle, r.obj)) doReq(c, r);
    // landings / take-offs (before the landers' hover: a moving one isn't held where it was)
    for (auto it = s_moves.begin(); it != s_moves.end();) {
        Move& m = *it;
        if (!alive(m.handle, m.obj) || aibrain::driven(m.handle)) {  // (gone, or a script took it: ai.control)
            it = s_moves.erase(it);
            continue;
        }
        if (!(m.flyby ? stepFlyby(c, m, dt) : stepMove(c, m, dt))) { ++it; continue; }
        if (m.flyby) {
            lua::log("shuttle: %08X fly-by done", m.handle);
        } else if (m.land) {
            lua::log("shuttle: %08X landed", m.handle);
            Parked p;
            p.obj = m.obj, p.handle = m.handle, p.height = m.height, p.y = m.p1[1];
            s_parked.push_back(p);
        } else {
            lua::log("shuttle: %08X took off", m.handle);
        }
        it = s_moves.erase(it);
    }
    for (auto it = s_landers.begin(); it != s_landers.end();) {
        Lander& l = *it;
        if (!alive(l.handle, l.obj)) {
            // (removed: its box goes with it. It isn't a world.spawn object, so nothing else removes it and the editor
            //  can't delete it: 2026-12-06 16:36, REMOVE left the cargo box behind. 2026-12-16: a box it already dropped
            //  stays while a play test or mission runs (a DROP CARGO lander is removed at its path's END while its box
            //  is still landing / opening); it goes when the editor is back in edit mode, below)
            const bool editing = playmode::craftless() && !worldspawn::scenePlaying();
            for (Box& b : s_boxes) {
                if (b.lander != l.handle) continue;
                const bool dropped = alive(b.handle, b.obj) && pk32(b.obj + 0x10C) == 0xFFFFFFFFu;
                if (dropped && !editing) {
                    lua::log("shuttle: %08X gone, its dropped box %08X stays", l.handle, b.handle);
                    b.lander = 0;
                } else if (alive(b.handle, b.obj)) {
                    lua::log("shuttle: %08X's box %08X removed with it", l.handle, b.handle);
                    ::rt::control::guestCall(c, gfn::ObjectRemove, {b.obj});
                }
            }
            std::erase_if(s_boxes, [&](const Box& b) { return b.lander == l.handle; });
            it = s_landers.erase(it);
            continue;
        }
        wr32(l.obj + kState, 0xFFFFFFFFu);
        const float now = pkf(l.obj + kGear);
        float t = l.target;
        if (!l.instant && std::isfinite(now)) {
            const float step = kGearRate * float(dt);
            t = now < l.target ? std::min(now + step, l.target) : std::max(now - step, l.target);
        }
        if (!l.applied) {
            // its gear anim (AnimPlayerSetAnim? 7FC99A74 keeps it at player +8): AnimFind? 7FC22784 finds "<model>_an"
            // only when that was loaded; with none the gear is never touched
            l.hasGear = guestPtr(pk32(l.obj + kGearAnim + 8)) && pk32(l.obj + kGearAnim) != 0;
            lua::log("shuttle: %08X is a _custom lander (class 0x%02X): no landing script, Lua flies it%s", l.handle, l.cls,
                     l.hasGear ? "" : "; no gear clip loaded, lander.gear does nothing");
            l.applied = true;
            if (l.hasGear) showGear(c, l.obj, t);
        } else if (l.hasGear && t != now) {
            showGear(c, l.obj, t);
        }
        // nobody flies it: it hovers where it is (its mover would take it along its path)
        // (not in plain edit mode: there the editor moves and turns it, and the hover put it back: 2026-12-06, a
        //  dropship couldn't be turned)
        const bool editing = playmode::craftless() && !worldspawn::scenePlaying();
        const bool flown = editing || aibrain::driven(l.handle) || parked(l.obj) || moving(l.obj) || worldspawn::asleep(l.obj) || worldspawn::held(l.obj);
        if (flown) l.hovering = false;
        else {
            if (!l.hovering) keepBlock(l.obj, l.block), l.hovering = true;
            putBlock(l.obj, l.block);
        }
        if (l.cls == 0xA2)
            if (const u32 bh = pk32(l.obj + kBox); bh != 0xFFFFFFFFu && std::none_of(s_boxes.begin(), s_boxes.end(), [&](const Box& b) { return b.handle == bh; }))
                if (const u32 bo = ::rt::control::guestCall(c, gfn::HandleToObject, {bh}); guestPtr(bo)) s_boxes.push_back({bh, bo, l.handle});
        if (l.cls == 0xA2) carryBox(c, l);
        ++it;
    }
    // (dropped boxes whose lander is gone: removed once the editor is back in edit mode, a play test's Stop)
    if (playmode::craftless() && !worldspawn::scenePlaying())
        std::erase_if(s_boxes, [&](const Box& b) {
            if (b.lander != 0) return false;
            if (alive(b.handle, b.obj)) {
                lua::log("shuttle: dropped box %08X removed (edit mode)", b.handle);
                ::rt::control::guestCall(c, gfn::ObjectRemove, {b.obj});
            }
            return true;
        });
    std::erase_if(s_boxes, [&](const Box& b) { return !alive(b.handle, b.obj); });
    // a dropped box sets down (OBJimperialLanderBox +0x11C top byte: landed; +0x10C its carrier, -1 dropped): dust
    for (Box& b : s_boxes) {
        const bool landed = (pk32(b.obj + 0x11C) >> 24) != 0, carried = pk32(b.obj + 0x10C) != 0xFFFFFFFFu;
        if (!carried && !landed) b.fell = true;
        if (b.fell && landed && !b.dusted) {
            b.dusted = true;
            groundDust(c, pkf(b.obj + 0xA8), pkf(b.obj + 0xB0), kBoxDust);
            lua::log("shuttle: box %08X down: ground dust", b.handle);
        }
    }
    for (auto it = s_parked.begin(); it != s_parked.end();) {
        Parked& p = *it;
        if (!alive(p.handle, p.obj)) { it = s_parked.erase(it); continue; }
        if (!p.placed) place(c, p);
        if (!p.asleep) {
            putBlock(p.obj, p.block);
            worldspawn::repin(p.obj);  // (a pinned one: the play test's default AI pins placed craft, 16:36)
            const bool wingsDone = !winged(p.obj) || std::fabs(pkf(p.obj + kWingNow) - pkf(p.obj + kWingTarget)) < 0.001f;
            const Lander* l = lander(p.obj);
            const bool gearDone = !l || !l->hasGear || pkf(p.obj + kGear) == l->target;
            if (wingsDone && gearDone) {
                worldspawn::setAsleep(p.obj, true);
                p.asleep = true;
            }
        }
        ++it;
    }
}

// ---- for the Lua side ----
namespace detail {
// ours, or one of the game's own landers (0xA1 / 0xA2 as it is: adopt takes it on at its first gear / landing)
bool anyLander(u32 obj) {
    const u32 vt = pk32(obj + 0x80);
    return lander(obj) != nullptr || vt == kLanderVt || vt == kAtstLanderVt;
}
float parkHeight(u32 obj) { return parkHeightOf(obj); }
u32 landerClass(u32 obj) {
    if (const Lander* l = lander(obj)) return l->cls;
    const u32 vt = pk32(obj + 0x80);
    return vt == kLanderVt ? 0xA1 : vt == kAtstLanderVt ? 0xA2 : 0;
}
bool isParked(u32 obj) { return parked(obj) != nullptr; }
void dust(double x, double z, double size) {
    if (s_dust.size() < 64) s_dust.push_back({float(x), float(z), float(size)});
}
float gearTarget(u32 obj) { const Lander* l = lander(obj); return l ? l->target : NAN; }
u32 lookup(u32 handle) {  // our landers' and boxes' handles (not world.spawn ones: the boxes)
    for (const Lander& l : s_landers)
        if (l.handle == handle) return l.obj;
    for (const Box& b : s_boxes)
        if (b.handle == handle) return b.obj;
    return 0;
}
bool isBox(u32 obj) {
    return std::any_of(s_boxes.begin(), s_boxes.end(), [&](const Box& b) { return b.obj == obj; });
}
void queue(int kind, u32 obj, float v, bool b) { s_reqs.push_back({Req::Kind(kind), obj, pk32(obj + 0x14), v, b}); }
void queueMove(bool land, u32 obj, float v, float a, float b, float c, float d, float hover, float speed, bool wings, float within = 0,
               float surface = NAN) {
    Req r{land ? Req::Land : Req::TakeOff, obj, pk32(obj + 0x14), v, wings};
    r.spot[0] = a, r.spot[1] = b, r.spot[2] = c, r.spot[3] = d, r.spot[4] = hover, r.spot[5] = speed, r.spot[6] = within;
    r.spot[7] = surface;
    s_reqs.push_back(r);
}
// lander.drop with a velocity (a path rider: our moves and paths keep +0xB4 at 0): the box keeps half of it
void queueDrop(u32 obj, float vx, float vy, float vz) {
    Req r{Req::Drop, obj, pk32(obj + 0x14), 0.f, true};
    r.spot[0] = vx, r.spot[1] = vy, r.spot[2] = vz;
    s_reqs.push_back(r);
}
void queueFlyby(u32 obj, const float* a) {
    Req r{Req::FlyBy, obj, pk32(obj + 0x14)};
    for (int i = 0; i < kFbCount; i++) r.spot[i] = a[i];
    s_reqs.push_back(r);
}
// "landing" / "taking_off" / "flyby" / "" (also while its request waits for the next frame)
const char* moveState(u32 obj) {
    if (const Move* m = moving(obj)) return m->flyby ? "flyby" : m->land ? "landing" : "taking_off";
    for (const Req& r : s_reqs)
        if (r.obj == obj && (r.kind == Req::Land || r.kind == Req::TakeOff || r.kind == Req::FlyBy))
            return r.kind == Req::FlyBy ? "flyby" : r.kind == Req::Land ? "landing" : "taking_off";
    return "";
}
// a fly-by's stage: "approach" / "brake" / "leave" / "" (none)
const char* flybyStage(u32 obj) {
    if (const Move* m = moving(obj); m && m->flyby) return m->stage == 0 ? "approach" : m->stage == 1 ? "brake" : "leave";
    for (const Req& r : s_reqs)
        if (r.obj == obj && r.kind == Req::FlyBy) return "approach";
    return "";
}
}  // namespace detail
// (2026-12-16, thread "Overhaul the lander path drop") a lander box we carry (s_boxes: its 0xA2 is taken on, carryBox
// puts it under it every frame) or one it dropped: world_spawn's keepParts leaves it to us. Before, both put it
// somewhere (the parts on their made-time spot, often inside the lander; carryBox 30 under it), so it jumped, and
// a path rider (asleep) had its dropped box put back on it every frame, so it never fell or opened
bool ownsBox(u32 obj) { return detail::isBox(obj); }
}  // namespace rt::shuttle

// ---- Lua ----------------------------------------------------------------------------------------
namespace rt::lua::shuttle {
namespace sh = rt::shuttle;
namespace {
bool guestObj(u32 x) { return (x & 3) == 0 && x >= 0x7E000000u && x < kGuestRamEnd && x != 0xFFFFFFFFu; }
// a world.spawn handle, an object's address, or one of our landers' / boxes' handles -> the object (0: none)
u32 objOf(double v) {
    if (const u32 o = rt::worldspawn::spawnedFrom(v)) return o;
    const u32 x = u32(int64_t(v));
    if (guestObj(x) && guestObj(peekGuest32(x + 0x80))) return x;
    if (const u32 o = sh::detail::lookup(x)) return o;
    // (any other game handle: a flight group's fighters, a level object; 2026-12-18 a cutscene WINGS on a B-wing
    //  group was "refused": its members' handles aren't world.spawn ones)
    return rt::worldspawn::anyObject(v);
}
using Ret = std::tuple<bool, sol::object>;
Ret no(sol::this_state ts, const std::string& why) { return {false, sol::make_object(ts, why)}; }
Ret yes(sol::this_state ts) { return {true, sol::make_object(ts, sol::lua_nil)}; }
bool custom() { return !rt::level::currentId().empty(); }
enum { kGearReq, kDropReq, kWingsReq, kParkReq, kUnparkReq };
}  // namespace

void reset() {}

void bind(sol::state& lua) {
    // fx.ground_dust(x, z, size) -> true (2026-12-18): the AT-AT fall's impact dust and ground mark in a ring of
    // radius `size` (default 40) on the ground at x, z, next frame, in a mission / play test (shuttle.cpp groundDust).
    // Dropped cargo boxes make theirs on their own; scripts\drop_cargo.lua calls it as a dropped AT-AT lands
    ::rt::lua::apiTable(lua.lua_state(), "fx")["ground_dust"] = [](double x, double z, sol::optional<double> size) {
        if (!std::isfinite(x) || !std::isfinite(z)) return false;
        sh::detail::dust(x, z, size.value_or(40.0));
        return true;
    };
    sol::table lander = lua.create_named_table("lander");
    lander["gear"] = [](double h, double t, sol::optional<bool> instant, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj || !sh::detail::anyLander(obj)) return no(ts, "not a lander (class 0xA1 / 0xA2)");
        sh::detail::queue(kGearReq, obj, float(std::clamp(t, 0.0, 1.0)), instant.value_or(false));
        return yes(ts);
    };
    // lander.drop(h [, {x, y, z}]): the velocity it has at the release (2026-12-16, a lander riding a path: the path
    // moves it, its own velocity stays 0, so the box fell straight down); the box keeps half of it
    lander["drop"] = [](double h, sol::optional<sol::table> vel, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj || (peekGuest32(obj + 0x80) != GA(0x7FDD800Cu) && sh::detail::landerClass(obj) != 0xA2)) return no(ts, "not an AT-ST lander (class 0xA2)");
        if (peekGuest32(obj + 0x488) == 0xFFFFFFFFu) return no(ts, "it has no box (already dropped)");
        if (vel) {
            const float vx = float(vel->get_or("x", 0.0)), vy = float(vel->get_or("y", 0.0)), vz = float(vel->get_or("z", 0.0));
            if (std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz)) {
                sh::detail::queueDrop(obj, vx, vy, vz);
                return yes(ts);
            }
        }
        sh::detail::queue(kDropReq, obj, 0, false);
        return yes(ts);
    };
    lander["box"] = [](double h, sol::this_state ts) -> sol::object {
        const u32 obj = objOf(h);
        if (!obj || sh::detail::landerClass(obj) != 0xA2) return sol::make_object(ts, sol::lua_nil);
        const u32 b = peekGuest32(obj + 0x488);
        if (b == 0xFFFFFFFFu) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, double(b));
    };
    lander["box_state"] = [](double h, sol::this_state ts) -> sol::object {
        u32 obj = sh::detail::lookup(u32(int64_t(h)));
        if (!obj) obj = objOf(h);
        if (!obj || !sh::detail::isBox(obj)) return sol::make_object(ts, sol::lua_nil);
        sol::table t = sol::state_view(ts).create_table();
        const bool landed = (peekGuest32(obj + 0x11C) >> 24) != 0;
        const double door = std::clamp(double(pkf(obj + 0x114)), 0.0, 1.0);
        t["landed"] = landed;
        t["falling"] = !landed && peekGuest32(obj + 0x10C) == 0xFFFFFFFFu;
        t["carried"] = peekGuest32(obj + 0x10C) != 0xFFFFFFFFu;
        t["door"] = door;
        t["open"] = landed && door >= 1.0;
        t["x"] = pkf(obj + 0xA8), t["y"] = pkf(obj + 0xAC), t["z"] = pkf(obj + 0xB0);
        return t;
    };
    lander["state"] = [](double h, sol::this_state ts) -> sol::object {
        const u32 obj = objOf(h);
        if (!obj || !sh::detail::anyLander(obj)) return sol::make_object(ts, sol::lua_nil);
        sol::table t = sol::state_view(ts).create_table();
        t["gear"] = pkf(obj + 0x214);
        t["gear_target"] = sh::detail::gearTarget(obj);
        if (sh::detail::landerClass(obj) == 0xA2)
            if (const u32 b = peekGuest32(obj + 0x488); b != 0xFFFFFFFFu) t["box"] = double(b);
        t["class"] = double(sh::detail::landerClass(obj));
        t["parked"] = sh::detail::isParked(obj);
        return t;
    };

    sol::object ao = lua["ai"];
    sol::table ai = ao.is<sol::table>() ? ao.as<sol::table>() : lua.create_named_table("ai");
    ai["wings"] = [](double h, sol::optional<bool> open, sol::optional<bool> instant, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 obj = objOf(h);
        const u32 vt = obj ? peekGuest32(obj + 0x80) : 0;
        if (!obj || !guestObj(vt) || peekGuest32(vt + 0x6C) != GA(0x7FCE0804u))
            return {sol::make_object(ts, false), sol::make_object(ts, std::string("it has no wings the game moves (Lambda shuttle, AI X-wing / B-wing)"))};
        if (!open) return {sol::make_object(ts, double(pkf(obj + 0x1EC))), sol::make_object(ts, double(pkf(obj + 0x1E8)))};
        if (!custom()) return {sol::make_object(ts, false), sol::make_object(ts, std::string("custom missions only"))};
        sh::detail::queue(kWingsReq, obj, instant.value_or(false) ? 1.f : 0.f, *open);
        return {sol::make_object(ts, true), sol::make_object(ts, sol::lua_nil)};
    };
    ai["park"] = [](double h, sol::optional<bool> on, sol::optional<sol::table> o, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj) return no(ts, "no such object");
        if (!custom()) return no(ts, "custom missions only");
        if (!on.value_or(true)) {
            sh::detail::queue(kUnparkReq, obj, 0, false);
            return yes(ts);
        }
        const double def = sh::detail::parkHeight(obj);
        const double height = o ? (*o).get_or("height", def) : def;
        sh::detail::queue(kParkReq, obj, float(std::clamp(height, -100.0, 2000.0)), false);
        return yes(ts);
    };
    // ai.land(h, spot [, {time, height}]) / ai.takeoff(h [, {height, time}]): the C++ halves (wrappers below)
    ai["_land"] = [](double h, double x, double z, double yaw, double time, sol::optional<double> height, double hover,
                     double speed, bool wings, double within, double surface, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj) return no(ts, "no such object");
        if (!custom()) return no(ts, "custom missions only");
        if (!std::isfinite(x) || !std::isfinite(z)) return no(ts, "no spot");
        const double def = sh::detail::parkHeight(obj);
        sh::detail::queueMove(true, obj, float(std::clamp(height.value_or(def), -100.0, 2000.0)), float(x), float(z),
                              float(yaw), float(std::clamp(time, 0.1, 60.0)),  // (yaw nan: keeps its heading)
                              float(std::clamp(hover, 0.0, 2000.0)), float(std::clamp(speed, 0.0, 2000.0)), wings,
                              std::isfinite(within) ? float(std::clamp(within, 0.0, 120.0)) : 0.f,
                              std::isfinite(surface) ? float(std::clamp(surface, -100000.0, 100000.0)) : NAN);
        return yes(ts);
    };
    ai["_takeoff"] = [](double h, double height, double time, double forward, sol::optional<double> turn,
                        sol::optional<bool> wings, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj) return no(ts, "no such object");
        if (!custom()) return no(ts, "custom missions only");
        const double tu = turn.value_or(0.0);
        sh::detail::queueMove(false, obj, 0, float(std::clamp(height, 0.0, 5000.0)), float(std::clamp(time, 0.1, 60.0)),
                              float(std::clamp(forward, 0.0, 5000.0)), float(std::isfinite(tu) ? std::clamp(tu, -360.0, 360.0) : 0.0),
                              0, 0, wings.value_or(true));
        return yes(ts);
    };
    // ai.flyby_drop's C++ half (wrapper below): o holds the numbers (FlyByArg), all given by the wrapper
    ai["_flyby"] = [](double h, double x, double z, double yaw, sol::table o, sol::this_state ts) -> Ret {
        const u32 obj = objOf(h);
        if (!obj) return no(ts, "no such object");
        if (!custom()) return no(ts, "custom missions only");
        if (!std::isfinite(x) || !std::isfinite(z)) return no(ts, "no spot");
        float a[sh::kFbCount] = {};
        a[sh::kFbX] = float(x), a[sh::kFbZ] = float(z), a[sh::kFbYaw] = float(yaw);  // (yaw nan: across from where it is)
        auto num = [&](const char* k, double def, double lo, double hi) { return float(std::clamp(o.get_or(k, def), lo, hi)); };
        a[sh::kFbHeight] = num("height", 110, 0, 5000);  // (RS: the ship skims ~110 up, its box ~80)
        a[sh::kFbSpeed] = num("speed", 0, 0, 2000);
        a[sh::kFbSlow] = num("slow", 0.3, 0.05, 1);
        a[sh::kFbLead] = num("lead", 3, 0.2, 30);
        a[sh::kFbFlare] = num("flare", 20, -60, 60);
        a[sh::kFbLeave] = num("leave", 10, -60, 60);
        a[sh::kFbLeaveTime] = num("leave_time", 3, 0.1, 30);
        a[sh::kFbReturnTime] = num("return_time", 5, 0.1, 30);
        a[sh::kFbClimb] = num("climb", 1000, -2000, 5000);
        a[sh::kFbExit] = num("exit", 2200, 100, 50000);
        a[sh::kFbDive] = num("dive", 400, 0, 5000);
        sh::detail::queueFlyby(obj, a);
        return yes(ts);
    };
    ai["flyby_stage"] = [](double h, sol::this_state ts) -> sol::object {  // "approach" / "brake" / "leave" / nil
        const u32 obj = objOf(h);
        const std::string st = obj ? sh::detail::flybyStage(obj) : "";
        if (st.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, st);
    };
    ai["landing"] = [](double h, sol::this_state ts) -> sol::object {  // "landing" / "taking_off" / "flyby" / "parked" / nil
        const u32 obj = objOf(h);
        if (!obj) return sol::make_object(ts, sol::lua_nil);
        const std::string st = sh::detail::moveState(obj);
        if (!st.empty()) return sol::make_object(ts, st);
        if (sh::detail::isParked(obj)) return sol::make_object(ts, std::string("parked"));
        return sol::make_object(ts, sol::lua_nil);
    };
    // the landing pose of any craft that has one (plan: landWings(h, "up" / "down"))
    lua.script(R"lua(
        function ai.land_wings(h, dir, instant)
            local landing = dir == "up"
            if dir ~= "up" and dir ~= "down" then return false, 'dir is "up" (landing pose) or "down" (flight pose)' end
            if lander.state(h) then return lander.gear(h, landing and 0 or 1, instant) end
            local now = ai.wings(h)
            if now then return ai.wings(h, not landing, instant) end
            return false, "it has no wings or gear to move"
        end
        landWings = ai.land_wings
        -- parking also stops what else moves it: its brain, and a spline path it rides (the play test's default AI,
        -- leveleditor\scripts\default_ai.lua, puts a placed Lambda on a hidden loop: 2026-12-06 16:52)
        local park = ai.park
        function ai.park(h, on, o)
            if on ~= false then
                if ai.brain and ai.brain(h) then ai.use(h, "game") end
                if path and path.followers then
                    for _, f in ipairs(path.followers()) do
                        if f.target == h then path.stop(h) break end
                    end
                end
            end
            return park(h, on, o)
        end
        -- ai.land(h, spot [, {time = 3, height, hover = 60, speed, wings = true, within, surface}]): from where it is it rides a smooth
        -- curve to `hover` over the spot (at `speed`, default its own, slowing at the end), then its landing pose (gear
        -- down / wings folded unless wings = false) and the ship-swap pickup's spin down onto the spot (position and
        -- turn, e = sin(t / time * pi / 2)), holds 0.5 s, then is parked (ai.park). spot: an ai.target's name or id, or
        -- {x, z [, yaw]} (yaw in degrees; none: it keeps its heading). It sets down on whatever stands there (a landing
        -- platform, a roof: the collision ray down), else the ground. within = s: all of it (curve and descent) in that
        -- long, the descent its last 35% (1.5..4 s; a cutscene's LAND bar). surface = y: sets down on that height
        -- instead (a cutscene LAND's SET HEIGHT)
        local function stopOthers(h)
            if ai.brain and ai.brain(h) then ai.use(h, "game") end
            if path and path.followers then
                for _, f in ipairs(path.followers()) do
                    if f.target == h then path.stop(h) break end
                end
            end
        end
        function ai.land(h, spot, o)
            o = o or {}
            local s = spot
            if type(spot) == "string" or type(spot) == "number" then
                s = ai.find_target(spot)
                if not s then return false, "no target " .. tostring(spot) end
            end
            if type(s) ~= "table" or not (tonumber(s.x) and tonumber(s.z)) then return false, "spot: a target's name / id, or {x, z [, yaw]}" end
            stopOthers(h)
            return ai._land(h, s.x, s.z, tonumber(s.yaw) or (0 / 0), tonumber(o.time) or 3, o.height,
                tonumber(o.hover) or 60, tonumber(o.speed) or 0, o.wings ~= false, tonumber(o.within) or 0,
                tonumber(o.surface) or (0 / 0))
        end
        -- ai.takeoff(h [, {height = 150, time = 3, forward = 80, turn = 0, wings = true}]): unparked, up `height` and
        -- `forward` along its heading, eased, turning `turn` degrees (+ to the right) on the way;
        -- then it hovers there (a lander) or is free: ai.control / ai.use it. wings: flight pose (gear up / wings open)
        -- at the start, game landers too
        function ai.takeoff(h, o)
            o = o or {}
            stopOthers(h)
            return ai._takeoff(h, tonumber(o.height) or 150, tonumber(o.time) or 3, tonumber(o.forward) or 80,
                tonumber(o.turn) or 0, o.wings ~= false)
        end
        -- ai.drop_cargo(h, spot [, opts]) (phase 4, the game's AT-ST drop for custom missions): it lands on spot as
        -- ai.land does (curve, gear, spin down), drops its box (an AT-ST dropship 0xA2; other craft have none: the cargo
        -- comes out beside them after 1 s), and when the box's doors are open the cargo is made there (world.spawn,
        -- awake, on the ground, facing the spot's way). Then, with leave (default true), it waits `wait` s and takes
        -- off; then(h) runs once it is up (nil: it hovers there). opts: cargo = a class or a list of classes
        -- (default 0x9C, an AT-ST), side ("imperial"), wait 2, leave, then, done(cargo handles) when the cargo is made,
        -- time / height / hover / speed as ai.land. -> true, or false and why
        local drops = {}  -- handle -> {stage, ...}
        -- cargo.dropped(handles, ship, spot) fires once dropped cargo is out (2026-12-06: the cargo stands, then
        -- "a script should take over once a trigger is fired: cargo.dropped()"). Scripts take it with
        -- cargo.on_dropped(fn(handles, ship, spot)) -> id; cargo.off_dropped(id)
        cargo = cargo or {}
        local dropped = {}
        function cargo.on_dropped(fn) dropped[#dropped + 1] = fn return #dropped end
        function cargo.off_dropped(id) dropped[id] = false end
        function cargo.dropped(handles, ship, spot)
            for _, fn in ipairs(dropped) do
                if fn then
                    local ok, err = pcall(fn, handles, ship, spot)
                    if not ok then log("cargo.dropped: " .. tostring(err)) end
                end
            end
        end
        function ai.drop_state(h) local d = drops[h] return d and d.stage or nil end
        -- the cargo out at x, z (ground, awake, facing the spot's way, side by side), then done / cargo.dropped
        local function spawnCargo(d, h, s, kinds, o, x, z)
            d.stage = "cargo"
            local yaw = tonumber(s.yaw)
            local left = #kinds
            for i, cls in ipairs(kinds) do
                local off = (i - (#kinds + 1) / 2) * 40  -- (more than one: side by side)
                world.spawn { class = cls, x = x + off, y = 0, z = z, yaw = yaw, ground = true, act = true,
                    done = function(c, w)
                        if c then
                            d.made[#d.made + 1] = c
                            world.set_team(c, o.side or "imperial")
                            log(string.format("ai.drop_cargo: %x's cargo class 0x%02X out: %x", h, cls, c))
                        else
                            log("ai.drop_cargo: cargo class " .. tostring(cls) .. ": " .. tostring(w))
                        end
                        left = left - 1
                        if left == 0 then
                            if o.done then o.done(d.made) end
                            cargo.dropped(d.made, h, s.name or s.id or s)
                        end
                    end }
            end
            d.t = 0
        end
        local function spotOf(spot)
            if type(spot) == "string" or type(spot) == "number" then return ai.find_target(spot) end
            if type(spot) == "table" and tonumber(spot.x) and tonumber(spot.z) then return spot end
        end
        function ai.drop_cargo(h, spot, o)
            o = o or {}
            local s = spot
            if type(spot) == "string" or type(spot) == "number" then s = ai.find_target(spot) end
            if type(s) ~= "table" then return false, "no target " .. tostring(spot) end
            local kinds = o.cargo or 0x9C  -- (not named cargo: that would hide the global cargo table)
            if type(kinds) ~= "table" then kinds = { kinds } end
            local ok, why = ai.land(h, s, { time = o.time, height = o.height, hover = o.hover, speed = o.speed, surface = o.surface })
            if not ok then return false, why end
            local d = { stage = "landing", box = lander.box(h), t = 0, made = {} }
            drops[h] = d
            local function out(x, z) spawnCargo(d, h, s, kinds, o, x, z) end
            timer.every(0.1, function()
                if drops[h] ~= d then return false end  -- (another drop took it over)
                if not world.info(h) then drops[h] = nil return false end
                d.t = d.t + 0.1
                if d.stage == "landing" then
                    if ai.landing(h) == "parked" then
                        d.t = 0
                        if d.box and lander.drop(h) then d.stage = "dropping"
                        else d.stage = "unloading" end
                    elseif d.t > 120 then log("ai.drop_cargo: " .. tostring(h) .. " never landed") drops[h] = nil return false end
                elseif d.stage == "dropping" then
                    local b = lander.box_state(d.box)
                    if b and b.open then out(b.x, b.z)
                    elseif not b or d.t > 20 then
                        local i = world.info(h)
                        out(i.x, i.z + 60)
                    end
                elseif d.stage == "unloading" then  -- (no box: beside it)
                    if d.t >= 1 then
                        local i = world.info(h)
                        out(i.x + 60, i.z)
                    end
                elseif d.stage == "cargo" then
                    if o.leave == false then d.stage = "done" drops[h] = nil return false end
                    if d.t >= (tonumber(o.wait) or 2) then
                        ai.takeoff(h)
                        d.stage = "leaving"
                    end
                elseif d.stage == "leaving" then
                    if not ai.landing(h) then
                        drops[h] = nil
                        if o["then"] then o["then"](h) end
                        return false
                    end
                end
            end)
            return true
        end
        -- ai.flyby_drop(h, spot [, opts]) (Rebel Strike's mid-air drop, RS-FLYBY-DROP.md): it never stops. A curve
        -- from where it is onto a line across the spot (along the spot's yaw, else straight from where it is), braking
        -- over `lead` s to `slow` x cruise at the spot with its nose flared up (legs down), the box let go `height` over
        -- the spot while still moving (the box keeps half its speed, falls with the game's gravity, lands, opens), then
        -- speeding back up, nose down, climbing `climb` over `exit`. The cargo comes out where the box lands once its
        -- doors are open (no box: on the spot 1.5 s after the release), then cargo.dropped. At the track's end then(h)
        -- (nil: it hovers there; scripts fly it on). opts (all optional, easy to tune; defaults from RS on-foot Hoth
        -- L_06/01): height 110, speed (cruise; its own, else 500), slow 0.3, lead 3, dive 400 (how far over the drop
        -- height braking starts: a U-shaped swoop), flare 20, leave 10, leave_time 3, return_time 5, climb 1000, exit 2200;
        -- cargo / side / done as ai.drop_cargo. -> true, or false and why. ai.drop_state(h): "flyby" / "falling" /
        -- "cargo" / nil
        function ai.flyby_drop(h, spot, o)
            o = o or {}
            local s = spotOf(spot)
            if not s then return false, "no target " .. tostring(spot) end
            local kinds = o.cargo or 0x9C
            if type(kinds) ~= "table" then kinds = { kinds } end
            stopOthers(h)
            local ok, why = ai._flyby(h, s.x, s.z, tonumber(s.yaw) or (0 / 0), o)
            if not ok then return false, why end
            local d = { stage = "flyby", box = lander.box(h), t = 0, made = {} }
            drops[h] = d
            local shipDone, cargoDone = false, false
            timer.every(0.1, function()
                if drops[h] ~= d then return false end
                if not world.info(h) and not d.box then drops[h] = nil return false end
                d.t = d.t + 0.1
                if not shipDone and ai.landing(h) ~= "flyby" then
                    shipDone = true
                    if world.info(h) and o["then"] then o["then"](h) end
                end
                if d.stage == "flyby" then
                    if ai.flyby_stage(h) == "leave" or shipDone then d.stage = "falling" d.t = 0 end
                elseif d.stage == "falling" then
                    local b = d.box and lander.box_state(d.box)
                    if b and b.open then spawnCargo(d, h, s, kinds, o, b.x, b.z)
                    elseif (not d.box and d.t >= 1.5) or (d.box and (not b or d.t > 20)) then spawnCargo(d, h, s, kinds, o, s.x, s.z) end
                elseif d.stage == "cargo" then
                    cargoDone = true
                end
                if cargoDone and shipDone then drops[h] = nil return false end
            end)
            return true
        end
    )lua");
}

}  // namespace rt::lua::shuttle
