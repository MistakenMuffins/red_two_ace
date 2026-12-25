// Space battle debris stays: see space_debris.h (LUA-API.md "Space debris", mods\space_debris).
#include "space_debris.h"
#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "lua_core.h"
#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace rt::spacedebris {
namespace {
constexpr gaddr::GameAddr kDebrisVtable{0x7FDCE6E4u};  // OBJtieWingDebris (Create 7FCF80EC stores it at +0x80)
constexpr gaddr::GameAddr kGravity{0x7FDCE480u};       // the vector Update adds (x dt) to the velocity: (0, -100, 0)
constexpr gaddr::GameAddr kTieDamage{0x7FCF70A4u};      // OBJtie*::Damage, vt +0x18 of every TIE class
constexpr gaddr::GameAddr kDt{0x80095D78u};            // the frame's game seconds (Update's dt)
constexpr u32 kLife = 0x104, kSpinRate = 0xF0, kCurving = 0x110, kSmoke = 0x111, kPos = 0xA8, kVel = 0xB4;
constexpr double kHold = 2.0;  // life a kept piece never drops below (the fade starts under 1, the removal at 0)
constexpr double kFade = 1.0;  // life a released piece gets: the game fades it over that second, then removes it

struct Settings {
    bool on = false;
    double max = 120, keepTime = 0, drift = 12, settle = 4, spin = 0.4, smokeTime = 3;
} s_set;

enum class How {
    Game,   // left to the game (a ground map, debris off, or fading away)
    Kept,   // debris on, in space: stays, drifting
    Held,   // pull() has it: called again within kGrip or it is let go
    Flung,  // burst() threw it: straight out until its life ends
};
constexpr double kGrip = 0.25;    // seconds a piece stays Held after the last pull()
constexpr double kCore = 12.0;    // pull() brings a piece this close to the centre
constexpr double kEase = 4.0;     // and slows it from this many times its distance a second
constexpr size_t kMaxLive = 480;  // breakApart() adds no pieces past this many

struct Piece {
    u32 obj = 0, handle = 0;
    double age = 0, grip = 0;
    bool space = false;  // no ground under it when first seen
    How how = How::Game;
};
std::vector<Piece> s_pieces;  // every live piece, oldest first
std::minstd_rand s_rng{20261222};

double rnd(double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(s_rng); }

bool alive(const Piece& p) {
    return peekGuest32(p.obj + 0x80) == kDebrisVtable && peekGuest32(p.obj + 0x14) == p.handle &&
           (peekGuest32(p.obj) & 0x4) == 0;
}

void release(Piece& p) {
    if (pkf(p.obj + kLife) > kFade) wrf(p.obj + kLife, kFade);
    p.how = How::Game;
}

void dropGone() {
    std::erase_if(s_pieces, [](const Piece& p) { return !alive(p); });
}

size_t count(How how) {
    return size_t(std::count_if(s_pieces.begin(), s_pieces.end(), [&](const Piece& p) { return p.how == how; }));
}

// past max, the oldest kept pieces fade away
void trim() {
    size_t kept = count(How::Kept);
    for (auto it = s_pieces.begin(); kept > size_t(s_set.max) && it != s_pieces.end(); ++it)
        if (it->how == How::Kept) release(*it), --kept;
}

Piece* find(u32 obj) {
    for (Piece& p : s_pieces)
        if (p.obj == obj) return &p;
    return nullptr;
}

// The living pieces within radius of `at` that aren't fading: fn(piece, its offset from `at`, the distance)
template <class F>
size_t within(const double at[3], double radius, F&& fn) {
    dropGone();
    size_t n = 0;
    for (Piece& p : s_pieces) {
        double out[3], d2 = 0;
        for (u32 k = 0; k < 3; k++) out[k] = double(pkf(p.obj + kPos + 4 * k)) - at[k], d2 += out[k] * out[k];
        if (!std::isfinite(d2) || d2 > radius * radius || pkf(p.obj + kLife) < kFade) continue;
        fn(p, out, std::sqrt(d2));
        n++;
    }
    return n;
}

void setVelocity(u32 obj, const double v[3]) {
    wr8(obj + kCurving, 0);
    for (u32 k = 0; k < 3; k++) wrf(obj + kVel + 4 * k, v[k]);
}
}  // namespace

bool before(Ctx& c, u32 obj) {
    Piece* p = find(obj);
    if (!p || p->handle != peekGuest32(obj + 0x14)) {  // new (or the memory holds a new piece now)
        dropGone();
        Piece n;
        n.obj = obj, n.handle = peekGuest32(obj + 0x14);
        double y = 0;
        n.space = !worldspawn::groundHeight(c, pkf(obj + kPos), pkf(obj + kPos + 8), y);
        s_pieces.push_back(n);
        p = &s_pieces.back();
        if (s_set.on && n.space) {
            p->how = How::Kept;
            trim();
        }
    }
    const double dt = std::clamp(double(pkf(kDt)), 0.0, 0.25);
    p->age += dt;
    if (p->how == How::Held && (p->grip -= dt) <= 0) p->how = s_set.on && p->space ? How::Kept : How::Game;
    if (p->how == How::Kept && (!s_set.on || (s_set.keepTime > 0 && p->age > s_set.keepTime))) release(*p);
    if (p->how == How::Game || (p->how == How::Flung && !p->space)) return false;
    if (p->how == How::Flung) return true;  // (its life runs out)
    if (pkf(obj + kLife) < kHold) wrf(obj + kLife, kHold);
    if (p->how == How::Kept && p->age > s_set.smokeTime) wr8(obj + kSmoke, 0);
    return true;
}

