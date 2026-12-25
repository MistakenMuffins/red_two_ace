// Hardpoints H4 (objects\ craft files, SecondaryHardpoints / SecondaryFire; 2026-12-06: "vader's tie fires his
// clusters from both sides of his ship each shot"): the player's torpedoes and missiles leave from points of the craft's
// own choosing. Every player secondary launch goes through one of three launchers, each (fire matrix r3, damage r4,
// owner handle r5, ..., speed f1) -> MissileCreate? 7FC705A8: ProtonTorpedoFire 7FC70A6C (dumb), ProtonTorpedoFireHoming
// 7FC70EB4 (a lock), ClusterMissileLaunch 7FC71FEC (Vader's TIE, from SecondaryWeaponsUpdate? 7FC3A628), all returning
// the missile. "linked": the launch is made once per point (the first takes the game's, the others are free: no ammo);
// "alternate": each launch moves to the next point. Custom weapons C1 (thread "Add custom weapons", 2026-12-06):
// BombDrop 7FC73664 hooked too (bombs take the points as well), a WeaponSecondary file's "Fires" swaps the craft's own
// launcher for another one, and fire() is the one way in for a point whose weapon file fires a torpedo, cluster missile
// or bomb (cheats.cpp laserBoltFire: Hardpoints on the craft's guns). C2: Count / Spread (several shots, turned off the
// aim) and a blast for torpedoes and cluster missiles (BlastRadius / BlastDamage: where the missile ends, every object
// in the radius is hurt as the game's bomb does it). E1: a weapon file's "Effect" (objects\effects\, effects.cpp) plays
// where its torpedo / missile / bomb ends, and the imploder's stages play effect files too.
#include "hardpoints.h"
#include "control.h"
#include "cheats.h"
#include "object_track.h"
#include "effects.h"
#include "locking_rocket.h"
#include "model_damage.h"
#include "ship_parts.h"
#include "shoot_down.h"
#include "sonic_mine.h"
#include "space_debris.h"
#include "turret.h"
#include "weapon_models.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "objects.h"
#include "world_spawn.h"
#include "runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <random>
#include <string>
#include <vector>

namespace rt {
void hle_HomingMissileLaunch(Ctx& c);  // (objects.cpp: the shooter's Missile* stats, weapon_fire)
}

namespace rt::hardpoints {
using objects::Fires;
namespace {
constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr double kPi = 3.14159265358979;
u32 s_next = 0;  // "alternate": the next point
std::minstd_rand s_rng{20261206};

// Torpedoes / cluster missiles with a blast (C2): watched each frame until they are gone, then the blast where they
// last were
struct Blast {
    u32 obj = 0, handle = 0, owner = 0;
    double radius = 0, damage = 0;
    std::string effect;  // E1: played where it ends
    float pos[3] = {};
    bool seen = false;  // found alive once (else it was never a missile: dropped)
    std::chrono::steady_clock::time_point born;
};
std::vector<Blast> s_blasts;
u32 s_blastCraft = 0;  // the player's craft when they were fired (another one: a new mission, dropped)

void watch(u32 missile, u32 owner, double radius, double damage, const std::string& effect) {
    if (!(radius > 0) && effect.empty()) return;
    if (!guestPtr(missile) || s_blasts.size() >= 64) return;
    Blast b;
    b.obj = missile, b.handle = rd32(missile + 0x14), b.owner = owner;
    b.radius = std::clamp(radius, 0.0, 5000.0), b.damage = damage, b.effect = effect;
    for (u32 k = 0; k < 3; k++) b.pos[k] = pkf(missile + 0xA8 + 4 * k);
    b.born = std::chrono::steady_clock::now();
    s_blastCraft = rd32(kPlayerPtr);
    s_blasts.push_back(b);
}

// C2 Spread: `dst` = `src` (an object matrix, 0x40 bytes: right +0x00, up +0x0C, forward +0x18, position +0x24)
// turned at random up to `deg` degrees off its forward row (evenly over the cone's disc)
void spreadCopy(u32 src, u32 dst, double deg) {
    if (dst != src)
        for (u32 k = 0; k < 0x40; k += 4) wr32(dst + k, rd32(src + k));
    if (!(deg > 0)) return;
    std::uniform_real_distribution<double> u(0.0, 1.0);
    const double a = std::tan(std::min(deg, 89.0) * kPi / 180.0) * std::sqrt(u(s_rng));
    const double phi = u(s_rng) * 2.0 * kPi;
    double r[3], up[3], f[3], n[3];
    for (u32 k = 0; k < 3; k++) r[k] = pkf(src + 4 * k), up[k] = pkf(src + 0x0C + 4 * k), f[k] = pkf(src + 0x18 + 4 * k);
    const double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]), ul = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    const double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!(rl > 1e-6) || !(ul > 1e-6) || !(fl > 1e-6)) return;
    for (int k = 0; k < 3; k++) n[k] = f[k] / fl + a * (std::cos(phi) * r[k] / rl + std::sin(phi) * up[k] / ul);
    const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (double& v : n) v /= nl;
    // the right / up rows square to the new forward again (Gram-Schmidt), each row's length kept (a scaled matrix)
    auto square = [&](double* row, double len) {
        const double d = (row[0] * n[0] + row[1] * n[1] + row[2] * n[2]);
        for (int k = 0; k < 3; k++) row[k] -= d * n[k];
        const double l = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
        if (l > 1e-6)
            for (int k = 0; k < 3; k++) row[k] *= len / l;
    };
    square(r, rl);
    square(up, ul);
    for (u32 k = 0; k < 3; k++) {
        wrf(dst + 4 * k, r[k]);
        wrf(dst + 0x0C + 4 * k, up[k]);
        wrf(dst + 0x18 + 4 * k, n[k] * fl);
    }
}

// One launch the game's way, from matrix `mtx` (an object matrix, 0x40 bytes: rows, position +0x24, copied), with the
// registers and stack back as they were after; our scratch (matrix copy, homing params) sits below the caller's frame.
//   proton:  ProtonTorpedoFire 7FC70A6C (matrix r3, damage r4, owner handle r5, r6 0, speed f1)
//   cluster: ClusterMissileLaunch 7FC71FEC (matrix r3, damage r4, owner r5, homing params r6, speed f1); the params
//            from PlayerHomingParams 7FC68F4C (0x24 bytes), kind +0 = 9 and target +4 = -1 as Vader's TIE (it seeks)
//   bomb:    BombDrop 7FC73664 (matrix r3, r4 1, damage r5, owner r6, r7 1, r8 0, fuse? f1 (Y-wing cfg +0x184),
//            speed f2, blast radius f3) -> BombCreate 7FC72758 (radius at bomb +0x184, its square +0x188)
// Returns the missile / bomb object (0 when none was made).
u32 launchAs(Ctx& c, Fires kind, u32 mtx, s32 damage, double speed, double radius, u32 owner) {
    const objects::LaunchDefaults d = objects::launchDefaults(kind);
    if (!(speed > 0)) speed = d.speed;
    speed = cheats::projectileSpeed(speed, kind != Fires::Bomb);  // (keeps ahead of a sped-up craft, as the bolts)
    if (damage <= 0) damage = d.damage;
    const u32 scratch = (c.r[1] - 0x180u) & ~0xFu;  // matrix +0, homing params +0x40
    for (u32 k = 0; k < 0x40; k += 4) wr32(scratch + k, rd32(mtx + k));
    switch (kind) {
    case Fires::Proton:
        return ::rt::control::guestCall(c, gfn::TorpedoFire_orig, {scratch, u32(damage), owner, 0}, {speed}, scratch);
    case Fires::Cluster: {
        const u32 params = scratch + 0x40;
        ::rt::control::guestCall(c, gfn::PlayerHomingParams, {0, params}, {}, scratch);
        wr32(params, 9);
        wr32(params + 4, 0xFFFFFFFFu);
        return ::rt::control::guestCall(c, gfn::ClusterMissileLaunch_orig, {scratch, u32(damage), owner, params}, {speed}, scratch);
    }
    case Fires::Bomb:
        return ::rt::control::guestCall(c, gfn::BombDrop_orig, {scratch, 1, u32(damage), owner, 1, 0}, {d.fuse, speed, radius > 0 ? radius : d.radius}, scratch);
    default:
        return 0;
    }
}

