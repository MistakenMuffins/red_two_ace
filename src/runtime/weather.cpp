// Rain, snow and fog banks for custom levels (weather.h).
#include "weather.h"

#include "environment.h"
#include "game_addrs.h"
#include "gfx/fog_volume.h"
#include "gfx/gx_bridge.h"
#include "custom_level.h"
#include "lua_core.h"
#include "objects.h"
#include "runtime.h"
#include "terrain.h"
#include "world_spawn.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <vector>

namespace rt::weather {
namespace {

constexpr float kClear = 6.f;         // no weather closer to the camera than this (the canopy), canopy drops aside

// per particle kind
struct Kind {
    int maxCount;      // at amount 1
    float box;         // the box round the camera (world units, each side)
    float fall;        // units a second
    float size;        // quad width
    float streak;      // seconds of motion a streak shows
    float maxStreak;   // the longest a streak gets (units)
    float sight;       // how much it shortens the view at amount 1 (0..1)
    u8 r, g, b, a;     // default colour, alpha at the head
};
// (2026-12-13: packed closer round the camera, 12 x / 27 x as dense as before: at amount 1 the old boxes showed a few
// dozen drops, as anything past ~50 units is under a pixel; the view's fog greys the distance, visibility())
constexpr Kind kRain = {8000, 400.f, 650.f, 0.45f, 0.016f, 6.f, 0.55f, 200, 208, 222, 190};
constexpr Kind kSnow = {12000, 240.f, 45.f, 0.85f, 0.012f, 1.5f, 0.85f, 255, 255, 255, 235};  // (amount 1: a blizzard)
// space dust: still specks in a big box round the camera over the cloud layer (the space zone), streaking past at speed
constexpr Kind kDust = {900, 1600.f, 0.f, 1.5f, 0.035f, 60.f, 0.f, 222, 228, 240, 200};
constexpr int kBankMax = 160;
constexpr float kBankBox = 5000.f;
constexpr int kMistMax = 260;
constexpr float kMistBox = 1400.f;
enum Cell { kCellRain = 0, kCellFlake = 1, kCellPuff = 2, kCellDrop = 3, kCellWisp = 4, kCellSolid = 5 };

using Clock = std::chrono::steady_clock;
struct Fade {
    double from = 0, to = 0, seconds = 0;
    Clock::time_point start;
    double now() const {
        if (seconds <= 0) return to;
        const double t = std::clamp(std::chrono::duration<double>(Clock::now() - start).count() / seconds, 0.0, 1.0);
        return from + (to - from) * t;
    }
    void set(double v, double s) { from = now(), to = v, seconds = std::clamp(s, 0.0, 600.0), start = Clock::now(); }
    void reset(double v) { from = to = v, seconds = 0; }
};

bool s_active = false;
Precip s_precip;
bool s_fadingOut = false;  // setPrecip to none over some seconds: what falls fades, then it is none
Banks s_banks;
Clouds s_clouds;
constexpr double kDefaultCover = 0.6;  // a level's cloud layer when level.json has no env.clouds
double defaultCover() { return level::spaceWorld() ? 0.0 : kDefaultCover; }  // (WORLD: SPACE: no cloud layer)
Space s_space;  // the space zone's dust, stars and glow (times the defaults)
Flat s_flat;    // the flat clouds' look (WORLD > FLAT CLOUDS)
Fade s_precipAmount, s_banksAmount, s_cloudsAmount;
u8 s_fogR = 128, s_fogG = 128, s_fogB = 128;
float s_light[3] = {1.f, 1.f, 1.f};  // the level's light on the weather (setLight)
float s_precipLit = 0;               // how much of it rain and snow take (0 by day, 1 at night)
double s_time = 0;           // game seconds since the level started (the particles' clock)
float s_dt = 0;              // this frame's game seconds
float s_eye[3] = {}, s_vel[3] = {};
bool s_eyeKnown = false;
bool s_newFrame = false;     // (one clock step per game frame, however many passes draw it)

// the player's craft (push-away, hull drops, canopy drops)
struct Craft {
    bool valid = false;
    float pos[3] = {}, vel[3] = {};  // world: the craft's origin and speed
    float mid[3] = {};               // world: the hull's middle (the origin until the hull is known)
    float radius = 4.f;              // the hull's size, or a guess from the chase camera's distance
    bool cockpit = false;            // the camera is inside it
};
Craft s_craft;
// Water and snow on the hull: drops sit on the triangles the bridge captured as the craft was drawn (gfx::playerHull,
// camera space), at barycentric (u, v), and slide with the air past the ship across neighbouring triangles; off an
// open edge (a wing's trailing edge) or at the end of their life they leave as loose drops in the world.
struct HullDrop {
    int tri;
    float u, v;
    float slide[3];  // camera space units a second (this frame's)
    float age, life, size;
};
struct LooseDrop {
    float pos[3], vel[3];  // world
    float age, life, size;
    bool flake;
};
std::vector<HullDrop> s_hullDrops;
std::vector<LooseDrop> s_loose;
float s_dropDebt = 0;
struct HullMesh {
    size_t tris = 0;         // the topology the neighbours were built for
    std::vector<int> adj;    // per triangle edge k (opposite corner k): the triangle across it, or -1
    float outward = 1.f;     // +1 / -1: which winding faces out
    std::vector<float> n;    // this frame: outward unit normal per triangle (camera space)
    std::vector<float> area;
    bool valid = false;      // captured this frame
    u64 serial = 0;
};
HullMesh s_mesh;
constexpr size_t kHullDropMax = 140, kLooseMax = 260;
constexpr int kDropsPerTri = 2;  // (no pile-ups where the air hits hardest)

// a fixed pseudo-random number 0..1 for particle i, channel k
float rnd(u32 i, u32 k) {
    u32 h = i * 0x9E3779B1u ^ (k + 1) * 0x85EBCA77u;
    h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12, h *= 0x297A2D39u, h ^= h >> 15;
    return float(h & 0xFFFFFF) / float(0x1000000);
}
u32 s_rndNext = 1;
float rndNext() { return rnd(s_rndNext++, 99); }
float wrap(float v, float box) { return v - box * std::floor(v / box + 0.5f); }  // into [-box/2, box/2)
float len3(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

struct View {
    float eye[3];
    float rot[9];  // world -> camera rows
    float nearPlane;
    float hfov;    // radians, the whole width
};
bool readView(View& v) {
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if ((view & 3) || view < 0x7E000000u || view >= kGuestRamEnd) return false;
    const auto f = [&](u32 off) { return bflt(peekGuest32(view + off)); };
    for (int i = 0; i < 3; i++) v.eye[i] = f(0x24 + 4 * i);
    for (u32 row = 0; row < 3; row++)
        for (u32 col = 0; col < 3; col++) v.rot[row * 3 + col] = f(0x74 + row * 16 + col * 4);
    v.nearPlane = f(0x124);
    v.hfov = f(0x130);
    if (!(v.hfov > 0.2f && v.hfov < 3.f)) v.hfov = 1.4f;
    for (float x : v.eye)
        if (!std::isfinite(x)) return false;
    return std::isfinite(v.nearPlane);
}
void toCamera(const View& v, const float w[3], float c[3]) {
    for (int r = 0; r < 3; r++) c[r] = v.rot[r * 3] * w[0] + v.rot[r * 3 + 1] * w[1] + v.rot[r * 3 + 2] * w[2];
}
u32 rgba(u8 r, u8 g, u8 b, float a) { return (u32(r) << 24) | (u32(g) << 16) | (u32(b) << 8) | u32(std::clamp(a, 0.f, 255.f)); }

// one corner: camera-space position, colour, texture coordinate in a cell (u, v 0..1 inside it)
void corner(gfx::ParticleBatch& out, const float p[3], u32 col, int cell, float u, float v) {
    for (int c = 0; c < 3; c++) out.xyz.push_back(p[c]);
    out.rgba.push_back(col);
    constexpr float kInset = 0.5f / 128.f;  // (the bridge's 128 x 128 atlas, a 4 x 4 grid of cells)
    const float u0 = float(cell % 4) * 0.25f + kInset, v0 = float(cell / 4) * 0.25f + kInset, span = 0.25f - 2.f * kInset;
    out.st.push_back(u0 + u * span);
    out.st.push_back(v0 + v * span);
}

// a quad from a to b (camera space), w wide, facing the camera; ends = true stretches it by w / 2 past a and b (a
// round picture stays round when a and b meet)
void streakQuad(gfx::ParticleBatch& out, const float a0[3], const float b0[3], float w, u32 headRgba, u32 tailRgba, int cell,
                bool ends) {
    float a[3] = {a0[0], a0[1], a0[2]}, b[3] = {b0[0], b0[1], b0[2]};
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    float dl = len3(d);
    if (dl < 1e-5f) {  // (no motion: along the screen's up)
        d[0] = 0, d[1] = 1, d[2] = 0, dl = 1;
        if (!ends) return;
    }
    if (ends)
        for (int c = 0; c < 3; c++) a[c] -= d[c] / dl * w * 0.5f, b[c] += d[c] / dl * w * 0.5f;
    // across = d x a (perpendicular to the streak and to the line of sight)
    float x[3] = {d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0]};
    float xl = len3(x);
    if (xl < 1e-6f) x[0] = 1, x[1] = 0, x[2] = 0, xl = 1;
    for (float& c : x) c *= 0.5f * w / xl;
    const float p0[3] = {a[0] + x[0], a[1] + x[1], a[2] + x[2]}, p1[3] = {a[0] - x[0], a[1] - x[1], a[2] - x[2]};
    const float p2[3] = {b[0] - x[0], b[1] - x[1], b[2] - x[2]}, p3[3] = {b[0] + x[0], b[1] + x[1], b[2] + x[2]};
    corner(out, p0, headRgba, cell, 0, 0);
    corner(out, p1, headRgba, cell, 1, 0);
    corner(out, p2, tailRgba, cell, 1, 1);
    corner(out, p3, tailRgba, cell, 0, 1);
}
// a camera-facing quad round c (camera space), half width rx, half height ry
void sprite(gfx::ParticleBatch& out, const float c[3], float rx, float ry, u32 col, int cell) {
    const float p[4][3] = {{c[0] - rx, c[1] + ry, c[2]}, {c[0] + rx, c[1] + ry, c[2]}, {c[0] + rx, c[1] - ry, c[2]}, {c[0] - rx, c[1] - ry, c[2]}};
    corner(out, p[0], col, cell, 0, 0);
    corner(out, p[1], col, cell, 1, 0);
    corner(out, p[2], col, cell, 1, 1);
    corner(out, p[3], col, cell, 0, 1);
}

const Kind& kindOf(int type) { return type == 1 ? kRain : kSnow; }
float precipNow() { return s_precip.type ? float(std::clamp(s_precipAmount.now(), 0.0, 1.0)) : 0.f; }
// (WORLD: SPACE has no cloud layer, whatever the level kept from a ground map: its height would be a white wall)
float cloudsNow() { return level::spaceWorld() ? 0.f : float(std::clamp(s_cloudsAmount.now(), 0.0, 1.0)); }
// 1 below the cloud layer's underside (or no clouds), 0 above it: rain and snow are only there
float belowClouds(float y) {
    if (cloudsNow() <= 0.01f) return 1.f;
    return std::clamp((float(s_clouds.base) - y) / 150.f + 0.5f, 0.f, 1.f);
}

void drawPrecip(const View& v, gfx::ParticleBatch& out) {
    if (s_precip.type == 0) return;
    const float dayBoost = 1.f + 0.4f * (1.f - s_precipLit);  // (unlit by day: bolder, or it melts into a bright sky)
    const Kind& k = kindOf(s_precip.type);
    const int count = int(precipNow() * float(k.maxCount));
    if (count <= 0) return;
    const u8 cr = s_precip.ownColour ? s_precip.r : k.r, cg = s_precip.ownColour ? s_precip.g : k.g,
             cb = s_precip.ownColour ? s_precip.b : k.b;
    const float wind[3] = {float(s_precip.windX), 0.f, float(s_precip.windZ)};
    const float half = k.box * 0.5f;
    const float t = float(s_time);
    const float cloudBase = cloudsNow() > 0.01f ? float(s_clouds.base) : 1e30f;
    // the craft, from the eye, and the sphere the drops are pushed out of
    float craftRel[3] = {0, 0, 0};
    const float push = s_craft.radius * (s_mesh.valid ? 1.05f : 1.6f);
    if (s_craft.valid)
        for (int c = 0; c < 3; c++) craftRel[c] = s_craft.mid[c] - v.eye[c];
    for (int i = 0; i < count; i++) {
        const float fall = k.fall * (0.85f + 0.3f * rnd(i, 3));
        float drift[3] = {wind[0], -fall, wind[2]};
        float pos[3] = {rnd(i, 0) * k.box + drift[0] * t, rnd(i, 1) * k.box + drift[1] * t, rnd(i, 2) * k.box + drift[2] * t};
        if (s_precip.type == 2) {  // snow wanders
            const float ph = rnd(i, 4) * 6.2831853f, fq = 0.6f + rnd(i, 5);
            pos[0] += std::sin(t * fq + ph) * 6.f;
            pos[2] += std::cos(t * fq * 0.8f + ph) * 6.f;
        }
        float rel[3];
        for (int c = 0; c < 3; c++) rel[c] = wrap(pos[c] - v.eye[c], k.box);
        if (s_craft.valid) {  // pushed out of a sphere round the player's craft: they swirl round the ship
            float dc[3] = {rel[0] - craftRel[0], rel[1] - craftRel[1], rel[2] - craftRel[2]};
            const float dl = len3(dc);
            if (dl < push && dl > 1e-3f)
                for (int c = 0; c < 3; c++) rel[c] = craftRel[c] + dc[c] / dl * push;
        }
        const float dist = len3(rel);
        if (dist < kClear || dist > half) continue;
        // the air past the camera: the drop's motion minus the camera's
        float move[3], tail[3];
        for (int c = 0; c < 3; c++) move[c] = (drift[c] - s_vel[c]) * k.streak;
        const float ml = len3(move), cut = ml > k.maxStreak ? k.maxStreak / ml : 1.f;  // (short even at speed)
        for (int c = 0; c < 3; c++) tail[c] = rel[c] - move[c] * cut;
        float a[3], b[3];
        toCamera(v, rel, a);
        toCamera(v, tail, b);
        if (a[2] > -v.nearPlane && b[2] > -v.nearPlane) continue;  // behind the camera (it looks down -z)
        const float edge = std::clamp((half - dist) / (half * 0.35f), 0.f, 1.f);         // fade at the box's edge
        const float nearFade = std::clamp((dist - kClear) / (kClear * 2.f), 0.f, 1.f);  // and close up
        float alpha = float(k.a) * edge * nearFade * dayBoost;
        if (cloudBase < 1e29f) {  // (only below the cloud layer: it falls out of the clouds' underside)
            const float wy = v.eye[1] + rel[1];
            if (wy > cloudBase) continue;
            alpha *= std::clamp((cloudBase - wy) / 150.f, 0.f, 1.f);
        }
        const float w = k.size * (0.7f + 0.6f * rnd(i, 6));
        if (s_precip.type == 1) streakQuad(out, a, b, w, rgba(cr, cg, cb, alpha), rgba(cr, cg, cb, alpha * 0.4f), kCellRain, false);
        else streakQuad(out, a, b, w, rgba(cr, cg, cb, alpha), rgba(cr, cg, cb, alpha), kCellFlake, true);
    }
}

// over the cloud layer's top (zones.lua: 3000 without a layer), fading in over the first 400 units
float dustNow(float eyeY) {
    if (level::spaceWorld()) return 1.f;  // (WORLD: SPACE: space at every height)
    const float top = s_clouds.top > s_clouds.base ? float(s_clouds.top) : 3000.f;
    return std::clamp((eyeY - top) / 400.f, 0.f, 1.f);
}

// The atmosphere entry / exit (2026-12-05: "a transition effect for entry/exit"): while the ground fades over the
// shader planet (terrain::planetBand 0..1, strongest half way) a heat haze over the view, a hot glow round its edges
// and speed lines rushing out from the middle; orange-white coming down (entry), the atmosphere's blue going up
void drawEntry(const View& v, gfx::ParticleBatch& out) {
    const float band = terrain::planetBand();
    const float s = std::sin(3.14159265f * std::clamp(band, 0.f, 1.f));
    if (s <= 0.01f) return;
    const terrain::PlanetInfo p = terrain::planet();
    const float down = std::clamp(-s_vel[1] / 300.f, 0.f, 1.f);  // descending: the heat of entry
    const float hz[3] = {p.hazeColor[0] * 255.f, p.hazeColor[1] * 255.f, p.hazeColor[2] * 255.f};
    const auto mixc = [](float a, float b, float t) { return u8(std::clamp(a + (b - a) * t, 0.f, 255.f)); };
    const u8 r = mixc(hz[0], 255.f, down), g = mixc(hz[1], 150.f, down), b = mixc(hz[2], 70.f, down);
    const float d = std::max(v.nearPlane * 4.f, 10.f);
    const float hx = d * std::tan(v.hfov * 0.5f), hy = hx * 0.75f;
    // the haze over everything
    const float mid[3] = {0.f, 0.f, -d};
    sprite(out, mid, hx * 2.6f, hy * 2.6f, rgba(r, g, b, 85.f * s), kCellPuff);
    // the hot glow round the edges
    for (int i = 0; i < 16; i++) {
        const float a = float(i) * (6.2831853f / 16.f);
        const float c[3] = {std::cos(a) * hx * 1.05f, std::sin(a) * hy * 1.05f, -d};
        sprite(out, c, hx * 0.7f, hx * 0.7f, rgba(r, g, b, 120.f * s), kCellPuff);
    }
    // speed lines: from part way out to past the edge, each running out and starting again
    const u8 wr = mixc(r, 255.f, 0.6f), wg = mixc(g, 255.f, 0.6f), wb = mixc(b, 255.f, 0.6f);
    for (u32 i = 0; i < 70; i++) {
        const float a = rnd(i, 40) * 6.2831853f;
        float t = rnd(i, 41) + float(s_time) * (1.2f + rnd(i, 42));
        t -= std::floor(t);
        const float r0 = 0.25f + 0.9f * t, len = 0.12f + 0.25f * t;
        const float ca = std::cos(a) * hx, sa = std::sin(a) * hy;
        const float p0[3] = {ca * r0, sa * r0, -d}, p1[3] = {ca * (r0 + len), sa * (r0 + len), -d};
        const float fade = s * std::sin(3.14159265f * t);
        streakQuad(out, p0, p1, d * 0.006f, rgba(wr, wg, wb, 0.f), rgba(wr, wg, wb, 150.f * fade), kCellPuff, false);
    }
}

void drawDust(const View& v, gfx::ParticleBatch& out) {
    const float amount = dustNow(v.eye[1]);
    if (amount <= 0.f || s_space.dustBrightness <= 0 || s_space.dustSize <= 0) return;
    const Kind& k = kDust;
    const float half = k.box * 0.5f;
    for (int i = 0; i < k.maxCount; i++) {
        float rel[3];
        for (int c = 0; c < 3; c++) rel[c] = wrap(rnd(i, 10 + c) * k.box - v.eye[c], k.box);
        const float dist = len3(rel);
        if (dist < kClear || dist > half) continue;
        // still in the world: they streak by the camera's own motion
        float move[3], tail[3];
        for (int c = 0; c < 3; c++) move[c] = -s_vel[c] * k.streak;
        const float ml = len3(move), cut = ml > k.maxStreak ? k.maxStreak / ml : 1.f;
        for (int c = 0; c < 3; c++) tail[c] = rel[c] - move[c] * cut;
        float a[3], b[3];
        toCamera(v, rel, a);
        toCamera(v, tail, b);
        if (a[2] > -v.nearPlane && b[2] > -v.nearPlane) continue;
        const float edge = std::clamp((half - dist) / (half * 0.4f), 0.f, 1.f);
        const float nearFade = std::clamp((dist - kClear) / (kClear * 4.f), 0.f, 1.f);
        const float alpha = float(k.a) * edge * nearFade * amount * (0.5f + 0.5f * rnd(i, 14)) * float(s_space.dustBrightness);
        const float w = k.size * (0.6f + 0.8f * rnd(i, 15)) * float(s_space.dustSize);
        streakQuad(out, a, b, w, rgba(k.r, k.g, k.b, alpha), rgba(k.r, k.g, k.b, alpha * 0.3f), kCellFlake, true);
    }
}

// the level's sun seen from space: a bright core in a wide soft glow, where our ground's light comes from
// The second sun's direction: the first turned round the world's up axis by sun2_angle (side by side, as Tatooine's)
void sunTwo(const float dir[3], float out[3]) {
    const float a = float(s_space.sun2Angle) * 0.017453293f, ca = std::cos(a), sa = std::sin(a);
    out[0] = dir[0] * ca - dir[2] * sa, out[1] = dir[1], out[2] = dir[0] * sa + dir[2] * ca;
}

void drawSun(const View& v, gfx::ParticleBatch& out) {
    const float amount = dustNow(v.eye[1]);
    const terrain::SunInfo s = terrain::sun();
    if (amount <= 0.f || len3(s.dir) < 0.5f) return;
    constexpr float kDist = 19000.f;
    // one sun: a wide soft glow, a brighter inner glow and a white-hot core, tinted toward its colour
    const auto one = [&](const float dir[3], float size, u8 r, u8 g, u8 b) {
        if (size <= 0.f) return;
        const float w[3] = {dir[0] * kDist, dir[1] * kDist, dir[2] * kDist};
        float c[3];
        toCamera(v, w, c);
        if (c[2] > -v.nearPlane) return;
        const auto mixc = [](u8 col, u8 white, float t) { return u8(float(col) + (float(white) - float(col)) * t); };
        sprite(out, c, kDist * 0.09f * size, kDist * 0.09f * size, rgba(r, g, b, 70.f * amount), kCellPuff);
        sprite(out, c, kDist * 0.035f * size, kDist * 0.035f * size, rgba(mixc(r, 255, 0.5f), mixc(g, 255, 0.5f), mixc(b, 255, 0.5f), 150.f * amount), kCellPuff);
        sprite(out, c, kDist * 0.014f * size, kDist * 0.014f * size, rgba(255, 252, 245, 255.f * amount), kCellFlake);
    };
    one(s.dir, float(s_space.sunSize), 255, 236, 200);
    if (s_space.sun2 > 0) {
        float d2[3];
        sunTwo(s.dir, d2);
        one(d2, float(s_space.sun2), s_space.sun2R, s_space.sun2G, s_space.sun2B);
    }
}

// How much of the sun the planet leaves showing from the eye (terrain::planet(): the squashed sphere), 0..1 with a
// soft edge so the glare fades as the sun sets behind the planet's rim
float sunShowing(const View& v, const float dir[3]) {
    const terrain::PlanetInfo p = terrain::planet();
    if (!p.on) return 1.f;
    const float a = p.radius[0], k = a / p.radius[1];
    const float e[3] = {v.eye[0] - p.centre[0], (v.eye[1] - p.centre[1]) * k, v.eye[2] - p.centre[2]};
    float d[3] = {dir[0], dir[1] * k, dir[2]};
    const float dl = len3(d);
    for (float& x : d) x /= dl;
    const float t = -(e[0] * d[0] + e[1] * d[1] + e[2] * d[2]);
    if (t <= 0.f) return 1.f;  // (the planet is behind the eye's line to the sun)
    const float m[3] = {e[0] + d[0] * t, e[1] + d[1] * t, e[2] + d[2] * t};
    const float x = std::clamp((len3(m) - a * 0.99f) / (a * 0.06f), 0.f, 1.f);
    return x * x * (3.f - 2.f * x);
}

// The sun's lens flare when looked at over the cloud layer: a glow round it, a thin streak across, and coloured
// ghosts along the line from it through the middle of the screen; fades as the sun leaves the view or sets behind
// the planet. Close in front of the camera (in front of the world, as a lens would see it).
void drawGlare(const View& v, gfx::ParticleBatch& out) {
    const float amount = dustNow(v.eye[1]);
    const terrain::SunInfo sn = terrain::sun();
    if (amount <= 0.f || s_space.glare <= 0 || len3(sn.dir) < 0.5f) return;
    float c[3];
    toCamera(v, sn.dir, c);
    const float facing = -c[2] / std::max(len3(c), 1e-6f);
    float strength = std::clamp((facing - 0.55f) / 0.4f, 0.f, 1.f);
    strength = strength * strength * (3.f - 2.f * strength) * amount * float(s_space.glare) * sunShowing(v, sn.dir);
    if (strength <= 0.003f) return;
    const float sx = c[0] / -c[2], sy = c[1] / -c[2];
    const float d = std::max(v.nearPlane * 4.f, 10.f);
    const auto at = [&](float t, float out3[3]) {  // t 0 = on the sun, 1 = mirrored through the middle of the screen
        out3[0] = sx * (1.f - 2.f * t) * d, out3[1] = sy * (1.f - 2.f * t) * d, out3[2] = -d;
    };
    float p[3];
    at(0.f, p);
    sprite(out, p, d * 0.35f, d * 0.35f, rgba(255, 236, 205, 60.f * strength), kCellPuff);
    sprite(out, p, d * 0.9f, d * 0.012f, rgba(255, 240, 225, 45.f * strength), kCellPuff);
    struct Ghost {
        float t, size;
        u8 r, g, b;
        float a;
    };
    static constexpr Ghost kGhosts[] = {{0.35f, 0.025f, 255, 200, 150, 34}, {0.55f, 0.06f, 150, 200, 255, 18},
                                        {0.7f, 0.018f, 255, 240, 200, 38},  {0.95f, 0.09f, 180, 255, 200, 12},
                                        {1.15f, 0.04f, 255, 170, 120, 24},  {1.4f, 0.13f, 160, 180, 255, 10}};
    for (const Ghost& g : kGhosts) {
        at(g.t, p);
        sprite(out, p, d * g.size, d * g.size, rgba(g.r, g.g, g.b, g.a * strength), kCellPuff);
    }
}

void drawBanks(const View& v, gfx::ParticleBatch& out) {
    const double amount = std::clamp(s_banksAmount.now(), 0.0, 1.0);
    if (amount <= 0.002 || !(s_banks.top > s_banks.bottom)) return;
    const u8 cr = s_banks.followFog ? s_fogR : s_banks.r, cg = s_banks.followFog ? s_fogG : s_banks.g,
             cb = s_banks.followFog ? s_fogB : s_banks.b;
    const float half = kBankBox * 0.5f, t = float(s_time);
    const float height = float(s_banks.top - s_banks.bottom);
    for (int i = 0; i < kBankMax; i++) {
        const float radius = 250.f + 350.f * rnd(i, 7);
        float rel[3] = {wrap(rnd(i, 0) * kBankBox + float(s_precip.windX) * t - v.eye[0], kBankBox),
                        float(s_banks.bottom) + radius * 0.4f + rnd(i, 1) * std::max(1.f, height - radius * 0.8f) - v.eye[1],
                        wrap(rnd(i, 2) * kBankBox + float(s_precip.windZ) * t - v.eye[2], kBankBox)};
        const float flat = std::sqrt(rel[0] * rel[0] + rel[2] * rel[2]);
        const float dist = len3(rel);
        if (flat > half) continue;
        float c[3];
        toCamera(v, rel, c);
        if (c[2] > radius - v.nearPlane) continue;  // (wholly behind)
        const float edge = std::clamp((half - flat) / (half * 0.3f), 0.f, 1.f);
        const float nearFade = std::clamp((dist - radius * 0.3f) / radius, 0.f, 1.f);  // flying through one: it thins out
        const float alpha = float(amount) * 150.f * edge * nearFade;
        if (alpha < 1.f) continue;
        sprite(out, c, radius, radius * 0.6f, rgba(cr, cg, cb, alpha), kCellPuff);
    }
}

// Mist: the fog you fly through. Small soft puffs fixed in the world in a box round the camera, wherever the fog
// banks are (their heights, amount and colour), so the near air streams past while the banks show the far fog. A puff
// thins out as it reaches the camera (no flat card filling the view); each turns slowly and has its own shade.
void drawMist(const View& v, gfx::ParticleBatch& out) {
    const double amount = std::clamp(s_banksAmount.now(), 0.0, 1.0);
    if (amount <= 0.002 || !(s_banks.top > s_banks.bottom)) return;
    const u8 cr = s_banks.followFog ? s_fogR : s_banks.r, cg = s_banks.followFog ? s_fogG : s_banks.g,
             cb = s_banks.followFog ? s_fogB : s_banks.b;
    const float half = kMistBox * 0.5f, t = float(s_time);
    const float lo = float(s_banks.bottom), hi = float(s_banks.top), soft = std::min(80.f, (hi - lo) * 0.25f);
    const int count = int(kMistMax * amount);
    for (int i = 0; i < count; i++) {
        const float r = 18.f + 40.f * rnd(i, 7);
        float rel[3];
        const float at[3] = {rnd(i, 0) * kMistBox + float(s_precip.windX) * t, rnd(i, 1) * kMistBox,
                             rnd(i, 2) * kMistBox + float(s_precip.windZ) * t};
        for (int c = 0; c < 3; c++) rel[c] = wrap(at[c] - v.eye[c], kMistBox);
        const float wy = v.eye[1] + rel[1];
        if (wy < lo || wy > hi) continue;
        const float dist = len3(rel);
        if (dist > half) continue;
        float c[3];
        toCamera(v, rel, c);
        if (c[2] > r - v.nearPlane) continue;  // (wholly behind)
        const float band = std::clamp(std::min(wy - lo, hi - wy) / std::max(1.f, soft), 0.f, 1.f);
        const float edge = std::clamp((half - dist) / (half * 0.4f), 0.f, 1.f);
        const float nearFade = std::clamp((dist - r * 0.5f) / (r * 1.5f), 0.f, 1.f);
        const float alpha = float(amount) * 70.f * band * edge * nearFade;
        if (alpha < 1.f) continue;
        const float shade = 0.85f + 0.3f * rnd(i, 8);
        const auto sh = [shade](u8 x) { return u8(std::min(255.f, float(x) * shade)); };
        const u32 col = rgba(sh(cr), sh(cg), sh(cb), alpha);
        // (a slow turn: the puff picture rotated in the view)
        const float ang = rnd(i, 9) * 6.2831853f + t * (rnd(i, 10) - 0.5f) * 0.3f;
        const float ca = std::cos(ang) * r, sa = std::sin(ang) * r;
        const float p[4][3] = {{c[0] - ca + sa, c[1] + sa + ca, c[2]}, {c[0] + ca + sa, c[1] - sa + ca, c[2]},
                               {c[0] + ca - sa, c[1] - sa - ca, c[2]}, {c[0] - ca - sa, c[1] + sa - ca, c[2]}};
        corner(out, p[0], col, kCellPuff, 0, 0);
        corner(out, p[1], col, kCellPuff, 1, 0);
        corner(out, p[2], col, kCellPuff, 1, 1);
        corner(out, p[3], col, kCellPuff, 0, 1);
    }
}

// The player's craft this frame: where it is, how fast, and whether the camera sits in its cockpit
void readCraft(const View& v) {
    s_craft.valid = false;
    const u32 craft = peekGuest32(gaddr::kPlayer);
    if ((craft & 3) || craft < 0x7E000000u || craft >= kGuestRamEnd) return;
    float pos[3];
    for (int c = 0; c < 3; c++) pos[c] = bflt(peekGuest32(craft + 0xA8 + 4 * c));
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return;
    float d[3] = {pos[0] - v.eye[0], pos[1] - v.eye[1], pos[2] - v.eye[2]};
    const float dist = len3(d);
    if (dist > 400.f) return;  // (the camera is somewhere else: the editor's free cam, a cutscene)
    if (s_dt > 0.f) {
        float jump = 0;
        for (int c = 0; c < 3; c++) jump += std::fabs(pos[c] - s_craft.pos[c]);
        for (int c = 0; c < 3; c++) {
            const float vel = jump < 3000.f ? (pos[c] - s_craft.pos[c]) / s_dt : 0.f;
            s_craft.vel[c] = s_craft.vel[c] * 0.6f + vel * 0.4f;
        }
    }
    for (int c = 0; c < 3; c++) s_craft.pos[c] = s_craft.mid[c] = pos[c];
    s_craft.cockpit = dist < 4.f;
    if (!s_craft.cockpit) s_craft.radius = std::clamp(dist * 0.22f, 3.f, 25.f);
    s_craft.valid = true;
}

void toWorld(const View& v, const float c[3], float w[3]) {  // camera space -> world (a position: add the eye)
    for (int r = 0; r < 3; r++) w[r] = v.rot[r] * c[0] + v.rot[3 + r] * c[1] + v.rot[6 + r] * c[2];
}
const float* hullCorner(const gfx::Hull& h, int tri, int k) { return &h.tri[size_t(tri) * 9 + size_t(k) * 3]; }
// a point on triangle t at barycentric (u, v): A + u (B - A) + v (C - A)
void hullPoint(const gfx::Hull& h, int t, float u, float v, float p[3]) {
    const float *a = hullCorner(h, t, 0), *b = hullCorner(h, t, 1), *c = hullCorner(h, t, 2);
    for (int i = 0; i < 3; i++) p[i] = a[i] + u * (b[i] - a[i]) + v * (c[i] - a[i]);
}
// the barycentric (u, v) of p (in or near triangle t's plane)
void hullBary(const gfx::Hull& h, int t, const float p[3], float& u, float& v) {
    const float *a = hullCorner(h, t, 0), *b = hullCorner(h, t, 1), *c = hullCorner(h, t, 2);
    const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const float d[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
    const float d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), b1 = dot(d, e1), b2 = dot(d, e2);
    const float det = d11 * d22 - d12 * d12;
    if (std::fabs(det) < 1e-12f) return void(u = v = 1.f / 3.f);
    u = (d22 * b1 - d12 * b2) / det;
    v = (d11 * b2 - d12 * b1) / det;
}

// This frame's hull: new topology -> neighbours (edges matched by their corners' positions) and which way is out;
// every frame -> normals and areas. False when the craft was not drawn this frame.
bool readHull() {
    const gfx::Hull& h = gfx::playerHull();
    s_mesh.valid = h.serial != s_mesh.serial && !h.tri.empty();
    s_mesh.serial = h.serial;
    if (!s_mesh.valid) return false;
    const size_t tris = h.tri.size() / 9;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < tris * 3; i++)
        for (int c = 0; c < 3; c++) lo[c] = std::min(lo[c], h.tri[i * 3 + c]), hi[c] = std::max(hi[c], h.tri[i * 3 + c]);
    const float mid[3] = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
    const float ext[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    const float radius = std::max(0.5f, len3(ext) * 0.5f);
    s_mesh.n.resize(tris * 3);
    s_mesh.area.resize(tris);
    float votes = 0;
    for (size_t t = 0; t < tris; t++) {
        const float *a = &h.tri[t * 9], *b = a + 3, *c = a + 6;
        const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float l = len3(n);
        s_mesh.area[t] = l * 0.5f;
        for (int k = 0; k < 3; k++) s_mesh.n[t * 3 + k] = l > 0.f ? n[k] / l : 0.f;
        float out[3];
        for (int k = 0; k < 3; k++) out[k] = (a[k] + b[k] + c[k]) / 3.f - mid[k];
        votes += (out[0] * n[0] + out[1] * n[1] + out[2] * n[2]);
    }
    if (tris != s_mesh.tris) {  // (another craft, another LOD)
        s_mesh.tris = tris;
        s_mesh.outward = votes >= 0.f ? 1.f : -1.f;
        s_hullDrops.clear();
        s_mesh.adj.assign(tris * 3, -1);
        const float q = radius * 0.002f;
        const auto key = [&](const float* p) {
            u64 k = 0;
            for (int c = 0; c < 3; c++) k = k * 2097152u + (u64(s64(std::lround(p[c] / q))) & 0x1FFFFF);
            return k;
        };
        std::unordered_map<u64, std::pair<int, int>> open;  // edge -> (triangle, corner opposite it)
        open.reserve(tris * 3);
        for (size_t t = 0; t < tris; t++)
            for (int k = 0; k < 3; k++) {
                u64 a = key(hullCorner(h, int(t), (k + 1) % 3)), b = key(hullCorner(h, int(t), (k + 2) % 3));
                if (a > b) std::swap(a, b);
                const u64 e = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull + (a << 6) + (a >> 2));
                const auto [it, added] = open.try_emplace(e, int(t), k);
                if (added || it->second.first < 0) continue;
                s_mesh.adj[t * 3 + size_t(k)] = it->second.first;
                s_mesh.adj[size_t(it->second.first) * 3 + size_t(it->second.second)] = int(t);
                it->second.first = -1;  // (an edge joins two triangles at most)
            }
        logf("weather", "player hull: %zu triangles, radius %.1f", tris, radius);
    }
    for (float& x : s_mesh.n) x *= s_mesh.outward;
    return true;
}

// Water and snow on the hull, once a game frame: new drops where the air meets the hull, sliding, leaving
void stepHull(const View& v) {
    const gfx::Hull& h = gfx::playerHull();
    const bool hull = readHull();
    if (hull) {  // the craft's middle and size from its hull (better than the chase camera's guess)
        const size_t tris = h.tri.size() / 9;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < tris * 3; i++)
            for (int c = 0; c < 3; c++) lo[c] = std::min(lo[c], h.tri[i * 3 + c]), hi[c] = std::max(hi[c], h.tri[i * 3 + c]);
        const float mid[3] = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
        const float ext[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
        float w[3];
        toWorld(v, mid, w);
        for (int c = 0; c < 3; c++) s_craft.mid[c] = v.eye[c] + w[c];
        s_craft.radius = std::max(0.5f, len3(ext) * 0.5f);
        s_craft.valid = true;
    } else {
        s_hullDrops.clear();
    }
    const float R = s_craft.radius;
    const float wind[3] = {float(s_precip.windX), 0.f, float(s_precip.windZ)};
    // loose drops: start with the ship's speed, the air slows them to the wind's
    for (size_t i = 0; i < s_loose.size();) {
        LooseDrop& d = s_loose[i];
        d.age += s_dt;
        if (d.age >= d.life) {
            d = s_loose.back(), s_loose.pop_back();
            continue;
        }
        const float drag = std::min(1.f, s_dt * (d.flake ? 9.f : 5.f));
        d.vel[1] -= (d.flake ? 60.f : 400.f) * s_dt;
        for (int c = 0; c < 3; c++) d.vel[c] += (wind[c] - d.vel[c]) * drag, d.pos[c] += d.vel[c] * s_dt;
        i++;
    }
    const float amount = precipNow();
    if (!hull || s_craft.cockpit || amount <= 0.f || s_dt <= 0.f || belowClouds(s_craft.mid[1]) < 0.5f) return void(s_dropDebt = 0);
    const bool rain = s_precip.type == 1;
    const Kind& k = kindOf(s_precip.type);
    // the air past the ship (world, then camera space) and the pull of gravity along the hull
    const float airW[3] = {wind[0] - s_craft.vel[0], -k.fall - s_craft.vel[1], wind[2] - s_craft.vel[2]};
    const float down[3] = {0.f, -1.f, 0.f};
    float air[3], grav[3];
    toCamera(v, airW, air);
    toCamera(v, down, grav);
    const float speed = len3(air);
    if (speed < 1.f) return;
    const float dir[3] = {air[0] / speed, air[1] / speed, air[2] / speed};
    const size_t tris = h.tri.size() / 9;
    // where drops land: area facing into the air
    static std::vector<float> cdf;
    cdf.resize(tris);
    float total = 0;
    for (size_t t = 0; t < tris; t++) {
        const float* n = &s_mesh.n[t * 3];
        total += s_mesh.area[t] * std::max(0.f, -(n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2]));
        cdf[t] = total;
    }
    const auto loose = [&](const float pc[3], const float velW[3], float life, float size, bool flake) {
        if (s_loose.size() >= kLooseMax) return;
        LooseDrop d{};
        toWorld(v, pc, d.pos);
        for (int c = 0; c < 3; c++) d.pos[c] += v.eye[c], d.vel[c] = velW[c];
        d.life = life, d.size = size, d.flake = flake;
        s_loose.push_back(d);
    };
    static std::vector<u8> onTri;
    onTri.assign(tris, 0);
    for (const HullDrop& d : s_hullDrops)
        if (size_t(d.tri) < tris && onTri[d.tri] < 255) onTri[d.tri]++;
    if (total > 0.f) {
        s_dropDebt += amount * (rain ? 18.f + speed * 0.06f : 10.f + speed * 0.03f) * s_dt;
        for (; s_dropDebt >= 1.f; s_dropDebt -= 1.f) {
            const float pick = rndNext() * total;
            const int t = int(std::lower_bound(cdf.begin(), cdf.end(), pick) - cdf.begin());
            if (t >= int(tris) || onTri[t] >= kDropsPerTri) continue;
            onTri[t]++;
            float r1 = std::sqrt(rndNext()), r2 = rndNext();
            const float u = r1 * (1.f - r2), vv = r1 * r2;  // (uniform over the triangle)
            float pc[3];
            hullPoint(h, t, u, vv, pc);
            const float* n = &s_mesh.n[size_t(t) * 3];
            if (rain) {  // a burst of fine spray off the hull ...
                float nW[3];
                toWorld(v, n, nW);
                const int bits = 2 + int(rndNext() * 2.f);
                for (int i = 0; i < bits; i++) {
                    float vel[3];
                    for (int c = 0; c < 3; c++)
                        vel[c] = s_craft.vel[c] + (nW[c] * (0.6f + 0.6f * rndNext()) + (rndNext() * 2.f - 1.f) * 0.7f) * R * 2.5f;
                    loose(pc, vel, 0.1f + 0.12f * rndNext(), std::min(R * (0.005f + 0.003f * rndNext()), 0.06f), false);
                }
            }
            if (s_hullDrops.size() < kHullDropMax && rndNext() < (rain ? 0.6f : 0.9f))  // ... and what stays on it
                s_hullDrops.push_back({t, u, vv, {0, 0, 0}, 0.f, rain ? 0.8f + 1.4f * rndNext() : 0.8f + 2.f * rndNext(),
                                       std::min(R * (rain ? 0.008f + 0.006f * rndNext() : 0.012f + 0.01f * rndNext()), rain ? 0.12f : 0.2f)});
        }
    }
    // sliding: the air along the hull pushes them back, gravity pulls a little; snow clings more
    const float push = std::min(speed / 450.f, 1.2f) * R * (rain ? 0.8f : 0.25f);
    for (size_t i = 0; i < s_hullDrops.size();) {
        HullDrop& d = s_hullDrops[i];
        d.age += s_dt;
        const float* n = &s_mesh.n[size_t(d.tri) * 3];
        const float an = air[0] * n[0] + air[1] * n[1] + air[2] * n[2], gn = grav[0] * n[0] + grav[1] * n[1] + grav[2] * n[2];
        float tang[3], gt[3];
        for (int c = 0; c < 3; c++) tang[c] = air[c] - n[c] * an, gt[c] = grav[c] - n[c] * gn;
        const float tl = len3(tang);
        const float grip = std::min(1.f, d.age * (rain ? 6.f : 1.5f));  // (a fresh drop sits still a moment)
        for (int c = 0; c < 3; c++)
            d.slide[c] = ((tl > 1e-3f ? tang[c] / tl * push : 0.f) + gt[c] * R * (rain ? 0.35f : 0.08f)) * grip;
        float p[3];
        hullPoint(h, d.tri, d.u, d.v, p);
        bool gone = d.age >= d.life;
        if (!gone) {
            float q[3] = {p[0] + d.slide[0] * s_dt, p[1] + d.slide[1] * s_dt, p[2] + d.slide[2] * s_dt};
            float u, vv;
            hullBary(h, d.tri, q, u, vv);
            for (int hop = 0; hop < 3; hop++) {
                const float w = 1.f - u - vv;
                if (u >= 0.f && vv >= 0.f && w >= 0.f) break;
                const int edge = w < u && w < vv ? 0 : u < vv ? 1 : 2;  // (the corner whose weight went most negative)
                const int next = s_mesh.adj[size_t(d.tri) * 3 + size_t(edge)];
                // onto the edge
                float wa = std::max(w, 0.f), wb = std::max(u, 0.f), wc = std::max(vv, 0.f);
                const float sum = wa + wb + wc;
                if (sum <= 0.f) wa = wb = wc = 1.f / 3.f;
                else wa /= sum, wb /= sum, wc /= sum;
                float e[3];
                hullPoint(h, d.tri, wb, wc, e);
                if (next < 0) {  // an open edge (the back of a wing): off it goes
                    gone = true;
                    for (int c = 0; c < 3; c++) p[c] = e[c];
                    break;
                }
                d.tri = next;
                hullBary(h, d.tri, e, u, vv);
                u = std::clamp(u, 0.f, 1.f), vv = std::clamp(vv, 0.f, 1.f - u);
            }
            if (!gone) d.u = u, d.v = vv;
        }
        if (gone) {  // it leaves the ship: a loose drop (or a flake) that the air takes
            if (d.age < d.life || rain) {
                float slideW[3];
                toWorld(v, d.slide, slideW);
                float vel[3];
                for (int c = 0; c < 3; c++) vel[c] = s_craft.vel[c] + slideW[c];
                loose(p, vel, rain ? 0.35f : 0.6f, d.size * 0.8f, !rain);
            }
            d = s_hullDrops.back(), s_hullDrops.pop_back();
            continue;
        }
        i++;
    }
}

