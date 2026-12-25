// Rebel Strike's sonic mine: see sonic_mine.h and RS-WEAPONS.md 2c (the decode this follows, function by function).
#include "sonic_mine.h"
#include "control.h"
#include "lua_core.h"
#include "custom_sound.h"
#include "object_track.h"
#include "effects.h"
#include "game_addrs.h"
#include "rs_import.h"
#include "runtime.h"
#include "game_funcs.h"
#include "weapon_models.h"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <chrono>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace rt::sonicmine {
namespace {
constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr double kPi = 3.14159265358979;

// ---- Rebel Strike's curves (CurveSetType 7F4FD8A8, CurveStep 7F4FD3C4): t runs 0 -> 1 over the time, the value is
// the shape of t. Only the three the sonic mine uses.
enum class Shape { SineOut = 2, Sqrt = 5, Square = 6 };  // (RS's type numbers)
struct Curve {
    Shape shape = Shape::Square;
    double t = 0, time = 1;
    double value() const {
        switch (shape) {
        case Shape::SineOut: return std::sin(t * kPi / 2);
        case Shape::Sqrt: return std::sqrt(t);
        default: return t * t;
        }
    }
    bool step(double dt) {  // false once it is through (the particle is dead)
        t = std::min(1.0, t + dt / time);
        return t < 1.0;
    }
};

// ---- The sonic mine's FX parameter blocks (StaticInitFX 7F312318), named as Rebel Strike's structs name their fields
using Rgba = std::array<u8, 4>;
// FXPARAM_Shocksphere (PDLShocksphereManager, model SFXBlackHole). Spawn 7F580350 (useObjectShape off): the shapes are
// made unit length first (VecNormalize 8003EE74), then x the size: (1, 40, 1) -> 0.25 x 10 x 0.25, (1.5, 0.1, 1.5) ->
// 7.05 x 0.47 x 7.05 (a thin streak collapsing into a small disc)
struct FxParamShocksphere {
    double startShape[3], endShape[3], size, time, timeAlphaFadeStart;
    Rgba tintA;
};
struct FxParamShockwave3DO {  // FXPARAM_Shockwave3DO (PDLShockwaveManager, model SFXShockWave)
    double startSize, endSize, startHeight, endHeight, time, timeAlphaFadeStart;
    Rgba tintA;
};
struct FxParamWaterSplash {  // FXPARAM_WaterSplash (PDLWaterSplashManager, model SFXWaterSplash)
    double size, height, time, timeIntoScale, timeAlphaFadeStart;
    Rgba tintA, tintB;
};
// FXPARAM_GLOW (PDLGlowManager): no owner (FX_SpawnGlow 7F56C69C r3 = 0), so size = sizeScale; customColor off: the
// default colour table 7F67CD00[0] = white
struct FxParamGlow {
    double sizeScale, sizeSpeed, alphaSpeed, lifeTime;
};
constexpr FxParamShocksphere kBlockA{{1, 40, 1}, {1.5, 0.1, 1.5}, 10, 0.8, 0.9, {0, 229, 255, 176}};  // the pillar
constexpr FxParamShockwave3DO kBlockB{4, 800, 10, 10, 4, 0.3, {0, 233, 255, 200}};  // the ring (and the kill band)
constexpr FxParamWaterSplash kBlockC{0.5, 120, 0.7, 0.2, 0.2, {0, 229, 255, 201}, {0, 233, 255, 115}};  // the columns
constexpr FxParamGlow kBlockD{100, -800, 0, 0.24}, kBlockE{140, -800, 0, 0.2}, kBlockF{120, -900, 0, 0.25}, kBlockG{10, 20, 60, 1};
constexpr double kFrame = 1.0 / 59.94;  // Video_SetFrameRate 7F2071AC: the frame time the charge timers count in
constexpr double kBoomToEnd = 3.9;      // state 3's timer: the boom until the mine is removed (the band stops then)
constexpr const char* kModels[] = {"SFXShockWave", "SFXBlackHole", "SFXWaterSplash"};  // made by rs_import on first use
// the shocksphere's alternateTexture (PDLShocksphereManager: FX texture id 8, + 80 / s, back to 8 at 17; FXTexture_Get
// 7F56D66C = the "explo" frames): SFXBlackHole made with each frame as its texture
constexpr int kAltFirst = 8, kAltEnd = 17;
constexpr double kAltRate = 80;
std::string altModel(int id) { return "SFXBlackHole@explo#" + std::to_string(id); }
// the glow texture (FXTextures_Load? 7F56A514: "glows/glwBlue") on a flat square
constexpr const char* kGlowQuad = "quad@glwBlue";
bool s_rsGlow = false;  // the quad was made (no disc: the effects.cpp sprite instead)

// ---- A PDL manager's particle (PDLShockwaveManager::UpdateParticle 7F57F5A8 / DrawParticle 7F57F868, the
// shocksphere's and the splash's the same way): its model scaled along the mine's rows (left, up, forward) from `from`
// to `to` by the curve's value v, tint A (range: A -> B by v), its alpha x (1 - v) / (1 - fadeStart) once v >= fadeStart
struct ModelFx {
    std::string model;
    double alt = -1;  // >= 0: the alternate texture id now (model = altModel of it)
    bool add = false;  // drawn added on top (else alpha blended)
    double pos[3] = {}, rows[3][3] = {};
    double from[3] = {}, to[3] = {};
    Curve curve;
    double fadeStart = 1;
    Rgba tintA{}, tintB{};
    bool range = false;
};
wmodels::Fx drawOf(const ModelFx& f) {
    const double v = f.curve.value();
    wmodels::Fx d;
    d.model = f.alt >= 0 ? "rs:" + altModel(int(f.alt)) : f.model;
    d.add = f.add;
    for (int j = 0; j < 3; j++) {
        const double s = f.from[j] + (f.to[j] - f.from[j]) * v;
        for (int i = 0; i < 3; i++) d.m[i * 3 + j] = float(f.rows[j][i] * s);
        d.pos[j] = float(f.pos[j]);
    }
    for (int k = 0; k < 4; k++) {
        const double a = f.tintA[size_t(k)], b = f.tintB[size_t(k)];
        d.rgba[k] = float((f.range ? a + (b - a) * v : a) / 255.0);
    }
    if (v >= f.fadeStart && f.fadeStart < 1) d.rgba[3] *= float((1.0 - v) / (1.0 - f.fadeStart));
    return d;
}

// ---- WPNsonicMine
struct Mine {
    u32 obj = 0, handle = 0, owner = 0;  // the torpedo (0 once gone)
    objects::Shot::Implode m;
    int state = 0;     // +0x240: 0 flying, 2 charging, 3 the burst to come, 4 the band
    double timer = 0;  // +0x1EC
    double pos[3] = {}, rows[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // its matrix (left, up, forward) and place
    bool shell = false;  // +0x244: the band running (StartShell)
    Curve band;          // +0x248
    std::vector<u32> hit;  // +0x2BC: hit once each
};
std::vector<Mine> s_mines;
std::vector<ModelFx> s_fx;
// PDLGlowManager's particle: size += sizeSpeed x dt, alpha -= alphaSpeed x dt; gone at lifeTime or size <= 0
struct Glow {
    double pos[3] = {}, size = 0, sizeSpeed = 0, alpha = 255, alphaSpeed = 0, life = 0, turn = 0;
};
std::vector<Glow> s_glows;
u32 s_craft = 0;  // the player's craft when the last mine was fired (another one: a new mission, all dropped)
bool s_script = false;  // a burst() mine is about (no craft needed: the craft check is skipped until all is done)

// FX_SpawnGlow 7F56C69C at the mine. PDLGlowManager::UpdateParticle 7F5657B0: size += sizeSpeed x dt, alpha -=
// alphaSpeed x dt, gone at lifeTime or size <= 0; DrawParticle 7F565914: a camera-facing quad size wide (half-width
// size x 0.5), turned at random (Add 7F565620; the range here a guess?), white x the glwBlue texture, added on top (the
// manager's draw 7F56603C: GXSetBlendMode(BLEND, SRCALPHA, ONE))
void glow(const Mine& mn, const FxParamGlow& p) {
    if (!s_rsGlow) {  // (no Rebel Strike disc: our own glow sprite)
        const double life = p.sizeSpeed < 0 ? std::min(p.lifeTime, p.sizeScale / -p.sizeSpeed) : p.lifeTime;
        static constexpr u8 kWhite[3] = {255, 255, 255};
        effects::glow(mn.pos, p.sizeScale / 2, (p.sizeScale + p.sizeSpeed * life) / 2, life, kWhite, 255 - p.alphaSpeed * life);
        return;
    }
    if (s_glows.size() >= 16) return;
    Glow gl;
    for (int k = 0; k < 3; k++) gl.pos[k] = mn.pos[k];
    gl.size = p.sizeScale, gl.sizeSpeed = p.sizeSpeed, gl.alphaSpeed = p.alphaSpeed, gl.life = p.lifeTime;
    gl.turn = (double(std::rand() % 10000) / 10000.0) * kPi - kPi / 2;
    s_glows.push_back(gl);
}
bool glowStep(Glow& gl, double dt) {
    gl.life -= dt, gl.size += gl.sizeSpeed * dt, gl.alpha = std::max(0.0, gl.alpha - gl.alphaSpeed * dt);
    return gl.life > 0 && gl.size > 0;
}
wmodels::Fx drawOf(const Glow& gl) {
    wmodels::Fx d;
    d.model = std::string("rs:") + kGlowQuad;
    for (int k = 0; k < 3; k++) d.pos[k] = float(gl.pos[k]);
    d.rgba[3] = float(gl.alpha / 255.0);
    d.add = true, d.face = float(gl.size * 0.5), d.turn = float(gl.turn);
    return d;
}
// a shape (x, y, z) made unit length, as the shocksphere spawn does
std::array<double, 3> unit(const double v[3]) {
    const double n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return {v[0] / n, v[1] / n, v[2] / n};
}
ModelFx fxAt(const Mine& mn, const char* model) {
    ModelFx f;
    f.model = std::string("rs:") + model;
    for (int k = 0; k < 3; k++) {
        f.pos[k] = mn.pos[k];
        for (int j = 0; j < 3; j++) f.rows[k][j] = mn.rows[k][j];
    }
    return f;
}
void spawn(ModelFx f) {
    if (s_fx.size() < 32) s_fx.push_back(std::move(f));
}

// AI side: the shooter's team (obj +0x08: 1 rebel, 2 imperial) is spared unless Friendly; 0 = only the shooter
u32 teamOf(Ctx& c, u32 scratch, u32 owner) {
    const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, {owner}, {}, scratch);
    const u32 t = guestPtr(obj) ? rd32(obj + 0x08) : 0;
    return t == 1 || t == 2 ? t : 0;
}

// an object's bound sphere (RS GatherInShell? 7F311C78 asks the object for it, vt +0x50): the model instance's cache
// (+0x1B8 centre, +0x1C4 radius; wingman_cmd.cpp centreOf); else its position and 0
double boundOf(u32 obj, double c[3]) {
    constexpr gaddr::GameAddr kModelInstTable{0x7FDE9AD0u};
    for (u32 k = 0; k < 3; k++) c[k] = pkf(obj + 0xA8 + 4 * k);
    const u32 h = rd32(obj + 0xC8);
    if (!h || h == kNone) return 0;
    const u32 gens = rd32(kModelInstTable + 0x3428), ptrs = rd32(kModelInstTable + 0x3424);
    if (!guestPtr(gens) || !guestPtr(ptrs)) return 0;
    const u32 slot = (h & 0xFFF) * 4;
    if (rd32(gens + slot) != (h >> 12)) return 0;
    const u32 inst = rd32(ptrs + slot);
    if (!guestPtr(inst)) return 0;
    double cc[3], d2 = 0;
    for (u32 k = 0; k < 3; k++) cc[k] = pkf(inst + 0x1B8 + 4 * k), d2 += (cc[k] - c[k]) * (cc[k] - c[k]);
    const double r = pkf(inst + 0x1C4);
    if (!(r > 0.05 && r < 5000) || !std::isfinite(d2) || std::sqrt(d2) > r * 2 + 50) return 0;  // (a stale cache)
    for (int k = 0; k < 3; k++) c[k] = cc[k];
    return r;
}

// ShellUpdate 7F311E48: r = start + (end - start) x the band's value (t^2 over Time). GatherInShell? 7F311C78(r, 2r,
// thickness / 2): an object's bound sphere (centre, R), h = (centre - mine) . up: out when |h| - R > thickness / 2;
// d = |centre - mine + (thickness / 2) h up| (as RS writes it: the distance in the plane with h stretched across);
// hit when d + R >= r and d - R <= 2r, once each, only if a ray from the mine reaches it (LineOfSight). Fighters take
// Damage (RS 1000), the rest StaticDamage (10000). "Shape": "sphere": no plane, d the straight distance.
void shellUpdate(Ctx& c, u32 scratch, Mine& mn, double dt) {
    mn.band.step(dt);
    const objects::Shot::Implode& m = mn.m;
    const double r = m.shellStart + (m.shellEnd - m.shellStart) * mn.band.value(), half = m.shellThick / 2;
    const double* up = mn.rows[1];
    const u32 team = m.friendly ? 0 : teamOf(c, scratch, mn.owner);
    const u32 iter = scratch;  // iterator +0, ray start +0x10, direction +0x20, hit +0x30
    std::vector<std::pair<u32, s32>> hits;  // (damaged after the walk: a kill may change the lists)
    for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, {9, iter}, {}, scratch); h != kNone && hits.size() < 128; h = ::rt::control::guestCall(c, gfn::ObjectIterNext, {iter}, {}, scratch)) {
        if (h == mn.owner || std::find(mn.hit.begin(), mn.hit.end(), h) != mn.hit.end()) continue;
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch);  // HandleToObject
        if (!guestPtr(obj) || (team && rd32(obj + 0x08) == team)) continue;
        double ctr[3], v[3];
        const double R = boundOf(obj, ctr);
        for (int k = 0; k < 3; k++) v[k] = ctr[k] - mn.pos[k];
        double w[3] = {v[0], v[1], v[2]};
        if (m.disc) {
            const double hh = v[0] * up[0] + v[1] * up[1] + v[2] * up[2];
            if (std::fabs(hh) - R > half) continue;
            for (int k = 0; k < 3; k++) w[k] += half * hh * up[k];
        }
        const double d = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (!std::isfinite(d) || d + R < r || d - R > 2 * r) continue;
        const double dist = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (m.los && dist > 1.0) {  // CollisionRay 7FCACF80 (start, unit direction, mask 0xC: the terrain and static world)
            for (u32 k = 0; k < 3; k++) wrf(scratch + 0x10 + 4 * k, mn.pos[k]), wrf(scratch + 0x20 + 4 * k, v[k] / dist);
            const u32 hit = ::rt::control::guestCall(c, gfn::CollisionRay, {scratch + 0x10, scratch + 0x20, 0xC, scratch + 0x30, 0, 0, 0, 0}, {dist}, scratch);
            if (hit & 0xFF) {
                double hd2 = 0;
                for (u32 k = 0; k < 3; k++) {
                    const double e = double(pkf(scratch + 0x30 + 4 * k)) - mn.pos[k];
                    hd2 += e * e;
                }
                if (std::isfinite(hd2) && std::sqrt(hd2) < dist - R - 15.0) continue;  // (something in the way)
            }
        }
        const bool fighter = objects::classGroup(track::objectClass(obj)) == "starship";
        const s32 amount = s32(std::lround(fighter ? m.shellDamage : m.shellStatic));
        if (amount > 0) hits.emplace_back(h, amount);
    }
    for (const auto& [h, amount] : hits) {
        ::rt::control::guestCall(c, gfn::ObjectDamageByHandle, {h, u32(amount), mn.owner}, {}, scratch);  // ObjectDamageByHandle (the shooter's kill)
        mn.hit.push_back(h);
    }
}

