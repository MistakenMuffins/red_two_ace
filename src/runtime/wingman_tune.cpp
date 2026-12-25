// Wingman tuning (wingman_tune.h). Static findings: API\research\wingmen\WINGMAN-TUNING.md (2026-12-01).
//
//   speed      AiWingmanMove::Engage? 7FCE7D2C sets the wingman's speed (+0xC0) every frame from the constant
//              0x80099850 (120.0, only Engage loads it); Order2? 7FCE7BBC from 0x80099844 (140.0, only it).
//              Following you (FollowPlayer? 7FCE7444) is not changed.
//   accuracy   WingmanAimAtTarget? 7FCE9250 (from all 6 wingman Fire functions) turns each shot toward the
//              manager's aim target (+0x20) by at most 0x800998BC (0.0349 rad = 2 degrees, only it loads it).
//   The three constants are plain memory (the recompiled code reads them each time): written once a frame
//   in missions as stock x multiplier, and back to stock outside missions, so a savestate or a new
//   mission can't leave a changed value behind.
//   damage     ObjectDamage 7FCDCD14 (object r3, hit r4): hit +0x04 = the attacker's handle, +0x10 = amount
//   toughness  (s32), +0x0C = type (7 kills outright). From a wingman: amount x damage; on a wingman:
//   invincible amount x toughness (invincible: 0, and type 7 turned into 1). Put back after the call.
//   fire_rate  AiGunUpdate? 7FCDEB50 (gun r3, dt f1): a gun whose owner (+0x68) is a wingman has dt x (k - 1)
//              more taken off its countdown (+0xA8), the method of the confirmed enemy fire-rate cheat.
//   range      the same gun's range (+0x8C, when it starts shooting) x range for the call. (Bolts still fade
//              at 2 x bolt speed, 1200 for the X-wing, so more than ~1.5 does nothing.)
// A wingman: its handle (object +0x14) is in the manager 0x7FDF80B0 slot +0x18 or +0x1C, or an extra (wingmen_ext.cpp).
#include "wingman_tune.h"
#include "wingmen_ext.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "runtime.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <tuple>