// The imploder (2026-12-06: "shoot out a bomb, the bomb flies straight, stops for a second, then explosion, then
// collapses inside itself, any fighters within a set range get pulled in and destroyed (non-capital ships)"): a dumb
// torpedo from a weapon file with "Implode": true. Fly (StopAfter s, or until it hits something) -> hold (the torpedo
// stays where it is: its Update is skipped with flag +0 0x10 and it is still drawn; HoldEffect) -> explode (the torpedo
// removed, ObjectRemove 7FC0CFC8; ExplodeEffect) -> pull (PullTime s, PullEffect: by default a shell of puffs shrinking
// into the centre; every fighter, AI class kind "starship" (objects::classGroup), but the shooter within PullRadius is moved
// towards the centre each frame (position +0xA8), faster and faster up to PullSpeed, and destroyed with
// ObjectDamageByHandle? 7FCDD6B4 (100000, the shooter's kill) once within KillRadius; a TIE breaks apart first and its
// pieces are held in the core, space_debris.cpp) -> EndEffect, and the pieces fly out at BurstSpeed. The effect files
// (E1, objects\effects\imploder_*.json by default) grow with PullRadius / 300 and stretch with HoldTime / 1 s and
// PullTime / 2.5 s. Capital ships, turrets, ground units and props are left alone. Game time only (nothing moves while
// paused). A weapon file with "Shockwave" is Rebel Strike's sonic mine instead (sonic_mine.cpp).
struct Imploder {
    u32 obj = 0, handle = 0, owner = 0;
    objects::Shot::Implode m;
    int phase = 0;  // 0 fly, 1 hold, 2 explode, 3 pull, 4 burst
    double t = 0;
    float core[3] = {};
    std::vector<u32> killed;  // (pulled in and destroyed)
};

// A blast (C2's and fx.blast): every object of object list 9 (ObjectIterFirst? 7FC0CD94 (list r3, u16 iterator r4) /
// ObjectIterNext? 7FC0CE48 (iterator r3): handles, -1 at the end) but `owner` whose position (+0xA8) is within radius of
// pos takes damage x (1 - distance / radius) through ObjectDamageByHandle? 7FCDD6B4 (handle r3, amount r4, attacker r5:
// the kill is the shooter's). Returns the handles hurt.
std::vector<u32> hurt(Ctx& c, const double pos[3], double radius, double damage, u32 owner) {
    if (!(radius > 0)) return {};
    const u32 scratch = (c.r[1] - 0x100u) & ~0xFu;  // iterator +0
    const u32 iter = scratch;
    std::vector<std::pair<u32, s32>> hits;  // (damaged after the walk: a kill may change the lists)
    for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, {9, iter}, {}, scratch); h != 0xFFFFFFFFu && hits.size() < 128; h = ::rt::control::guestCall(c, gfn::ObjectIterNext, {iter}, {}, scratch)) {
        if (h == owner) continue;
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch);  // HandleToObject
        if (!guestPtr(obj)) continue;
        double d2 = 0;
        for (u32 k = 0; k < 3; k++) {
            const double v = double(pkf(obj + 0xA8 + 4 * k)) - pos[k];
            d2 += v * v;
        }
        if (!std::isfinite(d2) || d2 >= radius * radius) continue;
        const s32 amount = s32(std::lround(damage * (1.0 - std::sqrt(d2) / radius)));
        if (amount > 0) hits.emplace_back(h, amount);
    }
    std::vector<u32> out;
    for (const auto& [h, amount] : hits) {
        ::rt::control::guestCall(c, gfn::ObjectDamageByHandle, {h, u32(amount), owner}, {}, scratch);
        out.push_back(h);
    }
    mdamage::blast(pos, radius, damage);  // (destroyable placed custom models in reach, model_damage.cpp)
    return out;
}

std::vector<Imploder> s_imploders;
u32 s_implodeCraft = 0;

void implodeWatch(u32 torpedo, u32 owner, const objects::Shot::Implode& m) {
    if (!m.on || !guestPtr(torpedo)) return;
    if (!m.launchFx.empty()) {  // (where it leaves the craft: the sonic mine's release sound)
        double pos[3];
        for (u32 k = 0; k < 3; k++) pos[k] = pkf(torpedo + 0xA8 + 4 * k);
        effects::play(m.launchFx, pos);
    }
    if (m.shell) return sonicmine::watch(torpedo, owner, m);
    if (s_imploders.size() >= 8) return;
    Imploder im;
    im.obj = torpedo, im.handle = rd32(torpedo + 0x14), im.owner = owner, im.m = m;
    for (u32 k = 0; k < 3; k++) im.core[k] = pkf(torpedo + 0xA8 + 4 * k);
    s_implodeCraft = rd32(kPlayerPtr);
    s_imploders.push_back(im);
}

// "Trail": false (weapon file, objects::ModelRef): a torpedo / missile's smoke trail (its handle at +0xFC, made by
// FXTrailCreate 7FC7AD78 in the launch) let go at once (FXTrailRelease 7FC7AE18: what there is fades) and the handle set
// to none (-1), so its trail update (WPNHomingClusterMissile::Move? 7FC712D0, vt +0x5C of all 4 missile classes -> FXTrailFeed 7FC7AE74) feeds nothing; both skip a -1
// and a torpedo's flame (TorpedoLaunchEffect 7FC7A2A8: a particle emitter riding the torpedo, made by both torpedo
// launches; its handle is not kept) is not made while s_noFlame is set (hle_TorpedoLaunchEffect)
bool s_noFlame = false;
// The heat shimmer behind a torpedo / missile: its update (WPNHomingClusterMissile+::Update 7FC706F8, all of them)
// adds the frame time to +0xF4 and, each time it passes a step, calls ExplosionSpawn 7FC794C4(0, its matrix): a
// refraction puff (DistortMeshCreate 7FD32384). +0xF4 set far below 0 never gets there.
void dropTrail(Ctx& c, u32 obj) {
    if (!guestPtr(obj)) return;
    const u32 scratch = (c.r[1] - 0x400u) & ~0xFu;
    ::rt::control::guestCall(c, gfn::FXTrailRelease, {obj + 0xFC}, {}, scratch);
    wr32(obj + 0xFC, 0xFFFFFFFFu);
    wrf(obj + 0xF4, -1e30);
}

// "TrailColor" (weapon file, objects::ModelRef): each tinted trail's colour by its handle (FXTrailCreate's, kept in the
// missile at +0xFC; the trail object's +0x14). OBJFXTrail::Draw 7FC7B278 makes its tube white (GXSetTevColorIn 0x80036468
// stage 0: ZERO, ZERO, ZERO, ONE); while a tinted one draws (trailDrawBegin / trailDrawEnd around hle_OBJFXTrailDraw)
// that ONE becomes KONST, konst colour K3 (hle_GXSetTevColorIn), and stage 0's konst select is put back after
std::unordered_map<u32, u32> s_trailRgba;
u32 s_drawRgba = 0;         // the trail being drawn's colour (0: the game's white)
bool s_drawKsel = false;    // stage 0's konst select was changed for it
u32 s_drawOldKsel = 0;      // (what it was)