void drawHull(const View& v, gfx::ParticleBatch& out) {
    const gfx::Hull& h = gfx::playerHull();
    const Kind& k = kindOf(s_precip.type ? s_precip.type : 1);
    const bool rain = s_precip.type != 2;
    const u8 cr = s_precip.ownColour ? s_precip.r : k.r, cg = s_precip.ownColour ? s_precip.g : k.g,
             cb = s_precip.ownColour ? s_precip.b : k.b;
    if (s_mesh.valid && !s_craft.cockpit && h.tri.size() / 9 == s_mesh.tris)
        for (const HullDrop& d : s_hullDrops) {
            float p[3];
            hullPoint(h, d.tri, d.u, d.v, p);
            const float* n = &s_mesh.n[size_t(d.tri) * 3];
            if (n[0] * p[0] + n[1] * p[1] + n[2] * p[2] > 0.f) continue;  // (the far side)
            for (int c = 0; c < 3; c++) p[c] += n[c] * d.size * 0.6f;  // (just off the paint)
            const float fadeIn = std::min(1.f, d.age * 12.f), fadeOut = std::clamp((d.life - d.age) * 4.f, 0.f, 1.f);
            const float a = (rain ? 140.f : 200.f) * fadeIn * fadeOut;
            const float back[3] = {p[0] - d.slide[0] * 0.03f, p[1] - d.slide[1] * 0.03f, p[2] - d.slide[2] * 0.03f};
            if (rain) streakQuad(out, back, p, d.size, rgba(cr, cg, cb, a * 0.4f), rgba(cr, cg, cb, a), kCellDrop, true);
            else streakQuad(out, back, p, d.size, rgba(cr, cg, cb, a), rgba(cr, cg, cb, a), kCellFlake, true);
        }
    for (const LooseDrop& d : s_loose) {
        float rel[3], c[3], dv[3], tail[3];
        for (int i = 0; i < 3; i++) rel[i] = d.pos[i] - v.eye[i], dv[i] = d.vel[i] - s_vel[i];
        toCamera(v, rel, c);
        if (c[2] > -v.nearPlane) continue;
        toCamera(v, dv, tail);
        const float t = d.age / d.life;
        const float a = (d.flake ? 180.f : 120.f) * (1.f - t);
        const float b[3] = {c[0] - tail[0] * 0.02f, c[1] - tail[1] * 0.02f, c[2] - tail[2] * 0.02f};
        if (d.flake) streakQuad(out, b, c, d.size, rgba(cr, cg, cb, a), rgba(cr, cg, cb, a), kCellFlake, true);
        else streakQuad(out, b, c, d.size, rgba(cr, cg, cb, a * 0.3f), rgba(cr, cg, cb, a), kCellDrop, true);
    }
}

