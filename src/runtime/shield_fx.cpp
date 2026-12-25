// Placeable shields: see shield_fx.h.
#include "shield_fx.h"
#include "game_addrs.h"
#include "gfx/gx_bridge.h"
#include "lua_core.h"
#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace rt::shield {
namespace {
using Clock = std::chrono::steady_clock;
constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.f;
constexpr size_t kMax = 64;
constexpr float kGoneFade = 0.6f;     // seconds: its object gone, it fades out by itself

struct Shield {
    int id = 0;
    bool dome = true;
    double follow = 0;        // the object it rides (a handle; 0: stands at pos)
    bool hadObject = false;   // its object was seen at least once
    float pos[3] = {};        // where it stands (riding: its object's origin, last seen)
    float facing = 0;         // radians: its object's facing (forward's yaw), last seen
    float lift = 0;           // units over its object's origin / pos
    float radius = 300, height = 200;  // dome: across, up
    float width = 400, wallHeight = 200, turn = 0;  // plane: across, up, degrees
    float rgb[3] = {0.35f, 0.7f, 1.f};
    float opacity = 0.35f, glow = 0.6f, shimmer = 1.f;
    bool solid = true, hidden = false;
    // style "rs1" (2026-12-17: "replicate the RS1 shield effect"): Rogue Squadron 1's own effect, decoded from
    // its PC exe's Shield.c (see Rs1Wave). cycle: RS1's shield_PAL colours (else the shield's own colour)
    bool rs1 = false, cycle = true;
    bool smooth = true;          // rs1: a fine round shell (24 x 96; wall 24 x 48) instead of RS1's 20 x 5 facets
    struct Rs1Wave {
        bool on = false;
        int mode = 0;            // 0 point (towards dir), 1 round it (dir's x, z), 2 a band at height dir.y
        float c0[3] = {};        // colour at the wave's edge (0..255); alpha there 0
        float step[3] = {};      // added at its middle
        float amp = 128;         // alpha at its middle, times sin(phase * pi)
        float thresh = 0;        // 0..65536: how far from dir it reaches (65536 = nowhere)
        float dir[3] = {256, 0, 0};
        float spin[3] = {};      // degrees / s round x, y, z
        float phase = 0, speed = 1;  // 0..1 its life, per second (0: lasts)
        float aStep = 0;
    };
    Rs1Wave waves[4];
    // hit flashes (ours, drawn as soft glows on the shell: "the laser shots are too big ... pixelated"; RS1 made
    // them a wave of the grid): world offset from the base point, shell normal, colour, age 0..1
    struct Rs1Flash {
        float off[3], n[3], rgb[3];
        float age = 0;
    };
    std::vector<Rs1Flash> flashes;
    bool rs1Made = false;
    float rs1Timer = 0;          // to the next roaming wave
    int rs1State = 0;            // 0 up, 1 starting to fall, 2 falling, 3 fading out
    float rs1Fall = 0;
    // fading out: seconds to go of `fadeTime` (fadeTime 0: not fading)
    float fadeTime = 0, fadeLeft = 0;
    // fading in when made
    float bornAge = 0;
};
std::map<int, Shield> s_shields;
int s_next = 1;
Clock::time_point s_last = Clock::now();
float s_clock = 0;  // seconds since start (the shimmer's drift)
bool s_logged = false;

// the shimmer texture: a 64 x 64 hex cell grid with soft glowing walls, white, the walls in alpha (GX RGBA8 tiles + mips)
struct Tex {
    std::shared_ptr<std::vector<u8>> gc;
    u32 w = 64, h = 64, levels = 0, id = 0;
};
const Tex& hexTexture() {
    static Tex t;
    if (t.gc) return t;
    const u32 n = 64;
    std::vector<u8> px(size_t(n) * n * 4);
    // hexagons in a grid that tiles: 4 cells across, rows sqrt(3) apart -> squashed into the square (it repeats)
    for (u32 y = 0; y < n; y++)
        for (u32 x = 0; x < n; x++) {
            const float u = (float(x) + 0.5f) / n * 4.f, v = (float(y) + 0.5f) / n * 4.f;  // 4 x 4 cells
            // distance to the nearest hex centre (offset rows), then to its edge
            float best = 1e9f, second = 1e9f;
            for (int cy = -1; cy <= 5; cy++)
                for (int cx = -1; cx <= 5; cx++) {
                    const float hx = float(cx) + ((cy & 1) ? 0.5f : 0.f), hy = float(cy);
                    const float d = std::sqrt((u - hx) * (u - hx) + (v - hy) * (v - hy));
                    if (d < best) second = best, best = d;
                    else if (d < second) second = d;
                }
            const float edge = std::clamp(1.f - (second - best) / 0.18f, 0.f, 1.f);  // 1 on a wall
            const float a = 0.18f + 0.82f * edge * edge;
            u8* p = px.data() + (size_t(y) * n + x) * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = u8(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
        }
    t.gc = std::make_shared<std::vector<u8>>();
    std::vector<u8> cur = px;
    for (u32 lw = n, lh = n;; t.levels++) {  // (as sky_objects.cpp: 4 x 4 blocks, AR pairs then GB)
        for (u32 by = 0; by < lh; by += 4)
            for (u32 bx = 0; bx < lw; bx += 4) {
                u8 out[64];
                for (u32 k = 0; k < 16; k++) {
                    const u32 x = std::min(bx + (k & 3), lw - 1), y = std::min(by + (k >> 2), lh - 1);
                    const u8* p = cur.data() + (size_t(y) * lw + x) * 4;
                    out[2 * k] = p[3], out[2 * k + 1] = p[0];
                    out[32 + 2 * k] = p[1], out[33 + 2 * k] = p[2];
                }
                t.gc->insert(t.gc->end(), out, out + 64);
            }
        if (lw == 1 && lh == 1) break;
        const u32 nw = std::max(1u, lw / 2), nh = std::max(1u, lh / 2);
        std::vector<u8> next(size_t(nw) * nh * 4);
        for (u32 y = 0; y < nh; y++)
            for (u32 x = 0; x < nw; x++)
                for (u32 c = 0; c < 4; c++) {
                    u32 sum = 0;
                    for (u32 k = 0; k < 4; k++)
                        sum += cur[(size_t(std::min(y * 2 + (k >> 1), lh - 1)) * lw + std::min(x * 2 + (k & 1), lw - 1)) * 4 + c];
                    next[(size_t(y) * nw + x) * 4 + c] = u8((sum + 2) / 4);
                }
        cur.swap(next), lw = nw, lh = nh;
    }
    t.levels++;
    t.id = gfx::newTextureId();
    return t;
}

// ---- RS1 style: Rogue Squadron 1's shield, as its PC exe's Shield.c does it (Rogue Squadron.EXE, decoded 2026-12-17;
// API\research\maw-shield\RS1-SHIELD.md). The model's own vertex colours are thrown away: every frame each vertex gets
// the sum of up to 4 "waves" (nothing: fully clear). A wave: a colour pair from shield_PAL (edge colour -> middle colour),
// a direction, a reach (thresh) and an alpha that swells and dies with sin(phase * pi):
//   - from the start: one lasting band (pair 3: 8B8BEB -> 53C3FF, reach 40000, alpha 128) whose height swings with its
//     direction spinning 180 degrees / s round z: a glow running up the dome and back, every 2 s;
//   - every 1-2 s a roaming wave (pairs 0-2: white -> 9193FC / 82FAD4 / C3B4EF, reach 40000, 1 s) round the dome,
//     sweeping sideways at 90-180 degrees / s either way;
//   - a hit: pair 6 (red -> white) or 7 (green -> white) round the hit point, reach 60000, 1 s;
//   - going down: the lasting band ends, a bright band (alpha 255) from the top grows over all of it in 2 s, then
//     fades in 1 s, then the shield is gone.
// The model space is RS1's: radius 256, y down (the top at y -256).
constexpr u8 kRs1Pal[16][3] = {
    {0xFF, 0xFF, 0xFF}, {0x91, 0x93, 0xFC}, {0xFF, 0xFF, 0xFF}, {0x82, 0xFA, 0xD4}, {0xFF, 0xFF, 0xFF}, {0xC3, 0xB4, 0xEF},
    {0x8B, 0x8B, 0xEB}, {0x53, 0xC3, 0xFF}, {0xCF, 0x8B, 0xD7}, {0xFF, 0xFF, 0xFF}, {0x00, 0x00, 0xFF}, {0xFF, 0xFF, 0xFF},
    {0xFF, 0x00, 0x00}, {0xFF, 0xFF, 0xFF}, {0x00, 0xFF, 0x00}, {0xFF, 0xFF, 0xFF}};
u32 s_rng = 0x2545F491u;
u32 rnd() { s_rng = s_rng * 1103515245u + 12345u; return (s_rng >> 16) & 0x7FFF; }

// a free wave slot, set up as Shield.c's wave setup (PC 004A71D8): pair = one of `count` pairs from `first`
Shield::Rs1Wave* rs1NewWave(Shield& s, int first, int count) {
    for (auto& w : s.waves) {
        if (w.on) continue;
        w = Shield::Rs1Wave{};
        const int pair = first + int(rnd() % u32(std::max(1, count)));
        float a[3], b[3];
        for (int k = 0; k < 3; k++) a[k] = kRs1Pal[pair * 2][k], b[k] = kRs1Pal[pair * 2 + 1][k];
        if (!s.cycle && pair < 6) {  // (own colour: white -> it roaming, darker -> it for the bands)
            for (int k = 0; k < 3; k++) b[k] = s.rgb[k] * 255.f, a[k] = pair == 3 ? b[k] * 0.55f : 255.f;
        }
        for (int k = 0; k < 3; k++) w.c0[k] = a[k], w.step[k] = b[k] - a[k];
        const float ang = float(rnd() % 3600) * 0.1f * kDeg;
        w.dir[0] = 256.f * std::cos(ang), w.dir[1] = 0, w.dir[2] = 256.f * std::sin(ang);
        w.on = true;
        return &w;
    }
    return nullptr;
}
bool rs1Busy(const Shield& s) {
    for (const auto& w : s.waves)
        if (w.on) return true;
    return false;
}
// one step of Shield.c's update (PC 004A6020 message 3 + 004A6FBE)
void rs1Tick(Shield& s, float dt) {
    if (!s.rs1Made) {  // (made: the lasting band)
        s.rs1Made = true;
        for (auto& w : s.waves) w.on = false;
        s.rs1State = 0, s.rs1Timer = 0;
        if (auto* w = rs1NewWave(s, 3, 1)) {
            w->thresh = 40000, w->mode = 2, w->dir[0] = 256, w->dir[1] = 0, w->dir[2] = 0;
            w->spin[2] = 180, w->speed = 0, w->phase = 0.5f;
        }
    }
    if (s.fadeTime > 0 && s.rs1State == 0) s.rs1State = 1;
    if (s.rs1State == 0) {
        s.rs1Timer -= dt;
        if (s.rs1Timer < 0)
            if (auto* w = rs1NewWave(s, 0, 3)) {
                w->thresh = 40000, w->mode = 1;
                float a = 180.f - float(rnd() % 360);
                if (std::fabs(a) < 90.f) a += a < 0 ? -90.f : 90.f;
                w->spin[1] = a;
                s.rs1Timer = float(rnd() & 0xFF) / 255.f + 1.f;
            }
    } else if (s.rs1State == 1) {
        for (auto& w : s.waves)
            if (w.on && w.speed == 0) w.speed = 1;
        if (auto* w = rs1NewWave(s, 3, 1)) {
            w->mode = 2, w->dir[0] = 0, w->dir[1] = -256, w->dir[2] = 0;
            w->amp = 255, w->thresh = 50000, w->phase = 0.5f, w->speed = 0;
            s.rs1Fall = 1, s.rs1State = 2;
        }
    } else if (s.rs1State == 2) {
        for (auto& w : s.waves)
            if (w.on && w.mode == 2 && w.dir[1] == -256 && w.speed == 0) {
                w.thresh = s.rs1Fall * 50000.f;
                s.rs1Fall -= dt;
                if (s.rs1Fall < -1.f) w.speed = 0.5f, s.rs1State = 3;
                break;
            }
        if (s.rs1State == 2 && !rs1Busy(s)) s.rs1State = 3;
    }
    for (auto& w : s.waves) {
        if (!w.on) continue;
        w.phase += w.speed * dt;
        if (w.phase >= 1.f) { w.on = false; continue; }
        float d[3] = {w.dir[0], w.dir[1], w.dir[2]};
        const float ax = w.spin[0] * dt * kDeg, ay = w.spin[1] * dt * kDeg, az = w.spin[2] * dt * kDeg;
        if (ax != 0) { const float y = d[1] * std::cos(ax) - d[2] * std::sin(ax), z = d[1] * std::sin(ax) + d[2] * std::cos(ax); d[1] = y, d[2] = z; }
        if (ay != 0) { const float x = d[0] * std::cos(ay) + d[2] * std::sin(ay), z = -d[0] * std::sin(ay) + d[2] * std::cos(ay); d[0] = x, d[2] = z; }
        if (az != 0) { const float x = d[0] * std::cos(az) - d[1] * std::sin(az), y = d[0] * std::sin(az) + d[1] * std::cos(az); d[0] = x, d[1] = y; }
        const float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / 256.f;
        if (l > 0) for (int k = 0; k < 3; k++) w.dir[k] = std::round(d[k] / l);  // (RS1 keeps it in shorts)
        w.aStep = std::sin(w.phase * kPi) * w.amp;
    }
    for (auto& f : s.flashes) f.age += dt * 1.6f;
    s.flashes.erase(std::remove_if(s.flashes.begin(), s.flashes.end(), [](const Shield::Rs1Flash& f) { return f.age >= 1.f; }),
                    s.flashes.end());
}
// a vertex's colour (0..255 RGBA) at RS1 model point v (radius 256, y down): Shield.c PC 004A6B8A
void rs1Colour(const Shield& s, const float v[3], float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    for (const auto& w : s.waves) {
        if (!w.on) continue;
        float d;
        if (w.mode == 1) {
            const float r = std::sqrt(v[0] * v[0] + v[2] * v[2]);
            d = r > 0 ? (w.dir[0] * v[0] + w.dir[2] * v[2]) * 256.f / r : 0.f;
        } else if (w.mode == 2) {
            d = (256.f - std::fabs(v[1] - w.dir[1])) * 256.f;
        } else {
            d = w.dir[0] * v[0] + w.dir[1] * v[1] + w.dir[2] * v[2];
        }
        d -= w.thresh;
        if (d <= 0) continue;
        float t = d / (65536.f - w.thresh);
        const float ta = s.smooth ? t * t * (3.f - 2.f * t) : t;  // (smooth: soft-edged waves)
        const float a = std::max(0.f, w.aStep * ta);
        if (s.smooth) {
            // colours mixed by their alpha (RS1 just adds them: a wave's white edge then shows as a hard line where
            // it crosses another wave)
            for (int k = 0; k < 3; k++) out[k] += (w.c0[k] + w.step[k] * t) * a;
        } else {
            for (int k = 0; k < 3; k++) out[k] += w.c0[k] + w.step[k] * t;
        }
        out[3] += a;
    }
    if (s.smooth && out[3] > 0)
        for (int k = 0; k < 3; k++) out[k] /= out[3];
    for (int k = 0; k < 4; k++) out[k] = std::clamp(out[k], 0.f, 255.f);
}
// RS1 model point of a dome / wall spot. Dome: x, z across (radius -> 256), up -> -y (height -> 256). Wall: laid on the
// front half of that dome (u -1..1 round it, v 0..1 up it)
void rs1DomePoint(const Shield& s, const float w[3], float v[3]) {
    float b[3];
    b[0] = s.pos[0], b[1] = s.pos[1] + s.lift, b[2] = s.pos[2];
    const float R = std::max(1.f, s.radius), H = std::max(1.f, s.height);
    v[0] = (w[0] - b[0]) / R * 256.f, v[1] = -(w[1] - b[1]) / H * 256.f, v[2] = (w[2] - b[2]) / R * 256.f;
}
void rs1WallPoint(float u, float vUp, float v[3]) {
    const float lon = std::clamp(u, -1.f, 1.f) * kPi * 0.5f, lat = std::clamp(vUp, 0.f, 1.f) * kPi * 0.5f;
    v[0] = 256.f * std::cos(lat) * std::sin(lon), v[1] = -256.f * std::sin(lat), v[2] = 256.f * std::cos(lat) * std::cos(lon);
}

// its object now (0: gone)
u32 objectOf(const Shield& s) {
    if (s.follow == 0) return 0;
    const u32 obj = worldspawn::anyObject(s.follow);
    return obj && worldspawn::liveObject(obj) ? obj : 0;
}

// moves riding shields onto their objects; starts the fade of those whose object is gone; drops faded ones
void tick() {
    const Clock::time_point now = Clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - s_last).count(), 0.f, 0.25f);
    s_last = now;
    s_clock += dt;
    for (auto it = s_shields.begin(); it != s_shields.end();) {
        Shield& s = it->second;
        s.bornAge += dt;
        if (s.follow != 0) {
            if (const u32 obj = objectOf(s)) {
                float p[3], fwd[3];
                bool ok = true;
                for (u32 k = 0; k < 3; k++) {
                    ok = ok && std::isfinite(p[k] = bflt(rd32(obj + 0xA8 + 4 * k)));
                    ok = ok && std::isfinite(fwd[k] = bflt(rd32(obj + 0x9C + 4 * k)));
                }
                if (ok) {
                    std::copy(p, p + 3, s.pos);
                    if (fwd[0] * fwd[0] + fwd[2] * fwd[2] > 1e-6f) s.facing = std::atan2(fwd[0], fwd[2]);
                    s.hadObject = true;
                }
            } else if (s.fadeTime <= 0) {
                s.fadeTime = s.fadeLeft = kGoneFade;
            }
        }
        if (s.rs1) {
            rs1Tick(s, dt * std::max(0.05f, s.shimmer));
            if (s.rs1State == 3 && !rs1Busy(s)) {
                it = s_shields.erase(it);
                continue;
            }
        }
        if (s.fadeTime > 0) {
            s.fadeLeft -= dt;
            if (s.fadeLeft <= 0 && (!s.rs1 || s.fadeLeft < -8.f)) {  // (RS1 style: its own fall, above; 8 s at most)
                it = s_shields.erase(it);
                continue;
            }
        }
        ++it;
    }
}

