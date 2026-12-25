// Turrets under Lua control: see turret.h (and LUA-API.md "Turrets").
#include "turret.h"
#include "control.h"
#include "lua_core.h"
#include "world_spawn.h"
#include "custom_mission.h"

#include "object_track.h"
#include "guns.h"
#include "objects.h"
#include "weapon_models.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace rt::turret {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kTiltRate = 90.0 * kDeg;  // the game's own tilt speed (90 deg/s)
constexpr double kSeenFor = 1.0;           // seconds: a turret whose update didn't run for this long is gone

// fields of a turret (OBJturret, set up by TurretInit? 7FD8E1F0; read by TurretUpdate 7FCF87B8)
constexpr u32 kTarget = 0x18C;          // the handle it aims at (0xFFFFFFFF none)
constexpr u32 kEase = 0x104;            // > 0: no aiming, the tilt eases back to 0 (hit / stunned?)
constexpr u32 kModel = 0xC8;            // its model handle
constexpr u32 kMatrix = 0x84;           // its turn (rows right +0x84, up +0x90, nose +0x9C), place +0xA8
constexpr u32 kTurn = 0x244, kTilt = 0x248;             // the gun's angles (radians)
constexpr u32 kTurnRate = 0x24C;                         // radians a second
constexpr u32 kTurnMin = 0x250, kTurnMax = 0x254;        // both 0: turns all the way round
constexpr u32 kTiltMin = 0x258, kTiltMax = 0x25C;        // both 0: 0 .. 90 deg
constexpr u32 kPivotRight = 0x268, kPivotUp = 0x26C;    // the gun's pivot, from its place
constexpr u32 kGunNode = 0x288;                          // the model node the game aims from (-1 none)
constexpr u32 kNodeMatrix = 0x28C;                       // that node's matrix (the game's own scratch; rows +0, +0xC, +0x18, place +0x24)
constexpr u32 kAppliedTurn = 0x2D4, kAppliedTilt = 0x2D8;  // the angles the model shows
constexpr u32 kDestroyed = 0x2D0;                        // u8: a wreck (TurretSetDestroyed? 7FCF9774): its update only runs the guns

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Seen {
    u32 obj, vt;
    double at;
};
std::vector<Seen> s_seen;

struct Control {
    u32 obj, vt;
    enum Mode { Angles, Point, Object } mode = Angles;
    double turn = 0, tilt = 0;   // Angles: where to (radians)
    double point[3] = {};        // Point
    u32 target = 0, targetVt = 0;  // Object: followed by its place (+0xA8)
    double turnRate = -1, tiltRate = -1;  // radians a second; < 0 the game's own, 0 at once
    bool autoFire = false;
    bool applyOnce = true;  // the model shows the angles even if they never change (a new turret shows its rest pose)
    bool byHold = false;    // the held turret's own control (level, no target): goes when it is let go
};
std::vector<Control> s_controls;
struct Fire {
    u32 obj;
    int shots;  // weapon.fire: every gun this many times at its next update
};
std::vector<Fire> s_fires;

Control* control(u32 obj) {
    for (Control& k : s_controls)
        if (k.obj == obj) return &k;
    return nullptr;
}
bool alive(u32 obj, u32 vt) { return guestPtr(obj) && pk32(obj + 0x80) == vt && !(pk32(obj) & 2u); }

struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 rdv(u32 a) { return {pkf(a), pkf(a + 4), pkf(a + 8)}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 add(V3 a, V3 b, double k) { return {a.x + b.x * k, a.y + b.y * k, a.z + b.z * k}; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 flat(V3 v, V3 n) { return add(v, n, -dot(v, n)); }  // v without its part along n (n unit)

// Angles that point the gun at `at` (world), in the game's own sense (TurretUpdate's: the turn grows when the target
// is round the turret's up from the gun's nose; the tilt grows when the target is above). As the game does, from the
// gun node (+0x288): it shows the angles the model was last given (+0x2D4 / +0x2D8), so the turn steps from there.
// The Hoth guns' gun node is their turn node (+0x280; the tilt is in node +0x284): their tilt is the target's height
// angle seen from it. A gun node of its own (the Death Star turret's) has the tilt in it: the tilt steps too.
// No gun node: the turret's own matrix (turn 0 = its nose).
constexpr u32 kTurnNode = 0x280;
void aimAt(Ctx& c, u32 obj, V3 at, double& turn, double& tilt) {
    const V3 right = rdv(obj + kMatrix), up = rdv(obj + kMatrix + 0xC), nose = rdv(obj + kMatrix + 0x18);
    V3 pivot = rdv(obj + 0xA8);
    pivot = add(pivot, right, pkf(obj + kPivotRight));
    pivot = add(pivot, up, pkf(obj + kPivotUp));
    const V3 d = sub(at, pivot);
    auto height = [&](V3 u) {
        const V3 h = flat(d, u);
        return std::atan2(dot(d, u), std::sqrt(std::max(0.0, dot(h, h))));
    };
    const u32 node = pk32(obj + kGunNode);
    if (int32_t(node) >= 0 && pk32(obj + kModel)) {
        ::rt::control::guestCall(c, gfn::ModelNodeMatrix, obj + kNodeMatrix, pk32(obj + kModel), obj + kMatrix, node);
        const V3 gNose = rdv(obj + kNodeMatrix + 0x18), gUp = rdv(obj + kNodeMatrix + 0xC);
        const V3 a = flat(gNose, up), b = flat(d, up);
        if (dot(a, a) > 1e-9 && dot(b, b) > 1e-9) turn = pkf(obj + kAppliedTurn) + std::atan2(dot(cross(a, b), up), dot(a, b));
        tilt = height(gUp) + (node != pk32(obj + kTurnNode) ? pkf(obj + kAppliedTilt) : 0.0);
        return;
    }
    turn = std::atan2(dot(d, right), dot(d, nose));
    tilt = height(up);
}

double wrapPi(double a) {
    a = std::fmod(a + kPi, 2 * kPi);
    return (a < 0 ? a + 2 * kPi : a) - kPi;
}
// as the game keeps them: free turn wraps round, limits clamp; tilt 0..90 deg without limits
void limit(u32 obj, double& turn, double& tilt) {
    const double t0 = pkf(obj + kTurnMin), t1 = pkf(obj + kTurnMax);
    turn = (t0 == 0 && t1 == 0) ? wrapPi(turn) : std::clamp(turn, std::min(t0, t1), std::max(t0, t1));
    const double l0 = pkf(obj + kTiltMin), l1 = pkf(obj + kTiltMax);
    tilt = (l0 == 0 && l1 == 0) ? std::clamp(tilt, 0.0, kPi / 2) : std::clamp(tilt, std::min(l0, l1), std::max(l0, l1));
}
double stepTo(double from, double to, double rate, double dt, bool wraps) {
    double d = to - from;
    if (wraps) d = wrapPi(d);
    if (rate > 0) d = std::clamp(d, -rate * dt, rate * dt);
    return from + d;
}

// Custom levels only (cmission::running: the level reads 99; the original levels keep the game's aim): a gun that turns
// all the way round (turn limits both 0) whose target is more than 90 deg round from where it faces turns toward it
// from the turret's own body, at its turn speed. The game turns it from the gun node's nose (aimAt), which has no
// sideways part once the gun has tilted up to 90 deg: an OBJsdSmallGun on a hard point pointed straight up for good
// once its target passed behind it (2026-12-16). It also turns while the gun points up (tilt over 85 deg) until it
// faces the target; then the game's own aim takes over. While it turns, the game's update runs keeping our turn
// (updateKeeping): with the gun pointing up its own turn was the same 47.85 deg every frame.
bool turnRound(Ctx& c, u32 obj, double dt) {
    if (pkf(obj + kTurnMin) != 0 || pkf(obj + kTurnMax) != 0 || s32(pk32(obj + kEase)) > 0) return false;
    const u32 th = pk32(obj + kTarget), node = pk32(obj + kGunNode);
    if (!th || th == 0xFFFFFFFFu || int32_t(node) < 0 || !pk32(obj + kModel)) return false;
    const u32 t = rt::worldspawn::anyObject(double(th));
    if (!t || t == obj) return false;
    const V3 up = rdv(obj + kMatrix + 0xC);
    const V3 b = flat(sub(rdv(t + 0xA8), rdv(obj + 0xA8)), up);
    ::rt::control::guestCall(c, gfn::ModelNodeMatrix, obj + kNodeMatrix, pk32(obj + kModel), obj + kMatrix, node);
    // where the gun faces, flat: its nose's flat part, minus its up's (tilted by a: cos a and -sin a times the same way,
    // so their difference never vanishes, even pointing straight up)
    const V3 a = sub(flat(rdv(obj + kNodeMatrix + 0x18), up), flat(rdv(obj + kNodeMatrix + 0xC), up));
    if (dot(a, a) < 1e-9 || dot(b, b) < 1e-9) return false;
    const double off = std::atan2(dot(cross(a, b), up), dot(a, b));  // (the game's sense, as aimAt)
    // (behind it; or round it while the gun still points up, where the game can't turn it)
    if (!(std::fabs(off) > kPi / 2 || (std::fabs(off) > 2 * kDeg && pkf(obj + kTilt) > 85 * kDeg))) return false;
    const double at = pkf(obj + kAppliedTurn), rate = pkf(obj + kTurnRate);
    if (!std::isfinite(at) || std::fabs(at) > 100) return false;
    wrf(obj + kTurn, wrapPi(stepTo(at, at + off, std::isfinite(rate) && rate > 0 ? rate : kPi, dt, true)));
    return true;
}
// the game's update keeping the angles we gave it: it runs with no target (it turns the model, runs the guns), its
// target and ease back after (Lua control, turnRound)
void updateKeeping(Ctx& c, u32 obj) {
    const u32 target = pk32(obj + kTarget), ease = pk32(obj + kEase);
    wr32(obj + kTarget, 0xFFFFFFFFu), wr32(obj + kEase, 0);
    gfn::TurretUpdate_orig(c);
    if (pk32(obj + kTarget) == 0xFFFFFFFFu) wr32(obj + kTarget, target);
    if (pk32(obj + kEase) == 0) wr32(obj + kEase, ease);
}

void seen(u32 obj) {
    const double t = now();
    const u32 vt = pk32(obj + 0x80);
    for (Seen& s : s_seen)
        if (s.obj == obj) {
            s.vt = vt, s.at = t;
            return;
        }
    std::erase_if(s_seen, [&](const Seen& s) { return t - s.at > kSeenFor; });
    s_seen.push_back({obj, vt, t});
}
}  // namespace

// one world.spawn made of a turret class: asleep ones (the level editor places them frozen) never run their update,
// so they are never seen (2026-12-03: turret_test only found the turrets it spawned itself)
bool spawnedTurret(u32 obj) {
    const int cls = rt::worldspawn::spawnedClass(obj);
    return cls >= 0 && rt::objects::classGroup(u32(cls)) == "gunturret";
}
bool isTurret(u32 obj) {
    const double t = now();
    return std::any_of(s_seen.begin(), s_seen.end(), [&](const Seen& s) { return s.obj == obj && t - s.at <= kSeenFor && alive(obj, s.vt); }) ||
           spawnedTurret(obj);
}
bool holdsFire(u32 obj) {
    const Control* k = control(obj);
    return k && !k->autoFire;
}
bool firesAtWill(u32 obj) {
    const Control* k = control(obj);
    return k && k->autoFire;
}

namespace {
// the turret whose matrix rows are unit while its update runs (see turret.h rowScale), and their real lengths
u32 s_unitObj = 0;
float s_unitLen[3] = {1, 1, 1};
// unit rows for the update's length, the scale put back after (every return of update)
struct UnitRows {
    u32 obj = 0;
    explicit UnitRows(u32 o) {
        float len[3];
        bool scaled = false;
        for (u32 r = 0; r < 3; r++) {
            const V3 v = rdv(o + kMatrix + 12 * r);
            len[r] = float(std::sqrt(dot(v, v)));
            if (!std::isfinite(len[r]) || len[r] < 1e-4f) return;
            scaled = scaled || std::fabs(len[r] - 1.f) > 1e-3f;
        }
        if (!scaled || s_unitObj) return;
        obj = s_unitObj = o;
        for (u32 r = 0; r < 3; r++) {
            s_unitLen[r] = len[r];
            for (u32 k = 0; k < 3; k++) wrf(o + kMatrix + 12 * r + 4 * k, pkf(o + kMatrix + 12 * r + 4 * k) / len[r]);
        }
    }
    ~UnitRows() {
        if (!obj) return;
        for (u32 r = 0; r < 3; r++)
            for (u32 k = 0; k < 3; k++) wrf(obj + kMatrix + 12 * r + 4 * k, pkf(obj + kMatrix + 12 * r + 4 * k) * s_unitLen[r]);
        s_unitObj = 0;
    }
    UnitRows(const UnitRows&) = delete;
    UnitRows& operator=(const UnitRows&) = delete;
};
// A skinned turret aims from its skin's first muzzle: the game measures the gun's angles from its pivot (its place plus
// +0x268 right / +0x26C up, as aimAt), the host's own gun near the ground; a tall or scaled skin's barrels sit far above
// it and their bolts passed over a craft level with them (BUGS-AND-FIXES 2.156). For the update's length the pivot's up
// offset is the muzzle's height (along the turret's up; turn, lead and limits stay the game's), put back after.
struct MuzzlePivot {
    u32 obj = 0;
    float up = 0;
    explicit MuzzlePivot(u32 o) {
        float m[12];
        if (rd8(o + kDestroyed) || !rt::wmodels::skinHasMuzzles(o) || !rt::wmodels::skinMuzzleAt(o, 0, m)) return;
        const V3 right = rdv(o + kMatrix), upv = rdv(o + kMatrix + 0xC);
        const double l = std::sqrt(dot(upv, upv));
        if (!(l > 1e-4)) return;
        const V3 u = {upv.x / l, upv.y / l, upv.z / l};
        V3 pivot = add(rdv(o + 0xA8), right, pkf(o + kPivotRight) / std::max(1e-4, std::sqrt(dot(right, right))));
        pivot = add(pivot, u, pkf(o + kPivotUp));
        const double dh = dot(sub({m[9], m[10], m[11]}, pivot), u);
        if (!std::isfinite(dh) || std::fabs(dh) < 0.5) return;
        obj = o, up = pkf(o + kPivotUp);
        wrf(o + kPivotUp, float(up + dh));
    }
    ~MuzzlePivot() {
        if (obj) wrf(obj + kPivotUp, up);
    }
    MuzzlePivot(const MuzzlePivot&) = delete;
    MuzzlePivot& operator=(const MuzzlePivot&) = delete;
};
}  // namespace
float rowScale(u32 obj, int r) { return obj && obj == s_unitObj && r >= 0 && r < 3 ? s_unitLen[r] : 1.f; }

// shots Lua asked for: every gun once (AiGunFire's own body: its hold would stop them)
void fireQueued(Ctx& c, u32 obj) {
    rt::worldspawn::firingOnPurpose(true);  // (a held turret's lasers let them through)
    for (Fire& f : s_fires)
        if (f.obj == obj)
            for (; f.shots > 0; f.shots--)
                for (const guns::Gun& gun : guns::list(obj)) {
                    if (gun.ammo == 0) continue;
                    ::rt::control::guestCall(c, gfn::AiGunFire_orig, gun.addr);
                }
    std::erase_if(s_fires, [&](const Fire& f) { return f.obj == obj; });
    rt::worldspawn::firingOnPurpose(false);
}

// TurretUpdate 0x7FCF87B8 (hle, hooks.txt; obj r3): see turret.h
void update(Ctx& c) {
    const u32 obj = c.r[3];
    seen(obj);
    const UnitRows unit(obj);  // (a scaled turret aims with unit rows; its scale back after)
    const MuzzlePivot muzzle(obj);  // (a skinned one aims from its skin's muzzle; its pivot back after)
    Control* k = control(obj);
    if (k && !alive(obj, k->vt)) {
        std::erase_if(s_controls, [&](const Control& z) { return z.obj == obj; });
        k = nullptr;
    }
    if (k && k->byHold && !rt::worldspawn::held(obj)) {
        std::erase_if(s_controls, [&](const Control& z) { return z.obj == obj; });
        k = nullptr;
    }
    if (!k && rt::worldspawn::held(obj) && !rd8(obj + kDestroyed)) {  // (level, no target: see turret.h)
        s_controls.push_back({obj, pk32(obj + 0x80)});
        k = &s_controls.back();
        k->byHold = true;
        logf("turret", "held turret %08X: level, no target", obj);
    }
    if (k && k->byHold && rt::worldspawn::asleep(obj)) {  // (an asleep one runs one update only: level at once, shown
        k->turn = k->tilt = 0;                             // even if a turret gone from this address left its control)
        wrf(obj + kTurn, 0.0), wrf(obj + kTilt, 0.0);
        k->applyOnce = true;
    }
    if (!k || rd8(obj + kDestroyed)) {
        if (!k && !rd8(obj + kDestroyed) && rt::cmission::running() &&
            turnRound(c, obj, std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25)))
            updateKeeping(c, obj);  // (the game would put its own turn back: see turnRound)
        else
            gfn::TurretUpdate_orig(c);
        if (!s_fires.empty()) fireQueued(c, obj);
        return;
    }
    const double dt = std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25);
    if (k->mode == Control::Object) {
        if (!alive(k->target, k->targetVt)) k->mode = Control::Angles, k->turn = pkf(obj + kTurn), k->tilt = pkf(obj + kTilt);
        else for (int i = 0; i < 3; i++) k->point[i] = pkf(k->target + 0xA8 + 4 * u32(i));
    }
    double turn = k->turn, tilt = k->tilt;
    if (k->mode != Control::Angles) aimAt(c, obj, {k->point[0], k->point[1], k->point[2]}, turn, tilt);
    limit(obj, turn, tilt);
    const bool wraps = pkf(obj + kTurnMin) == 0 && pkf(obj + kTurnMax) == 0;
    const double turnRate = k->turnRate < 0 ? pkf(obj + kTurnRate) : k->turnRate;
    const double tiltRate = k->tiltRate < 0 ? kTiltRate : k->tiltRate;
    wrf(obj + kTurn, stepTo(pkf(obj + kTurn), turn, turnRate, dt, wraps));
    wrf(obj + kTilt, stepTo(pkf(obj + kTilt), tilt, tiltRate, dt, false));
    if (k->applyOnce) {
        k->applyOnce = false;
        wrf(obj + kAppliedTurn, 1000.0), wrf(obj + kAppliedTilt, 1000.0);  // (the update applies angles that moved)
    }
    updateKeeping(c, obj);
    if (!s_fires.empty()) fireQueued(c, obj);
}
}  // namespace rt::turret