// The cloud layer the Rebel Strike way (its Hoth flight: API\research\rebel-strike-sky\RS-HOTH-SKY.md), when the
// volumetric fog doesn't draw it in 3D (graphics.json volume_clouds false, fog low / off, no lighting engine): the
// low-end look, which also hides the ground's swap to the shader planet.
//   - the deck: one flat sheet of cumulus seen from above at the shader planet's swap line in the layer, a 20 x 20
//     grid of 1500-unit cells round the camera (half size 15000), the picture fixed in the world and drifting with
//     0.6 of the wind, opaque near and fading out between 70% and 80% of 15000 units of view depth.
//   - the cirrus ceiling: a sheet of thin cirrus always 1450 over the camera (you never reach it), same size and fade.
//   - the gaps: the bridge's deck pictures, opaque where their green is over the cover level (RS: 120 the deck, 130
//     the cirrus), soft over the next 64 levels. cover 0.6 (the default) = 120.
//   - the white-out: within 160 units of the deck a full-screen (205, 205, 210) whose alpha is 1 - smoothstep of the
//     distance / 160 (opaque at the deck); inside the layer the level's fog closes in (layerHaze, environment.cpp). The
//     ground gives way to the shader planet in one step at the deck (terrain.cpp), hidden in it.
//   - both sheets fade out with the planet's band as you climb on to space (its own clouds take over).
//   - all of it set per level in Flat (WORLD > FLAT CLOUDS): the deck on/off, opacity, edge softness, reach, drift;
//     the cirrus cover, height, size, fibre length, softness, opacity, colour; the white-out's band and strength.
constexpr float kDeckHalf = 15000.f;
constexpr float kWhiteOut = 160.f;  // units either side of the layer (the wingtip trails' strength)
bool flatNow() {
    return s_active && cloudsNow() > 0.01f && s_clouds.top > s_clouds.base && !fogvol::cloudsTakeOver();
}
float deckY() {
    const float t = std::clamp(terrain::look().planetSwap, 0.f, 1.f);
    return float(s_clouds.base) + t * float(s_clouds.top - s_clouds.base);
}
float smooth01(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
// the deck picture's cover level (0 - 255 of green) for the weather's cover: 120 at 0.6 as Rebel Strike's Hoth
float deckBias(float cover) { return std::clamp(200.f - 133.f * cover, 0.f, 250.f); }

void drawDeck(const View& v, gfx::ParticleBatch& out, bool cirrus) {
    const float fade = (1.f - terrain::planetBand()) *  // (over the layer the planet's own clouds take over)
                       float(std::clamp(cirrus ? s_flat.cirrusOpacity : s_flat.deckOpacity, 0.0, 1.0));
    if (fade <= 0.01f || (cirrus ? s_flat.cirrus <= 0 : !s_flat.deck)) return;
    const float cover = cirrus ? std::min(1.f, cloudsNow() * float(s_flat.cirrus)) : cloudsNow();
    out.cover = deckBias(cover) + (cirrus ? 10.f : 0.f);
    out.softness = float(cirrus ? s_flat.cirrusSoftness : s_flat.deckSoftness);
    out.streaks = float(s_flat.cirrusStreaks);
    constexpr int kGrid = 20;
    const float half = kDeckHalf * float(s_flat.distance);
    const float fadeNear = 0.7f * half, fadeFar = 0.8f * half;
    const float y = cirrus ? v.eye[1] + float(s_flat.cirrusHeight) : deckY();
    const float tile = 8000.f * float(std::clamp(s_clouds.scale, 0.1, 10.0)) * (cirrus ? 1.03f * float(s_flat.cirrusSize) : 1.f);
    const float t = float(s_time) * float(s_flat.drift);
    // (the cirrus drifts on its own a little too, so a still day still shows it moving)
    const float driftX = (float(s_precip.windX) * (cirrus ? 0.5f : 0.6f) + (cirrus ? 12.f : 0.f)) * t;
    const float driftZ = (float(s_precip.windZ) * (cirrus ? 0.5f : 0.6f) + (cirrus ? 5.f : 0.f)) * t;
    u8 r = 255, g = 255, b = 255;
    if (!cirrus && s_clouds.ownColour) r = s_clouds.r, g = s_clouds.g, b = s_clouds.b;
    if (cirrus && s_flat.cirrusOwnColour) r = s_flat.cirrusR, g = s_flat.cirrusG, b = s_flat.cirrusB;
    const float cell = 2.f * half / kGrid;
    const float cx = v.eye[0], cz = v.eye[2];
    // one whole-repeat origin for the sheet (keeps the numbers small, never a seam inside it)
    const float u0 = 64.f * std::floor((cx - driftX) / tile / 64.f), v0 = 64.f * std::floor((cz - driftZ) / tile / 64.f);
    const float offU = cirrus ? 0.37f : 0.f, offV = cirrus ? 0.61f : 0.f;
    float pts[kGrid + 1][kGrid + 1][3];
    float alpha[kGrid + 1][kGrid + 1];
    float uv[kGrid + 1][kGrid + 1][2];
    for (int i = 0; i <= kGrid; i++)
        for (int j = 0; j <= kGrid; j++) {
            const float wx = cx - half + cell * float(i), wz = cz - half + cell * float(j);
            const float rel[3] = {wx - v.eye[0], y - v.eye[1], wz - v.eye[2]};
            toCamera(v, rel, pts[i][j]);
            const float depth = -pts[i][j][2];  // (view depth, as Rebel Strike's texgen)
            alpha[i][j] = 255.f * fade * (1.f - std::clamp((depth - fadeNear) / (fadeFar - fadeNear), 0.f, 1.f));
            uv[i][j][0] = (wx - driftX) / tile - u0 + offU;
            uv[i][j][1] = (wz - driftZ) / tile - v0 + offV;
        }
    const auto vert = [&](int i, int j) {
        for (int c = 0; c < 3; c++) out.xyz.push_back(pts[i][j][c]);
        out.rgba.push_back(rgba(r, g, b, alpha[i][j]));
        out.st.push_back(uv[i][j][0]);
        out.st.push_back(uv[i][j][1]);
    };
    for (int i = 0; i < kGrid; i++)
        for (int j = 0; j < kGrid; j++) {
            if (alpha[i][j] + alpha[i + 1][j] + alpha[i + 1][j + 1] + alpha[i][j + 1] < 1.f) continue;
            vert(i, j), vert(i + 1, j), vert(i + 1, j + 1), vert(i, j + 1);
        }
}

// How near the cloud layer y is: 1 inside it, 1 - smoothstep(distance / 160) outside (the wingtip trails' strength)
float layerStrength(float y) {
    if (!s_active || cloudsNow() <= 0.01f || !(s_clouds.top > s_clouds.base)) return 0.f;
    const float d = std::max({float(s_clouds.base) - y, y - float(s_clouds.top), 0.f});
    return 1.f - smooth01(std::min(d, kWhiteOut) / kWhiteOut);
}
// the white-out's strength (flat clouds only): 1 - smoothstep(distance from the deck / its band, 160), times its strength
float whiteOutStrength(float y) {
    const float band = float(s_flat.whiteOut);
    if (!flatNow() || band <= 0.f) return 0.f;
    return float(s_flat.whiteOutStrength) * (1.f - smooth01(std::min(std::fabs(y - deckY()), band) / band));
}
u32 cloudWhite(float a) {
    const u8 r = s_clouds.ownColour ? s_clouds.r : 205, g = s_clouds.ownColour ? s_clouds.g : 205,
             b = s_clouds.ownColour ? s_clouds.b : 210;
    return rgba(r, g, b, a);
}
// The wingtip trails (2026-12-07: "trailing smoke to the sides of ships (4 for the x-wing, 2 for the a-wing, etc)
// while going through the clouds, we could re-use the missile trail 'smoke'"). The missile trail, OBJFXTrail
// (FXTrailCreate 7FC7AD78 / FXTrailFeed 7FC7AE74 / FXTrailRelease 7FC7AE18, API\research\contrails\CONTRAILS.md), has
// no texture: a white tube, a point every `spacing` units, half-width 0.125 growing to 5x, alpha at most 128, each point
// gone after 1 s. Drawn here the same way (a ribbon facing the camera, soft across with the wisp cell) so the numbers
// can be tuned (Trails, env.set_trails). The tips: the player craft's model nodes furthest out to each side
// (objects::craftNodes, craft space), one per side, or two (top and bottom) when the side's far nodes split in height
// (the X-wing's S-foils); at most 4. Logged once per craft. They trail while the craft is in or near the cloud layer
// (layerStrength), and fade out after.
struct TrailPoint {
    float p[3];
    float age;
    float a;  // strength when laid
};
constexpr int kTrailPoints = 160;
struct Trail {
    TrailPoint pts[kTrailPoints];
    int head = 0, count = 0;
    float last[3] = {};
    bool started = false;
};
constexpr int kTrailTips = 4;
Trail s_trails[kTrailTips];
Trails s_trailSet;
u32 s_trailCraft = 0, s_trailModel = 0;
float s_tipLocal[kTrailTips][3];
int s_tipCount = 0;
int s_tipTries = 0;     // findTips attempts on this craft
float s_tipRetry = 0;   // seconds to the next attempt

// A model's node positions in model space (x = right, y up, z forward), read as ModelNodeMatrix 7FC1171C does it: the
// model handle (craft +0xC8; the cockpit model +0x384) -> the model table 0x7FDF9AD0 (+0x3428 generations, +0x3424
// models, slot = handle & 0xFFF, generation = handle >> 12) -> posed node matrices [model +0xC +0x14C], 48 bytes each from
// node 1, translation in column 3 (model x points left). Every node 1-64 that looks sane (not stopping at a bad one).
// why: what failed, for the log.
bool guestOk(u32 p) { return !(p & 3) && p >= 0x7E000000u && p < kGuestRamEnd; }
std::vector<objects::NodeInfo> modelNodes(u32 handle, std::string& why) {
    std::vector<objects::NodeInfo> r;
    char b[160];
    if (!handle) return why = "no model handle", r;
    const u32 slot = (handle << 2) & 0x3FFC;
    // (the model table: 0x7FDE9AD0 in ModelInstDraw's notes, 0x7FDF9AD0 in ModelNodeMatrix's: whichever holds pointers)
    u32 gens = 0, models = 0, table = 0;
    for (const u32 t : {GA(0x7FDE9AD0u), GA(0x7FDF9AD0u)}) {
        const u32 g = peekGuest32(t + 0x3428), m = peekGuest32(t + 0x3424);
        if (guestOk(g) && guestOk(m)) {
            gens = g, models = m, table = t;
            break;
        }
    }
    if (!table) {
        std::snprintf(b, sizeof b, "no model table (7FDE9AD0: %08X %08X, 7FDF9AD0: %08X %08X)", peekGuest32(GA(0x7FDE9AD0u) + 0x3424),
                      peekGuest32(GA(0x7FDE9AD0u) + 0x3428), peekGuest32(GA(0x7FDF9AD0u) + 0x3424), peekGuest32(GA(0x7FDF9AD0u) + 0x3428));
        return why = b, r;
    }
    const u32 gen = peekGuest32(gens + slot);
    if (gen != ((handle >> 12) & 0xFFFFF)) {
        std::snprintf(b, sizeof b, "handle %08X generation %X, table has %X", handle, (handle >> 12) & 0xFFFFF, gen);
        return why = b, r;
    }
    const u32 model = peekGuest32(models + slot);
    const u32 poses = guestOk(model) ? peekGuest32(model + 0xC + 0x14C) : 0;
    if (!guestOk(poses)) {
        std::snprintf(b, sizeof b, "handle %08X model %08X: no posed nodes (%08X)", handle, model, poses);
        return why = b, r;
    }
    int bad = 0;
    for (int n = 1; n <= 64; n++) {
        const u32 m = poses + u32(n - 1) * 48;
        float l[3];
        for (int k = 0; k < 3; k++) l[k] = bflt(peekGuest32(m + 12 + 16 * u32(k)));
        const float r0 = std::fabs(bflt(peekGuest32(m))) + std::fabs(bflt(peekGuest32(m + 4))) + std::fabs(bflt(peekGuest32(m + 8)));
        const bool ok = r0 > 0.01f && r0 < 10.f && std::isfinite(l[0]) && std::isfinite(l[1]) && std::isfinite(l[2]) &&
                        std::fabs(l[0]) < 1000 && std::fabs(l[1]) < 1000 && std::fabs(l[2]) < 1000;
        if (!ok) {
            if (++bad >= 4) break;  // (past the model's nodes)
            continue;
        }
        bad = 0;
        r.push_back({n, -l[0], l[1], l[2]});
    }
    std::snprintf(b, sizeof b, "table %08X handle %08X model %08X poses %08X: %zu nodes", table, handle, model, poses, r.size());
    why = b;
    return r;
}

void findTips(u32 craft) {
    s_tipCount = 0;
    // the outside model first, then the cockpit one (in cockpit view only that one may be posed)
    std::string why1, why2;
    std::vector<objects::NodeInfo> nodes = modelNodes(peekGuest32(craft + 0xC8), why1);
    if (nodes.size() < 2) nodes = modelNodes(peekGuest32(craft + 0x384), why2);
    float maxX = 0;
    for (const auto& n : nodes)
        if (std::isfinite(n.x) && std::isfinite(n.y) && std::isfinite(n.z)) maxX = std::max(maxX, std::fabs(n.x));
    if (maxX < 0.5f) {
        if (s_tipTries++ < 3)  // (tried again every second; logged the first 3 times)
            lua::log("weather: wingtip trails: craft %08X: no usable nodes yet (outside model: %s; cockpit model: %s)", craft,
                     why1.c_str(), why2.empty() ? "not tried" : why2.c_str());
        return;
    }
    std::string list;
    for (int side = -1; side <= 1; side += 2) {
        // the far nodes on this side (within 80% of the widest), then split by height if they spread
        float lo = 1e9f, hi = -1e9f;
        for (const auto& n : nodes)
            if (n.x * float(side) >= 0.8f * maxX) lo = std::min(lo, n.y), hi = std::max(hi, n.y);
        const bool split = hi - lo > 0.15f * maxX;
        for (int half = 0; half < (split ? 2 : 1); half++) {
            const objects::NodeInfo* best = nullptr;
            for (const auto& n : nodes) {
                if (n.x * float(side) < 0.8f * maxX) continue;
                if (split && ((half == 0) != (n.y >= 0.5f * (lo + hi)))) continue;
                if (!best || std::fabs(n.x) > std::fabs(best->x)) best = &n;
            }
            if (!best || s_tipCount >= kTrailTips) continue;
            s_tipLocal[s_tipCount][0] = best->x, s_tipLocal[s_tipCount][1] = best->y, s_tipLocal[s_tipCount][2] = best->z;
            s_tipCount++;
            char b[64];
            std::snprintf(b, sizeof b, " node %d (%.1f, %.1f, %.1f)", best->node, best->x, best->y, best->z);
            list += b;
        }
    }
    lua::log("weather: wingtip trails: craft %08X, %d tips from %zu nodes (widest %.2f):%s", craft, s_tipCount, nodes.size(), maxX, list.c_str());
}

void clearTrails() {
    for (Trail& t : s_trails) t.head = t.count = 0, t.started = false;
}

void stepTrails(const View& v) {
    const Trails& set = s_trailSet;
    const u32 craft = peekGuest32(gaddr::kPlayer);
    const bool craftOk = s_active && set.on && !(craft & 3) && craft >= 0x7E000000u && craft < kGuestRamEnd;
    const u32 model = craftOk ? peekGuest32(craft + 0xC8) : 0;
    if (!craftOk || craft != s_trailCraft || model != s_trailModel) {
        clearTrails();
        s_trailCraft = craftOk ? craft : 0, s_trailModel = model, s_tipCount = 0, s_tipTries = 0, s_tipRetry = 0;
    }
    if (craftOk && s_tipCount == 0 && (s_tipRetry -= s_dt) <= 0.f) {
        s_tipRetry = 1.f;
        findTips(craft);
    }
    if (s_dt <= 0.f) return;
    const float life = std::max(float(set.life), 0.05f);
    for (Trail& t : s_trails)
        for (int i = 0; i < t.count; i++) t.pts[(t.head - 1 - i + kTrailPoints) % kTrailPoints].age += s_dt / life;
    for (Trail& t : s_trails)
        while (t.count > 0 && t.pts[(t.head - t.count + kTrailPoints) % kTrailPoints].age >= 1.f) t.count--;
    if (!craftOk || s_tipCount == 0) return;
    // the craft's matrix: rows LEFT +0x84 (craftNodes x is right), up +0x90, forward +0x9C, position +0xA8
    float m[12];
    for (u32 k = 0; k < 12; k++) m[k] = bflt(peekGuest32(craft + 0x84 + 4 * k));
    for (float x : m)
        if (!std::isfinite(x)) return;
    const float strength = set.test ? 1.f : layerStrength(m[10]);
    const float spacing = std::max(float(set.spacing), 0.5f);
    for (int i = 0; i < s_tipCount; i++) {
        const float* l = s_tipLocal[i];
        float w[3];
        for (int c = 0; c < 3; c++) w[c] = m[9 + c] + -m[c] * l[0] + m[3 + c] * l[1] + m[6 + c] * l[2];
        Trail& t = s_trails[i];
        float d[3] = {w[0] - t.last[0], w[1] - t.last[1], w[2] - t.last[2]};
        const float moved = len3(d);
        if (t.started && moved > 2000.f) t.count = 0, t.started = false;  // (a cut, a respawn)
        if (strength <= 0.f) {
            t.started = false;
            continue;
        }
        if (t.started && moved < spacing) continue;
        TrailPoint& pt = t.pts[t.head];
        for (int c = 0; c < 3; c++) pt.p[c] = w[c], t.last[c] = w[c];
        pt.age = 0.f, pt.a = strength;
        t.head = (t.head + 1) % kTrailPoints;
        t.count = std::min(t.count + 1, kTrailPoints);
        t.started = true;
    }
}

void drawTrails(const View& v, gfx::ParticleBatch& out) {
    const Trails& set = s_trailSet;
    if (!set.on) return;
    const u32 craft = s_trailCraft;
    float tip[kTrailTips][3];
    bool live = false;
    if (craft && s_tipCount > 0) {
        float m[12];
        for (u32 k = 0; k < 12; k++) m[k] = bflt(peekGuest32(craft + 0x84 + 4 * k));
        live = std::isfinite(m[9]) && std::isfinite(m[10]) && std::isfinite(m[11]);
        for (int i = 0; live && i < s_tipCount; i++)
            for (int c = 0; c < 3; c++)
                tip[i][c] = m[9 + c] + -m[c] * s_tipLocal[i][0] + m[3 + c] * s_tipLocal[i][1] + m[6 + c] * s_tipLocal[i][2];
    }
    const float w0 = float(set.width), grow = float(set.grow), amax = 255.f * float(set.alpha);
    static auto s_lastLog = std::chrono::steady_clock::now();
    int quads = 0, points = 0;
    for (int i = 0; i < kTrailTips; i++) {
        const Trail& t = s_trails[i];
        if (t.count < 1) continue;
        // the points newest first, the live tip in front while it is still laying the trail
        float cp[kTrailPoints + 1][3], age[kTrailPoints + 1], str[kTrailPoints + 1];
        int n = 0;
        if (live && t.started && i < s_tipCount) {
            float rel[3] = {tip[i][0] - v.eye[0], tip[i][1] - v.eye[1], tip[i][2] - v.eye[2]};
            toCamera(v, rel, cp[n]);
            const TrailPoint& last = t.pts[(t.head - 1 + kTrailPoints) % kTrailPoints];
            age[n] = 0.f, str[n] = last.a, n++;
        }
        for (int k = 0; k < t.count; k++) {
            const TrailPoint& pt = t.pts[(t.head - 1 - k + kTrailPoints) % kTrailPoints];
            float rel[3] = {pt.p[0] - v.eye[0], pt.p[1] - v.eye[1], pt.p[2] - v.eye[2]};
            toCamera(v, rel, cp[n]);
            age[n] = pt.age, str[n] = pt.a, n++;
        }
        // each point's side offset: across the trail, facing the camera
        float side[kTrailPoints + 1][3];
        for (int k = 0; k < n; k++) {
            const int a = std::max(k - 1, 0), b = std::min(k + 1, n - 1);
            float d[3] = {cp[b][0] - cp[a][0], cp[b][1] - cp[a][1], cp[b][2] - cp[a][2]};
            float s[3] = {d[1] * cp[k][2] - d[2] * cp[k][1], d[2] * cp[k][0] - d[0] * cp[k][2], d[0] * cp[k][1] - d[1] * cp[k][0]};
            const float sl = len3(s);
            const float half = w0 * (1.f + (grow - 1.f) * std::min(age[k], 1.f));
            for (int c = 0; c < 3; c++) side[k][c] = sl > 1e-6f ? s[c] / sl * half : 0.f;
        }
        for (int k = 0; k + 1 < n; k++) {
            if (cp[k][2] > -v.nearPlane && cp[k + 1][2] > -v.nearPlane) continue;  // (behind the camera)
            const auto alphaAt = [&](int j) {
                const float fade = 1.f - smooth01(std::clamp(age[j], 0.f, 1.f));
                const float in = std::min(float(j) / 2.f, 1.f);  // (soft start at the tip)
                return amax * fade * str[j] * (0.35f + 0.65f * in);
            };
            const float a0 = alphaAt(k), a1 = alphaAt(k + 1);
            if (a0 < 1.f && a1 < 1.f) continue;
            float q[4][3];
            for (int c = 0; c < 3; c++) {
                q[0][c] = cp[k][c] - side[k][c], q[1][c] = cp[k][c] + side[k][c];
                q[2][c] = cp[k + 1][c] + side[k + 1][c], q[3][c] = cp[k + 1][c] - side[k + 1][c];
            }
            corner(out, q[0], cloudWhite(std::min(a0, 255.f)), kCellWisp, 0.5f, 0.f);
            corner(out, q[1], cloudWhite(std::min(a0, 255.f)), kCellWisp, 0.5f, 1.f);
            corner(out, q[2], cloudWhite(std::min(a1, 255.f)), kCellWisp, 0.5f, 1.f);
            corner(out, q[3], cloudWhite(std::min(a1, 255.f)), kCellWisp, 0.5f, 0.f);
            quads++;
        }
        points += t.count;
    }
    // (every 2 s while there is a trail: how much was drawn, for the log)
    const auto now = std::chrono::steady_clock::now();
    if (points > 0 && now - s_lastLog > std::chrono::seconds(2)) {
        s_lastLog = now;
        lua::log("weather: wingtip trails: %d tips, %d points, %d pieces drawn, half-width %.2f", s_tipCount, points, quads, w0);
    }
}
// the white-out at the deck (flat clouds only): one quad over the whole view just past the near plane
void drawWhiteOut(const View& v, gfx::ParticleBatch& out) {
    const float k = whiteOutStrength(v.eye[1]);
    if (k <= 0.f) return;
    const float z = -std::max(v.nearPlane * 2.f, 0.3f);
    const float half = -z * std::tan(v.hfov * 0.5f) * 1.5f;  // (wider than any screen shape)
    const float c[3] = {0.f, 0.f, z};
    sprite(out, c, half, half, cloudWhite(255.f * k), kCellSolid);
}

// Canopy drops (rain, cockpit view only): drops on the glass, just past the near plane, that run out from the middle
// of the view faster as the ship goes faster. Drawn before the cockpit, so its frame covers them.
void drawCanopy(const View& v, gfx::ParticleBatch& out) {
    const float amount = precipNow();
    if (!s_craft.valid || !s_craft.cockpit || s_precip.type != 1 || amount <= 0.f) return;
    const float z = std::max(v.nearPlane * 1.3f, 0.05f);
    const float halfW = z * std::tan(v.hfov * 0.5f), halfH = halfW * 0.75f;
    const float speed = len3(s_craft.vel);
    const float rate = 0.25f + speed / 400.f;  // runs a second
    const int count = int(30.f * amount);
    const float t = float(s_time);
    for (int i = 0; i < count; i++) {
        const float phase = std::fmod(t * rate * (0.7f + 0.6f * rnd(i, 11)) + rnd(i, 12), 1.f);
        const float sx = rnd(i, 13) * 1.2f - 0.6f, sy = rnd(i, 14) * 1.2f - 0.6f;  // where it lands, -0.6..0.6 of the view
        const float spread = 1.f + 2.2f * phase;
        const float x = sx * spread, y = sy * spread;
        if (std::fabs(x) > 1.1f || std::fabs(y) > 1.1f) continue;
        const float a[3] = {x * halfW, y * halfH, -z};
        const float back = std::min(0.25f, speed / 2000.f);  // its trail, longer at speed
        const float b[3] = {x * halfW * (1.f - back), y * halfH * (1.f - back), -z};
        const float size = halfW * (0.018f + 0.02f * rnd(i, 15));
        const float alpha = 150.f * std::min(1.f, phase * 8.f) * (1.f - phase);
        streakQuad(out, b, a, size, rgba(220, 228, 240, alpha * 0.5f), rgba(230, 236, 245, alpha), kCellDrop, true);
    }
}

std::string colourOf(const nlohmann::json& j, const char* key, bool& own, u8& r, u8& g, u8& b, const char* keyword) {
    for (const char* k : {key, "color"}) {
        if (!j.contains(k)) continue;
        const std::string c = j[k].is_string() ? j[k].get<std::string>() : "";
        if (c == keyword) own = false;
        else if (env::parseColour(c, r, g, b)) own = true;
        else return std::string("\"") + key + "\" must be \"" + keyword + "\" or like \"#b0b8c8\"";
    }
    return "";
}

// the flat clouds' settings checked, then taken (setFlat, level.json env.flat)
std::string setFlatChecked(const Flat& f) {
    const auto in = [](double v, double lo, double hi) { return v >= lo && v <= hi; };
    if (!in(f.deckOpacity, 0, 1) || !in(f.cirrusOpacity, 0, 1) || !in(f.whiteOutStrength, 0, 1))
        return "deck_opacity, cirrus_opacity and white_out_strength must be 0 - 1";
    if (!in(f.deckSoftness, 0.25, 4) || !in(f.cirrusSoftness, 0.25, 4)) return "deck_softness / cirrus_softness must be 0.25 - 4";
    if (!in(f.distance, 0.5, 2)) return "distance must be 0.5 - 2";
    if (!in(f.drift, 0, 4)) return "drift must be 0 - 4";
    if (!in(f.cirrus, 0, 2) || !in(f.cirrusStreaks, 0, 2)) return "cirrus / cirrus_streaks must be 0 - 2";
    if (!in(f.cirrusHeight, 300, 5000)) return "cirrus_height must be 300 - 5000";
    if (!in(f.cirrusSize, 0.25, 4)) return "cirrus_size must be 0.25 - 4";
    if (!in(f.whiteOut, 0, 1000)) return "white_out must be 0 - 1000";
    s_flat = f;
    return "";
}

// the flat clouds' two sheets (deck and cirrus), farthest first, each its own batch (its own picture)
template <class Send>
void drawSkyLayers(const View& v, Send&& send) {
    if (!flatNow()) return;
    if (const terrain::PlanetInfo p = terrain::planet(); p.on && p.orbitT > 0.99f) return;  // (the planet's clouds)
    const bool deckFirst = std::fabs(v.eye[1] - deckY()) > float(s_flat.cirrusHeight);
    for (int k = 0; k < 2; k++) {
        const bool cirrus = (k == 0) != deckFirst;
        gfx::ParticleBatch b;
        b.texture = cirrus ? 2 : 1, b.lit = 1.f;
        for (int c = 0; c < 3; c++) b.light[c] = s_light[c];
        drawDeck(v, b, cirrus);
        send(b);
    }
}

}  // namespace