// 0..1: how much of it shows now (fading in when made, out when going; flickering as it collapses)
float strength(const Shield& s) {
    float k = std::min(1.f, s.bornAge / 0.4f);
    if (s.rs1) return k;  // (RS1 style: going down is its own fall)
    if (s.fadeTime > 0) {
        const float f = std::clamp(s.fadeLeft / s.fadeTime, 0.f, 1.f);
        const float flicker = 0.55f + 0.45f * std::sin(s_clock * 55.f + float(s.id));
        k *= f * (f > 0.15f ? flicker : 1.f);
    }
    return k;
}

// a dome's or wall's base point (its spot + lift)
void basePoint(const Shield& s, float b[3]) { b[0] = s.pos[0], b[1] = s.pos[1] + s.lift, b[2] = s.pos[2]; }
// a wall's own axes: across (unit, flat) and its face normal (unit, flat)
void wallAxes(const Shield& s, float across[3], float normal[3]) {
    const float a = (s.follow != 0 ? s.facing : 0.f) + s.turn * kDeg;
    across[0] = std::cos(a), across[1] = 0, across[2] = -std::sin(a);
    normal[0] = std::sin(a), normal[1] = 0, normal[2] = std::cos(a);
}

// a hit flash at world point x, y, z: a small soft glow on the shell, red (green) round a white middle, 0.6 s
// (Shield.c message 5 makes it a wave, pair 6 red -> white / 7 green -> white, reach 60000: a big blocky patch)
bool rs1Hit(Shield& s, float x, float y, float z, bool green) {
    float b[3], n[3];
    basePoint(s, b);
    if (s.dome) {
        const float R = std::max(1.f, s.radius), H = std::max(1.f, s.height);
        n[0] = (x - b[0]) / (R * R), n[1] = (y - b[1]) / (H * H), n[2] = (z - b[2]) / (R * R);
    } else {
        float across[3];
        wallAxes(s, across, n);
    }
    const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l < 1e-9f) return false;
    Shield::Rs1Flash f;
    for (int k = 0; k < 3; k++) f.n[k] = n[k] / l;
    f.off[0] = x - b[0], f.off[1] = y - b[1], f.off[2] = z - b[2];
    f.rgb[0] = green ? 0.f : 1.f, f.rgb[1] = green ? 1.f : 0.25f, f.rgb[2] = green ? 0.3f : 0.2f;
    if (s.flashes.size() >= 16) s.flashes.erase(s.flashes.begin());
    s.flashes.push_back(f);
    return true;
}