// WPNsonicMine::Update 7F3115DC's switch, when the timer has run out; false: removed
bool advance(Ctx& c, u32 scratch, Mine& mn) {
    const objects::Shot::Implode& m = mn.m;
    switch (mn.state) {
    case 0:  // it stops; GameObj_SetModel 7F2FCA74(mine, 0): the mine is gone. Then straight on:
        if (mn.obj) ::rt::control::guestCall(c, gfn::ObjectRemove, {mn.obj}, {}, scratch);  // ObjectRemove
        mn.obj = 0;
        [[fallthrough]];
    case 1: {  // glow D; AudioDuck?(on) 7F3121C4: the game's sound fades out until the boom
        glow(mn, kBlockD);
        mn.state = 2, mn.timer = 1.5 * kFrame;
        const double toBoom = mn.timer + kBlockA.time - 5 * kFrame;
        if (m.duckDown > 0 || m.duckUp > 0) csound::duck(m.duckDown, std::max(0.0, toBoom - m.duckDown) + m.duckHold, m.duckUp, m.duckLevel);
        return true;
    }
    case 2: {  // glow E, the pillar (A), the columns up and down (C twice: the mine's up row negated, and it stays so)
        glow(mn, kBlockE);
        ModelFx a = fxAt(mn, kModels[1]);
        const auto s0 = unit(kBlockA.startShape), s1 = unit(kBlockA.endShape);
        for (int k = 0; k < 3; k++) a.from[k] = s0[size_t(k)] * kBlockA.size, a.to[k] = s1[size_t(k)] * kBlockA.size;
        a.curve = {Shape::Sqrt, 0, kBlockA.time}, a.fadeStart = kBlockA.timeAlphaFadeStart, a.tintA = a.tintB = kBlockA.tintA;
        if (s_rsGlow) a.alt = kAltFirst;  // (alternateTexture 1; the frames are made with the glow quad, from the same disc)
        spawn(a);
        for (int copy = 0; copy < 2; copy++) {
            if (copy)
                for (double& v : mn.rows[1]) v = -v;
            ModelFx c = fxAt(mn, kModels[2]);
            c.from[0] = c.from[2] = c.to[0] = c.to[2] = kBlockC.size, c.from[1] = c.to[1] = kBlockC.height;
            c.curve = {Shape::SineOut, kBlockC.timeIntoScale, kBlockC.time}, c.fadeStart = kBlockC.timeAlphaFadeStart;
            c.tintA = kBlockC.tintA, c.tintB = kBlockC.tintB, c.range = true;
            spawn(c);
        }
        mn.state = 3, mn.timer = kBlockA.time - 5 * kFrame;
        glow(mn, kBlockG);
        return true;
    }
    case 3: {  // glow F, the ring (B), StartShell 7F312D6C (the same block), the boom; AudioDuck?(off): the sound returns
        glow(mn, kBlockF);
        ModelFx r = fxAt(mn, kModels[0]);
        r.from[0] = r.from[2] = m.shellStart, r.to[0] = r.to[2] = m.shellEnd;
        r.from[1] = kBlockB.startHeight, r.to[1] = kBlockB.endHeight;
        r.curve = {Shape::Square, 0, m.shellTime}, r.fadeStart = kBlockB.timeAlphaFadeStart, r.tintA = r.tintB = kBlockB.tintA;
        r.add = true;  // (added on top: the check against RS, 2026-12-09; the material decode says alpha blend, see RS-WEAPONS 2c)
        spawn(r);
        mn.shell = true, mn.band = {Shape::Square, 0, m.shellTime};
        if (!m.explodeFx.empty()) effects::play(m.explodeFx, mn.pos);
        mn.state = 4, mn.timer = kBoomToEnd;
        return true;
    }
    default:  // 4: StopSound? 7F312E1C (the boom has ended by now) and removed
        return false;
    }
}