// a launch's smoke trail as its weapon file says: dropped ("Trail": false) or tinted ("TrailColor")
void trailOf(Ctx& c, u32 obj, const objects::ModelRef& m, bool bomb) {
    if (bomb || !guestPtr(obj)) return;
    if (!m.trail) return dropTrail(c, obj);
    const u32 h = rd32(obj + 0xFC);
    if (!m.trailRgba || (h >> 16) == 0xFFFFu) return;
    tintTrail(h, m.trailRgba);
}

// one of the imploder's effect files at its centre (E1; "" none)
void implodeFx(const Imploder& im, const std::string& name, double time) {
    if (name.empty()) return;
    const double pos[3] = {im.core[0], im.core[1], im.core[2]};
    effects::play(name, pos, im.m.radius / 300.0, time);
}

// one frame of one imploder; false when it is over
bool implodeStep(Ctx& c, u32 scratch, Imploder& im, double dt) {
    const bool alive = im.obj && ::rt::control::guestCall(c, gfn::HandleToObject, {im.handle}, {}, scratch) == im.obj;  // HandleToObject
    if (!alive) im.obj = 0;
    switch (im.phase) {
    case 0:  // fly
        im.t += dt;
        if (alive)
            for (u32 k = 0; k < 3; k++) im.core[k] = pkf(im.obj + 0xA8 + 4 * k);
        if (alive && im.t < im.m.stopAfter) return true;
        im.phase = alive ? 1 : 2;  // (it hit something: straight to the explosion)
        im.t = 0;
        if (alive) implodeFx(im, im.m.holdFx, im.m.hold);
        return true;
    case 1:  // hold: the torpedo hangs there
        if (alive) wr32(im.obj, rd32(im.obj) | 0x10u);
        im.t += dt;
        if (im.t >= im.m.hold) im.phase = 2;
        return true;
    case 2:  // explode
        if (alive) ::rt::control::guestCall(c, gfn::ObjectRemove, {im.obj}, {}, scratch);  // ObjectRemove
        im.obj = 0;
        implodeFx(im, im.m.explodeFx, 1.0);
        implodeFx(im, im.m.pullFx, im.m.pullTime / 2.5);
        im.phase = 3, im.t = 0;
        return true;
    case 3: {  // pull
        im.t += dt;
        const double core[3] = {im.core[0], im.core[1], im.core[2]};
        if (im.m.burstSpeed > 0) spacedebris::pull(core, im.m.radius, im.m.pullSpeed);
        const double frac = std::min(1.0, im.t / im.m.pullTime);
        const double step = im.m.pullSpeed * (0.3 + 0.7 * frac) * dt;
        const u32 iter = scratch;
        std::vector<u32> kill;
        for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, {9, iter}, {}, scratch); h != 0xFFFFFFFFu; h = ::rt::control::guestCall(c, gfn::ObjectIterNext, {iter}, {}, scratch)) {
            if (h == im.owner || std::find(im.killed.begin(), im.killed.end(), h) != im.killed.end()) continue;
            const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch);
            if (!guestPtr(obj) || objects::classGroup(track::objectClass(obj)) != "starship") continue;
            double v[3], d2 = 0;
            for (u32 k = 0; k < 3; k++) v[k] = double(im.core[k]) - pkf(obj + 0xA8 + 4 * k), d2 += v[k] * v[k];
            if (!std::isfinite(d2) || d2 >= im.m.radius * im.m.radius) continue;
            const double d = std::sqrt(d2);
            if (d - step <= im.m.killRadius) {
                kill.push_back(h);
                continue;
            }
            for (u32 k = 0; k < 3; k++) wrf(obj + 0xA8 + 4 * k, pkf(obj + 0xA8 + 4 * k) + v[k] / d * step);
        }
        for (const u32 h : kill) {  // (after the walk: a kill may change the lists)
            im.killed.push_back(h);
            if (im.m.burstSpeed > 0) spacedebris::breakApart(c, ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch), scratch);
            ::rt::control::guestCall(c, gfn::ObjectDamageByHandle, {h, 100000u, im.owner}, {}, scratch);  // ObjectDamageByHandle
        }
        if (frac >= 1.0) im.phase = 4, im.t = 0;
        return true;
    }
    default: {  // burst, a moment later: the last kills' pieces are counted from their first update
        im.t += dt;
        if (im.t < 0.1) return true;
        implodeFx(im, im.m.endFx, 1.0);
        const double core[3] = {im.core[0], im.core[1], im.core[2]};
        if (im.m.burstSpeed > 0) spacedebris::burst(core, im.m.radius, im.m.burstSpeed);
        return false;
    }
    }
}

void implodeFrame(Ctx& c) {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::clamp(std::chrono::duration<double>(now - last).count(), 0.0, 0.1);
    last = now;
    if (s_imploders.empty()) return;
    if (!s_implodeCraft || rd32(kPlayerPtr) != s_implodeCraft) {  // (the mission ended or changed)
        s_imploders.clear();
        return;
    }
    if (rd32(gaddr::kGameState) != 0) return;  // (paused, a cutscene: everything waits)
    const u32 scratch = (c.r[1] - 0x80u) & ~0xFu;  // iterator +0
    std::erase_if(s_imploders, [&](Imploder& im) { return !implodeStep(c, scratch, im, dt); });
}

// Rebel Strike's missile flight (objects::Weave, RS-WEAPONS.md 2b; RS HomingWeave 7F30A8FC): every frame a watched
// torpedo / missile is moved by the change of its weave offset, in its own side / up plane (rows +0x84 / +0x90), so the
// game's own homing keeps steering it at the target while it corkscrews or hops round the way there. The offset grows
// in over the first FadeIn units from where it was fired and shrinks to nothing within FadeOut of the nearest object
// (object list 9, not the shooter) as it closes in (RS: 0.5 (1 - cos (pi x)) both ways). TrailEffect plays behind it.
struct Weaver {
    u32 obj = 0, handle = 0, owner = 0;
    objects::Weave w;
    float from[3] = {};
    double angle = 0, dirSign = 1;  // corkscrew
    double hopA[2] = {}, hopB[2] = {}, hopT = 1, hopRate = 1;  // jinks: from A to B, t 0..1
    double last[3] = {};   // the world offset applied so far
    double trailT = 0;
};
std::vector<Weaver> s_weavers;
u32 s_weaveCraft = 0;
constexpr size_t kMaxWeavers = 16;

void weaveWatch(u32 missile, u32 owner, const objects::Weave& w) {
    if (!w.on() || !guestPtr(missile) || s_weavers.size() >= kMaxWeavers) return;
    Weaver v;
    v.obj = missile, v.handle = rd32(missile + 0x14), v.owner = owner, v.w = w;
    for (u32 k = 0; k < 3; k++) v.from[k] = pkf(missile + 0xA8 + 4 * k);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    v.dirSign = u(s_rng) < 0.5 ? -1.0 : 1.0;
    v.angle = u(s_rng) * 360.0;
    v.hopT = 1;  // (picks its first hop at once)
    s_weaveCraft = rd32(kPlayerPtr);
    s_weavers.push_back(v);
}

double easeCos(double x) { return 0.5 * (1.0 - std::cos(kPi * std::clamp(x, 0.0, 1.0))); }