void after(u32 obj) {
    const Piece* p = find(obj);
    if (!p) return;
    const double dt = std::clamp(double(pkf(kDt)), 0.0, 0.25);
    const u32 v = obj + kVel;
    double vx = pkf(v), vy = pkf(v + 4), vz = pkf(v + 8);
    if (rd8(obj + kCurving) == 0) {  // the game just added gravity x dt: take it back
        vx -= pkf(kGravity) * dt, vy -= pkf(kGravity + 4) * dt, vz -= pkf(kGravity + 8) * dt;
    }
    const bool settles = p->how == How::Kept;
    const double k = s_set.settle > 0 ? std::exp(-dt / s_set.settle) : 0.0;
    const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (settles && speed > s_set.drift && speed > 1e-6) {
        const double to = s_set.drift + (speed - s_set.drift) * k;
        vx *= to / speed, vy *= to / speed, vz *= to / speed;
    }
    if (std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz)) wrf(v, vx), wrf(v + 4, vy), wrf(v + 8, vz);
    const double spin = pkf(obj + kSpinRate);
    if (settles && std::isfinite(spin) && std::fabs(spin) > s_set.spin) {
        const double mag = s_set.spin + (std::fabs(spin) - s_set.spin) * k;
        wrf(obj + kSpinRate, spin < 0 ? -mag : mag);
    }
}

bool breakApart(Ctx& c, u32 obj, u32 below) {
    if (!guestPtr(obj) || peekGuest32(peekGuest32(obj + 0x80) + 0x18) != kTieDamage) return false;
    dropGone();
    if (s_pieces.size() >= kMaxLive) return false;
    return (::rt::control::guestCall(c, gfn::OBJtie_BreakApart, {obj}, {}, below) & 0xFF) != 0;
}

size_t pull(const double at[3], double radius, double speed) {
    return within(at, radius, [&](Piece& p, const double out[3], double d) {
        const double in = std::min(speed, kEase * std::max(0.0, d - kCore));
        double v[3];
        for (u32 k = 0; k < 3; k++) v[k] = d > 1e-3 ? -out[k] / d * in : 0.0;
        setVelocity(p.obj, v);
        p.how = How::Held, p.grip = kGrip;
    });
}

size_t burst(const double at[3], double radius, double speed) {
    return within(at, radius, [&](Piece& p, const double[3], double) {
        const double up = rnd(-1, 1), turn = rnd(0, 6.283185307179586), flat = std::sqrt(1 - up * up);  // (any way out)
        const double fast = speed * rnd(0.5, 1.0);
        const double v[3] = {flat * std::cos(turn) * fast, up * fast, flat * std::sin(turn) * fast};
        setVelocity(p.obj, v);
        wrf(p.obj + kSpinRate, rnd(3, 9));
        wrf(p.obj + kLife, rnd(3, 6));
        p.how = How::Flung;
    });
}

size_t keptCount() {
    dropGone();
    return count(How::Kept);
}

size_t releaseAll() {
    dropGone();
    size_t n = 0;
    for (Piece& p : s_pieces)
        if (p.how == How::Kept) release(p), ++n;
    return n;
}

}  // namespace rt::spacedebris

namespace rt::lua::spacedebris {
namespace sd = rt::spacedebris;

void reset() {
    sd::s_set.on = false;
    sd::releaseAll();
}

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("debris");
    // debris.set{...} -> true (space_debris.h)
    t["set"] = [](sol::table o) {
        sd::Settings& s = sd::s_set;
        const auto num = [&](const char* key, double& v, double lo, double hi) {
            const sol::optional<double> x = o[key];
            if (x && std::isfinite(*x)) v = std::clamp(*x, lo, hi);
        };
        if (const sol::optional<bool> v = o["on"]; v) s.on = *v;
        num("max", s.max, 0, 400);
        num("keep_time", s.keepTime, 0, 3600);
        num("drift", s.drift, 0, 500);
        num("settle", s.settle, 0, 60);
        num("spin", s.spin, 0, 20);
        num("smoke_time", s.smokeTime, 0, 3600);
        return true;
    };
    t["get"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        const sd::Settings& s = sd::s_set;
        sol::table out = lv.create_table();
        out["on"] = s.on, out["max"] = s.max, out["keep_time"] = s.keepTime, out["drift"] = s.drift;
        out["settle"] = s.settle, out["spin"] = s.spin, out["smoke_time"] = s.smokeTime;
        return out;
    };
    t["count"] = [] { return double(sd::keptCount()); };
    t["clear"] = [] { return double(sd::releaseAll()); };
    // debris.pull / burst(x, y, z, radius, speed) -> how many pieces, or nil and why
    const auto mover = [](size_t (*move)(const double[3], double, double)) {
        return [move](double x, double y, double z, double radius, double speed) -> std::tuple<sol::optional<double>, std::string> {
            const double at[3] = {x, y, z};
            for (const double v : {x, y, z, radius, speed})
                if (!std::isfinite(v)) return {sol::nullopt, "x, y, z, radius and speed must be numbers"};
            return {double(move(at, std::clamp(radius, 0.0, 5000.0), std::clamp(speed, 0.0, 2000.0))), ""};
        };
    };
    t["pull"] = mover(sd::pull);
    t["burst"] = mover(sd::burst);
}
}  // namespace rt::lua::spacedebris
