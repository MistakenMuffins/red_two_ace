// Lua AI brains, phase 0. See ai_brain.h.
#include "ai_brain.h"
#include "control.h"
#include "lua_core.h"
#include "lua_player.h"

#include "custom_level.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "guns.h"
#include "runtime.h"
#include "spline_path.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::aibrain {
namespace {
constexpr double kAhead = 600.0;        // no goal: a point this far ahead, level, at the height it was taken at
constexpr const char* kNoMover = "it has no flying AI (no mover)";  // (step: frame() flies it itself)
constexpr u32 kBlock = 0x40;            // obj +0x84..+0xC4: matrix (+0x84, position +0xA8), velocity +0xB4, speed +0xC0

struct Driven {
    std::string mod;
    u32 obj = 0;          // the object (from its address, or the game's HandleToObject each frame)
    bool hasGoal = false;
    float goal[3] = {};
    float speed = 0;      // 0 = its cruise
    float cruise = 0;     // its speed when taken (+0xC0)
    float holdY = 0;      // its height when taken: with no goal it flies level there
    float ahead = 0;      // AiSteerToPoint's answer last frame: how far ahead of its nose the goal is (local z)
    double steeredAt = -1;  // game clock of the last steer
    u32 steps = 0;          // steers so far
    bool firing = false;    // weapon.auto: its guns fire along their barrels, `rate` shots a second
    float rate = 5;
    double nextShot = 0;
    float ground = NAN;     // the ground's height under it (NAN: no ground there), every 0.1 s
    double groundAt = -1;
    u32 after[kBlock / 4] = {};  // +0x84..+0xC4 (matrix, velocity, speed) as the last steer left it
    std::string why;      // why the hook couldn't steer it ("" = it does)
    bool logged = false;
    // ai.evade (2026-12-06: "both, script picks"): jinks (sudden sideways / up-down swerves off its line) and
    // barrel rolls (a corkscrew round its line while it rolls round its nose), on top of wherever Lua steers it
    struct Evade {
        int style = 0;            // 0 off, 1 jinks, 2 barrel rolls, 3 both (mostly jinks, now and then a roll)
        bool whenAimed = false;   // only while the player points at it (and kAimHold s after)
        float size = 200;         // how far off its line it swerves (at kAhead ahead)
        float pace = 1;           // x faster / slower swerves
        float range = 1200;       // "aimed at": the player this close ...
        float cone = 0.95f;       // ... with its nose this close to it (cos)
        u32 seed = 1;
        float off[2] = {}, want[2] = {};  // jink: where its goal is pushed now (right, up), where it is heading
        double nextJink = 0;
        double rollStart = -1;    // barrel roll under way since (game clock), -1 none
        float rollDir = 1;
        float rollShown = 0;      // the roll round its nose step() left on its matrix (taken off before the next steer)
        double lastStep = -1;
        bool active = false;      // evading this frame
        double aimedUntil = -1;
    } ev;
    bool threat = false;      // the player's craft points at it, within range
    float threatDist = NAN;   // to the player's craft (NAN: no player craft flying)
    float threatAim = NAN;    // degrees off the player's nose
};
std::unordered_map<u32, Driven> s_driven;  // by handle

// weapon.auto on an object Lua doesn't drive: only its guns, the game (or a path) flies it on
struct AutoFire {
    std::string mod;
    float rate = 5;
    double nextShot = 0;
};
std::unordered_map<u32, AutoFire> s_autoFire;  // by handle

// ai.target (2026-12-06: invisible targets, enemies to whoever targets them, not destroyable, scripts remove
// them): a world.spawn object (made by the Lua side of ai.target) kept asleep and unseen by the game's flag 0x10, set
// here every frame: ObjectListUpdate skips it (no AI, no guns, it never moves, and its death, which runs in its update,
// never comes) and ObjectListDraw doesn't draw it (world_spawn's own asleep objects are drawn: they aren't these).
// It stays in the world's object lists, so the game's target search can find it, and Lua brains steer at its spot.
struct Target {
    u32 id = 0, handle = 0, obj = 0;  // handle 0: still being made
    float pos[3] = {};
    std::string side, mod, name;  // name: "" or unique (ai.find_target; trigger zones name their spot by it)
    u32 cls = 0;
    float yaw = 0;                // degrees, its facing (a landing craft lines up with it)
    bool ground = false;          // stood on the ground: its y follows the object's
    bool lost = false;            // its object went (a play test's STOP makes the placed objects again): kept, and
                                  // ai.revive_targets makes it a new one (2026-12-06: targets placed in the editor)
};
std::vector<Target> s_targets;
u32 s_nextTarget = 1;
double s_clock = 0;

constexpr gaddr::GameAddr kFlockVt{0x7FDCE3E4u};
constexpr double kAimHold = 1.5;     // ai.evade when = "aimed": keeps evading this long after the player looks away
constexpr double kRollTime = 1.1;    // one barrel roll, s
constexpr float kPi = 3.14159265f;

float rnd(Driven::Evade& e) {  // 0..1 (each craft its own sequence)
    e.seed = e.seed * 1664525u + 1013904223u;
    return float(e.seed >> 8) / 16777216.f;
}
// rows R (right) and U (up) turned round the nose F by angle a (the craft rolls; the nose stays)
void rollRows(u32 obj, float a) {
    if (a == 0) return;
    float R[3], U[3];
    for (int i = 0; i < 3; i++) R[i] = pkf(obj + 0x84 + u32(i) * 4), U[i] = pkf(obj + 0x90 + u32(i) * 4);
    const float c = std::cos(a), sn = std::sin(a);
    for (int i = 0; i < 3; i++) {
        wrf(obj + 0x84 + u32(i) * 4, R[i] * c + U[i] * sn);
        wrf(obj + 0x90 + u32(i) * 4, U[i] * c - R[i] * sn);
    }
}
// ai.evade: moves goal G (from P) off its line: a jink offset or a corkscrew; returns the roll round the nose to show
// (rolls only where `rolls`: a flight group's invisible leader just swerves, its fighters follow in formation)
float evadeGoal(Driven& d, const float P[3], float G[3], bool rolls) {
    Driven::Evade& e = d.ev;
    const double dt = e.lastStep < 0 ? 0.0 : std::clamp(s_clock - e.lastStep, 0.0, 0.1);
    e.lastStep = s_clock;
    e.active = e.style != 0 && (!e.whenAimed || s_clock < e.aimedUntil);
    if (!e.active) {  // (eases back onto its line)
        e.rollStart = -1;
        for (int i = 0; i < 2; i++) e.want[i] = 0;
    } else if (e.rollStart < 0 && s_clock >= e.nextJink) {
        const bool roll = rolls && (e.style == 2 || (e.style == 3 && rnd(e) < 0.25f));
        if (roll) {
            e.rollStart = s_clock;
            e.rollDir = rnd(e) < 0.5f ? -1.f : 1.f;
            e.want[0] = e.want[1] = 0;
            e.nextJink = s_clock + kRollTime / double(e.pace) + 0.3 + 0.5 * double(rnd(e));
        } else {  // (a swerve to the other side from the last, a bit up or down, held a short random time)
            const float side = e.want[0] > 0 ? -1.f : e.want[0] < 0 ? 1.f : (rnd(e) < 0.5f ? -1.f : 1.f);
            e.want[0] = side * e.size * (0.6f + 0.4f * rnd(e));
            e.want[1] = e.size * 0.5f * (2.f * rnd(e) - 1.f);
            e.nextJink = s_clock + (0.35 + 0.55 * double(rnd(e))) / double(e.pace);
        }
    }
    const float k = std::min(1.f, float(dt) * 5.f * e.pace);
    for (int i = 0; i < 2; i++) e.off[i] += (e.want[i] - e.off[i]) * k;
    float ox = e.off[0], oy = e.off[1], roll = 0;
    if (e.rollStart >= 0) {
        const float t = float((s_clock - e.rollStart) * double(e.pace) / kRollTime);
        if (t >= 1.f) e.rollStart = -1;
        else {  // (one turn of a corkscrew round its line, rolling with it)
            const float a = 2.f * kPi * t;
            ox += e.rollDir * e.size * 0.6f * std::sin(a);
            oy += e.size * 0.6f * (1.f - std::cos(a));
            roll = e.rollDir * a;
        }
    }
    if (ox == 0 && oy == 0) return roll;
    float D[3] = {G[0] - P[0], G[1] - P[1], G[2] - P[2]};
    const float dl = std::sqrt(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
    if (!(dl > 1.f)) return roll;
    for (float& v : D) v /= dl;
    float R[3] = {D[2], 0.f, -D[0]};  // (up x D: its line's right, level)
    float rl = std::sqrt(R[0] * R[0] + R[2] * R[2]);
    if (rl < 1e-3f) R[0] = 1, R[2] = 0, rl = 1;
    R[0] /= rl, R[2] /= rl;
    const float U[3] = {D[1] * R[2] - D[2] * R[1], D[2] * R[0] - D[0] * R[2], D[0] * R[1] - D[1] * R[0]};
    const float L = std::min(dl, float(kAhead));  // (the swerve as seen kAhead ahead: the same angle near or far)
    for (int i = 0; i < 3; i++) G[i] = P[i] + D[i] * L + R[i] * ox + U[i] * oy;
    return roll;
}
// the player's craft aiming at obj? (ai.state threat; ai.evade when = "aimed")
void threatCheck(Driven& d, u32 obj) {
    d.threat = false, d.threatDist = NAN, d.threatAim = NAN;
    const u32 craft = pk32(gaddr::kPlayer);
    if (!guestPtr(craft) || craft == obj || !playerFlying()) return;
    float D[3], N[3];
    for (int i = 0; i < 3; i++) D[i] = pkf(obj + 0xA8 + u32(i) * 4) - pkf(craft + 0xA8 + u32(i) * 4), N[i] = pkf(craft + 0x9C + u32(i) * 4);
    const float dl = std::sqrt(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
    if (!std::isfinite(dl)) return;
    d.threatDist = dl;
    const float cosA = dl > 1.f ? std::clamp((D[0] * N[0] + D[1] * N[1] + D[2] * N[2]) / dl, -1.f, 1.f) : 1.f;
    d.threatAim = std::acos(cosA) * 180.f / kPi;
    d.threat = dl < d.ev.range && cosA > d.ev.cone;
    if (d.threat) d.ev.aimedUntil = s_clock + kAimHold;
}  // OBJflock (a flight group, class 0x87): its guns are its members'

// one shot from every AI gun of obj (a flight group: of each member) through the gun's own fire function
// (fire(owner r3, gun r4), gun +0x90, as AiGunFire? calls it), the gun's target (+8) hidden for the call so the gun
// doesn't turn to it: the shot goes along the barrel, where Lua pointed the craft. 0 guns: none.
std::vector<u32> gunOwners(u32 obj) {
    if (pk32(obj + 0x80) == kFlockVt) return worldspawn::flockMembers(obj);
    return {obj};
}
}  // namespace

namespace {
int fireGuns(Ctx& c, u32 obj) {
    int n = 0;
    worldspawn::firingOnPurpose(true);  // (a held object's bolts let through, hle AiLaserBoltFire)
    for (const u32 o : gunOwners(obj))
        for (const guns::Gun& g : guns::list(o)) {
            if (g.ammo == 0) continue;  // (out of ammo)
            const GuestFn fn = lookupFn(pk32(g.addr + 0x90));
            if (!fn) continue;
            const u32 target = pk32(g.addr + 8);
            wr32(g.addr + 8, 0xFFFFFFFFu);
            ::rt::control::guestCall(c, fn, o, g.addr);
            wr32(g.addr + 8, target);
            n++;
        }
    worldspawn::firingOnPurpose(false);
    return n;
}

// the mover a move control steps, or 0 and why not
u32 moverOf(u32 ctl, u32 obj, std::string& why) {
    const u32 st = pk32(ctl + 8);
    const u32 mover = guestPtr(st) ? pk32(st + 4) : 0;
    if (!guestPtr(mover) || pk32(mover + 0x54) != obj) return why = kNoMover, 0u;
    if (pk16(mover + 0x58) & 4) return why = "a ground mover (walkers and tanks aren't taken yet)", 0u;
    return mover;
}
}  // namespace

bool step(Ctx& c) {
    if (s_driven.empty()) return false;
    const u32 ctl = c.r[3];
    const u32 obj = pk32(ctl);
    if (!guestPtr(obj)) return false;
    if (pk32(obj + 0x80) == kFlockVt) return false;  // (a flight group's leader has no mover: frame moves it)
    const auto it = s_driven.find(pk32(obj + 0x14));
    if (it == s_driven.end()) return false;
    Driven& d = it->second;
    std::string why;
    const u32 mover = moverOf(ctl, obj, why);
    if (!mover) {
        if (d.why != why) lua::log("ai: %08X can't be steered: %s (the game's AI keeps it)", pk32(obj + 0x14), why.c_str());
        d.why = why;
        return false;
    }
    d.why.clear();
    rollRows(obj, -d.ev.rollShown);  // (the game steers it as if it hadn't rolled)
    d.ev.rollShown = 0;
    float P[3], F[3];
    for (int i = 0; i < 3; i++) P[i] = pkf(obj + 0xA8 + u32(i) * 4), F[i] = pkf(obj + 0x9C + u32(i) * 4);
    if (!d.logged) {
        d.logged = true;
        d.cruise = pkf(obj + 0xC0);
        d.holdY = P[1];
        if (!std::isfinite(d.cruise) || d.cruise < 30.f || d.cruise > 2000.f) d.cruise = 120.f;
        lua::log("ai: %08X steered by Lua (%s): mover %08X vt %08X mode %u, cruise %.0f", pk32(obj + 0x14), d.mod.c_str(),
                 mover, pk32(mover + 0x74), pk32(pk32(ctl + 8) + 0xC), double(d.cruise));
    }
    // (no goal: straight and level. A point along the nose itself drifted with every small pitch, and two TIEs flew
    //  into the ground, 2026-12-06 log 06-11-58)
    const float flat = std::sqrt(F[0] * F[0] + F[2] * F[2]);
    float G[3] = {P[0] + (flat > 0.01f ? F[0] / flat : 0.f) * float(kAhead), d.holdY, P[2] + (flat > 0.01f ? F[2] / flat : 1.f) * float(kAhead)};
    if (d.hasGoal) G[0] = d.goal[0], G[1] = d.goal[1], G[2] = d.goal[2];
    const float roll = evadeGoal(d, P, G, true);
    const u32 pt = ::rt::control::guestScratch(c), out = pt + 0x10, arrived = pt + 0x20, mode = pt + 0x24;
    for (int i = 0; i < 3; i++) wrf(pt + u32(i) * 4, G[i]);
    wr32(arrived, 0), wr32(mode, 0);
    // AiSteerToPoint?(mover, own matrix, &point, &out, &arrived, 0, &mode; f1, f2): FollowPlayer's arguments
    Ctx after;
    ::rt::control::guestCall(
        c,
        [&](Ctx& t) {
            t.r[3] = mover, t.r[4] = obj + 0x84, t.r[5] = pt, t.r[6] = out, t.r[7] = arrived, t.r[8] = 0, t.r[9] = mode;
            t.f[1] = t.ps1[1] = s2d(rd32(GA(0x800997D4u) /* r2-0x524C */));
            t.f[2] = t.ps1[2] = s2d(rd32(GA(0x8009982Cu) /* r2-0x51F4 */));
        },
        gfn::AiSteerToPoint, &after);
    d.ahead = float(after.f[1]);
    // MtxOrthonormalize?(+0x84)
    ::rt::control::guestCall(c, gfn::MtxOrthonormalize, obj + 0x84);
    rollRows(obj, roll);  // (a barrel roll: round its nose, on top of the game's own bank)
    d.ev.rollShown = roll;
    // AiSetSpeed?(mover, +0x84; f1 target, f2 the mover's acceleration +0x18): speed +0xC0 and velocity +0xB4
    const float target = d.speed > 0 ? d.speed : d.cruise;
    ::rt::control::guestCall(c, gfn::AiSetSpeed, {mover, obj + 0x84}, {rsingle(double(target)), s2d(rd32(mover + 0x18))});
    // the object's vt+0x1C, as the flight group step ends
    const u32 vt = pk32(obj + 0x80);
    if (guestPtr(vt))
        if (GuestFn f = lookupFn(pk32(vt + 0x1C))) ::rt::control::guestCall(c, f, obj);
    d.steeredAt = s_clock;
    d.steps++;
    for (u32 i = 0; i < kBlock; i += 4) d.after[i / 4] = pk32(obj + 0x84 + i);
    return true;
}

void flockUpdate(Ctx& c) {
    const u32 flock = c.r[3];
    struct Kept { u32 obj, h, steps; u32 block[kBlock / 4]; };
    std::vector<Kept> kept;
    if (!s_driven.empty() && guestPtr(flock))
        if (const u32 arr = pk32(flock + 0x130); guestPtr(arr))
            for (u32 i = 0, n = pk16(flock + 0x12A); i < n && i < 32; i++) {
                const u32 m = pk32(arr + 4 * i);
                if (!guestPtr(m)) continue;
                const auto it = s_driven.find(pk32(m + 0x14));
                if (it == s_driven.end()) continue;
                Kept k{m, it->first, it->second.steps, {}};
                for (u32 j = 0; j < kBlock; j += 4) k.block[j / 4] = pk32(m + 0x84 + j);
                kept.push_back(k);
            }
    gfn::OBJflockUpdate_orig(c);
    for (const Kept& k : kept) {
        const auto it = s_driven.find(k.h);
        if (it == s_driven.end() || pk32(k.obj + 0x14) != k.h) continue;  // (let go or gone meanwhile)
        const u32* src = it->second.steps != k.steps ? it->second.after : k.block;  // (Lua's steer inside it wins)
        for (u32 j = 0; j < kBlock; j += 4) wr32(k.obj + 0x84 + j, src[j / 4]);
    }
}

// A flight group's invisible leader (OBJflock) has no mover: with no path it stays on its spot and its fighters circle
// it; on a path spline_path.cpp moves it and they follow in formation. A Lua-driven one is flown here like a craft:
// its nose turns toward the goal at most kFlockTurn a second, and it moves along the nose at its speed.
constexpr float kFlockTurn = 0.8f;    // rad/s
constexpr float kFlockCruise = 120.f; // its speed with none asked (its fighters' cruise is about 105)
void flyFlock(Driven& d, u32 obj, double dt) {
    if (dt <= 0 || dt > 0.25) return;
    float P[3], F[3];
    for (int i = 0; i < 3; i++) P[i] = pkf(obj + 0xA8 + u32(i) * 4), F[i] = pkf(obj + 0x9C + u32(i) * 4);
    float fl = std::sqrt(F[0] * F[0] + F[1] * F[1] + F[2] * F[2]);
    if (!(fl > 0.01f)) F[0] = 0, F[1] = 0, F[2] = 1, fl = 1;
    for (float& v : F) v /= fl;
    if (!d.logged) {
        d.logged = true;
        d.holdY = P[1];
        d.cruise = kFlockCruise;
        if (pk32(obj + 0x80) == kFlockVt)
            lua::log("ai: %08X (a flight group) steered by Lua (%s): its leader flies, its fighters follow", pk32(obj + 0x14), d.mod.c_str());
        else
            lua::log("ai: %08X steered by Lua (%s): no mover, flown directly", pk32(obj + 0x14), d.mod.c_str());
    }
    float G[3];
    if (d.hasGoal) G[0] = d.goal[0], G[1] = d.goal[1], G[2] = d.goal[2];
    else {
        const float flat = std::sqrt(F[0] * F[0] + F[2] * F[2]);
        G[0] = P[0] + (flat > 0.01f ? F[0] / flat : 0.f) * float(kAhead), G[1] = d.holdY;
        G[2] = P[2] + (flat > 0.01f ? F[2] / flat : 1.f) * float(kAhead);
    }
    evadeGoal(d, P, G, false);
    float D[3] = {G[0] - P[0], G[1] - P[1], G[2] - P[2]};
    const float dl = std::sqrt(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
    if (dl > 1.f) {
        for (float& v : D) v /= dl;
        const float cosA = std::clamp(F[0] * D[0] + F[1] * D[1] + F[2] * D[2], -1.f, 1.f);
        const float a = std::acos(cosA), step = kFlockTurn * float(dt);
        if (a > step) {  // (turn part of the way: rotate F toward D by `step` in their plane)
            float O[3] = {D[0] - F[0] * cosA, D[1] - F[1] * cosA, D[2] - F[2] * cosA};
            float ol = std::sqrt(O[0] * O[0] + O[1] * O[1] + O[2] * O[2]);
            if (ol < 1e-4f) O[0] = F[2], O[1] = 0, O[2] = -F[0], ol = std::sqrt(O[0] * O[0] + O[2] * O[2]) + 1e-6f;  // (straight behind: turn sideways)
            for (int i = 0; i < 3; i++) F[i] = F[i] * std::cos(step) + O[i] / ol * std::sin(step);
        } else {
            for (int i = 0; i < 3; i++) F[i] = D[i];
        }
    }
    d.ahead = dl * (F[0] * D[0] + F[1] * D[1] + F[2] * D[2]);
    const float speed = d.speed > 0 ? d.speed : d.cruise;
    for (int i = 0; i < 3; i++) P[i] += F[i] * speed * float(dt);
    // rows: +0x84 right = up x nose, +0x90 up, +0x9C nose (as AiFlockSteer's level-out 7FCE2550 builds them)
    float U[3] = {0, 1, 0};
    float R[3] = {U[1] * F[2] - U[2] * F[1], U[2] * F[0] - U[0] * F[2], U[0] * F[1] - U[1] * F[0]};
    float rl = std::sqrt(R[0] * R[0] + R[1] * R[1] + R[2] * R[2]);
    if (rl < 1e-3f) R[0] = 1, R[1] = 0, R[2] = 0, rl = 1;
    for (float& v : R) v /= rl;
    U[0] = F[1] * R[2] - F[2] * R[1], U[1] = F[2] * R[0] - F[0] * R[2], U[2] = F[0] * R[1] - F[1] * R[0];
    for (int i = 0; i < 3; i++) {
        wrf(obj + 0x84 + u32(i) * 4, R[i]), wrf(obj + 0x90 + u32(i) * 4, U[i]), wrf(obj + 0x9C + u32(i) * 4, F[i]);
        wrf(obj + 0xA8 + u32(i) * 4, P[i]), wrf(obj + 0xB4 + u32(i) * 4, F[i] * speed);
    }
    wrf(obj + 0xC0, speed);
    d.steeredAt = s_clock;
}

// handle -> object with the game's own HandleToObject 7FC0CCD8 (0: gone), every register put back
u32 handleToObject(Ctx& c, u32 h) {
    const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, h);
    return guestPtr(obj) ? obj : 0u;
}

std::mutex s_markMu;
std::vector<TargetMark> s_marks;  // (for the render thread)

// ai.attack (thread "RS TIE spawns", 2026-12-09): the game's own attack order, as script action A41 / A43 give it
// (ScriptSetTargets? 7FC92C88): the object's vt+0x54 (AiSetTarget? 7FCDCFB4 for every AI class, OBJflock::SetOrders?
// 7FCF49C0 for a flight group: engage distance 0 = it chases the target, its fighters get it too) with (obj, add r4,
// target handle r5); the first target replaces (unless `add`), the rest are added. Queued by Lua, given next frame.
struct AttackOrder {
    u32 who = 0;
    std::vector<u32> targets;  // handles; 0 = the player (its handle is read when the order is given); none: the order ends
    bool add = false;
    std::string mod;
};
std::vector<AttackOrder> s_attacks;

// the player's craft's handle now (player struct +0 = its object), 0 none
u32 playerHandle() {
    const u32 obj = pk32(gaddr::kPlayer);
    return guestPtr(obj) && obj >= 0x7E000000u ? pk32(obj + 0x14) : 0u;
}

// ai.clear_attack: a flight group's attack order ends as script action A41 without a target ends it, then its mover idles
// (mode 5, what world.spawn's groups start in): only then do its fighters follow a path or ai.set_patrol_point
void clearAttack(Ctx& c, u32 obj, const AttackOrder& o) {
    const u32 st = pk32(obj + 0x114);
    if (pk32(obj + 0x80) != kFlockVt || !guestPtr(st)) {
        lua::log("ai.clear_attack (%s): %08X is not a flight group", o.mod.c_str(), o.who);
        return;
    }
    if (pk16(obj + 0x12C) == 0) return;  // (no fighter left)
    ::rt::control::guestCall(c, gfn::OBJflock_ClearOrders, obj);
    wr32(st + 0xC, 5u);
    worldspawn::flockSteerAt(obj, pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0));
}

void attacksFrame(Ctx& c, bool inMission) {
    if (s_attacks.empty()) return;
    std::vector<AttackOrder> orders;
    orders.swap(s_attacks);
    if (!inMission) return;
    for (const AttackOrder& o : orders) {
        const u32 obj = handleToObject(c, o.who);
        if (!obj) { lua::log("ai.attack (%s): %08X is gone", o.mod.c_str(), o.who); continue; }
        if (o.targets.empty()) { clearAttack(c, obj, o); continue; }
        const u32 vt = pk32(obj + 0x80);
        const GuestFn f = guestPtr(vt) ? lookupFn(pk32(vt + 0x54)) : nullptr;
        if (!f) { lua::log("ai.attack (%s): %08X has no attack order (vt %08X)", o.mod.c_str(), o.who, vt); continue; }
        int given = 0;
        for (u32 t : o.targets) {
            const u32 h = t ? t : playerHandle();
            if (!h || h == o.who || !handleToObject(c, h)) continue;  // (a target that is gone is skipped, as A41 does)
            ::rt::control::guestCall(c, f, obj, (o.add || given > 0) ? 1u : 0u, h);
            given++;
        }
        if (!given) lua::log("ai.attack (%s): %08X: no target there", o.mod.c_str(), o.who);
    }
}

void targetsFrame(Ctx& c, bool inMission) {
    if (!inMission) {
        if (!s_targets.empty()) lua::log("ai: mission over, %zu target(s) gone with it", s_targets.size());
        s_targets.clear();
        std::lock_guard lk(s_markMu);
        s_marks.clear();
        return;
    }
    for (auto it = s_targets.begin(); it != s_targets.end();) {
        if (!it->handle) {  // (no object: a ground one sits on the ground below its spot, for its arrow and the brains)
            double y = 0;
            if (it->ground && worldspawn::groundHeight(c, it->pos[0], it->pos[2], y)) it->pos[1] = float(y);
            ++it;
            continue;
        }
        const u32 obj = handleToObject(c, it->handle);
        if (!obj || (it->obj && obj != it->obj)) {
            lua::log("ai: target %u (%08X)'s object is gone: kept, ai.revive_targets makes it again", it->id, it->handle);
            it->handle = 0, it->obj = 0, it->lost = true;
            ++it;
            continue;
        }
        it->obj = obj;
        if (it->ground) it->pos[1] = pkf(obj + 0xAC);  // (world.spawn ground = true put it on the ground)
        wr32(obj, pk32(obj) | 0x10u);
        ++it;
    }
    std::vector<TargetMark> marks;
    for (const Target& t : s_targets)
        marks.push_back({t.pos[0], t.pos[1], t.pos[2], t.yaw, t.name, t.side, t.obj != 0});
    std::lock_guard lk(s_markMu);
    s_marks = std::move(marks);
}

void frame(Ctx& c, bool inMission, double dt) {
    s_clock += dt;
    targetsFrame(c, inMission);
    attacksFrame(c, inMission);
    if (!inMission) s_autoFire.clear();
    for (auto it = s_autoFire.begin(); it != s_autoFire.end();) {
        const u32 obj = handleToObject(c, it->first);
        bool keep = obj != 0 && obj != pk32(gaddr::kPlayer);  // (gone, or the player's craft)
        if (keep && s_clock >= it->second.nextShot) {
            it->second.nextShot = s_clock + 1.0 / double(it->second.rate);
            keep = fireGuns(c, obj) > 0;
            if (!keep) lua::log("ai: %08X has no AI guns to fire", it->first);
        }
        it = keep ? std::next(it) : s_autoFire.erase(it);
    }
    if (s_driven.empty()) return;
    if (!inMission) {
        lua::log("ai: mission over, %zu Lua-driven craft let go", s_driven.size());
        s_driven.clear();  // (no ammo given back: the mission's objects are gone)
        return;
    }
    for (auto it = s_driven.begin(); it != s_driven.end();) {
        const u32 obj = handleToObject(c, it->first);
        if (!obj || (it->second.obj && obj != it->second.obj)) {
            lua::log("ai: %08X is gone", it->first);
            it = s_driven.erase(it);
            continue;
        }
        Driven& d = it->second;
        d.obj = obj;
        threatCheck(d, obj);
        // (a flight group's leader, and a craft whose AI step has no mover to steer, e.g. a world.spawn lander: flown here)
        if (d.why.empty() && d.steps == 0)  // (an AI state block +0x114 with no mover +4: a lone placed craft, a lander)
            if (const u32 st = pk32(obj + 0x114); guestPtr(st) && pk32(st + 4) == 0) d.why = kNoMover;
        // (not an asleep one: ai.park / world.set_asleep stop it where it is, 2026-12-06 16:49: a parked Lambda flew on in Play)
        if ((pk32(obj + 0x80) == kFlockVt || d.why.rfind(kNoMover, 0) == 0) && !worldspawn::asleep(obj)) flyFlock(d, obj, dt);
        if (d.firing && s_clock >= d.nextShot) {
            d.nextShot = s_clock + 1.0 / double(d.rate);
            if (fireGuns(c, obj) == 0) {
                d.firing = false;
                lua::log("ai: %08X has no AI guns to fire", it->first);
            }
        }
        if (s_clock - d.groundAt >= 0.1) {  // (every Lua-driven one, steered or not: 12:33 "no ground" while it couldn't be)
            d.groundAt = s_clock;
            double y = 0;
            d.ground = worldspawn::groundHeight(c, pkf(obj + 0xA8), pkf(obj + 0xB0), y) ? float(y) : NAN;
        }
        ++it;
    }
}

bool driven(u32 handle) { return s_driven.count(handle) != 0; }
void release(u32 handle) {
    if (const auto it = s_driven.find(handle); it != s_driven.end()) {
        s_driven.erase(it);
        lua::log("ai: %08X let go (parked)", handle);
    }
}

namespace detail {
std::vector<Target>& targets() { return s_targets; }
}  // namespace detail
std::vector<TargetMark> targetMarks() {
    std::lock_guard lk(s_markMu);
    return s_marks;
}
namespace detail {
u32 newTargetId() { return s_nextTarget++; }
void queueAttack(AttackOrder&& o) { s_attacks.push_back(std::move(o)); }
std::unordered_map<u32, Driven>& driven() { return s_driven; }
std::unordered_map<u32, AutoFire>& autoFire() { return s_autoFire; }
double clock() { return s_clock; }
float readF(u32 a) { return pkf(a); }
bool isPtr(u32 p) { return guestPtr(p); }
u32 read32(u32 a) { return pk32(a); }
}  // namespace detail
}  // namespace rt::aibrain