// false: it is gone
bool weaveStep(Ctx& c, u32 scratch, Weaver& v, double dt) {
    if (!v.obj || ::rt::control::guestCall(c, gfn::HandleToObject, {v.handle}, {}, scratch) != v.obj) return false;  // HandleToObject
    double pos[3];
    for (u32 k = 0; k < 3; k++) pos[k] = pkf(v.obj + 0xA8 + 4 * k);
    if (!std::isfinite(pos[0] + pos[1] + pos[2])) return false;
    const objects::Weave& w = v.w;
    if (!w.trailFx.empty() && (v.trailT -= dt) <= 0) {
        v.trailT = w.trailEvery;
        effects::play(w.trailFx, pos);
    }
    if (!w.mode) return true;
    // the envelope: in over FadeIn from where it left, out within FadeOut of the nearest object
    double flown2 = 0;
    for (int k = 0; k < 3; k++) flown2 += (pos[k] - v.from[k]) * (pos[k] - v.from[k]);
    double env = w.fadeIn > 0 ? easeCos(std::sqrt(flown2) / w.fadeIn) : 1.0;
    if (w.fadeOut > 0 && env > 0) {
        double near2 = 1e30;
        const u32 iter = scratch;
        for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, {9, iter}, {}, scratch); h != 0xFFFFFFFFu; h = ::rt::control::guestCall(c, gfn::ObjectIterNext, {iter}, {}, scratch)) {
            if (h == v.owner || h == v.handle) continue;
            const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch);
            if (!guestPtr(o)) continue;
            double d2 = 0;
            for (u32 k = 0; k < 3; k++) d2 += (double(pkf(o + 0xA8 + 4 * k)) - pos[k]) * (double(pkf(o + 0xA8 + 4 * k)) - pos[k]);
            if (std::isfinite(d2)) near2 = std::min(near2, d2);
        }
        env *= easeCos(std::sqrt(near2) / w.fadeOut);
    }
    // the offset in its own side / up plane
    double x = 0, y = 0;
    if (w.mode == 1) {
        v.angle = std::fmod(v.angle + v.dirSign * w.speed * dt, 360.0);
        x = std::cos(v.angle * kPi / 180.0) * w.size, y = std::sin(v.angle * kPi / 180.0) * w.size;
    } else {
        v.hopT += v.hopRate * dt;
        if (v.hopT >= 1.0) {
            std::uniform_real_distribution<double> u(-1.0, 1.0);
            v.hopA[0] = v.hopB[0], v.hopA[1] = v.hopB[1];
            do v.hopB[0] = u(s_rng), v.hopB[1] = u(s_rng);
            while (v.hopB[0] * v.hopB[0] + v.hopB[1] * v.hopB[1] > 1.0);
            v.hopB[0] *= w.size, v.hopB[1] *= w.size;
            const double len = std::hypot(v.hopB[0] - v.hopA[0], v.hopB[1] - v.hopA[1]);
            v.hopRate = std::clamp(w.speed / std::max(len, 1e-3), 0.2, 20.0);
            v.hopT = 0;
        }
        const double e = easeCos(v.hopT);
        x = v.hopA[0] + (v.hopB[0] - v.hopA[0]) * e, y = v.hopA[1] + (v.hopB[1] - v.hopA[1]) * e;
    }
    double now[3];
    for (u32 k = 0; k < 3; k++) now[k] = env * (x * pkf(v.obj + 0x84 + 4 * k) + y * pkf(v.obj + 0x90 + 4 * k));
    for (u32 k = 0; k < 3; k++) {
        const double moved = pos[k] + now[k] - v.last[k];
        if (std::isfinite(moved)) wrf(v.obj + 0xA8 + 4 * k, moved);
        v.last[k] = now[k];
    }
    return true;
}

void weaveFrame(Ctx& c) {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::clamp(std::chrono::duration<double>(now - last).count(), 0.0, 0.1);
    last = now;
    if (s_weavers.empty()) return;
    if (!s_weaveCraft || rd32(kPlayerPtr) != s_weaveCraft) {  // (the mission ended or changed)
        s_weavers.clear();
        return;
    }
    if (rd32(gaddr::kGameState) != 0) return;  // (paused: they wait)
    const u32 scratch = (c.r[1] - 0x80u) & ~0xFu;  // iterator +0
    std::erase_if(s_weavers, [&](Weaver& v) { return !weaveStep(c, scratch, v, dt); });
}

// Cooldown per point of the player's craft (gun 0-3, extras 4+)
std::array<std::chrono::steady_clock::time_point, 4 + 16> s_lastShot{};

// the launch from the player's craft: at its SecondaryHardpoints (the original call once per point, or at the next
// one); `self`: which launcher this is. Its WeaponSecondary file's "Fires" naming another one fires that instead (C1),
// Count / Spread make several from each point and BlastRadius / BlastDamage give torpedoes / missiles a blast (C2)
void launch(Ctx& c, void (*orig)(Ctx&), Fires self, bool bomb = false) {
    const u32 craft = rd32(kPlayerPtr);
    const u32 owner = c.r[bomb ? 6 : 5];
    if (!craft || owner != rd32(craft + 0x14)) {
        // (an AI's: its BombSpeed / BombDamage / BombRadius, weapon_fire; API 2.0; false: world.set_weapons_on stopped it)
        const shipparts::SecondaryLaunch pod(owner, c.r[3]);  // (a custom ship's: from its next "_secondary")
        if (bomb && !objects::aiBombDrop(c)) return void(c.r[3] = 0);
        orig(c);
        return;
    }
    // RS hold-to-lock missiles (locking_rocket.cpp): the game's own trigger fires nothing; the count it took is given back
    if (lockrocket::owns(craft)) {
        lockrocket::refund(craft);
        c.r[3] = 0;  // (no missile made)
        return;
    }
    double radius = 0;
    const Fires swap = objects::secondaryFires(craft, &radius);
    const objects::SecondaryExtras ex = objects::secondaryExtras(craft);
    // the craft's own launch (its damage; a missile's speed carries over to another missile) made with the other launcher
    const bool swapped = swap != Fires::Laser && swap != self;
    const Fires kind = swapped ? swap : self;
    const s32 damage = s32(c.r[bomb ? 5 : 4]);
    const double speed = !bomb && swap != Fires::Bomb ? c.f[1] : 0.0;  // (0: the other launcher's own)
    // the game's own launch keeps ahead of a sped-up craft too (torpedo / missile f1, bomb f2); launchAs does its own
    if (const int fs = bomb ? 2 : 1; std::isfinite(c.f[fs]) && c.f[fs] > 0.0)
        c.f[fs] = c.ps1[fs] = rsingle(cheats::projectileSpeed(c.f[fs], !bomb));
    const double blast = kind != Fires::Bomb ? ex.radius : 0.0;  // (a bomb's radius is its own: BombDrop f3)
    const double blastDamage = ex.blastDamage > 0 ? ex.blastDamage : double(damage);
    // the launch from the matrix at t.r[3]: Count of them, each turned by Spread
    auto shoot = [&](Ctx& t) {
        const Ctx args = t;
        Ctx first = args;
        for (int k = 0; k < std::max(1, ex.count); k++) {
            t = args;
            u32 mtx = args.r[3];
            if (ex.count > 1 || ex.spread > 0) {
                mtx = (args.r[1] - 0x140u) & ~0xFu;  // (below a moved point's copy at r1 - 0x100)
                spreadCopy(args.r[3], mtx, ex.spread);
                t.r[3] = mtx;
                t.r[1] = (mtx - 0x100u) & ~0xFu;
            }
            u32 made;
            s_noFlame = !ex.model.trail;
            if (swapped) {
                made = launchAs(t, swap, mtx, damage, speed, radius, owner);
            } else {
                orig(t);
                made = t.r[3];
            }
            s_noFlame = false;
            if (kind == Fires::Proton && ex.implode.on) implodeWatch(made, owner, ex.implode);
            else watch(made, owner, blast, blastDamage, ex.effect);
            if (kind != Fires::Bomb && !ex.implode.on) weaveWatch(made, owner, ex.weave);  // (RS missile flight)
            wmodels::attach(made, ex.model);  // (M3: its Model)
            trailOf(t, made, ex.model, kind == Fires::Bomb);
            if (!k) first = t;
        }
        t = first;
        t.r[1] = args.r[1];
    };
    static std::vector<std::array<float, 3>> points;
    const bool linked = objects::secondaryPoints(craft, points);
    if (points.empty()) {
        shoot(c);
        return;
    }
    const Ctx args = c;
    Ctx first = args;
    const size_t n = linked ? points.size() : 1;
    for (size_t i = 0; i < n; i++) {
        const std::array<float, 3>& p = points[linked ? i : s_next++ % points.size()];
        c = args;
        const u32 mtx = (args.r[1] - 0x100u) & ~0xFu;  // a copy of the launch matrix below the caller's frame
        for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, rd32(args.r[3] + k));  // (an object matrix: rows, position +0x24)
        for (u32 k = 0; k < 3; k++) wr32(mtx + 0x24 + 4 * k, fbits(p[k]));
        c.r[1] = (mtx - 0x100u) & ~0xFu;
        c.r[3] = mtx;
        shoot(c);
        if (!i) first = c;
    }
    c = first;  // (the first launch's result: the missile)
    c.r[1] = args.r[1];
}