u32 packColour(const float rgb[3], float a) {
    u32 c = 0;
    for (int k = 0; k < 3; k++) c |= u32(std::clamp(rgb[k] * 255.f + 0.5f, 0.f, 255.f)) << (24 - 8 * k);
    return c | u32(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
}

// a 32 x 32 soft round glow, white, the glow in alpha (hit flashes)
const Tex& glowTexture() {
    static Tex t;
    if (t.gc) return t;
    const u32 n = 32;
    t.w = t.h = n, t.levels = 1;
    t.gc = std::make_shared<std::vector<u8>>();
    for (u32 by = 0; by < n; by += 4)
        for (u32 bx = 0; bx < n; bx += 4) {
            u8 out[64];
            for (u32 k = 0; k < 16; k++) {
                const float u = (float(bx + (k & 3)) + 0.5f) / n * 2.f - 1.f, v = (float(by + (k >> 2)) + 0.5f) / n * 2.f - 1.f;
                const float r2 = std::min(1.f, u * u + v * v);
                const float a = (1.f - r2) * (1.f - r2);
                out[2 * k] = u8(std::clamp(a * 255.f + 0.5f, 0.f, 255.f)), out[2 * k + 1] = 255;
                out[32 + 2 * k] = 255, out[33 + 2 * k] = 255;
            }
            t.gc->insert(t.gc->end(), out, out + 64);
        }
    t.id = gfx::newTextureId();
    return t;
}
// a small white texture (the RS1 style has none: the vertex colour as it is)
const Tex& whiteTexture() {
    static Tex t;
    if (t.gc) return t;
    t.w = t.h = 4, t.levels = 1;
    t.gc = std::make_shared<std::vector<u8>>(64, u8(255));
    t.id = gfx::newTextureId();
    return t;
}
}  // namespace