bool update(Ctx& c, u32 scratch, Mine& mn, double dt) {
    const bool alive = mn.obj && ::rt::control::guestCall(c, gfn::HandleToObject, {mn.handle}, {}, scratch) == mn.obj;  // HandleToObject
    if (!alive) mn.obj = 0;
    if (mn.state == 0) {
        if (alive) {  // (its matrix: rows +0x84 left, +0x90 up, +0x9C forward, position +0xA8)
            for (u32 r = 0; r < 3; r++)
                for (u32 k = 0; k < 3; k++) mn.rows[r][k] = pkf(mn.obj + 0x84 + r * 12 + k * 4);
            for (u32 k = 0; k < 3; k++) mn.pos[k] = pkf(mn.obj + 0xA8 + 4 * k);
        } else {
            mn.timer = 0;  // (OnImpact? 7F311A4C: it hit something; the sequence starts where it was)
        }
    }
    mn.timer -= dt;
    if (mn.timer <= 0 && !advance(c, scratch, mn)) return false;
    if (mn.shell) shellUpdate(c, scratch, mn, dt);
    return true;
}
}  // namespace

void watch(u32 obj, u32 owner, const objects::Shot::Implode& m) {
    if (!guestPtr(obj) || s_mines.size() >= 8) return;
    for (const char* name : kModels) rsimport::import(name);  // (once made: looked up; no disc: none, the FX left out)
    s_rsGlow = rsimport::import(kGlowQuad).kind == rsimport::Kind::Model;
    for (int id = kAltFirst; s_rsGlow && id < kAltEnd; id++) s_rsGlow = rsimport::import(altModel(id)).kind == rsimport::Kind::Model;
    Mine mn;
    mn.obj = obj, mn.handle = rd32(obj + 0x14), mn.owner = owner, mn.m = m;
    mn.timer = m.stopAfter;  // (Reset 7F312E00: 1.2 s)
    for (u32 k = 0; k < 3; k++) mn.pos[k] = pkf(obj + 0xA8 + 4 * k);
    double n = 0;
    for (u32 k = 0; k < 3; k++) mn.rows[1][k] = pkf(obj + 0x90 + 4 * k), n += mn.rows[1][k] * mn.rows[1][k];
    if (!std::isfinite(n) || n < 1e-6) mn.rows[1][0] = mn.rows[1][2] = 0, mn.rows[1][1] = 1;
    s_craft = rd32(kPlayerPtr);
    s_mines.push_back(mn);
}