bool parseType(const std::string& s, int& type) {
    if (s == "none") return type = 0, true;
    if (s == "rain") return type = 1, true;
    if (s == "snow") return type = 2, true;
    return false;
}
const char* typeText(int type) { return type == 1 ? "rain" : type == 2 ? "snow" : "none"; }

void levelStart(const nlohmann::json& env) {
    s_active = true;
    s_precip = Precip{};
    s_fadingOut = false;
    s_banks = Banks{};
    s_time = 0;
    s_eyeKnown = false;
    s_hullDrops.clear();
    s_loose.clear();
    s_mesh = HullMesh{};
    s_craft = Craft{};
    if (env.is_object() && env.contains("weather") && env["weather"].is_object()) {
        const auto& j = env["weather"];
        Precip p;
        std::string why;
        if (j.contains("type") && (!j["type"].is_string() || !parseType(j["type"].get<std::string>(), p.type)))
            why = "\"type\" must be \"none\", \"rain\" or \"snow\"";
        if (j.contains("amount") && j["amount"].is_number()) p.amount = std::clamp(j["amount"].get<double>(), 0.0, 1.0);
        if (j.contains("wind") && j["wind"].is_array() && j["wind"].size() == 2 && j["wind"][0].is_number() && j["wind"][1].is_number())
            p.windX = j["wind"][0].get<double>(), p.windZ = j["wind"][1].get<double>();
        if (why.empty()) why = colourOf(j, "colour", p.ownColour, p.r, p.g, p.b, "default");
        if (why.empty()) s_precip = p;
        else logf("env", "level.json env.weather: %s (no weather)", why.c_str());
    }
    if (env.is_object() && env.contains("fog_banks") && env["fog_banks"].is_object()) {
        const auto& j = env["fog_banks"];
        Banks b;
        if (j.contains("amount") && j["amount"].is_number()) b.amount = std::clamp(j["amount"].get<double>(), 0.0, 1.0);
        if (j.contains("bottom") && j["bottom"].is_number()) b.bottom = j["bottom"].get<double>();
        if (j.contains("top") && j["top"].is_number()) b.top = j["top"].get<double>();
        bool own = false;
        const std::string why = colourOf(j, "colour", own, b.r, b.g, b.b, "fog");
        b.followFog = !own;
        if (why.empty() && b.top > b.bottom) s_banks = b;
        else logf("env", "level.json env.fog_banks: %s (no fog banks)", why.empty() ? "top must be above bottom" : why.c_str());
    }
    // a level without env.clouds gets the cloud layer on (2026-12-05: "have cloud layer on, as a default
    // setting"): kDefaultCover at the default heights. Turned off, it is saved as "clouds": { "amount": 0 }
    s_clouds = Clouds{};
    s_clouds.amount = defaultCover();
    if (env.is_object() && env.contains("clouds") && env["clouds"].is_object()) {
        const auto& j = env["clouds"];
        Clouds c;
        if (j.contains("amount") && j["amount"].is_number()) c.amount = std::clamp(j["amount"].get<double>(), 0.0, 1.0);
        if (j.contains("scale") && j["scale"].is_number()) c.scale = std::clamp(j["scale"].get<double>(), 0.1, 10.0);
        const std::string why = colourOf(j, "colour", c.ownColour, c.r, c.g, c.b, "default");
        if (why.empty()) s_clouds = c;
        else logf("env", "level.json env.clouds: %s (no clouds)", why.c_str());
    }
    s_space = Space{};
    if (env.is_object() && env.contains("space") && env["space"].is_object()) {
        const auto& j = env["space"];
        const auto num = [&](const char* key, double& out) {
            if (j.contains(key) && j[key].is_number()) out = std::clamp(j[key].get<double>(), 0.0, 4.0);
        };
        num("dust_size", s_space.dustSize), num("dust_brightness", s_space.dustBrightness);
        num("stars_size", s_space.starsSize), num("stars_brightness", s_space.starsBrightness);
        num("stars_amount", s_space.starsAmount);
        num("glare", s_space.glare), num("galaxy", s_space.galaxy), num("sun_size", s_space.sunSize), num("sun2", s_space.sun2);
        if (j.contains("sun2_angle") && j["sun2_angle"].is_number()) s_space.sun2Angle = std::clamp(j["sun2_angle"].get<double>(), -180.0, 180.0);
        bool own2 = false;
        const std::string why2 = colourOf(j, "sun2_colour", own2, s_space.sun2R, s_space.sun2G, s_space.sun2B, "default");
        if (!why2.empty()) logf("env", "level.json env.space: %s (the default)", why2.c_str());
        if (!own2) s_space.sun2R = Space{}.sun2R, s_space.sun2G = Space{}.sun2G, s_space.sun2B = Space{}.sun2B;
        if (j.contains("galaxy_tilt") && j["galaxy_tilt"].is_number()) s_space.galaxyTilt = std::clamp(j["galaxy_tilt"].get<double>(), 0.0, 180.0);
        bool own = false;
        const std::string why = colourOf(j, "galaxy_colour", own, s_space.galaxyR, s_space.galaxyG, s_space.galaxyB, "default");
        if (!why.empty()) logf("env", "level.json env.space: %s (the default)", why.c_str());
        if (!own) s_space.galaxyR = Space{}.galaxyR, s_space.galaxyG = Space{}.galaxyG, s_space.galaxyB = Space{}.galaxyB;
        num("glow_size", s_space.glowSize), num("glow_brightness", s_space.glowBrightness);
        num("nebula", s_space.nebula), num("nebula_swirl", s_space.nebulaSwirl), num("nebula_motion", s_space.nebulaMotion);
        const auto rng = [&](const char* key, double& out, double lo, double hi) {
            if (j.contains(key) && j[key].is_number()) out = std::clamp(j[key].get<double>(), lo, hi);
        };
        rng("nebula_size", s_space.nebulaSize, 10, 170), rng("nebula_angle", s_space.nebulaAngle, -180, 180);
        rng("nebula_height", s_space.nebulaHeight, -90, 90), rng("nebula_hole", s_space.nebulaHole, 0, 1);
        rng("nebula_seed", s_space.nebulaSeed, 0, 999);
        bool ownN = false, ownN2 = false;
        if (const std::string w = colourOf(j, "nebula_colour", ownN, s_space.nebulaR, s_space.nebulaG, s_space.nebulaB, "default"); !w.empty())
            logf("env", "level.json env.space: %s (the default)", w.c_str());
        if (!ownN) s_space.nebulaR = Space{}.nebulaR, s_space.nebulaG = Space{}.nebulaG, s_space.nebulaB = Space{}.nebulaB;
        if (const std::string w = colourOf(j, "nebula_colour2", ownN2, s_space.nebula2R, s_space.nebula2G, s_space.nebula2B, "default"); !w.empty())
            logf("env", "level.json env.space: %s (the default)", w.c_str());
        if (!ownN2) s_space.nebula2R = Space{}.nebula2R, s_space.nebula2G = Space{}.nebula2G, s_space.nebula2B = Space{}.nebula2B;
    }
    s_flat = Flat{};
    if (env.is_object() && env.contains("flat") && env["flat"].is_object()) {
        const auto& j = env["flat"];
        Flat f;
        const auto num = [&](const char* key, double& out) {
            if (j.contains(key) && j[key].is_number()) out = j[key].get<double>();
        };
        if (j.contains("deck") && j["deck"].is_boolean()) f.deck = j["deck"].get<bool>();
        num("deck_opacity", f.deckOpacity), num("deck_softness", f.deckSoftness), num("distance", f.distance);
        num("drift", f.drift), num("cirrus", f.cirrus), num("cirrus_height", f.cirrusHeight), num("cirrus_size", f.cirrusSize);
        num("cirrus_streaks", f.cirrusStreaks), num("cirrus_softness", f.cirrusSoftness), num("cirrus_opacity", f.cirrusOpacity);
        num("white_out", f.whiteOut), num("white_out_strength", f.whiteOutStrength);
        std::string why = colourOf(j, "cirrus_colour", f.cirrusOwnColour, f.cirrusR, f.cirrusG, f.cirrusB, "default");
        if (why.empty()) why = setFlatChecked(f);
        if (!why.empty()) logf("env", "level.json env.flat: %s (the defaults)", why.c_str());
    }
    s_precipAmount.reset(s_precip.amount);
    s_banksAmount.reset(s_banks.amount);
    s_cloudsAmount.reset(s_clouds.amount);
}