void draw() {
    tick();
    if (s_shields.empty()) return;
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if ((view & 3) || view < 0x7E000000u || view >= kGuestRamEnd) return;
    float eye[3], rot[9];
    for (u32 i = 0; i < 3; i++) eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
    for (float v : eye)
        if (!std::isfinite(v)) return;
    const Tex& tex = hexTexture();
    const auto cam = [&](const float w[3], std::vector<float>& out) {
        const float rel[3] = {w[0] - eye[0], w[1] - eye[1], w[2] - eye[2]};
        for (int r = 0; r < 3; r++) out.push_back(rot[r * 3] * rel[0] + rot[r * 3 + 1] * rel[1] + rot[r * 3 + 2] * rel[2]);
    };
    int drawn = 0;
    for (auto& [id, s] : s_shields) {
        if (s.hidden || (s.follow != 0 && !s.hadObject)) continue;
        const float k = strength(s);
        if (k <= 0.002f || s.opacity <= 0.002f) continue;
        // vertex grid: (rows + 1) x (cols + 1) points, world position, normal, edge weight (0..1), texture st
        struct Vtx {
            float p[3], n[3], edge, s, t;
        };
        std::vector<Vtx> grid;
        int rows, cols;
        float base[3];
        basePoint(s, base);
        {  // wholly outside the view (a cone of about 127 degrees round its axis, as custom models): not built at all
            const float r = std::max({s.radius, s.height, s.width, s.wallHeight, 1.f}) + 50.f;
            const float rel[3] = {base[0] - eye[0], base[1] - eye[1], base[2] - eye[2]};
            float c[3];
            for (int q = 0; q < 3; q++) c[q] = rot[q * 3] * rel[0] + rot[q * 3 + 1] * rel[1] + rot[q * 3 + 2] * rel[2];
            const float side = 2.f * std::max(-c[2], 0.f) + r;
            if (c[2] > r || std::fabs(c[0]) > side || std::fabs(c[1]) > side) continue;
        }
        if (s.rs1) {  // ---- RS1's look: its own shield_h shape (20 x 5 facets), coloured by its waves ----
            const int R1 = s.smooth ? 32 : (s.dome ? 5 : 6), C1 = s.smooth ? (s.dome ? 128 : 64) : (s.dome ? 20 : 12);
            std::vector<std::array<float, 3>> pts;
            std::vector<u32> cols;
            pts.reserve(size_t((R1 + 1) * (C1 + 1))), cols.reserve(size_t((R1 + 1) * (C1 + 1)));
            float across[3], normal[3];
            if (!s.dome) wallAxes(s, across, normal);
            const float aMul = std::clamp(s.opacity * 2.f * k, 0.f, 4.f);  // (OPACITY 0.5 = RS1's own)
            bool any = false;
            for (int i = 0; i <= R1; i++)
                for (int j = 0; j <= C1; j++) {
                    std::array<float, 3> q;
                    float m[3];
                    if (s.dome) {
                        const float lat = float(i) / R1 * (kPi * 0.5f), lon = float(j) / C1 * 2.f * kPi;
                        const float R = std::max(1.f, s.radius), H = std::max(1.f, s.height);
                        q = {base[0] + R * std::cos(lat) * std::sin(lon), base[1] + H * std::sin(lat), base[2] + R * std::cos(lat) * std::cos(lon)};
                        rs1DomePoint(s, q.data(), m);
                    } else {
                        const float uu = float(j) / C1 * 2.f - 1.f, vv = float(i) / R1;
                        const float u = uu * 0.5f * std::max(1.f, s.width), h = vv * std::max(1.f, s.wallHeight);
                        q = {base[0] + across[0] * u, base[1] + h, base[2] + across[2] * u};
                        rs1WallPoint(uu, vv, m);
                    }
                    pts.push_back(q);
                    float c[4];
                    rs1Colour(s, m, c);
                    const float rgb[3] = {c[0] / 255.f, c[1] / 255.f, c[2] / 255.f};
                    const float a = std::clamp(c[3] / 255.f * aMul, 0.f, 1.f);
                    any = any || a > 0.002f;
                    cols.push_back(packColour(rgb, a));
                }
            if (!any && s.flashes.empty()) continue;
            if (any) {
            gfx::MeshBatch b;
            const Tex& w = whiteTexture();
            b.tex = w.gc, b.texW = w.w, b.texH = w.h, b.texId = w.id, b.texLevels = 1;
            b.fx = 1;
            const size_t nv = size_t(R1 * C1 * 6);
            b.xyz.reserve(nv * 3), b.rgba.reserve(nv), b.st.reserve(nv * 2);
            const auto vtx = [&](int i, int j) {
                const size_t at = size_t(i * (C1 + 1) + j);
                cam(pts[at].data(), b.xyz);
                b.rgba.push_back(cols[at]);
                b.st.push_back(0.5f), b.st.push_back(0.5f);
            };
            for (int i = 0; i < R1; i++)
                for (int j = 0; j < C1; j++) {
                    vtx(i, j), vtx(i, j + 1), vtx(i + 1, j + 1);
                    vtx(i, j), vtx(i + 1, j + 1), vtx(i + 1, j);
                }
            const u32 n = gfx::meshQueue(std::move(b));
            wr8(0xCC008000, 0x61);
            wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
            }
            if (!s.flashes.empty()) {  // hit flashes: a coloured glow and a small white middle, on the shell
                gfx::MeshBatch g;
                const Tex& gt = glowTexture();
                g.tex = gt.gc, g.texW = gt.w, g.texH = gt.h, g.texId = gt.id, g.texLevels = 1;
                g.fx = 1;
                const float size = std::clamp(std::min(s.dome ? s.radius : s.width, s.dome ? s.height : s.wallHeight) * 0.06f, 14.f, 40.f);
                for (const auto& f : s.flashes) {
                    const float a = std::sin(std::min(1.f, f.age) * kPi) * std::clamp(s.opacity * 2.f, 0.f, 1.f) * k;
                    float t1[3] = {-f.n[2], 0, f.n[0]};  // (across: n x up)
                    float l1 = std::sqrt(t1[0] * t1[0] + t1[2] * t1[2]);
                    if (l1 < 1e-4f) t1[0] = 1, t1[2] = 0, l1 = 1;
                    for (float& v : t1) v /= l1;
                    const float t2[3] = {f.n[1] * t1[2] - f.n[2] * t1[1], f.n[2] * t1[0] - f.n[0] * t1[2], f.n[0] * t1[1] - f.n[1] * t1[0]};
                    float c[3];
                    for (int q = 0; q < 3; q++) c[q] = base[q] + f.off[q] + f.n[q] * 1.5f;
                    const auto quad = [&](float half, const float rgb[3], float alpha) {
                        const u32 col = packColour(rgb, std::clamp(alpha, 0.f, 1.f));
                        const float cs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
                        const int order[6] = {0, 1, 2, 0, 2, 3};
                        for (int o : order) {
                            float p[3];
                            for (int q = 0; q < 3; q++) p[q] = c[q] + (t1[q] * cs[o][0] + t2[q] * cs[o][1]) * half;
                            cam(p, g.xyz);
                            g.rgba.push_back(col);
                            g.st.push_back(cs[o][0] * 0.5f + 0.5f), g.st.push_back(cs[o][1] * 0.5f + 0.5f);
                        }
                    };
                    const float white[3] = {1, 1, 1};
                    const float grow = 0.7f + 0.3f * std::min(1.f, f.age * 2.f);
                    quad(size * grow, f.rgb, a * 0.9f);
                    quad(size * 0.4f * grow, white, a);
                }
                const u32 n = gfx::meshQueue(std::move(g));
                wr8(0xCC008000, 0x61);
                wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
            }
            drawn++;
            continue;
        }
        if (s.dome) {
            rows = 16, cols = 48;
            const float R = std::max(1.f, s.radius), H = std::max(1.f, s.height);
            for (int i = 0; i <= rows; i++) {
                const float lat = float(i) / rows * (kPi * 0.5f);
                for (int j = 0; j <= cols; j++) {
                    const float lon = float(j) / cols * 2.f * kPi;
                    Vtx v;
                    const float cl = std::cos(lat), sl = std::sin(lat);
                    v.p[0] = base[0] + R * cl * std::sin(lon), v.p[1] = base[1] + H * sl, v.p[2] = base[2] + R * cl * std::cos(lon);
                    float n[3] = {cl * std::sin(lon) / R, sl / H, cl * std::cos(lon) / R};
                    const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    for (int q = 0; q < 3; q++) v.n[q] = n[q] / nl;
                    v.edge = std::max(0.f, 1.f - float(i) / 2.f);  // (the ring where it meets the ground)
                    // the hex texture in tiles about 60 units big round its girth (whole tiles: it wraps)
                    const float tilesAround = std::max(4.f, std::round(2.f * kPi * R / 60.f / 4.f) * 4.f);
                    v.s = float(j) / cols * tilesAround / 4.f;
                    v.t = lat * std::max(R, H) / 60.f / 4.f;
                    grid.push_back(v);
                }
            }
        } else {
            rows = 8, cols = 12;
            float across[3], normal[3];
            wallAxes(s, across, normal);
            const float W = std::max(1.f, s.width), H = std::max(1.f, s.wallHeight);
            for (int i = 0; i <= rows; i++)
                for (int j = 0; j <= cols; j++) {
                    const float u = (float(j) / cols - 0.5f) * W, h = float(i) / rows * H;
                    Vtx v;
                    for (int q = 0; q < 3; q++) v.p[q] = base[q] + across[q] * u, v.n[q] = normal[q];
                    v.p[1] += h;
                    const float bu = std::min(float(j), float(cols - j)) / 1.5f, bv = std::min(float(i), float(rows - i)) / 1.5f;
                    v.edge = std::max(0.f, 1.f - std::min(bu, bv));  // (its border)
                    v.s = u / 240.f, v.t = h / 240.f;
                    grid.push_back(v);
                }
        }
        gfx::MeshBatch tint, sheen;
        for (gfx::MeshBatch* b : {&tint, &sheen}) {
            b->tex = tex.gc, b->texW = tex.w, b->texH = tex.h, b->texId = tex.id, b->texLevels = tex.levels;
        }
        tint.fx = 1;   // alpha blended
        sheen.fx = 2;  // added on top
        const float drift = s_clock * 0.05f * s.shimmer;
        const float pulse = 0.85f + 0.15f * std::sin(s_clock * 1.7f * std::max(0.2f, s.shimmer) + float(id));
        const auto vertex = [&](const Vtx& v) {
            float toEye[3] = {eye[0] - v.p[0], eye[1] - v.p[1], eye[2] - v.p[2]};
            const float el = std::max(1e-3f, std::sqrt(toEye[0] * toEye[0] + toEye[1] * toEye[1] + toEye[2] * toEye[2]));
            const float facing = std::fabs((v.n[0] * toEye[0] + v.n[1] * toEye[1] + v.n[2] * toEye[2]) / el);
            const float rim = (1.f - facing) * (1.f - facing);
            const float edge = std::max(rim, v.edge);
            const float aTint = std::clamp(s.opacity * k * (0.45f + 0.55f * edge * (0.4f + s.glow)), 0.f, 1.f);
            const float aSheen = std::clamp(s.opacity * k * pulse * (0.35f + 1.2f * s.glow * edge), 0.f, 1.f);
            cam(v.p, tint.xyz), cam(v.p, sheen.xyz);
            tint.rgba.push_back(packColour(s.rgb, aTint));
            sheen.rgba.push_back(packColour(s.rgb, aSheen));
            tint.st.push_back(v.s * 0.5f), tint.st.push_back(v.t * 0.5f);  // (the tint: bigger cells, still)
            sheen.st.push_back(v.s + drift), sheen.st.push_back(v.t - drift * 0.6f);
        };
        for (int i = 0; i < rows; i++)
            for (int j = 0; j < cols; j++) {
                const Vtx& a = grid[size_t(i * (cols + 1) + j)];
                const Vtx& b = grid[size_t(i * (cols + 1) + j + 1)];
                const Vtx& c = grid[size_t((i + 1) * (cols + 1) + j + 1)];
                const Vtx& d = grid[size_t((i + 1) * (cols + 1) + j)];
                vertex(a), vertex(b), vertex(c), vertex(a), vertex(c), vertex(d);
            }
        for (gfx::MeshBatch* b : {&tint, &sheen}) {
            const u32 n = gfx::meshQueue(std::move(*b));
            wr8(0xCC008000, 0x61);  // in order with the game's own commands (as weapon_models.cpp)
            wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
        }
        drawn++;
    }
    if (drawn && !s_logged) {
        s_logged = true;
        rt::lua::log("shield: first drawn (%d of %zu)", drawn, s_shields.size());
    }
}

