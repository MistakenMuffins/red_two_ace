// Distant battle fire: see distant_fire.h (and LUA-API.md "Distant battle fire",
// API\research\endor-distant-fire\ENDOR-DISTANT-FIRE.md).
#include "distant_fire.h"
#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "lua_core.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>
#include <vector>

namespace rt::distantfire {
namespace {
constexpr gaddr::GameAddr kFxHarvey{0x80095EB8u};  // r13-0x4EE8: the level's FXHarvey object (0 none; FxHarveyCreate?)

// a gun (64 bytes; FxGunStart 7FC7DA9C fills it, FxGunUpdate 7FC7DE60 runs it)
constexpr u32 kGunSize = 0x40, kGunOn = 0x3C;
// the game's gun settings, the same for every kind (the update functions' FxGunStart calls)
constexpr int kLook = 0, kBurst = 3, kBlast = 0;
constexpr double kWidth = 0.62, kLength = 100, kSpeed = 800, kRadius = 4000;

struct Kind {
    const char* name;
    gaddr::GameAddr vtable;
    u32 guns, gunCount;          // first gun's offset, how many (0: none)
    u32 explosionTimer, flakTimer;  // f32 countdowns the update fires at (0: none)
    gaddr::GameAddr center;      // vec3 in the game's data (0: none): Endor's battle, Bespin's gun zone
    bool partGate;               // only in the level's second part (part 1)
};
const Kind kKinds[] = {
    {"endor", {0x7FDC9674u}, 0x30, 6, 0x28, 0x24, {0x8005CD10u}, true},
    {"ds1", {0x7FDC96A0u}, 0x08, 8, 0, 0x04, {0}, false},
    {"bespin", {0x7FDC9614u}, 0x08, 8, 0, 0x04, {0x8005CD1Cu}, true},
    {"razor", {0x7FDC9644u}, 0, 0, 0x20, 0, {0}, false},
};

struct Settings {
    bool on = true, explosions = true, flak = true, everyPart = false;
    int guns = -1;  // -1: all
    bool hasCenter = false;
    double center[3] = {0, 0, 0};
    double radius = -1, width = -1, length = -1, speed = -1;  // -1: the game's
    int look = -1, burst = -1, blast = -1;
} s_set;

bool s_live = false;  // FxHarveyCreate? made the object and FxHarveyDestroy? has not freed it yet
// the game's own centre values (read the first time one is changed) and whether ours is in the data now
struct SavedCenter {
    bool saved = false, changed = false;
    float v[3] = {0, 0, 0};
};
SavedCenter s_centers[std::size(kKinds)];

struct Shot {
    double pos[3], dir[3];
    int look;
    double width, length, speed;
    const char* kind;
};
std::vector<Shot> s_shots;  // noted by the LaserBoltFireAt hook, handed to Lua by frame()
constexpr size_t kMaxNoted = 64;
struct LuaShot {
    double pos[3], dir[3];
    int look, blast;
    double width, length, speed, blastSize;
};
std::vector<LuaShot> s_luaShots;  // fx.distant_shot, fired by frame()
constexpr size_t kMaxLuaShots = 32;
bool s_firing = false;  // (our own fx.distant_shot calls are not noted)

std::vector<rt::lua::Callback> s_handlers;

u32 object() {
    if (!s_live) return 0;
    const u32 o = rd32(kFxHarvey);
    return guestPtr(o) ? o : 0;
}
const Kind* kindOf(u32 obj) {
    if (!obj) return nullptr;
    const u32 vt = rd32(obj);
    for (const Kind& k : kKinds)
        if (vt == u32(k.vtable)) return &k;
    return nullptr;
}
size_t indexOf(const Kind* k) { return size_t(k - kKinds); }

// the gun's number in its object (-1: not one of the object's guns)
int gunIndex(u32 obj, const Kind* k, u32 gun) {
    if (!k || !k->gunCount || gun < obj + k->guns) return -1;
    const u32 d = gun - (obj + k->guns);
    return (d % kGunSize == 0 && d / kGunSize < k->gunCount) ? int(d / kGunSize) : -1;
}
bool gunAllowed(int index) { return s_set.on && (s_set.guns < 0 || index < s_set.guns); }

void restoreCenters() {
    for (size_t i = 0; i < std::size(kKinds); i++) {
        SavedCenter& s = s_centers[i];
        if (!s.changed || !u32(kKinds[i].center)) continue;
        for (u32 j = 0; j < 3; j++) wr32(kKinds[i].center + 4 * j, fbits(s.v[j]));
        s.changed = false;
    }
}
void applyCenter(const Kind* k) {
    if (!k || !k->center.usa) return;
    SavedCenter& s = s_centers[indexOf(k)];
    if (!s_set.hasCenter) {
        if (s.changed) restoreCenters();
        return;
    }
    if (!s.saved) {
        for (u32 j = 0; j < 3; j++) s.v[j] = bflt(rd32(k->center + 4 * j));
        s.saved = true;
    }
    for (u32 j = 0; j < 3; j++) wrf(k->center + 4 * j, s_set.center[j]);
    s.changed = true;
}

void defaults() {
    s_set = Settings{};
    restoreCenters();
}
}  // namespace

void noteShot(const Ctx& c) {
    if (s_firing || s_handlers.empty() || s_shots.size() >= kMaxNoted) return;
    const u32 m = c.r[3];
    if (!guestPtr(m)) return;
    Shot s;
    for (u32 i = 0; i < 3; i++) s.pos[i] = bflt(rd32(m + 0x24 + 4 * i)), s.dir[i] = bflt(rd32(m + 0x18 + 4 * i));
    s.look = int(c.r[4] & 0xFF);
    s.width = c.f[1], s.length = c.f[2], s.speed = c.f[3];
    const Kind* k = kindOf(object());
    s.kind = k ? k->name : "other";
    s_shots.push_back(s);
}

void frame(Ctx& c) {
    if (!s_luaShots.empty()) {
        std::vector<LuaShot> shots;
        shots.swap(s_luaShots);
        if (!guestPtr(rd32(gaddr::kLaserBoltArray))) shots.clear();  // (no bolt pool: not in a mission)
        const u32 m = (c.r[1] - 0x100u) & ~0xFu;  // the matrix: below our stack, above the calls' frames (guestCall: -0x200)
        for (const LuaShot& s : shots) {
            // a basis round the direction (LaserBoltSetup reads +0x18 dir and +0x24 pos; the rest kept sane)
            const double* f = s.dir;
            double up[3] = {0, 1, 0};
            if (std::fabs(f[1]) > 0.99) up[0] = 1, up[1] = 0;
            double r[3] = {up[1] * f[2] - up[2] * f[1], up[2] * f[0] - up[0] * f[2], up[0] * f[1] - up[1] * f[0]};
            const double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
            for (double& v : r) v /= rl;
            const double u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
            for (u32 i = 0; i < 3; i++) {
                wrf(m + 4 * i, r[i]), wrf(m + 0xC + 4 * i, u[i]);
                wrf(m + 0x18 + 4 * i, f[i]), wrf(m + 0x24 + 4 * i, s.pos[i]);
            }
            s_firing = true;
            ::rt::control::guestCall(c, [&](Ctx& t) {
                t.r[3] = m, t.r[4] = u32(s.look), t.r[5] = 0;
                setF(t, 1, s.width), setF(t, 2, s.length), setF(t, 3, s.speed), setF(t, 4, 0), setF(t, 5, 0);
            }, gfn::LaserBoltFireAt);  // (through bolt_pool.cpp's hook: a bank with room)
            s_firing = false;
            if (s.blast >= 0) {  // the muzzle blast, as the background guns' (size 8, seen up to 3000)
                ::rt::control::guestCall(c, [&](Ctx& t) {
                    t.r[3] = u32(s.blast), t.r[4] = m + 0x24, t.r[5] = 255;
                    setF(t, 1, s.blastSize), setF(t, 2, 3000);
                }, gfn::LaserBlastAdd);
            }
        }
    }
    if (s_shots.empty()) return;
    const std::vector<Shot> shots = std::move(s_shots);
    s_shots.clear();
    if (s_handlers.empty()) return;
    sol::state_view lv(rt::lua::state());
    for (const Shot& s : shots) {
        sol::table e = lv.create_table();
        e["x"] = s.pos[0], e["y"] = s.pos[1], e["z"] = s.pos[2];
        e["dx"] = s.dir[0], e["dy"] = s.dir[1], e["dz"] = s.dir[2];
        e["look"] = s.look, e["speed"] = s.speed, e["width"] = s.width, e["length"] = s.length;
        e["kind"] = s.kind;
        for (size_t i = 0; i < s_handlers.size(); i++) {  // (by index: a handler may add handlers)
            const rt::lua::Callback cb = s_handlers[i];
            rt::lua::call(cb, e);
        }
    }
}

}  // namespace rt::distantfire