namespace rt {
// AiMoveStep? 7FCE54F8 (hooks.txt): every AI mover's step once a frame; Lua-driven crafts are steered by ai_brain.cpp
bool s_flockScaled = false;  // (hle_OBJflockUpdate: its members' steps already run scaled)
void hle_AiMoveStep(Ctx& c) {
    const u32 obj = (c.r[3] & 3) == 0 ? peekGuest32(c.r[3]) : 0;  // (control +0 = object)
    if (splinepath::drives(obj)) return;  // (a capital ship riding a path: the path moves it)
    // world.set_speed_scale (API 2.0 G8): the movers read the frame time from the global at r13-0x5028 (AiSetSpeed?,
    // AiApplyVelocity?, the object's vt+0x1C position step) and f1, so both run x k for this object's step only
    const float k = guestPtr(obj) && !s_flockScaled ? lua::player::speedScale(obj) : 1.f;  // (inside a scaled flight group: once)
    const u32 dtAt = gaddr::kGameFrameSeconds;  // (r13-0x5028)
    const u32 dtWas = k != 1.f ? rd32(dtAt) : 0;
    if (k != 1.f) {
        wr32(dtAt, d2s(rsingle(s2d(dtWas) * double(k))));
        c.f[1] = c.ps1[1] = rsingle(c.f[1] * double(k));
    }
    // ion stun in custom levels (API 2.0 G14, 2026-12-12): a stunned ship's AI no longer thinks, and its mover
    // kept turning toward a stale goal (Home One spun in place); in custom levels it drifts straight on instead: its
    // rows (+0x84..+0xA7) are put back after the step, so the step only carries it along its nose. Original levels keep
    // the game's own way; flight groups (OBJflock moves its fighters) and path riders (spline_path.cpp) have their own
    u32 rows[9] = {};
    bool keepRows = false;
    if (guestPtr(obj)) {
        const u32 sw = rd32(obj + 0x104);
        float stun;
        std::memcpy(&stun, &sw, 4);
        if (std::isfinite(stun) && stun > 0 && rd32(obj + 0x80) != aibrain::kFlockVt && !level::currentId().empty()) {
            keepRows = true;
            for (u32 i = 0; i < 9; i++) rows[i] = rd32(obj + 0x84 + 4 * i);
        }
    }
    if (!aibrain::step(c)) gfn::AiMoveStep_orig(c);
    if (keepRows)
        for (u32 i = 0; i < 9; i++) wr32(obj + 0x84 + 4 * i, rows[i]);
    if (k != 1.f) wr32(dtAt, dtWas);
}
// OBJflock::Update 7FCF16E4 (hooks.txt): it turns and moves its members itself, so a Lua-driven member kept circling its
// leader (2026-12-06, logs 05-54-22 and 06-05-05): what it does to that member is undone
// world.set_speed_scale on a flight group (API 2.0 G8): its whole update (it moves its members with the frame time at
// r13-0x5028, and steps its own mover through AiMoveStep) runs with the frame time x k
void hle_OBJflockUpdate(Ctx& c) {
    const u32 flock = c.r[3];
    float k = guestPtr(flock) ? lua::player::speedScale(flock) : 1.f;
    if (k == 1.f)
        for (const u32 m : worldspawn::flockMembers(flock))
            if (const float km = lua::player::speedScale(m); km != 1.f) {
                k = km;
                break;
            }
    if (k == 1.f || s_flockScaled) {
        aibrain::flockUpdate(c);
        return;
    }
    const u32 dtAt = gaddr::kGameFrameSeconds;  // (r13-0x5028)
    const u32 dtWas = rd32(dtAt);
    wr32(dtAt, d2s(rsingle(s2d(dtWas) * double(k))));
    s_flockScaled = true;
    aibrain::flockUpdate(c);
    s_flockScaled = false;
    wr32(dtAt, dtWas);
}
}  // namespace rt