void levelEnd() {
    s_active = false;
    s_precip = Precip{};
    s_fadingOut = false;
    s_banks = Banks{};
    s_clouds = Clouds{};
    s_space = Space{};
    s_flat = Flat{};
    s_precipAmount.reset(0);
    s_banksAmount.reset(0);
    s_cloudsAmount.reset(0);
    s_light[0] = s_light[1] = s_light[2] = 1.f;
    s_precipLit = 0;
}

void setFogColour(u8 r, u8 g, u8 b) {
    s_fogR = r, s_fogG = g, s_fogB = b, s_newFrame = true;
    // a fade-out (setPrecip to none over some seconds) that has finished: none now (an amount of 0 set on purpose
    // stays the weather it is)
    if (s_fadingOut && s_precipAmount.now() <= 0) s_precip.type = 0, s_fadingOut = false;
}
// The weather is lit mostly by the sky round it: a mix of the sun and the ambient. Fog and clouds always take that
// light; rain and snow only once the level is past half way to night (in daylight they keep their own colour, or they
// would vanish against the sky), fully at night.
void setLight(const float sun[3], const float amb[3]) {
    for (int c = 0; c < 3; c++) s_light[c] = std::clamp(0.55f * sun[c] + 0.45f * amb[c], 0.06f, 1.5f);
    const float day = (s_light[0] + s_light[1] + s_light[2]) / 3.f;
    s_precipLit = std::clamp((0.65f - day) / 0.25f, 0.f, 1.f);
}