namespace rt {
namespace df = distantfire;

// FxHarveyCreate? 0x7FC7F2D0 (hle; also a custom-mission level wrap): every level load makes the level's battle
// object (or none). A new level starts with the game's own battle: Lua's settings and centres go back first.
void hle_FxHarveyCreate(Ctx& c) {
    df::s_live = false;
    df::defaults();
    gfn::FxHarveyCreate_orig(c);
    df::s_live = true;
}
// FxHarveyDestroy? 0x7FC7F4AC (hle): the level's end deletes the object (the pointer at 0x80095EB8 is left as it was)
void hle_FxHarveyDestroy(Ctx& c) {
    df::s_live = false;
    df::restoreCenters();
    gfn::FxHarveyDestroy_orig(c);
}
// FxHarveyUpdate 0x7FC7F4EC (hle; dt f1): the object's update (vt +0xC). Explosions / flak off: their countdowns held
// above 0 for the call; every_part: Endor / Bespin see part 1 for the call (the update's only read of it)
void hle_FxHarveyUpdate(Ctx& c) {
    const u32 obj = df::object();
    const df::Kind* k = df::kindOf(obj);
    if (!k) return gfn::FxHarveyUpdate_orig(c);
    df::applyCenter(k);
    if (!df::s_set.explosions && k->explosionTimer) wrf(obj + k->explosionTimer, 1.0);
    if (!df::s_set.flak && k->flakTimer) wrf(obj + k->flakTimer, 1.0);
    const u32 part = rd32(gaddr::kCurrentPart);
    const bool force = df::s_set.everyPart && k->partGate && part != 1;
    if (force) wr32(gaddr::kCurrentPart, 1);
    gfn::FxHarveyUpdate_orig(c);
    if (force) wr32(gaddr::kCurrentPart, part);
}
// FxGunStart 0x7FC7DA9C (hle; gun r3, look r4, burst r5, blast r6, centre r7 (0: ahead of the camera), aim r8;
// f1 width, f2 length, f3 speed, f4 radius) -> 1 started: Lua's settings replace the game's numbers; a gun turned
// off (on = false, past `guns`) is not started
void hle_FxGunStart(Ctx& c) {
    const u32 obj = df::object();
    const df::Kind* k = df::kindOf(obj);
    const int i = df::gunIndex(obj, k, c.r[3]);
    if (i >= 0 && !df::gunAllowed(i)) {
        c.r[3] = 0;
        return;
    }
    const df::Settings& s = df::s_set;
    if (i >= 0) {
        if (s.look >= 0) c.r[4] = u32(s.look);
        if (s.burst >= 0) c.r[5] = u32(s.burst);
        if (s.blast >= 0) c.r[6] = u32(s.blast);
        if (s.width >= 0) setF(c, 1, s.width);
        if (s.length >= 0) setF(c, 2, s.length);
        if (s.speed >= 0) setF(c, 3, s.speed);
        if (s.radius >= 0) setF(c, 4, s.radius);
    }
    gfn::FxGunStart_orig(c);
}
// FxGunUpdate 0x7FC7DE60 (hle; gun r3, dt f1) -> 0 when the gun is done: a gun turned off stops at once
void hle_FxGunUpdate(Ctx& c) {
    const u32 obj = df::object();
    const int i = df::gunIndex(obj, df::kindOf(obj), c.r[3]);
    if (i >= 0 && !df::gunAllowed(i)) {
        wr8(c.r[3] + df::kGunOn, 0);
        c.r[3] = 0;
        return;
    }
    gfn::FxGunUpdate_orig(c);
}
}  // namespace rt

