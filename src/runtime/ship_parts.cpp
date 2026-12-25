// Custom ships' flying parts: see ship_parts.h.
#include "ship_parts.h"
#include "control.h"
#include "effects.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hardpoints.h"
#include "mod_config.h"  // (nlohmann/json)
#include "model_damage.h"
#include "model_settings.h"
#include "object_track.h"
#include "objects.h"
#include "runtime.h"
#include "weapon_models.h"
#include "wingman_cmd.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace rt::shipparts {
namespace {
using wmodels::Spot;
using Matrix = std::array<float, 12>;  // rows x, y, z, then the place (skinSpots)
constexpr u32 kNoTrail = 0xFFFFFFFFu;

// a wingtip trail (FXTrailCreate): long enough for a second at 300 units / s (its points fade in a second), a thin tube
// that widens a little a point (k grows by kTrailGrow a segment, 5 at most)
constexpr double kTrailLength = 300, kTrailSpacing = 5, kTrailHalfWidth = 0.05, kTrailGrow = 0.05;
// a boost line (BoostTrail): about a second at 500 units / s, as wide as part of its engine's glow all along
constexpr double kBoostLength = 520, kBoostSpacing = 10, kBoostWidth = 0.45, kBoostFrom = 1.05;  // (kBoostFrom: craft +0x484)
constexpr double kTrailMinSpeed = 20;  // units / s: slower, no trail
constexpr size_t kMaxTrails = 48;      // (each one a game object and its points)
constexpr double kJump = 3000;         // units / s: faster, it was put somewhere else (no trail across the map)

constexpr double kSmokeAfter = 1.0, kSmokeEvery = 0.12;  // seconds of thinner puffs after the last shot, one every
constexpr double kHotFrom = 0.5, kHotEvery = 0.05;       // lasers that overheat: they smoke from this heat on, one puff every
constexpr double kDefaultTopSpeed = 110;                 // (a class with no top speed of its own known)

struct Smoke {
    double left = 0, next = 0;  // seconds still to smoke, to the next puff
};
struct Ship {
    u32 handle = 0;
    std::string smokeEffect;  // ("" none)
    double topSpeed = kDefaultTopSpeed;
    float scale = 1;
    float pos[3] = {};
    double speed = -1;        // units / s, smoothed; -1: not measured yet
    std::vector<u32> trails;  // one a "_contrail", kNoTrail while it has none
    std::vector<u32> boost;   // BoostTrail: one a "_glow" engine, as trails
    std::vector<Smoke> smokes;
    bool heats = false, cooling = false;  // gunHeat
    double heat = 0, nextHot = 0;
    size_t nextSecondary = 0;
    bool seen = false;
};
std::unordered_map<u32, Ship> s_ships;  // by object

void placeOf(u32 obj, float out[3]) {
    for (u32 k = 0; k < 3; k++) out[k] = pkf(obj + 0xA8 + 4 * k);
}
double distance(const float a[3], const float b[3]) {
    return std::hypot(double(a[0]) - b[0], double(a[1]) - b[1], double(a[2]) - b[2]);
}

Ship makeShip(const wmodels::Worn& w) {
    Ship s;
    s.handle = pk32(w.obj + 0x14), s.scale = w.scale;
    placeOf(w.obj, s.pos);
    if (const double v = objects::cruiseSpeed(track::objectClass(w.obj)); v > 0) s.topSpeed = v;
    s.smokeEffect = "gun_smoke";
    const nlohmann::json raw = msettings::raw(w.model);
    if (const auto e = raw.find("Entity"); raw.is_object() && e != raw.end() && e->is_object())
        if (const auto f = e->find("FireSmoke"); f != e->end() && f->is_string()) s.smokeEffect = f->get<std::string>();
    if (s.smokeEffect == "none") s.smokeEffect.clear();
    return s;
}

void puff(const Ship& s, const Matrix& at, double size) {
    const double pos[3] = {at[9], at[10], at[11]};
    effects::play(s.smokeEffect, pos, size * s.scale);
}

void release(Ctx& c, std::vector<u32>& trails) {
    const u32 handle = control::guestScratch(c);
    for (u32& t : trails) {
        if (t == kNoTrail) continue;
        wr32(handle, t);
        control::guestCall(c, gfn::FXTrailRelease, handle);
        t = kNoTrail;
    }
}
void release(Ctx& c, Ship& s) { release(c, s.trails), release(c, s.boost); }
size_t trailCount() {
    size_t n = 0;
    for (const auto& [obj, s] : s_ships)
        for (const std::vector<u32>* list : {&s.trails, &s.boost}) n += size_t(std::count_if(list->begin(), list->end(), [](u32 t) { return t != kNoTrail; }));
    return n;
}

struct TrailLook {
    double length, spacing, halfWidth, grow;
    u32 rgba = 0;  // (0: the game's white)
};
// one trail behind each of these places, made when it has none yet
void feed(Ctx& c, std::vector<u32>& trails, const std::vector<Matrix>& at, const std::vector<TrailLook>& looks) {
    if (trails.size() != at.size()) release(c, trails), trails.assign(at.size(), kNoTrail);
    const u32 handle = control::guestScratch(c), matrix = handle + 0x10;  // (4 + 48 bytes)
    for (size_t i = 0; i < at.size(); i++) {
        u32& t = trails[i];
        const TrailLook& l = looks[i];
        if (t != kNoTrail && !lua::wingcmd::objectOfHandle(t)) t = kNoTrail;  // (gone: the level's objects were cleared)
        if (t == kNoTrail) {
            if (trailCount() >= kMaxTrails) return;
            wr32(handle, kNoTrail);
            control::guestCall(c, gfn::FXTrailCreate, {handle}, {l.length, l.spacing, l.halfWidth, l.grow});
            t = rd32(handle);
            if (t == kNoTrail) return;
        }
        if (l.rgba) hardpoints::tintTrail(t, l.rgba);
        wr32(handle, t);
        for (u32 k = 0; k < 12; k++) wrf(matrix + 4 * k, at[i][k]);
        control::guestCall(c, gfn::FXTrailFeed, handle, matrix);
    }
}

void feedTrails(Ctx& c, u32 obj, Ship& s) {
    if (s.speed < kTrailMinSpeed) return release(c, s.trails);
    const std::vector<Matrix> tips = wmodels::skinSpots(obj, Spot::Contrail);
    feed(c, s.trails, tips, std::vector<TrailLook>(tips.size(), {kTrailLength, kTrailSpacing, kTrailHalfWidth * s.scale, kTrailGrow * kTrailLength / kTrailSpacing}));
}

// the player craft's boost lines (BoostTrail) behind its engines
void feedBoost(Ctx& c, u32 obj, Ship& s) {
    const u32 rgba = obj == rd32(gaddr::kPlayer) && pkf(obj + 0x484) > kBoostFrom ? objects::craftExtras(obj).boostTrail : 0;
    if (!rgba) return release(c, s.boost);
    std::vector<Matrix> at;
    std::vector<TrailLook> looks;
    for (const wmodels::SkinLights& l : wmodels::skinLights()) {
        if (l.obj != obj) continue;
        for (const wmodels::SkinNode& n : l.nodes) {
            if (n.kind != "glow" || !mdamage::isEngineGlow(n.name)) continue;
            Matrix m;
            for (u32 k = 0; k < 9; k++) m[k] = pkf(obj + 0x84 + 4 * k);
            std::copy(n.pos, n.pos + 3, &m[9]);
            at.push_back(m);
            looks.push_back({kBoostLength, kBoostSpacing, kBoostWidth * n.radius * s.scale, 0.0, rgba});
        }
    }
    feed(c, s.boost, at, looks);
}

void smokeOn(u32 obj, Ship& s, double dt) {
    if (std::none_of(s.smokes.begin(), s.smokes.end(), [](const Smoke& k) { return k.left > 0; })) return;
    const std::vector<Matrix> at = wmodels::skinSpots(obj, Spot::Smoke);
    for (size_t i = 0; i < s.smokes.size() && i < at.size(); i++) {
        Smoke& k = s.smokes[i];
        if (k.left <= 0) continue;
        k.left -= dt, k.next -= dt;
        if (k.next > 0) continue;
        k.next = kSmokeEvery;
        puff(s, at[i], 0.3 + 0.5 * std::max(0.0, k.left / kSmokeAfter));
    }
}

// lasers that overheat: thin from kHotFrom on, thick from the moment they are off until they are cool
void smokeHot(u32 obj, Ship& s, double dt) {
    if (!s.heats || s.smokeEffect.empty() || (!s.cooling && s.heat < kHotFrom) || (s.nextHot -= dt) > 0) return;
    s.nextHot = kHotEvery;
    for (const Matrix& at : wmodels::skinSpots(obj, Spot::Smoke)) puff(s, at, s.cooling ? 0.5 + 1.0 * s.heat : 0.6 * s.heat);
}

size_t nearest(const std::vector<Matrix>& list, const float p[3]) {
    size_t best = 0;
    for (size_t i = 1; i < list.size(); i++)
        if (distance(&list[i][9], p) < distance(&list[best][9], p)) best = i;
    return best;
}
}  // namespace