Precip precip() { return s_precip; }
bool fadingOut() { return s_fadingOut; }
Banks banks() { return s_banks; }

std::string setPrecip(const Precip& p, double seconds) {
    if (!s_active) return "no custom level is running";
    if (p.type < 0 || p.type > 2) return "type must be \"none\", \"rain\" or \"snow\"";
    if (!(p.amount >= 0 && p.amount <= 1)) return "amount must be 0 - 1";
    if (!(std::fabs(p.windX) <= 5000 && std::fabs(p.windZ) <= 5000)) return "wind must be -5000 - 5000";
    if (p.type == 0 && s_precip.type != 0 && seconds > 0) {
        // fading out: what falls keeps falling while its amount goes to 0, then it is none (setFogColour: environment.cpp calls it every frame)
        s_precip.amount = 0, s_precip.windX = p.windX, s_precip.windZ = p.windZ;
        s_precipAmount.set(0, seconds);
        s_fadingOut = true;
        return "";
    }
    s_fadingOut = false;
    if (p.type != s_precip.type) s_precipAmount.reset(0);  // (a new kind of weather comes in from none)
    s_precip = p;
    if (!p.type) s_precip.amount = 0;
    s_precipAmount.set(p.type ? p.amount : 0, seconds);
    return "";
}

std::string setBanks(const Banks& b, double seconds) {
    if (!s_active) return "no custom level is running";
    if (!(b.amount >= 0 && b.amount <= 1)) return "amount must be 0 - 1";
    if (!(b.top > b.bottom)) return "top must be above bottom";
    s_banks = b;
    s_banksAmount.set(b.amount, seconds);
    return "";
}