void burst(const double pos[3], const double up[3], u32 owner, const objects::Shot::Implode& m) {
    if (s_mines.size() >= 8) return;
    for (const char* name : kModels) rsimport::import(name);
    s_rsGlow = rsimport::import(kGlowQuad).kind == rsimport::Kind::Model;
    for (int id = kAltFirst; s_rsGlow && id < kAltEnd; id++) s_rsGlow = rsimport::import(altModel(id)).kind == rsimport::Kind::Model;
    Mine mn;
    mn.owner = owner, mn.m = m;
    mn.state = 1, mn.timer = 0;  // (no flight: the charge starts next frame, where it is)
    for (int k = 0; k < 3; k++) mn.pos[k] = pos[k];
    double u[3] = {up[0], up[1], up[2]}, n = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!std::isfinite(n) || n < 1e-6) u[0] = 0, u[1] = 1, u[2] = 0, n = 1;
    for (int k = 0; k < 3; k++) u[k] /= n;
    // rows: left, up, forward round that up (any left at right angles to it)
    double f[3] = {0, 0, 1};
    if (std::fabs(u[2]) > 0.9) f[0] = 1, f[2] = 0;
    double l[3] = {u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]};
    const double ln = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    for (double& v : l) v /= ln;
    const double fw[3] = {l[1] * u[2] - l[2] * u[1], l[2] * u[0] - l[0] * u[2], l[0] * u[1] - l[1] * u[0]};
    for (int k = 0; k < 3; k++) mn.rows[0][k] = l[k], mn.rows[1][k] = u[k], mn.rows[2][k] = fw[k];
    s_script = true;
    s_mines.push_back(mn);
}