// ---- Lua ----------------------------------------------------------------------------------------
// ai.control(h [, {speed}])   (again: drops its point) h: a handle (world.spawn, world.flock members' `handle`) or an object address
//                             (world.flock members' `object`). true, or false and why
// ai.release([h])             back to the game's AI (no h: every one this mod drives)
// ai.steer_to(h, x, y, z [, speed])   fly at this point (until the next call)
// ai.speed(h, s)              target speed (0 = its cruise)
// weapon.auto(h, on [, rate])     its guns fire along their barrels (where it points), rate shots a second (default 5);
//                             one that isn't Lua-driven too: the game flies it on
// ai.state(h)                 { driven, steering, why, x, y, z, speed, nose_x/y/z, ground, firing, goal_x/y/z, ahead } or nil
// ai.controlled()             { handle, ... }
// ai.target{x, y, z [, side, class, name, yaw, ground]} -> id   an invisible, not destroyable target (Lua, in bind);
// ai.remove_target(id or name); ai.find_target(name or id); ai.targets()
namespace rt::lua::aibrain {
namespace ab = rt::aibrain;
namespace {
// an object's address (world.flock members' `object`, world.spawned's `object`)?
bool isObject(u32 x) { return ab::detail::isPtr(x) && x >= 0x7E000000u; }
// a handle, or an object's address -> its handle (obj+0x14, as world.spawn's handles); checked by the next frame
u32 handleFrom(double v) {
    const u32 x = u32(int64_t(v));
    return isObject(x) ? ab::detail::read32(x + 0x14) : x;
}
const char* modNow() {
    const int m = currentMod();
    return m >= 0 ? modName(m) : "?";
}
}  // namespace

void reset() {
    if (!ab::detail::driven().empty()) log("ai: Lua reloaded, %zu Lua-driven craft let go", ab::detail::driven().size());
    ab::detail::driven().clear();
    ab::detail::autoFire().clear();
}

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("ai");
    t["control"] = [](double hv, sol::optional<sol::table> o) -> std::tuple<bool, std::string> {
        if (rt::level::currentId().empty()) return {false, "custom missions only"};
        const u32 x = u32(int64_t(hv));
        const u32 h = handleFrom(hv);
        if (h == 0xFFFFFFFFu || h == 0) return {false, "no such object"};
        ab::Driven& d = ab::detail::driven()[h];
        if (isObject(x)) d.obj = x;  // (a handle alone: the next frame finds its object, or drops it as gone)
        d.mod = modNow();
        d.hasGoal = false;  // (no point: straight and level at the height it has now)
        d.logged = false;
        if (o) d.speed = float(std::clamp((*o).get_or("speed", 0.0), 0.0, 2000.0));
        log("ai.control(%08X) by %s", h, d.mod.c_str());
        return {true, ""};
    };
    t["release"] = [](sol::optional<double> hv) {
        auto& m = ab::detail::driven();
        if (!hv) {
            const std::string me = modNow();
            for (auto it = m.begin(); it != m.end();) {
                if (it->second.mod != me) { ++it; continue; }
                it = m.erase(it);
            }
            return true;
        }
        const u32 h = handleFrom(*hv);
        if (const auto it = m.find(h); it != m.end()) {
            m.erase(it);
            log("ai.release(%08X)", h);
        }
        return true;
    };
    t["steer_to"] = [](double hv, double x, double y, double z, sol::optional<double> sp) -> std::tuple<bool, std::string> {
        auto& m = ab::detail::driven();
        const auto it = m.find(handleFrom(hv));
        if (it == m.end()) return {false, "not Lua-driven (ai.control first)"};
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return {false, "not a point"};
        it->second.hasGoal = true;
        it->second.goal[0] = float(x), it->second.goal[1] = float(y), it->second.goal[2] = float(z);
        if (sp) it->second.speed = float(std::clamp(*sp, 0.0, 2000.0));
        return {true, ""};
    };
    ::rt::lua::apiTable(t.lua_state(), "weapon")["auto"] = [](double hv, bool on, sol::optional<double> rate) -> std::tuple<bool, std::string> {
        auto& m = ab::detail::driven();
        const u32 h = handleFrom(hv);
        const auto it = m.find(h);
        auto& guns = ab::detail::autoFire();
        if (it == m.end()) {  // (not Lua-driven: only its guns)
            if (!on) return guns.erase(h), std::tuple<bool, std::string>{true, ""};
            if (rt::level::currentId().empty()) return {false, "custom missions only"};
            if (h == 0xFFFFFFFFu || h == 0) return {false, "no such object"};
            ab::AutoFire& a = guns[h];
            a.mod = modNow();
            if (rate) a.rate = float(std::clamp(*rate, 0.5, 30.0));
            return {true, ""};
        }
        guns.erase(h);
        if (on && !it->second.firing) it->second.nextShot = 0;
        it->second.firing = on;
        if (rate) it->second.rate = float(std::clamp(*rate, 0.5, 30.0));
        return {true, ""};
    };
    // ai.evade(h, style [, {when, size, pace, range, cone}]): style "jink" / "roll" / "both" / false (off)
    t["evade"] = [](double hv, sol::object style, sol::optional<sol::table> o) -> std::tuple<bool, std::string> {
        auto& m = ab::detail::driven();
        const auto it = m.find(handleFrom(hv));
        if (it == m.end()) return {false, "not Lua-driven (ai.control first)"};
        auto& e = it->second.ev;
        int st = 0;
        if (style.is<std::string>()) {
            const std::string v = style.as<std::string>();
            st = v == "jink" ? 1 : v == "roll" ? 2 : v == "both" ? 3 : -1;
            if (st < 0) return {false, "style is \"jink\", \"roll\", \"both\" or false"};
        } else if (style.is<bool>() && style.as<bool>()) {
            st = 3;
        }
        e.style = st;
        e.seed = it->first * 2654435761u + 1u;
        if (o) {
            const std::string when = (*o).get_or<std::string>("when", e.whenAimed ? "aimed" : "always");
            if (when != "aimed" && when != "always") return {false, "when is \"always\" or \"aimed\""};
            e.whenAimed = when == "aimed";
            e.size = float(std::clamp((*o).get_or("size", double(e.size)), 0.0, 1000.0));
            e.pace = float(std::clamp((*o).get_or("pace", double(e.pace)), 0.2, 4.0));
            e.range = float(std::clamp((*o).get_or("range", double(e.range)), 50.0, 20000.0));
            const double cone = std::clamp((*o).get_or("cone", std::acos(double(e.cone)) * 180.0 / 3.14159265358979), 1.0, 90.0);
            e.cone = float(std::cos(cone * 3.14159265358979 / 180.0));
        }
        log("ai.evade(%08X): %s%s", it->first, st == 0 ? "off" : st == 1 ? "jinks" : st == 2 ? "barrel rolls" : "jinks and rolls",
            st && e.whenAimed ? " while aimed at" : "");
        return {true, ""};
    };
    t["speed"] = [](double hv, double s) -> std::tuple<bool, std::string> {
        auto& m = ab::detail::driven();
        const auto it = m.find(handleFrom(hv));
        if (it == m.end()) return {false, "not Lua-driven (ai.control first)"};
        it->second.speed = float(std::clamp(s, 0.0, 2000.0));
        return {true, ""};
    };
    t["state"] = [](double hv, sol::this_state s) -> sol::object {
        const u32 x = u32(int64_t(hv));
        const u32 h = handleFrom(hv);
        const auto& m = ab::detail::driven();
        const auto it = m.find(h);
        const u32 obj = it != m.end() && it->second.obj ? it->second.obj : isObject(x) ? x : 0u;
        if (!obj) return sol::make_object(s, sol::lua_nil);
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        o["handle"] = double(h);
        o["x"] = double(ab::detail::readF(obj + 0xA8));
        o["y"] = double(ab::detail::readF(obj + 0xAC));
        o["z"] = double(ab::detail::readF(obj + 0xB0));
        o["speed"] = double(ab::detail::readF(obj + 0xC0));
        o["nose_x"] = double(ab::detail::readF(obj + 0x9C));
        o["nose_y"] = double(ab::detail::readF(obj + 0xA0));
        o["nose_z"] = double(ab::detail::readF(obj + 0xA4));
        o["driven"] = it != m.end();
        if (it != m.end()) {
            const ab::Driven& d = it->second;
            o["steering"] = d.steeredAt >= 0 && ab::detail::clock() - d.steeredAt < 0.5;
            if (!d.why.empty()) o["why"] = d.why;
            if (d.hasGoal) o["goal_x"] = double(d.goal[0]), o["goal_y"] = double(d.goal[1]), o["goal_z"] = double(d.goal[2]);
            o["ahead"] = double(d.ahead);
            o["mod"] = d.mod;
            o["firing"] = d.firing;
            o["game_fire"] = !::rt::lua::player::weaponsOff(it->first, ::rt::lua::player::kFireLaser);  // (world.set_weapons_on)
            if (std::isfinite(d.ground)) o["ground"] = double(d.ground);
            static const char* const kStyle[] = {nullptr, "jink", "roll", "both"};
            if (d.ev.style) o["evade"] = kStyle[d.ev.style];
            o["evading"] = d.ev.active;
            o["rolling"] = d.ev.rollStart >= 0;
            o["threat"] = d.threat;
            if (std::isfinite(d.threatDist)) o["threat_dist"] = double(d.threatDist);
            if (std::isfinite(d.threatAim)) o["threat_aim"] = double(d.threatAim);
        }
        return sol::make_object(s, o);
    };
    // targets: the C++ half (the list survives Ctrl+R; ai.target / ai.remove_target are Lua, below)
    t["_target_new"] = [](double x, double y, double z, const std::string& side, double cls, const std::string& name,
                          double yaw, bool ground) {
        ab::Target tg;
        tg.id = ab::detail::newTargetId();
        tg.pos[0] = float(x), tg.pos[1] = float(y), tg.pos[2] = float(z);
        tg.side = side, tg.cls = u32(cls), tg.mod = modNow();
        tg.name = name, tg.yaw = float(yaw), tg.ground = ground;
        ab::detail::targets().push_back(tg);
        return double(tg.id);
    };
    t["_target_made"] = [](double id, double h) {  // false: removed while being made (the caller despawns it)
        for (ab::Target& tg : ab::detail::targets())
            if (tg.id == u32(id)) {
                tg.handle = u32(int64_t(h)), tg.lost = false;
                log("ai.target %u%s%s: %08X (class %02X, %s) at %.0f %.0f %.0f, yaw %.0f%s", tg.id,
                    tg.name.empty() ? "" : " ", tg.name.c_str(), tg.handle, tg.cls, tg.side.c_str(), double(tg.pos[0]),
                    double(tg.pos[1]), double(tg.pos[2]), double(tg.yaw), tg.ground ? ", on the ground" : "");
                return true;
            }
        return false;
    };
    t["_target_park"] = [](double id) {  // (made in the editor: no object until a play test, ai.revive_targets)
        for (ab::Target& tg : ab::detail::targets())
            if (tg.id == u32(id)) tg.lost = true;
    };
    t["_target_drop"] = [](double id) -> double {  // its handle (0: not made yet), woken so its removal runs
        auto& v = ab::detail::targets();
        for (auto it = v.begin(); it != v.end(); ++it)
            if (it->id == u32(id)) {
                const u32 h = it->handle;
                if (it->obj && ab::detail::isPtr(it->obj) && ab::detail::read32(it->obj + 0x14) == h)
                    wr32(it->obj, ab::detail::read32(it->obj) & ~0x10u);
                v.erase(it);
                return double(h);
            }
        return -1;
    };
    t["targets"] = [](sol::this_state s) {
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        int i = 1;
        for (const ab::Target& tg : ab::detail::targets()) {
            sol::table e = lv.create_table();
            e["id"] = double(tg.id), e["x"] = double(tg.pos[0]), e["y"] = double(tg.pos[1]), e["z"] = double(tg.pos[2]);
            e["side"] = tg.side, e["class"] = double(tg.cls), e["mod"] = tg.mod;
            e["yaw"] = double(tg.yaw), e["ground"] = tg.ground, e["lost"] = tg.lost;
            if (!tg.name.empty()) e["name"] = tg.name;
            if (tg.handle) e["handle"] = double(tg.handle);
            e["ready"] = tg.obj != 0;
            o[i++] = e;
        }
        return o;
    };
    lua.script(R"lua(
-- ai.target{x, y, z [, side] [, class] [, name] [, yaw] [, ground]} -> id, or nil and why. An invisible target the
-- game's AI treats as an object of `side` ("rebel" default: the Empire's craft go for it; "imperial": the Rebels').
-- Not destroyable; stays until ai.remove_target(id or name) or the mission's end. `class`: the object it is made of
-- (default 0x4B, a Rebel tripod gun). `name`: unique, for ai.find_target and trigger zones' target. `yaw`: its
-- facing in degrees (a landing craft lines up with it). `ground`: true stands it on the ground below x, z (its y then
-- follows the ground).
function ai.target(t)
    t = t or {}
    if not (tonumber(t.x) and tonumber(t.y) and tonumber(t.z)) then return nil, "x, y and z are needed" end
    local side, cls, name = t.side or "rebel", t.class or 0x4B, t.name and tostring(t.name) or ""
    if name ~= "" and ai.find_target(name) then return nil, "a target named " .. name .. " already exists" end
    local yaw = tonumber(t.yaw) or 0
    local id = ai._target_new(t.x, t.y, t.z, side, cls, name, yaw, t.ground == true)
    -- (in the editor's edit mode no object yet: one made now would become part of the level's layout at Play and come
    --  back visible at STOP. The arrow shows it; a play test makes its object: ai.revive_targets)
    if level and level.mode and level.mode() == "edit" and not player.exists() and not editor.is_scene_playing() then
        ai._target_park(id)
        return id
    end
    local ok, why = world.spawn {
        class = cls, x = t.x, y = t.y, z = t.z, yaw = yaw, ground = t.ground == true, act = true, free = true,
        done = function(h, w)
            if not h then ai._target_drop(id) log("ai.target " .. id .. ": " .. tostring(w)) return end
            if not ai._target_made(id, h) then world.despawn(h) return end
            world.set_team(h, side)
        end,
    }
    if not ok then ai._target_drop(id) return nil, why end
    return id
end
-- ai.find_target(name or id) -> the target's ai.targets() entry, or nil
function ai.find_target(key)
    for _, e in ipairs(ai.targets()) do
        if e.id == key or (e.name ~= nil and e.name == key) then return e end
    end
end
-- ai.remove_target(id or name) -> true, or false and why
function ai.remove_target(id)
    if type(id) == "string" then
        local e = ai.find_target(id)
        if not e then return false, "no such target" end
        id = e.id
    end
    local h = ai._target_drop(id)
    if h < 0 then return false, "no such target" end
    if h > 0 then world.despawn(h) end
    return true
end
-- ai.move_target(name or id, {x, z [, y] [, yaw]}) -> true, or false and why: moved (made again there, same name, side,
-- class and ground; a new id)
function ai.move_target(key, to)
    local e = ai.find_target(key)
    if not e then return false, "no such target" end
    to = to or {}
    ai.remove_target(e.id)
    local id, why = ai.target { x = to.x or e.x, y = to.y or e.y, z = to.z or e.z, yaw = to.yaw or e.yaw, name = e.name,
                                side = e.side, class = e.class, ground = e.ground }
    return id ~= nil, why
end
-- ai.revive_targets(): targets whose object went (a play test's STOP makes the placed objects again) get a new one.
-- The level scripts call it once a second
local reviving = {}
function ai.revive_targets()
    for _, e in ipairs(ai.targets()) do
        if e.lost and not reviving[e.id] then
            reviving[e.id] = true
            local id = e.id
            world.spawn {
                class = e.class, x = e.x, y = e.y, z = e.z, yaw = e.yaw, ground = e.ground, act = true, free = true,
                done = function(h, w)
                    reviving[id] = nil
                    if not h then log("ai.revive_targets " .. id .. ": " .. tostring(w)) return end
                    if not ai._target_made(id, h) then world.despawn(h) return end
                    world.set_team(h, e.side)
                end,
            }
        end
    end
end
)lua");
    // ai.attack(h, targets [, add]): the game's own attack order (script action A41; add = true: A43, kept with the old
    // ones). targets: "player", a handle / object address, or a list of them (up to 20). Any mission (a mod asks for it).
    t["attack"] = [](double hv, sol::object tg, sol::optional<bool> add) -> std::tuple<bool, std::string> {
        const u32 h = handleFrom(hv);
        if (h == 0 || h == 0xFFFFFFFFu) return {false, "no such object"};
        ab::AttackOrder o;
        o.who = h, o.add = add.value_or(false), o.mod = modNow();
        auto one = [&](const sol::object& v) -> bool {
            if (v.is<std::string>()) {
                if (v.as<std::string>() != "player") return false;
                o.targets.push_back(0);
            } else if (v.is<double>()) {
                const u32 th = handleFrom(v.as<double>());
                if (th == 0 || th == 0xFFFFFFFFu) return false;
                o.targets.push_back(th);
            } else return false;
            return true;
        };
        if (tg.is<sol::table>()) {
            for (auto& [k, v] : tg.as<sol::table>())
                if (o.targets.size() < 20 && !one(v)) return {false, "a target is not \"player\" or a handle"};
        } else if (!one(tg)) return {false, "target: \"player\", a handle, or a list of them"};
        if (o.targets.empty()) return {false, "no targets"};
        ab::detail::queueAttack(std::move(o));
        return {true, ""};
    };
    // ai.clear_attack(h): the flight group's attack order ends (next frame); it follows its path or its patrol point again
    t["clear_attack"] = [](double hv) -> std::tuple<bool, std::string> {
        ab::AttackOrder o;
        o.who = handleFrom(hv), o.mod = modNow();
        if (o.who == 0 || o.who == 0xFFFFFFFFu) return {false, "no such object"};
        ab::detail::queueAttack(std::move(o));
        return {true, ""};
    };
    // ai.set_patrol_point(h, {x, y, z}): where the fighters of a flight group without an attack order fly. The game draws
    // a new point near the group about 5 s after the last call
    t["set_patrol_point"] = [](double hv, const sol::table& p) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::spawnedObject(handleFrom(hv));
        if (!guestPtr(obj) || pk32(obj + 0x80) != ab::kFlockVt) return {false, "not a flight group (or it is gone)"};
        const double x = p.get_or("x", NAN), y = p.get_or("y", NAN), z = p.get_or("z", NAN);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return {false, "not a point"};
        ::rt::worldspawn::flockSteerAt(obj, x, y, z);
        return {true, ""};
    };
    t["controlled"] = [](sol::this_state s) {
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        int i = 1;
        for (const auto& [h, d] : ab::detail::driven()) o[i++] = double(h);
        return o;
    };
}
}  // namespace rt::lua::aibrain