namespace rt {
void hle_TurretUpdate(Ctx& c) { turret::update(c); }
}  // namespace rt

// ---- Lua ------------------------------------------------------------------------------------------------------
// A turret: a world.spawn handle, or the object itself (world.turrets' id, camera.get_selected).
// world.turrets()             -> { {id, kind, x, y, z, turn, tilt, controlled}, ... } every turret in the level
// world.turret(t)             -> { id, kind, turn, tilt, turn_min, turn_max, tilt_min, tilt_max, turn_speed, target,
//                                   controlled, auto_fire } or nil and why. Degrees.
// world.turret(t, { turn = deg, tilt = deg })   holds the gun there (Lua control)
// world.turret(t, { aim = {x, y, z} })          aims at a place; aim = <handle or object>: follows that object
//                 + speed = deg/s (both axes; 0 = at once; default the game's own), auto_fire = true (the game's
//                   own firing at what its guns see; default false: only weapon.fire)
// world.turret(t, false)      gives it back to the game (it aims at its own target again; a held one is let go)
// weapon.fire(t[, n])          every gun fires once (n times) at its next update -> true, or false and why
namespace rt::lua::turret {
namespace tr = rt::turret;
namespace {
// a turret by world.spawn handle or by object
u32 resolve(double id) {
    const u32 v = u32(int64_t(id));
    if (const u32 o = rt::worldspawn::spawnedObject(v); o && tr::isTurret(o)) return o;
    return tr::isTurret(v) ? v : 0;
}
std::string kind(u32 obj) {  // its class name (the vtable's RTTI: [[vt]] = "OBJhothTurret")
    const u32 rtti = pk32(pk32(obj + 0x80));
    const u32 name = rt::guestPtr(rtti) ? pk32(rtti) : 0;
    std::string s;
    for (u32 i = 0; i < 40 && rt::guestPtr(name & ~3u); i++) {
        const char ch = char(rd8(name + i));
        if (!ch) break;
        s += ch;
    }
    return s;
}
}  // namespace

void reset() { tr::s_controls.clear(), tr::s_fires.clear(); }

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");