void frame(Ctx& c) {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::clamp(std::chrono::duration<double>(now - last).count(), 0.0, 0.1);
    last = now;
    if (s_mines.empty() && s_fx.empty() && s_glows.empty()) {
        s_script = false;
        return;
    }
    if (!s_script && (!s_craft || rd32(kPlayerPtr) != s_craft)) {  // (the mission ended or changed)
        s_mines.clear(), s_fx.clear(), s_glows.clear();
        wmodels::setFx({});
        return;
    }
    if (rd32(gaddr::kGameState) != 0) return;  // (paused, a cutscene: everything waits, still drawn)
    {
        const u32 scratch = (c.r[1] - 0x100u) & ~0xFu;
        std::erase_if(s_mines, [&](Mine& mn) { return !update(c, scratch, mn, dt); });
    }
    std::erase_if(s_fx, [&](ModelFx& f) {
        if (f.alt >= 0 && (f.alt += kAltRate * dt) >= kAltEnd) f.alt = kAltFirst;
        return !f.curve.step(dt);
    });
    std::erase_if(s_glows, [&](Glow& gl) { return !glowStep(gl, dt); });
    std::vector<wmodels::Fx> draw;
    for (const ModelFx& f : s_fx) draw.push_back(drawOf(f));
    for (const Glow& gl : s_glows) draw.push_back(drawOf(gl));
    wmodels::setFx(std::move(draw));
}
}  // namespace rt::sonicmine