bool sweep(const float p0[3], const float dir[3], double radius, double before, double& dist, float point[3], float normal[3]) {
    bool hit = false;
    for (auto& [id, s] : s_shields) {
        if (!s.solid || s.hidden || s.fadeTime > 0 || (s.follow != 0 && !s.hadObject)) continue;
        float b[3];
        basePoint(s, b);
        if (s.dome) {
            // the ellipsoid grown by the sweep's radius, made a sphere by scaling y by R / H: |q + t d|^2 = R^2
            const double R = std::max(1.0, double(s.radius) + radius), H = std::max(1.0, double(s.height) + radius);
            const double ky = R / H;
            const double q[3] = {double(p0[0]) - b[0], (double(p0[1]) - b[1]) * ky, double(p0[2]) - b[2]};
            const double d[3] = {dir[0], dir[1] * ky, dir[2]};
            const double A = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
            const double B = 2 * (q[0] * d[0] + q[1] * d[1] + q[2] * d[2]);
            const double C = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] - R * R;
            if (C <= 0 || A < 1e-12) continue;  // (starting inside: shots and crafts from inside go out)
            const double disc = B * B - 4 * A * C;
            if (disc < 0) continue;
            const double t = (-B - std::sqrt(disc)) / (2 * A);
            if (t < 0 || t >= before) continue;
            const double hy = double(p0[1]) + dir[1] * t;
            if (hy < b[1] - radius) continue;  // (the lower half is under the ground: no wall there)
            float pt[3], n[3];
            for (int k = 0; k < 3; k++) pt[k] = float(double(p0[k]) + dir[k] * t);
            n[0] = float((pt[0] - b[0]) / (R * R)), n[1] = float((pt[1] - b[1]) / (H * H)), n[2] = float((pt[2] - b[2]) / (R * R));
            const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (nl < 1e-12f) continue;
            for (float& x : n) x /= nl;
            before = t, dist = t, hit = true;
            for (int k = 0; k < 3; k++) pt[k] -= float(radius) * n[k];  // (the point on the shell, not the sphere's centre)
            std::copy(pt, pt + 3, point), std::copy(n, n + 3, normal);
        } else {
            float across[3], nrm[3];
            wallAxes(s, across, nrm);
            const double side = (double(p0[0]) - b[0]) * nrm[0] + (double(p0[2]) - b[2]) * nrm[2];  // (its distance from the wall's plane)
            const double dn = double(dir[0]) * nrm[0] + double(dir[2]) * nrm[2];
            if (std::fabs(dn) < 1e-9) continue;
            const double sgn = side >= 0 ? 1.0 : -1.0;
            if (std::fabs(side) <= radius) continue;  // (already touching it: let it go)
            const double t = (sgn * radius - side) / dn;  // (the sweep's sphere touches the plane)
            if (t < 0 || t >= before) continue;
            float pt[3];
            for (int k = 0; k < 3; k++) pt[k] = float(double(p0[k]) + dir[k] * t);
            const double u = (pt[0] - b[0]) * across[0] + (pt[2] - b[2]) * across[2];
            const double h = pt[1] - b[1];
            if (std::fabs(u) > s.width * 0.5 + radius || h < -radius || h > s.wallHeight + radius) continue;
            for (int k = 0; k < 3; k++) pt[k] -= float(sgn * radius * nrm[k]);  // (the point on the wall)
            before = t, dist = t, hit = true;
            std::copy(pt, pt + 3, point);
            for (int k = 0; k < 3; k++) normal[k] = float(sgn * nrm[k]);
        }
    }
    return hit;
}