// the blast of a torpedo / missile that is gone (C2), as WPNBomb::Update 7FC72D30 does a bomb's: every object of
// object list 9 (ObjectIterFirst? 7FC0CD94 (list r3, u16 iterator r4) / ObjectIterNext? 7FC0CE48 (iterator r3):
// handles, -1 at the end) but the shooter, within the radius of its position (+0xA8), takes damage x (1 - distance /
// radius) through ObjectDamageByHandle? 7FCDD6B4 (handle r3, amount r4, attacker r5: the kill is the shooter's); its
// Effect file (E1, default "blast") plays there, grown by radius / 80
std::vector<u32> explode(Ctx& c, const Blast& b) {
    if (!b.effect.empty()) {
        const double pos[3] = {b.pos[0], b.pos[1], b.pos[2]};
        effects::play(b.effect, pos, b.radius > 0 ? std::clamp(b.radius / 80.0, 0.25, 3.0) : 1.0);
    }
    const double pos[3] = {b.pos[0], b.pos[1], b.pos[2]};
    return hurt(c, pos, b.radius, b.damage, b.owner);
}
}  // namespace

std::vector<u32> blastAt(Ctx& c, const double pos[3], double radius, double damage, u32 owner) {
    Blast b;
    b.owner = owner, b.radius = std::clamp(radius, 0.0, 5000.0), b.damage = damage;
    for (int k = 0; k < 3; k++) b.pos[k] = float(pos[k]);
    return explode(c, b);
}

bool fire(Ctx& c, u32 craft, u32 matrix, const objects::Shot& s, u32 owner) {
    (void)craft;
    if (s.fires == Fires::Laser || s.fires == Fires::Ion) return false;
    if (s.fires == Fires::None) return true;  // (a silent gun)
    if (s.cooldown > 0 && s.slot >= 0 && size_t(s.slot) < s_lastShot.size()) {
        const auto now = std::chrono::steady_clock::now();
        auto& last = s_lastShot[size_t(s.slot)];
        if (now - last < std::chrono::duration<double>(s.cooldown)) return true;  // (still cooling: nothing this shot)
        last = now;
    }
    const Ctx saved = c;
    const u32 mtx = (saved.r[1] - 0x140u) & ~0xFu;  // (below a moved point's copy at r1 - 0x100)
    for (int k = 0; k < std::max(1, s.count); k++) {
        spreadCopy(matrix, mtx, s.spread);
        c.r[1] = (mtx - 0x40u) & ~0xFu;
        s_noFlame = !s.model.trail;
        const u32 made = launchAs(c, s.fires, mtx, s.damage, s.speed, s.fires == Fires::Bomb ? s.radius : 0.0, owner);
        s_noFlame = false;
        if (s.implode.on) implodeWatch(made, owner, s.implode);
        else watch(made, owner, s.fires != Fires::Bomb ? s.radius : 0.0, s.blastDamage > 0 ? s.blastDamage : double(s.damage), s.effect);
        wmodels::attach(made, s.model);  // (M3: its Model)
        trailOf(c, made, s.model, s.fires == Fires::Bomb);
        c = saved;
    }
    return true;
}

void spread(u32 src, u32 dst, double deg) { spreadCopy(src, dst, deg); }

u32 launchFrom(Ctx& c, Fires kind, u32 obj, s32 damage, double ahead, u32 sound) {
    if (!guestPtr(obj) || kind == Fires::Laser || kind == Fires::None) return 0;
    const u32 owner = rd32(obj + 0x14);  // (the object's handle)
    const Ctx saved = c;
    const u32 mtx = (saved.r[1] - 0x140u) & ~0xFu;  // (as fire: below the caller's frame, above launchAs' scratch)
    for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, rd32(obj + 0x84 + k));  // (rows, position +0x24)
    double n[3], len = 0;
    for (u32 k = 0; k < 3; k++) n[k] = pkf(mtx + 0x18 + 4 * k), len += n[k] * n[k];
    len = std::sqrt(len);
    if (std::isfinite(len) && len > 1e-6 && ahead > 0)
        for (u32 k = 0; k < 3; k++) wrf(mtx + 0x24 + 4 * k, pkf(mtx + 0x24 + 4 * k) + n[k] / len * ahead);
    c.r[1] = (mtx - 0x40u) & ~0xFu;
    u32 made = 0;
    if (kind == Fires::Ion) {  // LaserBoltFire 7FC6F1D0 (matrix r3, look r4 = 2 ion, damage r5, owner r6, player r7 0;
                               // f1 width, f2 length, f3 speed, f4 the shooter's speed; f5 -> bolt +0x70, f6 its
                               // acceleration +0x58, f7 its top speed +0x5C: 0, as the AI's AiLaserBoltFire passes them.
                               // Left as they were, a bolt sped off out of sight at once: node guns 2026-12-11)
        const objects::LaunchDefaults d = objects::launchDefaults(Fires::Ion);
        const u32 scratch = (c.r[1] - 0x180u) & ~0xFu;
        for (u32 k = 0; k < 0x40; k += 4) wr32(scratch + k, rd32(mtx + k));
        ::rt::control::guestCall(c, gfn::BoltFire_orig, {scratch, 2, u32(damage > 0 ? damage : d.damage), owner, 0}, {d.width > 0 ? d.width : 1.0, d.length > 0 ? d.length : 10.0, d.speed > 0 ? d.speed : 600.0, 0.0, 0.0, 0.0, 0.0}, scratch);
        made = 1;
    } else {
        made = launchAs(c, kind, mtx, damage, 0.0, 0.0, owner);
    }
    if (sound != 0xFFFFFFFFu) {  // (SoundPlay? (sound id r3, matrix r4: position +0x24, r5 0): a 3D sound at the object)
        ::rt::control::guestCall(c, gfn::SoundPlay_orig, {sound, obj + 0x84, 0}, {}, (c.r[1] - 0x180u) & ~0xFu);
    }
    c = saved;
    return made;
}

// One TIE fighter homing missile from matrix `mtx` (0x40 bytes) at handle `target` (aim handle `aim`, as an AI gun's
// +8 / +0xC), through hle_HomingMissileLaunch (the owner's Missile* stats). The params as OBJtieFighter::FireMissile?
// 7FCF7DB8 builds them: kind 0x3B, target {handle, aim}, then the AI missile table's entry 1 (the TIE fighter's)
// +8..+0x1C at +0xC..+0x20 (+0xC homing turn rate); its scratch sits below mtx. speed 0: the table's.
u32 homingFrom(Ctx& c, u32 mtx, s32 damage, u32 owner, u32 target, u32 aim, double speed = 0.0) {
    const u32 kEntry = GA(0x8005CB48u) + 32u;
    const u32 params = (mtx - 0x40u) & ~0xFu;
    wr32(params, 0x3B);
    wr32(params + 4, target);
    wr32(params + 8, aim);
    for (u32 k = 0; k < 0x18; k += 4) wr32(params + 0xC + k, rd32(kEntry + 8 + k));
    return ::rt::control::guestCall(c, hle_HomingMissileLaunch, {mtx, u32(damage > 0 ? damage : s32(rd32(kEntry + 4))), owner, params},
                                    {speed > 0 ? speed : s2d(rd32(kEntry))}, params);
}