void frame(Ctx& c, bool inMission, double dt) {
    if (!inMission) return s_ships.clear();  // (the trails go with the level's objects)
    if (!(dt > 0)) return;
    for (auto& [obj, s] : s_ships) s.seen = false;
    for (const wmodels::Worn& w : wmodels::worn()) {
        auto it = s_ships.find(w.obj);
        if (it != s_ships.end() && it->second.handle != pk32(w.obj + 0x14)) release(c, it->second), s_ships.erase(it), it = s_ships.end();
        if (it == s_ships.end()) it = s_ships.emplace(w.obj, makeShip(w)).first;
        Ship& s = it->second;
        s.seen = true;
        float now[3];
        placeOf(w.obj, now);
        const double v = distance(now, s.pos) / dt;
        std::copy(now, now + 3, s.pos);
        if (!std::isfinite(v) || v > kJump) {
            release(c, s);
            continue;
        }
        s.speed = s.speed < 0 ? v : s.speed + (v - s.speed) * std::min(1.0, 6.0 * dt);
        feedTrails(c, w.obj, s);
        feedBoost(c, w.obj, s);
        smokeOn(w.obj, s, dt);
        smokeHot(w.obj, s, dt);
    }
    for (auto it = s_ships.begin(); it != s_ships.end();) {  // (shot down, removed, its skin taken off, the cockpit view)
        if (it->second.seen) {
            ++it;
            continue;
        }
        release(c, it->second);
        it = s_ships.erase(it);
    }
}