void clear() { s_shields.clear(); }

// ---- Lua -----------------------------------------------------------------------------------------------------------
namespace {
bool parseColour(const sol::object& o, float rgb[3]) {
    if (o.is<std::string>()) {
        std::string t = o.as<std::string>();
        if (!t.empty() && t[0] == '#') t.erase(0, 1);
        if (t.size() != 6) return false;
        for (char ch : t)
            if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
        const unsigned long v = std::strtoul(t.c_str(), nullptr, 16);
        rgb[0] = float((v >> 16) & 0xFF) / 255.f, rgb[1] = float((v >> 8) & 0xFF) / 255.f, rgb[2] = float(v & 0xFF) / 255.f;
        return true;
    }
    if (o.is<sol::table>()) {
        sol::table t = o.as<sol::table>();
        for (int k = 0; k < 3; k++) {
            const sol::optional<double> v = t[k + 1];
            if (!v || !std::isfinite(*v)) return false;
            rgb[k] = float(std::clamp(*v, 0.0, 255.0) / 255.0);
        }
        return true;
    }
    return false;
}
std::string hexOf(const float rgb[3]) {
    char h[8];
    std::snprintf(h, sizeof h, "#%02x%02x%02x", int(rgb[0] * 255.f + 0.5f), int(rgb[1] * 255.f + 0.5f), int(rgb[2] * 255.f + 0.5f));
    return h;
}
// t's fields over s: "" or why not
std::string read(const sol::table& t, Shield& s) {
    const auto num = [&](const char* key, float& out, double lo, double hi) {
        const sol::optional<double> v = t[key];
        if (v && std::isfinite(*v)) out = float(std::clamp(*v, lo, hi));
    };
    if (const sol::optional<std::string> sh = t["shape"]; sh) {
        if (*sh == "dome") s.dome = true;
        else if (*sh == "plane" || *sh == "wall") s.dome = false;
        else return "shape is \"dome\" or \"plane\"";
    }
    const sol::object on = t["on"];
    if (on.is<double>()) s.follow = on.as<double>();
    else if (on.is<bool>() && !on.as<bool>()) s.follow = 0;
    const char* keys[3] = {"x", "y", "z"};
    for (int k = 0; k < 3; k++)
        if (const sol::optional<double> v = t[keys[k]]; v && std::isfinite(*v)) s.pos[k] = float(*v);
    num("lift", s.lift, -100000, 100000);
    num("radius", s.radius, 5, 20000);
    num("height", s.height, 5, 20000);
    num("width", s.width, 5, 40000);
    num("wall_height", s.wallHeight, 5, 20000);
    num("turn", s.turn, -3600, 3600);
    num("opacity", s.opacity, 0, 1);
    num("glow", s.glow, 0, 1);
    num("shimmer", s.shimmer, 0, 3);
    if (const sol::object c = t["color"]; c.valid() && c.get_type() != sol::type::lua_nil)
        if (!parseColour(c, s.rgb)) return "color is \"#rrggbb\" or { r, g, b } 0-255";
    if (const sol::optional<std::string> st = t["style"]; st) {
        if (*st == "rs1") {
            if (!s.rs1) s.rs1Made = false;
            s.rs1 = true;
        }
        else if (*st == "hex") s.rs1 = false;
        else return "style is \"hex\" or \"rs1\"";
    }
    if (const sol::optional<bool> v = t["cycle"]; v) s.cycle = *v;
    if (const sol::optional<bool> v = t["smooth"]; v) s.smooth = *v;
    if (const sol::optional<bool> v = t["solid"]; v) s.solid = *v;
    if (const sol::optional<bool> v = t["hidden"]; v) s.hidden = *v;
    return "";
}
sol::table rowOf(sol::state_view lv, const Shield& s) {
    sol::table r = lv.create_table();
    r["id"] = s.id, r["shape"] = s.dome ? "dome" : "plane";
    if (s.follow != 0) r["on"] = s.follow;
    r["x"] = s.pos[0], r["y"] = s.pos[1], r["z"] = s.pos[2], r["lift"] = s.lift;
    r["radius"] = s.radius, r["height"] = s.height, r["width"] = s.width, r["wall_height"] = s.wallHeight, r["turn"] = s.turn;
    r["color"] = hexOf(s.rgb), r["opacity"] = s.opacity, r["glow"] = s.glow, r["shimmer"] = s.shimmer;
    r["solid"] = s.solid, r["hidden"] = s.hidden, r["fading"] = s.fadeTime > 0;
    r["style"] = s.rs1 ? "rs1" : "hex", r["cycle"] = s.cycle, r["smooth"] = s.smooth;
    return r;
}
}  // namespace
}  // namespace rt::shield