namespace rt::lua::distantfire {
namespace df = rt::distantfire;

bool isEvent(const std::string& name) { return name == "distant_fire"; }
void addEvent(const std::string&, const Callback& fn) { df::s_handlers.push_back(fn); }

void reset() {
    df::s_handlers.clear();
    df::s_shots.clear();
    df::s_luaShots.clear();
    df::defaults();
}

void bind(sol::state& lua) {
    sol::table fx = ::rt::lua::apiTable(lua.lua_state(), "fx");
    // fx.get_distant_fire() -> the level's background battle and the settings in use, nil when it has none
    fx["get_distant_fire"] = [](sol::this_state ts) -> sol::object {
        const u32 obj = df::object();
        const df::Kind* k = df::kindOf(obj);
        if (!k) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lv(ts);
        const df::Settings& s = df::s_set;
        sol::table t = lv.create_table();
        t["kind"] = k->name;
        t["on"] = s.on, t["explosions"] = s.explosions, t["flak"] = s.flak, t["every_part"] = s.everyPart;
        t["max_guns"] = int(k->gunCount);
        t["guns"] = s.guns < 0 ? int(k->gunCount) : std::min(s.guns, int(k->gunCount));
        int active = 0;
        for (u32 i = 0; i < k->gunCount; i++) active += rd8(obj + k->guns + i * df::kGunSize + df::kGunOn) ? 1 : 0;
        t["active"] = active;
        if (k->center.usa) {
            double v[3];
            for (u32 j = 0; j < 3; j++) v[j] = double(bflt(rd32(k->center + 4 * j)));
            sol::table c = lv.create_table();
            c["x"] = v[0], c["y"] = v[1], c["z"] = v[2];
            t["center"] = c;
        }
        if (k->gunCount) {
            t["radius"] = s.radius >= 0 ? s.radius : df::kRadius;
            t["look"] = s.look >= 0 ? s.look : df::kLook;
            t["width"] = s.width >= 0 ? s.width : df::kWidth;
            t["length"] = s.length >= 0 ? s.length : df::kLength;
            t["speed"] = s.speed >= 0 ? s.speed : df::kSpeed;
            t["burst"] = s.burst >= 0 ? s.burst : df::kBurst;
            t["blast"] = s.blast >= 0 ? s.blast : df::kBlast;
        }
        return sol::make_object(ts, t);
    };
    // fx.set_distant_fire{...} -> true: keys left out keep their value (distant_fire.h)
    fx["set_distant_fire"] = [](sol::table o) {
        df::Settings& s = df::s_set;
        const auto num = [&](const char* key, double& v, double lo, double hi) {
            const sol::optional<double> x = o[key];
            if (x && std::isfinite(*x)) v = std::clamp(*x, lo, hi);
        };
        const auto whole = [&](const char* key, int& v, int lo, int hi) {
            const sol::optional<double> x = o[key];
            if (x && std::isfinite(*x)) v = std::clamp(int(std::lround(*x)), lo, hi);
        };
        if (const sol::optional<bool> v = o["on"]; v) s.on = *v;
        if (const sol::optional<bool> v = o["explosions"]; v) s.explosions = *v;
        if (const sol::optional<bool> v = o["flak"]; v) s.flak = *v;
        if (const sol::optional<bool> v = o["every_part"]; v) s.everyPart = *v;
        whole("guns", s.guns, 0, 8);
        num("radius", s.radius, 0, 100000);
        num("width", s.width, 0.05, 50);
        num("length", s.length, 1, 5000);
        num("speed", s.speed, 10, 20000);
        whole("look", s.look, 0, 7);
        whole("burst", s.burst, 1, 50);
        whole("blast", s.blast, 0, 3);
        if (const sol::optional<sol::table> c = o["center"]; c) {  // {x, y, z} or {x =, y =, z =}
            const sol::table ct = *c;
            const char* const keys[3] = {"x", "y", "z"};
            double v[3];
            bool ok = true;
            for (int j = 0; j < 3; j++) {
                sol::optional<double> n = ct[keys[j]];
                if (!n) n = ct.get<sol::optional<double>>(j + 1);
                ok = ok && n && std::isfinite(*n);
                v[j] = n ? *n : 0.0;
            }
            if (ok) s.hasCenter = true, s.center[0] = v[0], s.center[1] = v[1], s.center[2] = v[2];
        }
        return true;
    };
    // fx.reset_distant_fire(): the game's own battle again
    fx["reset_distant_fire"] = [] { df::defaults(); };
    // fx.distant_shot(x, y, z, dx, dy, dz [, {look, width, length, speed, blast, blast_size}]) -> true: one harmless
    // bolt (no damage, no shooter) next frame, as a background gun's; false when the direction is 0 or too many queued
    fx["distant_shot"] = [](double x, double y, double z, double dx, double dy, double dz, sol::optional<sol::table> opts) {
        const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(l > 1e-6) || !std::isfinite(x + y + z + l) || df::s_luaShots.size() >= df::kMaxLuaShots) return false;
        df::LuaShot s{{x, y, z}, {dx / l, dy / l, dz / l}, df::kLook, df::kBlast, df::kWidth, df::kLength, df::kSpeed, 8.0};
        if (opts) {
            const sol::table& o = *opts;
            const auto num = [&](const char* key, double& v, double lo, double hi) {
                const sol::optional<double> n = o[key];
                if (n && std::isfinite(*n)) v = std::clamp(*n, lo, hi);
            };
            double look = s.look, blast = s.blast;
            num("look", look, 0, 7);
            num("blast", blast, -1, 3);
            s.look = int(std::lround(look)), s.blast = int(std::lround(blast));
            num("width", s.width, 0.05, 50);
            num("length", s.length, 1, 5000);
            num("speed", s.speed, 10, 20000);
            num("blast_size", s.blastSize, 0, 200);
        }
        df::s_luaShots.push_back(s);
        return true;
    };
}
}  // namespace rt::lua::distantfire