void fired(u32 handle, u32 mtx) {
    if (!handle || !guestPtr(mtx)) return;
    const auto it = std::find_if(s_ships.begin(), s_ships.end(), [&](const auto& e) { return e.second.handle == handle; });
    if (it == s_ships.end() || it->second.smokeEffect.empty() || it->second.heats) return;
    Ship& s = it->second;
    const std::vector<Matrix> smokes = wmodels::skinSpots(it->first, Spot::Smoke);
    if (smokes.empty()) return;
    s.smokes.resize(smokes.size());
    const float from[3] = {pkf(mtx + 0x24), pkf(mtx + 0x28), pkf(mtx + 0x2C)};
    const std::vector<Matrix> muzzles = wmodels::skinSpots(it->first, Spot::Muzzle);
    const size_t gun = nearest(muzzles, from);
    for (size_t i = 0; i < smokes.size(); i++) {
        const bool its = muzzles.empty() ? i == nearest(smokes, from) : nearest(muzzles, &smokes[i][9]) == gun;
        if (!its) continue;
        puff(s, smokes[i], 1.0);
        s.smokes[i] = {kSmokeAfter, kSmokeEvery};
    }
}

void gunHeat(u32 handle, double heat, bool cooling) {
    for (auto& [obj, s] : s_ships)
        if (s.handle == handle) s.heats = true, s.heat = heat, s.cooling = cooling;
}

float enginePower(u32 obj) {
    const auto it = s_ships.find(obj);
    if (it == s_ships.end() || it->second.speed < 0) return 1.f;
    return float(std::clamp(it->second.speed / it->second.topSpeed, 0.0, 1.5));
}

SecondaryLaunch::SecondaryLaunch(u32 handle, u32 mtx) {
    const u32 obj = guestPtr(mtx) ? wmodels::skinnedByHandle(handle) : 0;
    if (!obj) return;
    const std::vector<Matrix> pods = wmodels::skinSpots(obj, Spot::Secondary);
    if (pods.empty()) return;
    const auto it = s_ships.find(obj);
    const Matrix& pod = pods[it == s_ships.end() ? 0 : it->second.nextSecondary++ % pods.size()];
    at_ = mtx + 0x24;
    for (u32 k = 0; k < 3; k++) was_[k] = rd32(at_ + 4 * k), wrf(at_ + 4 * k, pod[9 + k]);
}
SecondaryLaunch::~SecondaryLaunch() {
    for (u32 k = 0; at_ && k < 3; k++) wr32(at_ + 4 * k, was_[k]);
}
}  // namespace rt::shipparts