u32 launchHoming(Ctx& c, u32 obj, s32 damage, double ahead, u32 sound) {
    if (!guestPtr(obj)) return 0;
    if (const std::vector<u32> m = worldspawn::flockMembers(obj); !m.empty()) obj = m.front();  // (a flight group: its first fighter)
    if (!guestPtr(obj) || (rd32(obj) & 2u)) return 0;
    const u32 owner = rd32(obj + 0x14);
    const Ctx saved = c;
    const u32 mtx = (saved.r[1] - 0x140u) & ~0xFu;
    for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, rd32(obj + 0x84 + k));
    double n[3], len = 0;
    for (u32 k = 0; k < 3; k++) n[k] = pkf(mtx + 0x18 + 4 * k), len += n[k] * n[k];
    len = std::sqrt(len);
    if (std::isfinite(len) && len > 1e-6 && ahead > 0)
        for (u32 k = 0; k < 3; k++) wrf(mtx + 0x24 + 4 * k, pkf(mtx + 0x24 + 4 * k) + n[k] / len * ahead);
    const u32 craft = rd32(kPlayerPtr);
    const u32 made = homingFrom(c, mtx, damage, owner, guestPtr(craft) ? rd32(craft + 0x14) : 0xFFFFFFFFu, 0);
    if (sound != 0xFFFFFFFFu) {
        ::rt::control::guestCall(c, gfn::SoundPlay_orig, {sound, obj + 0x84, 0}, {}, (c.r[1] - 0x180u) & ~0xFu);
    }
    c = saved;
    return made;
}

namespace {
struct MuzzleCatch {
    bool on = false;
    std::vector<std::array<u32, 16>> got;
} s_catch;
}  // namespace
void muzzleCatchBegin() { s_catch.on = true, s_catch.got.clear(); }
std::vector<std::array<u32, 16>> muzzleCatchEnd() {
    s_catch.on = false;
    return std::move(s_catch.got);
}
bool muzzleCatching() { return s_catch.on; }
bool muzzleCatch(u32 mtx) {
    if (!s_catch.on) return false;
    if (guestPtr(mtx) && s_catch.got.size() < 4) {
        std::array<u32, 16> m{};
        for (u32 k = 0; k < 16; k++) m[k] = rd32(mtx + 4 * k);
        s_catch.got.push_back(m);
    }
    return true;
}

u32 gunLaunch(Ctx& c, u32 gun, const guns::GunLaunch& l, const std::vector<std::array<u32, 16>>& muzzles) {
    const u32 owner = guestPtr(gun) ? rd32(gun + 0x68) : 0;
    if (!guestPtr(owner) || (rd32(owner) & 2u) || l.kind == guns::Launch::Own) return 0;
    if (muzzles.size() > 1) {  // (twin guns: one launch from each)
        u32 made = 0;
        for (const auto& m : muzzles) made = gunLaunch(c, gun, l, {m});
        return made;
    }
    const Ctx saved = c;
    const u32 mtx = (saved.r[1] - 0x140u) & ~0xFu;
    c.r[1] = (mtx - 0x80u) & ~0xFu;  // (every call's frame below our matrix and params)
    if (muzzles.size() == 1) {  // (where and how its own shot would have gone)
        for (u32 k = 0; k < 16; k++) wr32(mtx + 4 * k, muzzles[0][k]);
    } else {
        for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, rd32(owner + 0x84 + k));
        // the muzzle: a turret's barrel node (+0x288, the node its own fire functions shoot from), else the gun's own node
        // (+0x70, s16), else the owner's middle; then bent toward the (led) target as the game's fire functions do
        s32 node = s32(s16(rd16(gun + 0x70)));
        if (turret::isTurret(owner)) node = s32(rd32(owner + 0x288));
        if (node >= 0 && rd32(owner + 0xC8)) ::rt::control::guestCall(c, gfn::ModelNodeMatrix, mtx, rd32(owner + 0xC8), owner + 0x84, u32(node));
        ::rt::control::guestCall(c, gfn::AiGunAimFix, gun, mtx, 0);
    }
    const u32 me = rd32(owner + 0x14);
    u32 made = 0, sound = l.sound;
    s_noFlame = !l.model.trail;  // (a custom Model: no game launch flame, its trail dropped below, unless Trail)
    switch (l.kind) {
    case guns::Launch::Homing:
        made = homingFrom(c, mtx, l.damage, me, rd32(gun + 8), rd32(gun + 0xC), l.speed);
        if (sound == 0xFFFFFFFFu) sound = 0xEA;  // (the TIE's missile)
        break;
    case guns::Launch::Ion: {
        const objects::LaunchDefaults d = objects::launchDefaults(Fires::Ion);
        const u32 scratch = (c.r[1] - 0x180u) & ~0xFu;
        for (u32 k = 0; k < 0x40; k += 4) wr32(scratch + k, rd32(mtx + k));
        const double w = l.width > 0 ? l.width : d.width > 0 ? d.width : 1.0, len = l.length > 0 ? l.length : d.length > 0 ? d.length : 10.0,
                     sp = l.speed > 0 ? l.speed : d.speed > 0 ? d.speed : 600.0;
        ::rt::control::guestCall(c, gfn::BoltFire_orig, {scratch, 2, u32(l.damage > 0 ? l.damage : d.damage), me, 0}, {w, len, sp, 0.0, 0.0, 0.0, 0.0}, scratch);
        made = 1;
        if (sound == 0xFFFFFFFFu) sound = 0x118;  // (the Star Destroyer's ion cannon)
        break;
    }
    default: {
        const Fires f = l.kind == guns::Launch::Proton ? Fires::Proton : l.kind == guns::Launch::Cluster ? Fires::Cluster : Fires::Bomb;
        {
            const shipparts::SecondaryLaunch pod(me, mtx);  // (a custom ship's: from its next "_secondary")
            made = launchAs(c, f, mtx, l.damage, l.speed, 0.0, me);
        }
        if (sound == 0xFFFFFFFFu) sound = f == Fires::Proton ? 0x5u : f == Fires::Cluster ? 0xEAu : 0xE9u;  // (X-wing torpedo, TIE missile, TIE bomber)
        break;
    }
    }
    s_noFlame = false;
    if (l.kind != guns::Launch::Ion && guestPtr(made)) {  // (the weapon file's Model on it: M3, as the player's weapons)
        wmodels::attach(made, l.model);
        trailOf(c, made, l.model, l.kind == guns::Launch::Bomb);
        shootdown::add(made, me, l.shootDown);  // (its weapon file's Destroyable)
    }
    if (sound != 0xFFFFFFFFu) ::rt::control::guestCall(c, gfn::SoundPlay_orig, {sound, mtx, 0}, {}, (c.r[1] - 0x180u) & ~0xFu);
    c = saved;
    return made;
}