Clouds clouds() { return s_clouds; }
std::string setClouds(const Clouds& c, double seconds) {
    if (!s_active) return "no custom level is running";
    if (!(c.amount >= 0 && c.amount <= 1)) return "amount must be 0 - 1";
    if (!(c.scale >= 0.1 && c.scale <= 10)) return "scale must be 0.1 - 10";
    s_clouds = c;
    s_clouds.base = kLayerBase;  // (the height is fixed: weather.h)
    s_clouds.top = kLayerTop;
    s_cloudsAmount.set(c.amount, seconds);
    return "";
}
float cloudCover() { return s_active ? cloudsNow() : 0.f; }
bool flatClouds() { return flatNow(); }
Trails trails() { return s_trailSet; }
std::string setTrails(const Trails& t) {
    if (!(t.width > 0 && t.width <= 20) || !(t.grow >= 0.2 && t.grow <= 20)) return "width 0 - 20, grow 0.2 - 20";
    if (!(t.life >= 0.05 && t.life <= 10) || !(t.alpha >= 0 && t.alpha <= 4)) return "life 0.05 - 10 s, alpha 0 - 4";
    if (!(t.spacing >= 0.5 && t.spacing <= 200)) return "spacing must be 0.5 - 200";
    s_trailSet = t;
    if (!t.on) clearTrails();
    return "";
}
Space space() { return s_space; }
Flat flat() { return s_flat; }
std::string setFlat(const Flat& f) {
    if (!s_active) return "no custom level is running";
    return setFlatChecked(f);
}
static bool flatChanged() {
    const Flat d;
    const Flat& f = s_flat;
    return f.deck != d.deck || f.deckOpacity != d.deckOpacity || f.deckSoftness != d.deckSoftness || f.distance != d.distance ||
           f.drift != d.drift || f.cirrus != d.cirrus || f.cirrusHeight != d.cirrusHeight || f.cirrusSize != d.cirrusSize ||
           f.cirrusStreaks != d.cirrusStreaks || f.cirrusSoftness != d.cirrusSoftness || f.cirrusOpacity != d.cirrusOpacity ||
           f.cirrusOwnColour != d.cirrusOwnColour || (f.cirrusOwnColour && (f.cirrusR != d.cirrusR || f.cirrusG != d.cirrusG ||
           f.cirrusB != d.cirrusB)) || f.whiteOut != d.whiteOut || f.whiteOutStrength != d.whiteOutStrength;
}
std::string setSpace(const Space& sp) {
    if (!s_active) return "no custom level is running";
    for (double v : {sp.dustSize, sp.dustBrightness, sp.starsSize, sp.starsBrightness, sp.starsAmount, sp.glowSize, sp.glowBrightness,
                     sp.glare, sp.galaxy, sp.sunSize, sp.sun2})
        if (!(v >= 0 && v <= 4)) return "each must be 0 - 4 (1 = the default)";
    if (!(sp.galaxyTilt >= 0 && sp.galaxyTilt <= 180)) return "galaxy_tilt must be 0 - 180";
    if (!(sp.sun2Angle >= -180 && sp.sun2Angle <= 180)) return "sun2_angle must be -180 - 180";
    if (!(sp.nebula >= 0 && sp.nebula <= 4) || !(sp.nebulaSwirl >= 0 && sp.nebulaSwirl <= 4) || !(sp.nebulaMotion >= 0 && sp.nebulaMotion <= 4))
        return "nebula / nebula_swirl / nebula_motion must be 0 - 4";
    if (!(sp.nebulaSize >= 10 && sp.nebulaSize <= 170)) return "nebula_size must be 10 - 170";
    if (!(sp.nebulaAngle >= -180 && sp.nebulaAngle <= 180) || !(sp.nebulaHeight >= -90 && sp.nebulaHeight <= 90))
        return "nebula_angle -180 - 180, nebula_height -90 - 90";
    if (!(sp.nebulaHole >= 0 && sp.nebulaHole <= 1) || !(sp.nebulaSeed >= 0 && sp.nebulaSeed <= 999)) return "nebula_hole 0 - 1, nebula_seed 0 - 999";
    s_space = sp;
    return "";
}
static bool spaceChanged() {
    const Space d;
    return s_space.dustSize != d.dustSize || s_space.dustBrightness != d.dustBrightness || s_space.starsSize != d.starsSize ||
           s_space.starsBrightness != d.starsBrightness || s_space.starsAmount != d.starsAmount || s_space.glowSize != d.glowSize ||
           s_space.glowBrightness != d.glowBrightness || s_space.glare != d.glare || s_space.sunSize != d.sunSize || s_space.sun2 != d.sun2 ||
           s_space.sun2Angle != d.sun2Angle || s_space.sun2R != d.sun2R || s_space.sun2G != d.sun2G || s_space.sun2B != d.sun2B ||
           s_space.galaxy != d.galaxy || s_space.galaxyTilt != d.galaxyTilt || s_space.galaxyR != d.galaxyR ||
           s_space.galaxyG != d.galaxyG || s_space.galaxyB != d.galaxyB || s_space.nebula != d.nebula ||
           s_space.nebulaSize != d.nebulaSize || s_space.nebulaAngle != d.nebulaAngle || s_space.nebulaHeight != d.nebulaHeight ||
           s_space.nebulaR != d.nebulaR || s_space.nebulaG != d.nebulaG || s_space.nebulaB != d.nebulaB ||
           s_space.nebula2R != d.nebula2R || s_space.nebula2G != d.nebula2G || s_space.nebula2B != d.nebula2B ||
           s_space.nebulaHole != d.nebulaHole || s_space.nebulaSwirl != d.nebulaSwirl || s_space.nebulaSeed != d.nebulaSeed ||
           s_space.nebulaMotion != d.nebulaMotion;
}
bool changed() {
    return s_active && ((s_precip.type != 0 && s_precip.amount > 0) || s_banks.amount > 0 || s_clouds.amount > 0 || s_clouds.amount != defaultCover() || spaceChanged() || flatChanged());
}