namespace rt::lua::shield {
namespace sh = ::rt::shield;

void reset() { sh::clear(); }

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    // world.add_shield{ shape = "dome" | "plane", on = handle | x, y, z, lift, radius, height (dome), width,
    //                   wall_height, turn (plane), color, opacity, glow, shimmer, solid, hidden } -> id, or nil and why
    world["add_shield"] = [](sol::table t, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lv(ts);
        if (sh::s_shields.size() >= sh::kMax) return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, "too many shields (64)")};
        sh::Shield s;
        const std::string why = sh::read(t, s);
        if (!why.empty()) return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, why)};
        if (s.follow != 0 && !::rt::worldspawn::anyObject(s.follow))
            return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, "no such object")};
        s.id = sh::s_next++;
        sh::s_shields[s.id] = s;
        return {sol::make_object(lv, s.id), sol::make_object(lv, sol::lua_nil)};
    };
    // world.set_shield(id, { the same fields }) -> true, or false and why (a fading one can't be changed)
    world["set_shield"] = [](int id, sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        sol::state_view lv(ts);
        const auto it = sh::s_shields.find(id);
        if (it == sh::s_shields.end()) return {false, sol::make_object(lv, "no such shield")};
        sh::Shield s = it->second;
        const std::string why = sh::read(t, s);
        if (!why.empty()) return {false, sol::make_object(lv, why)};
        if (s.follow != it->second.follow) s.hadObject = false;
        it->second = s;
        return {true, sol::make_object(lv, sol::lua_nil)};
    };
    // world.remove_shield(id [, seconds]) -> true / false: gone at once, or faded out (flickering) over seconds
    world["remove_shield"] = [](int id, sol::optional<double> secs) {
        const auto it = sh::s_shields.find(id);
        if (it == sh::s_shields.end()) return false;
        if (secs && *secs > 0.01) {
            if (it->second.fadeTime <= 0) it->second.fadeTime = it->second.fadeLeft = float(std::min(*secs, 30.0));
        } else {
            sh::s_shields.erase(it);
        }
        return true;
    };
    // world.shield_hit(id, x, y, z [, "red" | "green"]) -> true / false: RS1 style: a hit flash round that world point
    // (RS1: red -> white, green for some shots; 1 s). Other styles: false
    world["shield_hit"] = [](int id, double x, double y, double z, sol::optional<std::string> colour) {
        const auto it = sh::s_shields.find(id);
        if (it == sh::s_shields.end() || !it->second.rs1 || it->second.rs1State != 0) return false;
        return sh::rs1Hit(it->second, float(x), float(y), float(z), colour && *colour == "green");
    };
    // world.get_shield(id) -> its fields (as add_shield's, plus id, fading), or nil
    world["get_shield"] = [](int id, sol::this_state ts) -> sol::object {
        sol::state_view lv(ts);
        const auto it = sh::s_shields.find(id);
        if (it == sh::s_shields.end()) return sol::make_object(lv, sol::lua_nil);
        return sh::rowOf(lv, it->second);
    };
    // world.shields() -> { row, ... }
    world["shields"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int n = 0;
        for (const auto& [id, s] : sh::s_shields) out[++n] = sh::rowOf(lv, s);
        return out;
    };
}
}  // namespace rt::lua::shield