bool shootFrom(Ctx& c, u32 obj, const double from[3], const double dir[3], int look, s32 damage, double speed, double width,
               double length, u32 sound) {
    // obj 0: nobody's shot (owner -1, as the Death Star trench's hidden gun, ScriptSnipePlayer? 7FC93C84): it belongs to
    // no side and hits whatever it meets, the player included (2026-12-15)
    if (obj && (!guestPtr(obj) || (rd32(obj) & 2u))) return false;
    double f[3] = {dir[0], dir[1], dir[2]};
    const double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!std::isfinite(fl) || fl < 1e-9) return false;
    for (double& v : f) v /= fl;
    // rows: right, up, forward (+0x18, the bolt's way), position +0x24 (as an object matrix)
    double up[3] = {0, 1, 0};
    if (std::abs(f[1]) > 0.99) up[0] = 1, up[1] = 0;
    double r[3] = {up[1] * f[2] - up[2] * f[1], up[2] * f[0] - up[0] * f[2], up[0] * f[1] - up[1] * f[0]};
    const double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    for (double& v : r) v /= rl;
    const double u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
    const objects::LaunchDefaults d = objects::launchDefaults(Fires::Ion);
    const u32 owner = obj ? rd32(obj + 0x14) : 0xFFFFFFFFu;
    const u32 mtx = (c.r[1] - 0x180u) & ~0xFu;
    for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, 0);
    for (u32 k = 0; k < 3; k++) {
        wrf(mtx + 0x00 + 4 * k, r[k]), wrf(mtx + 0x0C + 4 * k, u[k]), wrf(mtx + 0x18 + 4 * k, f[k]);
        wrf(mtx + 0x24 + 4 * k, from[k]);
    }
    if (obj)
        for (u32 k = 0x30; k < 0x40; k += 4) wr32(mtx + k, rd32(obj + 0x84 + k));  // (the rest as the shooter's own matrix has it)
    ::rt::control::guestCall(c, gfn::BoltFire_orig, {mtx, u32(std::clamp(look, 0, 7)), u32(damage > 0 ? damage : d.damage), owner, 0}, {width > 0 ? width : d.width > 0 ? d.width : 1.0, length > 0 ? length : d.length > 0 ? d.length : 10.0,
            speed > 0 ? speed : d.speed > 0 ? d.speed : 600.0, 0.0, 0.0, 0.0, 0.0}, mtx);
    if (sound != 0xFFFFFFFFu) ::rt::control::guestCall(c, gfn::SoundPlay_orig, {sound, mtx, 0}, {}, mtx);  // (SoundPlay? id r3, matrix r4: position +0x24)
    return true;
}

// RS hold-to-lock missiles (locking_rocket.cpp): one missile from the craft's next SecondaryHardpoints point (else its
// nose), the way the game fires a locked torpedo: PlayerHomingParams 7FC68F4C(slot, params), the lock's handle at +4
// (MissileTryLock 7FC6A938 writes {handle, word?} pairs; the second word 0 here, a guess) and ProtonTorpedoFireHoming
// 7FC70EB4 (matrix, damage, owner, params, r7 0, speed f1). target -1: no lock (it seeks as the game's own does).
// Damage / speed: the craft's slot (cfg +0x160 / +0x13C + slot x 4: the weapon file's Damage / Speed). Then as a
// launch from the craft: the file's Model, Trail, BlastRadius / Effect and the flight `weave`.
u32 fireLocked(Ctx& c, u32 craft, u32 weapon, u32 target, const objects::Weave& weave) {
    if (!guestPtr(craft) || !guestPtr(weapon)) return 0;
    const u32 cfg = rd32(craft + 0x37C), slot = rd32(weapon + 0x520);
    if (!guestPtr(cfg) || slot > 3) return 0;
    return fireLockedAs(c, craft, target, s32(rd32(cfg + 0x160 + 4 * slot)), pkf(cfg + 0x13C + 4 * slot), slot,
                        objects::secondaryExtras(craft), weave, true);
}

u32 fireLockedAs(Ctx& c, u32 craft, u32 target, s32 damage, double speed, u32 slot, const objects::SecondaryExtras& ex,
                 const objects::Weave& weave, bool points) {
    if (!guestPtr(craft)) return 0;
    const u32 owner = rd32(craft + 0x14);
    const objects::LaunchDefaults d = objects::launchDefaults(Fires::Proton);
    if (damage <= 0) damage = d.damage;
    if (!std::isfinite(speed) || speed <= 0) speed = d.speed;
    speed = cheats::projectileSpeed(speed, true);
    u32 made = 0;
    {
        const u32 scratch = (c.r[1] - 0x180u) & ~0xFu;  // matrix +0, homing params +0x40
        for (u32 k = 0; k < 0x40; k += 4) wr32(scratch + k, rd32(craft + 0x84 + k));  // (rows +0x84.., position +0xA8)
        static std::vector<std::array<float, 3>> pts;
        pts.clear();
        if (points) objects::secondaryPoints(craft, pts);
        if (!pts.empty()) {
            const std::array<float, 3>& p = pts[s_next++ % pts.size()];
            for (u32 k = 0; k < 3; k++) wr32(scratch + 0x24 + 4 * k, fbits(p[k]));
        }
        const u32 params = scratch + 0x40;
        ::rt::control::guestCall(c, gfn::PlayerHomingParams, {slot & 3u, params}, {}, scratch);
        wr32(params + 4, target);
        wr32(params + 8, 0);
        s_noFlame = !ex.model.trail;
        made = ::rt::control::guestCall(c, gfn::ProtonTorpedoFireHoming_orig, {scratch, u32(damage), owner, params, 0}, {speed}, scratch);
        s_noFlame = false;
    }
    if (!guestPtr(made)) return 0;
    const double blastDamage = ex.blastDamage > 0 ? ex.blastDamage : double(damage);
    watch(made, owner, ex.radius, blastDamage, ex.effect);
    weaveWatch(made, owner, weave);
    wmodels::attach(made, ex.model);
    trailOf(c, made, ex.model, false);
    return made;
}

namespace {
struct GroupMember {
    u32 obj, handle;
};
std::vector<std::pair<u32, std::vector<GroupMember>>> s_shotGroups;  // owner handle -> what its bolts pass through
std::vector<u32> s_bumped;                                          // +0x7A raised for the bolt being updated
void bump(u32 obj, int by) { wr16(obj + 0x7A, u32(u16(rd16(obj + 0x7A) + u32(by)))); }  // (+0x7A: s16)
}  // namespace

void setShotGroup(u32 owner, const std::vector<u32>& objs) {
    std::vector<GroupMember> v;
    for (const u32 o : objs)
        if (guestPtr(o) && rd32(o + 0x14) != owner && v.size() < 32) v.push_back({o, rd32(o + 0x14)});
    auto it = std::find_if(s_shotGroups.begin(), s_shotGroups.end(), [&](const auto& e) { return e.first == owner; });
    if (v.empty()) {
        if (it != s_shotGroups.end()) s_shotGroups.erase(it);
    } else if (it != s_shotGroups.end()) {
        it->second = std::move(v);
    } else {
        if (s_shotGroups.size() >= 128) s_shotGroups.erase(s_shotGroups.begin());
        s_shotGroups.emplace_back(owner, std::move(v));
    }
}
void shotGroupBegin(u32 owner) {
    s_bumped.clear();
    if (s_shotGroups.empty() || owner == 0xFFFFFFFFu) return;
    const auto it = std::find_if(s_shotGroups.begin(), s_shotGroups.end(), [&](const auto& e) { return e.first == owner; });
    if (it == s_shotGroups.end()) return;
    for (const GroupMember& m : it->second)  // (still that object: a freed one's memory may hold another by now)
        if (guestPtr(m.obj) && rd32(m.obj + 0x14) == m.handle && !(rd32(m.obj) & 2u)) bump(m.obj, 1), s_bumped.push_back(m.obj);
}
void shotGroupEnd() {
    for (const u32 o : s_bumped) bump(o, -1);
    s_bumped.clear();
}
void clearShotGroups() { s_shotGroups.clear(), s_bumped.clear(); }