namespace rt::lua::sonicmine {
void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    ::rt::lua::apiTable(world.lua_state(), "weapon")["sonic_mine"] = [](double x, double y, double z, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return {false, "not a number"};
        std::string file = "sonic_mine";
        double up[3] = {0, 1, 0};
        u32 owner = 0;
        if (opts) {
            const sol::table& t = *opts;
            if (const sol::optional<std::string> v = t["file"]; v) file = *v;
            if (const sol::optional<sol::table> u = t["up"]; u)
                up[0] = (*u)["x"].get_or(0.0), up[1] = (*u)["y"].get_or(1.0), up[2] = (*u)["z"].get_or(0.0);
            if (const sol::optional<double> v = t["owner"]; v && std::isfinite(*v) && *v >= 0) owner = u32(*v);
        }
        rt::objects::Shot::Implode m = rt::objects::weaponImplode(file);
        if (!m.shell) return {false, "weapon file " + file + " has no Shockwave"};
        if (opts) {
            const sol::table& t = *opts;
            if (const sol::optional<std::string> v = t["shape"]; v) m.disc = *v != "sphere";
            if (const sol::optional<bool> v = t["friendly"]; v) m.friendly = *v;
        }
        const double pos[3] = {x, y, z};
        rt::sonicmine::burst(pos, up, owner, m);
        return {true, ""};
    };
}
}  // namespace rt::lua::sonicmine