namespace rt {
namespace wtune {
namespace {
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr gaddr::GameAddr kEngageSpeed{0x80099850u};  // 120.0
constexpr gaddr::GameAddr kOrder2Speed{0x80099844u};  // 140.0
constexpr gaddr::GameAddr kAimTurn{0x800998BCu};      // 0.0349066 rad
constexpr float kEngageStock = 120.f, kOrder2Stock = 140.f, kAimStock = 0.034906585f;

std::atomic<float> s_speed{1.f}, s_damage{1.f}, s_toughness{1.f}, s_fireRate{1.f}, s_accuracy{1.f}, s_range{1.f};
std::atomic<bool> s_invincible{false};


bool isWingmanHandle(u32 h) {
    return h != kNone && h != 0 &&
           (h == pk32(gaddr::kWingmen + 0x18) || h == pk32(gaddr::kWingmen + 0x1C) || ::rt::wingext::isExtra(h));
}
bool isWingmanObject(u32 obj) { return guestPtr(obj) && isWingmanHandle(pk32(obj + 0x14)); }

u32 scaleAmount(u32 v0, double m) {
    if (const s32 v = s32(v0); v > 0 && v < 1000000) return u32(s32(std::lround(v * m)));
    if (const double f = s2d(v0); std::isfinite(f) && f > 0.0 && f < 1e6) return d2s(rsingle(f * m));
    return v0;
}
void writeConst(u32 a, float want) {
    const u32 bits = d2s(rsingle(double(want)));
    if (rd32(a) != bits) wr32(a, bits);
}
}  // namespace

DamageToken damageBefore(u32 obj, u32 hit) {
    DamageToken t;
    if (!guestPtr(hit)) return t;
    const float dmg = s_damage, tough = s_toughness;
    const bool inv = s_invincible;
    if (dmg == 1.f && tough == 1.f && !inv) return t;
    double m = 1.0;
    if (dmg != 1.f && isWingmanHandle(pk32(hit + 4))) m *= dmg;
    const bool onWingman = (tough != 1.f || inv) && isWingmanObject(obj);
    if (onWingman) m *= inv ? 0.0 : double(tough);
    t.hit = hit;
    if (onWingman && inv && pk32(hit + 0xC) == 7) {  // (type 7 kills outright)
        t.typeBefore = 7;
        t.typeWritten = 1;
        t.type = true;
        wr32(hit + 0xC, 1);
    }
    if (m != 1.0) {
        t.amountBefore = rd32(hit + 0x10);
        t.amountWritten = m == 0.0 ? 0 : scaleAmount(t.amountBefore, m);
        if (t.amountWritten != t.amountBefore) {
            t.amount = true;
            wr32(hit + 0x10, t.amountWritten);
        }
    }
    return t;
}
void damageAfter(const DamageToken& t) {
    if (t.amount && rd32(t.hit + 0x10) == t.amountWritten) wr32(t.hit + 0x10, t.amountBefore);
    if (t.type && rd32(t.hit + 0xC) == t.typeWritten) wr32(t.hit + 0xC, t.typeBefore);
}

GunToken gunBefore(u32 gun, double dt) {
    GunToken t;
    const float k = s_fireRate, r = s_range;
    if ((k == 1.f && r == 1.f) || !guestPtr(gun)) return t;
    const u32 owner = pk32(gun + 0x68);
    if (!isWingmanObject(owner)) return t;
    if (k != 1.f && dt > 0.0 && dt < 0.5) {
        const double c = s2d(rd32(gun + 0xA8));
        if (std::isfinite(c)) wr32(gun + 0xA8, d2s(rsingle(c - dt * (double(k) - 1.0))));
    }
    if (r != 1.f) {
        const double v = s2d(rd32(gun + 0x8C));
        if (std::isfinite(v) && v > 0.0 && v < 1e6) {
            t.gun = gun;
            t.rangeBefore = rd32(gun + 0x8C);
            t.rangeWritten = d2s(rsingle(v * r));
            t.range = true;
            wr32(gun + 0x8C, t.rangeWritten);
        }
    }
    return t;
}
void gunAfter(const GunToken& t) {
    if (t.range && rd32(t.gun + 0x8C) == t.rangeWritten) wr32(t.gun + 0x8C, t.rangeBefore);
}

void frame(bool inMission) {
    const float sp = inMission ? s_speed.load() : 1.f, ac = inMission ? s_accuracy.load() : 1.f;
    writeConst(kEngageSpeed, kEngageStock * sp);
    writeConst(kOrder2Speed, kOrder2Stock * sp);
    writeConst(kAimTurn, kAimStock * ac);
}
}  // namespace wtune

namespace lua::wtune {
namespace w = rt::wtune;

void reset() {
    w::s_speed = 1.f;
    w::s_damage = 1.f;
    w::s_toughness = 1.f;
    w::s_fireRate = 1.f;
    w::s_accuracy = 1.f;
    w::s_range = 1.f;
    w::s_invincible = false;
}

void bind(sol::state& lua) {
    sol::object wo = lua["wingmen"];
    sol::table wingmen = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("wingmen");

    // wingmen.set_tuning({ speed, damage, toughness, invincible, fire_rate, accuracy, range }) -> true, or false and why.
    // Any subset; multipliers (1 = stock), clamped. Kept until changed, Ctrl+R or the mods reload.
    wingmen["set_tuning"] = [](sol::table t) -> std::tuple<bool, std::string> {
        auto num = [&](const char* key, std::atomic<float>& out, double lo, double hi) -> bool {
            sol::object v = t[key];
            if (v.get_type() == sol::type::lua_nil) return true;
            if (v.get_type() != sol::type::number) return false;
            const double d = v.as<double>();
            if (!std::isfinite(d)) return false;
            out = float(std::clamp(d, lo, hi));
            return true;
        };
        for (const char* k : {"speed", "damage", "toughness", "fire_rate", "accuracy", "range"}) {
            sol::object v = t[k];
            if (v.get_type() != sol::type::lua_nil && v.get_type() != sol::type::number)
                return {false, std::string(k) + " must be a number"};
        }
        num("speed", w::s_speed, 0.5, 2.5);
        num("damage", w::s_damage, 0.0, 10.0);
        num("toughness", w::s_toughness, 0.0, 10.0);
        num("fire_rate", w::s_fireRate, 0.25, 4.0);
        num("accuracy", w::s_accuracy, 1.0, 10.0);
        num("range", w::s_range, 0.5, 1.5);
        sol::object inv = t["invincible"];
        if (inv.get_type() == sol::type::boolean) w::s_invincible = inv.as<bool>();
        return {true, ""};
    };
    // wingmen.get_tuning() -> the current multipliers
    wingmen["get_tuning"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table r = l.create_table();
        r["speed"] = double(w::s_speed.load());
        r["damage"] = double(w::s_damage.load());
        r["toughness"] = double(w::s_toughness.load());
        r["invincible"] = w::s_invincible.load();
        r["fire_rate"] = double(w::s_fireRate.load());
        r["accuracy"] = double(w::s_accuracy.load());
        r["range"] = double(w::s_range.load());
        return r;
    };
}
}  // namespace lua::wtune
}  // namespace rt