void frame(Ctx& c) {
    implodeFrame(c);
    sonicmine::frame(c);
    lockrocket::frame(c);  // (RS hold-to-lock missiles: before the weaves, so a missile fired now weaves this frame)
    weaveFrame(c);
    if (s_blasts.empty()) return;
    if (!s_blastCraft || rd32(kPlayerPtr) != s_blastCraft) {  // (the mission ended or changed: no blasts in the next one)
        s_blasts.clear();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    std::vector<Blast> done;
    {
        const u32 scratch = (c.r[1] - 0x80u) & ~0xFu;
        std::erase_if(s_blasts, [&](Blast& b) {
            if (now - b.born > std::chrono::seconds(30)) return true;  // (missiles live 10 s)
            if (::rt::control::guestCall(c, gfn::HandleToObject, {b.handle}, {}, scratch) == b.obj) {  // still flying: where it is now
                b.seen = true;
                for (u32 k = 0; k < 3; k++) b.pos[k] = pkf(b.obj + 0xA8 + 4 * k);
                return false;
            }
            if (b.seen) done.push_back(b);
            return true;
        });
    }
    for (const Blast& b : done) explode(c, b);
}
// TorpedoFire 0x7FC70A6C (its hook is hle_game.cpp hle_TorpedoFire, after the free crosshair's aim): the craft's
// proton torpedo launch through its hardpoints
void torpedoFire(Ctx& c) { launch(c, gfn::TorpedoFire_orig, Fires::Proton); }

void tintTrail(u32 handle, u32 rgba) {
    if (s_trailRgba.size() > 1024) s_trailRgba.clear();  // (handles are not reused soon; old ones are long gone)
    s_trailRgba[handle] = rgba;
}

std::vector<int> muzzlesFor(u32 craft, bool advance) {
    using Muzzles = objects::CraftExtras::Muzzles;
    static size_t s_turn = 0;
    const Muzzles how = objects::craftExtras(craft).muzzles;
    const int n = how == Muzzles::None ? 0 : wmodels::playerMuzzles(craft);
    if (n <= 0) return {};
    if (how == Muzzles::Alternate) {
        const int i = int(s_turn % size_t(n));
        if (advance) s_turn++;
        return {i};
    }
    std::vector<int> all(static_cast<size_t>(n));
    for (int i = 0; i < n; i++) all[size_t(i)] = i;
    return all;
}

bool fromMuzzle(u32 craft, int i, u32 src, u32 dst) {
    constexpr double kMuzzleMeet = 500.0;
    float at[12];
    if (!wmodels::skinMuzzleAt(craft, i, at)) return false;
    for (u32 k = 0; k < 0x40; k += 4) wr32(dst + k, rd32(src + k));
    double up[3], f[3], fl = 0;
    for (u32 k = 0; k < 3; k++) {
        up[k] = pkf(src + 0x0C + 4 * k);
        f[k] = pkf(src + 0x24 + 4 * k) + pkf(src + 0x18 + 4 * k) * kMuzzleMeet - at[9 + k];
        fl += f[k] * f[k];
    }
    fl = std::sqrt(fl);
    if (!std::isfinite(fl) || fl < 1.0) return false;
    for (double& v : f) v /= fl;
    double r[3] = {up[1] * f[2] - up[2] * f[1], up[2] * f[0] - up[0] * f[2], up[0] * f[1] - up[1] * f[0]};
    const double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (!(rl > 1e-6)) return false;
    for (double& v : r) v /= rl;
    const double u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
    for (u32 k = 0; k < 3; k++)
        wrf(dst + 4 * k, r[k]), wrf(dst + 0x0C + 4 * k, u[k]), wrf(dst + 0x18 + 4 * k, f[k]), wrf(dst + 0x24 + 4 * k, at[9 + k]);
    return true;
}

void trailDrawBegin(Ctx& c, u32 trail) {
    s_drawRgba = 0;
    if (s_trailRgba.empty() || !guestPtr(trail)) return;
    const auto it = s_trailRgba.find(rd32(trail + 0x14));
    if (it == s_trailRgba.end()) return;
    s_drawRgba = it->second;
    const u32 gx = peekGuest32(c.r[13] - 21056);  // (__GXData: its stage pair 0-1 konst selects at +0x1B0, stage 0 bits 4-8)
    s_drawOldKsel = guestPtr(gx) ? (peekGuest32(gx + 0x1B0) >> 4) & 0x1Fu : 0x06u;  // (GX_TEV_KCSEL_1_4, GXInit's)
}

void trailDrawEnd(Ctx& c) {
    if (s_drawKsel) ::rt::control::guestCall(c, gfn::GXSetTevKColorSel, 0, s_drawOldKsel);
    s_drawRgba = 0, s_drawKsel = false;
}

bool trailTevColorIn(Ctx& c) {
    if (!s_drawRgba || c.r[3] != 0 || c.r[4] != 0xF || c.r[5] != 0xF || c.r[6] != 0xF || c.r[7] != 0xC) return false;
    const u32 col = ::rt::control::guestScratch(c);
    wr32(col, s_drawRgba);  // (GXColor: r, g, b, a bytes)
    ::rt::control::guestCall(c, gfn::GxSetTevKColorCached, 3, col);  // (GX_KCOLOR3; the game's cache kept right)
    ::rt::control::guestCall(c, gfn::GXSetTevKColorSel, 0, 0x0F);    // (stage 0: GX_TEV_KCSEL_K3)
    s_drawKsel = true;
    c.r[7] = 0xE;  // d: GX_CC_KONST instead of GX_CC_ONE
    return true;
}
}  // namespace rt::hardpoints

namespace rt {
using hardpoints::Fires;
void gfn::ConcussionWeaponUpdate_orig(Ctx& c);  // (funcs.h declares it once the recompiler has the hook: FULL rebuild)
void hle_ProtonTorpedoFireHoming(Ctx& c) { hardpoints::launch(c, gfn::ProtonTorpedoFireHoming_orig, Fires::Proton); }
void hle_ClusterMissileLaunch(Ctx& c) { hardpoints::launch(c, gfn::ClusterMissileLaunch_orig, Fires::Cluster); }
void hle_BombDrop(Ctx& c) { hardpoints::launch(c, gfn::BombDrop_orig, Fires::Bomb, true); }
// ConcussionWeaponUpdate 7FC3A070 (weapon r3, craft r4): the A-wing's own concussion launcher (ConcussionMissileLaunch
// 7FC710E4, two missiles; not one of the launchers above). While RS's hold-to-lock weapon owns the craft
// (locking_rocket.cpp) it fires nothing: trigger result 0, the count untouched.
void hle_ConcussionWeaponUpdate(Ctx& c) {
    if (lockrocket::owns(c.r[4])) {
        c.r[3] = 0;
        return;
    }
    gfn::ConcussionWeaponUpdate_orig(c);
}
bool hardpoints::quietSound(u32 lr) {
    if (lr != GA(0x7FC661C0u) && lr != GA(0x7FC661D0u)) return false;  // (7FC66178's two SoundPlay calls: cockpit 5 / outside 6)
    const u32 craft = rd32(kPlayerPtr);
    return craft && !objects::secondaryExtras(craft).model.trail;
}
// (torpedo r4 handle, matrix r3, ...) -> its flame emitter's handle; none for a weapon file with "Trail": false (r3 -1:
// the launches don't keep it)
// GXSetTevColorIn 0x80036468 (stage r3, a-d r4-r7): a tinted smoke trail's white is its colour (hardpoints trailOf)
void hle_GXSetTevColorIn(Ctx& c) {
    hardpoints::trailTevColorIn(c);
    ORIG(GXSetTevColorIn)(c);
}
void hle_TorpedoLaunchEffect(Ctx& c) {
    if (hardpoints::s_noFlame) {
        c.r[3] = 0xFFFFFFFFu;
        return;
    }
    gfn::TorpedoLaunchEffect_orig(c);
}
}  // namespace rt