void toJson(nlohmann::ordered_json& env) {
    if (s_precip.type != 0 && s_precip.amount > 0) {
        nlohmann::ordered_json w = nlohmann::ordered_json::object();
        w["type"] = typeText(s_precip.type);
        w["amount"] = std::round(s_precip.amount * 100.0) / 100.0;
        w["wind"] = {std::round(s_precip.windX), std::round(s_precip.windZ)};
        if (s_precip.ownColour) w["colour"] = env::colourText(s_precip.r, s_precip.g, s_precip.b);
        env["weather"] = w;
    }
    if (s_banks.amount > 0) {
        nlohmann::ordered_json f = nlohmann::ordered_json::object();
        f["amount"] = std::round(s_banks.amount * 100.0) / 100.0;
        f["bottom"] = std::round(s_banks.bottom);
        f["top"] = std::round(s_banks.top);
        f["colour"] = s_banks.followFog ? std::string("fog") : env::colourText(s_banks.r, s_banks.g, s_banks.b);
        env["fog_banks"] = f;
    }
    if (s_clouds.amount <= 0) {
        env["clouds"] = nlohmann::ordered_json{{"amount", 0}};  // (off: no layer, not the default one)
    } else {
        nlohmann::ordered_json c = nlohmann::ordered_json::object();
        c["amount"] = std::round(s_clouds.amount * 100.0) / 100.0;
        c["scale"] = std::round(s_clouds.scale * 100.0) / 100.0;
        if (s_clouds.ownColour) c["colour"] = env::colourText(s_clouds.r, s_clouds.g, s_clouds.b);
        env["clouds"] = c;
    }
    if (spaceChanged()) {
        const auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
        env["space"] = {{"dust_size", r2(s_space.dustSize)},   {"dust_brightness", r2(s_space.dustBrightness)},
                        {"stars_size", r2(s_space.starsSize)}, {"stars_brightness", r2(s_space.starsBrightness)},
                        {"stars_amount", r2(s_space.starsAmount)},
                        {"glare", r2(s_space.glare)},          {"sun_size", r2(s_space.sunSize)},
                        {"sun2", r2(s_space.sun2)},            {"sun2_angle", std::round(s_space.sun2Angle)},
                        {"sun2_colour", env::colourText(s_space.sun2R, s_space.sun2G, s_space.sun2B)},
                        {"galaxy", r2(s_space.galaxy)},        {"galaxy_tilt", std::round(s_space.galaxyTilt)},
                        {"galaxy_colour", env::colourText(s_space.galaxyR, s_space.galaxyG, s_space.galaxyB)},
                        {"glow_size", r2(s_space.glowSize)},   {"glow_brightness", r2(s_space.glowBrightness)}};
        if (s_space.nebula > 0) {  // (the sky nebula: only when on)
            auto& sp = env["space"];
            sp["nebula"] = r2(s_space.nebula), sp["nebula_size"] = std::round(s_space.nebulaSize);
            sp["nebula_angle"] = std::round(s_space.nebulaAngle), sp["nebula_height"] = std::round(s_space.nebulaHeight);
            sp["nebula_colour"] = env::colourText(s_space.nebulaR, s_space.nebulaG, s_space.nebulaB);
            sp["nebula_colour2"] = env::colourText(s_space.nebula2R, s_space.nebula2G, s_space.nebula2B);
            sp["nebula_hole"] = r2(s_space.nebulaHole), sp["nebula_swirl"] = r2(s_space.nebulaSwirl);
            sp["nebula_seed"] = std::round(s_space.nebulaSeed), sp["nebula_motion"] = r2(s_space.nebulaMotion);
        }
    }
    if (flatChanged()) {
        const auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
        const Flat& f = s_flat;
        nlohmann::ordered_json j = {{"deck", f.deck},
                                    {"deck_opacity", r2(f.deckOpacity)},
                                    {"deck_softness", r2(f.deckSoftness)},
                                    {"distance", r2(f.distance)},
                                    {"drift", r2(f.drift)},
                                    {"cirrus", r2(f.cirrus)},
                                    {"cirrus_height", std::round(f.cirrusHeight)},
                                    {"cirrus_size", r2(f.cirrusSize)},
                                    {"cirrus_streaks", r2(f.cirrusStreaks)},
                                    {"cirrus_softness", r2(f.cirrusSoftness)},
                                    {"cirrus_opacity", r2(f.cirrusOpacity)},
                                    {"white_out", std::round(f.whiteOut)},
                                    {"white_out_strength", r2(f.whiteOutStrength)}};
        if (f.cirrusOwnColour) j["cirrus_colour"] = env::colourText(f.cirrusR, f.cirrusG, f.cirrusB);
        env["flat"] = j;
    }
}

bool s_hullMarked = false;
// The shader planet's fade (terrain.cpp, right after the planet pass laid over the ground): the atmosphere entry /
// exit effect and the re-entry cloud puffs. Drawn from draw() they came earlier in the frame than the ground and the
// planet, which covered them (2026-12-05 15:01: none seen, though the log counted ~90 puffs a frame)
void drawOverPlanet() {
    if (!s_active || cinematicSkip()) return;
    View v;
    if (!readView(v)) return;
    const auto send = [](gfx::ParticleBatch& b) {
        if (b.rgba.empty()) return;
        const u32 n = gfx::particleQueue(std::move(b));
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | gfx::kParticleMagic | n);
    };
    gfx::ParticleBatch glow;  // the entry effect: its own colours
    glow.texture = 0, glow.lit = 0.f;
    for (int c = 0; c < 3; c++) glow.light[c] = s_light[c];
    drawEntry(v, glow);
    send(glow);
    // over the planet: the cloud decks, the trails and the white-out (in draw() while no planet lies over the ground)
    drawSkyLayers(v, send);
    gfx::ParticleBatch puffs;  // lit by the level's light, as the cloud volume is (2026-12-05 15:27: colour)
    puffs.texture = 0, puffs.lit = 1.f;
    for (int c = 0; c < 3; c++) puffs.light[c] = s_light[c];
    drawTrails(v, puffs);
    drawWhiteOut(v, puffs);
    send(puffs);
}

void craftDrawBegin(u32 craft) {
    s_hullMarked = s_active && s_precip.type != 0 && !cinematicSkip() && craft == peekGuest32(gaddr::kPlayer);
    if (!s_hullMarked) return;
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kHullMagic);
}
void craftDrawEnd() {
    if (!s_hullMarked) return;
    s_hullMarked = false;
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kHullMagic | 1);
}

float spaceNow() {
    View v;
    if (readView(v)) return dustNow(v.eye[1]);
    return s_eyeKnown ? dustNow(s_eye[1]) : 0.f;
}

float layerHaze() {
    if (!s_active || !s_eyeKnown || !(s_clouds.top > s_clouds.base)) return 0.f;
    const float cover = cloudsNow();
    if (cover <= 0.01f) return 0.f;
    const float into = std::min(s_eye[1] - float(s_clouds.base), float(s_clouds.top) - s_eye[1]);  // (< 0: outside)
    return smooth01(into / float(kLayerHazeEdge)) * std::min(1.f, cover / 0.6f);
}
void layerHazeColour(u8& r, u8& g, u8& b) {
    r = s_clouds.ownColour ? s_clouds.r : kLayerHazeColour[0];
    g = s_clouds.ownColour ? s_clouds.g : kLayerHazeColour[1];
    b = s_clouds.ownColour ? s_clouds.b : kLayerHazeColour[2];
}

float visibility() {
    if (!s_active || s_precip.type == 0) return 0.f;
    return precipNow() * kindOf(s_precip.type).sight * (s_eyeKnown ? belowClouds(s_eye[1]) : 1.f);
}


void draw() {
    if (!s_active || cinematicSkip()) return;
    View v;
    if (!readView(v)) return;
    if (!s_trailSet.test && s_precip.type == 0 && s_banks.amount <= 0 && s_banksAmount.now() <= 0 && s_loose.empty() && cloudsNow() <= 0.f &&
        dustNow(v.eye[1]) <= 0.f && terrain::planetBand() <= 0.f)
        return;
    // the clock and the camera's speed: once per game frame (the cockpit draws the world twice)
    if (s_newFrame) {
        s_newFrame = false;
        const float dt = bflt(peekGuest32(gaddr::kMenuFrameSeconds));
        s_dt = (std::isfinite(dt) && dt > 0.f && dt < 0.5f) ? dt : 0.f;
        if (s_dt > 0.f) {
            s_time += s_dt;
            if (s_eyeKnown) {
                float vel[3], jump = 0;
                for (int c = 0; c < 3; c++) vel[c] = (v.eye[c] - s_eye[c]) / s_dt, jump += std::fabs(v.eye[c] - s_eye[c]);
                // (a cut, a respawn: no motion, and none left over from the shot before either. A camera cut of a
                //  cutscene is often only a few hundred units: by speed too, faster than any craft flies
                //  2026-12-10 "the space dust moves as the camera changes position")
                if (jump > 3000.f || jump > 2500.f * s_dt) {
                    for (int c = 0; c < 3; c++) s_vel[c] = 0.f;
                } else {
                    for (int c = 0; c < 3; c++) s_vel[c] = s_vel[c] * 0.6f + vel[c] * 0.4f;
                }
            }
        }
        for (int c = 0; c < 3; c++) s_eye[c] = v.eye[c];
        s_eyeKnown = true;
        readCraft(v);
        stepHull(v);
        stepTrails(v);
    }
    const auto batchOf = [](u8 texture, float lit) {
        gfx::ParticleBatch b;
        b.texture = texture, b.lit = lit;
        for (int c = 0; c < 3; c++) b.light[c] = s_light[c];
        return b;
    };
    const auto send = [](gfx::ParticleBatch& b) {
        if (b.rgba.empty() && !b.stars.on) return;
        const u32 n = gfx::particleQueue(std::move(b));
        wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the skybox marker)
        wr32(0xCC008000, 0x7E000000u | gfx::kParticleMagic | n);
    };
    // farthest first: the clouds, the fog (both always lit), then rain and snow (lit from dusk on)
    // the space zone: the stars (drawn by the bridge), the sun, its glare, the atmosphere entry / exit and the dust in
    // their own colours
    // (one batch: the bridge holds 8 a frame, and the cockpit draws the world twice)
    gfx::ParticleBatch space = batchOf(0, 0.f);
    {
        // the stars: drawn sharp by the bridge (stars_draw.cpp) before this batch
        gfx::StarField& st = space.stars;
        st.amount = dustNow(v.eye[1]);
        st.on = st.amount > 0.f && ((s_space.starsBrightness > 0 && s_space.starsSize > 0 && s_space.starsAmount > 0) || s_space.nebula > 0);
        st.size = float(s_space.starsSize), st.brightness = float(s_space.starsBrightness);
        st.count = float(s_space.starsAmount);
        st.galaxy = float(s_space.galaxy), st.tilt = float(s_space.galaxyTilt) * 0.017453293f;
        st.galaxyColour[0] = s_space.galaxyR / 255.f, st.galaxyColour[1] = s_space.galaxyG / 255.f, st.galaxyColour[2] = s_space.galaxyB / 255.f;
        st.time = float(s_time);
        st.nebula = float(s_space.nebula);
        {
            const double yaw = s_space.nebulaAngle * 0.017453293, pitch = s_space.nebulaHeight * 0.017453293;
            st.nebulaDir[0] = float(std::sin(yaw) * std::cos(pitch)), st.nebulaDir[1] = float(std::sin(pitch));
            st.nebulaDir[2] = float(std::cos(yaw) * std::cos(pitch));
        }
        st.nebulaSize = float(s_space.nebulaSize * 0.017453293);
        st.nebulaColour[0] = s_space.nebulaR / 255.f, st.nebulaColour[1] = s_space.nebulaG / 255.f, st.nebulaColour[2] = s_space.nebulaB / 255.f;
        st.nebulaColour2[0] = s_space.nebula2R / 255.f, st.nebulaColour2[1] = s_space.nebula2G / 255.f, st.nebulaColour2[2] = s_space.nebula2B / 255.f;
        st.nebulaHole = float(s_space.nebulaHole), st.nebulaSwirl = float(s_space.nebulaSwirl), st.nebulaSeed = float(s_space.nebulaSeed);
        st.nebulaMotion = float(s_space.nebulaMotion);
        for (int i = 0; i < 9; i++) st.rot[i] = v.rot[i];
    }
    drawSun(v, space);
    drawGlare(v, space);
    const bool over = terrain::planetOverlaid();  // (then drawOverPlanet draws the re-entry instead)
    if (!over) drawEntry(v, space);
    drawDust(v, space);
    send(space);
    if (!over) drawSkyLayers(v, send);
    gfx::ParticleBatch fog = batchOf(0, 1.f);
    drawBanks(v, fog);  // (big and soft)
    drawMist(v, fog);
    if (!over) drawTrails(v, fog), drawWhiteOut(v, fog);  // (else over the planet: drawOverPlanet)
    send(fog);
    gfx::ParticleBatch batch = batchOf(0, s_precipLit);
    drawPrecip(v, batch);
    drawHull(v, batch);
    drawCanopy(v, batch);
    send(batch);
}

}  // namespace rt::weather