    world["turrets"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        const double t = tr::now();
        std::vector<u32> list;
        for (const tr::Seen& s : tr::s_seen)
            if (t - s.at <= tr::kSeenFor && tr::alive(s.obj, s.vt)) list.push_back(s.obj);
        for (const auto& [o, cls] : rt::worldspawn::spawnedObjects())  // (asleep ones aren't seen)
            if (tr::spawnedTurret(o) && std::find(list.begin(), list.end(), o) == list.end()) list.push_back(o);
        for (const u32 obj : list) {
            sol::table e = lv.create_table();
            e["id"] = double(obj);
            e["kind"] = kind(obj);
            e["x"] = pkf(obj + 0xA8), e["y"] = pkf(obj + 0xAC), e["z"] = pkf(obj + 0xB0);
            e["turn"] = pkf(obj + tr::kTurn) / tr::kDeg, e["tilt"] = pkf(obj + tr::kTilt) / tr::kDeg;
            e["controlled"] = tr::control(obj) != nullptr;
            out[i++] = e;
        }
        return out;
    };

    world["turret"] = [](double id, sol::optional<sol::object> set, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        auto no = [&](const char* why) { return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string(why))}; };
        const u32 o = resolve(id);
        if (!o) return no("not a turret (or its update hasn't run yet)");
        if (set && set->is<bool>() && !set->as<bool>()) {
            if (tr::control(o)) logf("turret", "turret %08X back to the game", o);
            std::erase_if(tr::s_controls, [&](const tr::Control& k) { return k.obj == o; });
            rt::worldspawn::letGo(o);  // (a held one too: the game aims it again)
        } else if (set && set->is<sol::table>()) {
            const sol::table t = set->as<sol::table>();
            tr::Control* k = tr::control(o);
            if (!k) {
                tr::s_controls.push_back({o, pk32(o + 0x80)});
                k = &tr::s_controls.back();
                k->turn = pkf(o + tr::kTurn), k->tilt = pkf(o + tr::kTilt);
            }
            k->byHold = false;  // (Lua has it now)
            const sol::object aim = t["aim"];
            if (aim.is<sol::table>()) {
                const sol::table p = aim.as<sol::table>();
                k->mode = tr::Control::Point;
                k->point[0] = p.get_or(1, p.get_or("x", 0.0)), k->point[1] = p.get_or(2, p.get_or("y", 0.0)), k->point[2] = p.get_or(3, p.get_or("z", 0.0));
            } else if (aim.is<double>()) {
                const u32 v = u32(int64_t(aim.as<double>()));
                const u32 obj = rt::worldspawn::spawnedObject(v) ? rt::worldspawn::spawnedObject(v) : v;
                if (!rt::guestPtr(obj) || !rt::guestPtr(pk32(obj + 0x80))) return no("aim: no such object");
                k->mode = tr::Control::Object, k->target = obj, k->targetVt = pk32(obj + 0x80);
            } else if (t["turn"].valid() || t["tilt"].valid()) {
                if (k->mode != tr::Control::Angles) k->turn = pkf(o + tr::kTurn), k->tilt = pkf(o + tr::kTilt);
                k->mode = tr::Control::Angles;
                k->turn = t.get_or("turn", k->turn / tr::kDeg) * tr::kDeg;
                k->tilt = t.get_or("tilt", k->tilt / tr::kDeg) * tr::kDeg;
            }
            if (const sol::optional<double> sp = t["speed"]; sp) k->turnRate = k->tiltRate = std::max(0.0, *sp) * tr::kDeg;
            if (const sol::optional<bool> af = t["auto_fire"]; af) k->autoFire = *af;
            rt::worldspawn::updateOnce(o);  // (asleep: its update runs once, so the gun moves there)
            static u32 s_lastLogged = 0;
            if (o != s_lastLogged) {
                s_lastLogged = o;
                logf("turret", "turret %08X (%s) under Lua control: mode %d turn %.1f tilt %.1f deg", o, kind(o).c_str(), int(k->mode),
                     k->turn / tr::kDeg, k->tilt / tr::kDeg);
            }
        }
        sol::state_view lv(ts);
        sol::table r = lv.create_table();
        const tr::Control* k = tr::control(o);
        r["id"] = double(o);
        r["kind"] = kind(o);
        r["turn"] = pkf(o + tr::kTurn) / tr::kDeg, r["tilt"] = pkf(o + tr::kTilt) / tr::kDeg;
        r["turn_min"] = pkf(o + tr::kTurnMin) / tr::kDeg, r["turn_max"] = pkf(o + tr::kTurnMax) / tr::kDeg;
        r["tilt_min"] = pkf(o + tr::kTiltMin) / tr::kDeg, r["tilt_max"] = pkf(o + tr::kTiltMax) / tr::kDeg;
        r["turn_speed"] = pkf(o + tr::kTurnRate) / tr::kDeg;
        r["target"] = double(pk32(o + tr::kTarget));
        r["controlled"] = k != nullptr;
        r["auto_fire"] = !k || k->autoFire;
        return {sol::make_object(ts, r), sol::make_object(ts, sol::lua_nil)};
    };

    // (weapon.fire on a turret: fireTurret, from world_spawn.cpp's weapon.fire; API 2.5 merged weapon.fire_turret into it)
}
bool fireTurret(double id, int n, std::string& why) {
    const u32 o = resolve(id);
    if (!o) return false;  // (not a turret: weapon.fire tries its other kinds)
    if (rt::guns::list(o).empty()) return why = "it has no AI guns", true;
    auto it = std::find_if(tr::s_fires.begin(), tr::s_fires.end(), [&](const tr::Fire& f) { return f.obj == o; });
    if (it == tr::s_fires.end()) tr::s_fires.push_back(tr::Fire{o, 0}), it = tr::s_fires.end() - 1;
    it->shots = std::clamp(it->shots + n, 0, 8);
    rt::worldspawn::updateOnce(o);  // (asleep: its update runs once and fires them)
    why.clear();
    return true;
}
}  // namespace rt::lua::turret
