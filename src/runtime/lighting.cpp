// The lighting engine, game thread: lighting.h has the overview.
#include "lighting.h"
#include "bolt_glow.h"
#include "bolt_pool.h"
#include "camera_api.h"

#include "ext.h"
#include "environment.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "gfx_settings.h"
#include "lua_core.h"
#include "objects.h"
#include "runtime.h"
#include "ship_lights.h"
#include "tunables.h"
#include "gfx/gx_bridge.h"
#include "world_spawn.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace rt::lighting {
namespace {

// The view the models are drawn with (ModelDraw's, terrain.cpp kModelView): world -> view rows at +0x74 (3 x 4).
// 0x80095D80 (eye +0x24, the same rows) was read first: in the editor's free cam it held a view that didn't turn with
// the picture (an engine glow's light stayed put on the screen while the camera orbited), so it is only the fallback
constexpr gaddr::GameAddr kModelViewPtr{0x7FDE9AD0u, 0x3418};
constexpr gaddr::GameAddr kSunPtr{0x800961A0u};   // the level's sun light record: +0x10 its direction (terrain.cpp)

// the laser bolt record (0x74 bytes; LaserBoltSetup 7FC6DF58, bolt_end.cpp)
constexpr u32 kBoltFlags = 0x02;   // u8: 0x04 the player's bolt
constexpr u32 kBoltKind = 0x03;    // u8: the look = its texture (0 green, 1 red, 2 ion, 3 pink, 4 large pink)
constexpr u32 kBoltOwner = 0x08;   // the shooter's handle
constexpr u32 kBoltPos = 0x1C;     // the head
constexpr u32 kBoltDir = 0x28;     // unit direction
constexpr u32 kBoltLength = 0x44;  // the streak's length (shrinks after a hit)

// the dynamic lights' sizes: engine_scripts\lighting.json (tunables.h; live). 2026-12-05 (To DO item 10,
// glow2.png / HugeBloom.png): the lasers' light on the ground and the engines' light were far too strong
RT_TUNE(kBoltReach, "lighting", "bolt_reach", 2500.f, 0.f, 20000.f, 1.f,
        "laser bolts farther from the camera than this (world units) give no light");
RT_TUNE(kBoltRadius, "lighting", "bolt_radius", 90.f, 0.f, 2000.f, 1.f,
        "how far a laser bolt's light reaches from its streak (world units; was 160)");
RT_TUNE(kBoltIntensity, "lighting", "bolt_brightness", 0.8f, 0.f, 10.f, 1.f,
        "a laser bolt's light brightness (was 1.8)");


// the view: world -> view (3 rows of 4), false when it can't be read. viewDiff: how far 0x80095D80's rows are from
// it (lua.log, to tell whether the two ever differ)
float s_viewDiff = 0.f;
bool readRows(u32 ptr, float m[12]) {
    const u32 view = rd32(ptr);
    if (!guestPtr(view)) return false;
    for (int i = 0; i < 12; i++) {
        m[i] = rdf(view + 0x74 + 4 * i);
        if (!std::isfinite(m[i])) return false;
    }
    // a rotation: unit rows
    for (int r = 0; r < 3; r++) {
        const float l = m[4 * r] * m[4 * r] + m[4 * r + 1] * m[4 * r + 1] + m[4 * r + 2] * m[4 * r + 2];
        if (l < 0.8f || l > 1.2f) return false;
    }
    return true;
}
bool readView(float m[12]) {
    float o[12];
    const bool other = readRows(gaddr::kViewPtr, o);
    if (!readRows(kModelViewPtr, m)) {
        if (!other) return false;
        std::memcpy(m, o, sizeof o);
        s_viewDiff = -1.f;
        return true;
    }
    s_viewDiff = 0.f;
    if (other)
        for (int i = 0; i < 12; i++) s_viewDiff = std::max(s_viewDiff, std::abs(m[i] - o[i]));
    return true;
}
void toView(const float m[12], const float w[3], float v[3]) {
    for (int r = 0; r < 3; r++) v[r] = m[4 * r] * w[0] + m[4 * r + 1] * w[1] + m[4 * r + 2] * w[2] + m[4 * r + 3];
}
void dirToView(const float m[12], const float w[3], float v[3]) {
    for (int r = 0; r < 3; r++) v[r] = m[4 * r] * w[0] + m[4 * r + 1] * w[1] + m[4 * r + 2] * w[2];
}

// the colour by the bolt's look (bolt +3): a bolt's colour is its texture, picked by that look (texmap 0-4, LaserBoltsDraw;
// thread "Add weapon JSON stat files" 2026-12-06). Before it went by the shooter's team, but bolt +8 is the shooter's
// HANDLE, read as an object pointer, so every bolt but the player's and its wingmen's lit green (2026-12-06: a Hoth
// turret's red bolt, green light). Looks: 0 green (the base FireLasers 7FC3AF30, TIEs), 1 red (X-wing WeaponFire 7FC655C0), 2 ion blue, 3 pink, 4 large pink, 5-7 a mod's own colours (LaserLooks "#RRGGBB", objects::lookColour)
// (the LaserLooks tests, 15:33 / 15:45 / 15:51 UTC; pink light set in readBolts); any other look: red for the
// player's and wingmen's, else green. The first bolt of each look is logged
// ("lighting" tag) with its shooter's handle, to learn 3 and 4.
u8 boltColourKind(u8 flags, u8 look, u32 owner) {
    static bool s_seen[8] = {};
    if (look < 8 && !s_seen[look]) {
        s_seen[look] = true;
        logf("lighting", "bolt look %u first seen: flags %02X, shooter handle %08X%s", look, flags, owner,
             (flags & 0x04) ? " (the player)" : "");
    }
    if (look == 0) return 1;  // (green)
    if (look == 1) return 0;  // (red)
    if (look == 2) return 2;
    if (look == 3 || look == 4) return 0;  // (pink: readBolts colours it)
    if (flags & 0x04) return 0;
    const u32 w1 = rd32(gaddr::kWingmen + 0x18), w2 = rd32(gaddr::kWingmen + 0x1C);
    if (owner && (owner == w1 || owner == w2)) return 0;
    return 1;
}

void readBolts(const float m[12], std::vector<gfx::FrameLight2>& out) {
    boltpool::forEach([&](u32 r) {
        float pos[3], dir[3];
        for (int c = 0; c < 3; c++) pos[c] = rdf(r + kBoltPos + 4 * c), dir[c] = rdf(r + kBoltDir + 4 * c);
        const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (!std::isfinite(dl) || !(dl > 1e-4f)) return;
        float len = rdf(r + kBoltLength);
        if (!std::isfinite(len) || len <= 0.f) return;  // (finished)
        len = std::min(len, 200.f);
        float tail[3];
        for (int c = 0; c < 3; c++) tail[c] = pos[c] - dir[c] / dl * len;
        gfx::FrameLight2 l;
        toView(m, pos, l.a);
        toView(m, tail, l.b);
        const float dist = std::sqrt(l.a[0] * l.a[0] + l.a[1] * l.a[1] + l.a[2] * l.a[2]);
        if (!std::isfinite(dist) || dist > kBoltReach) return;
        l.line = true;
        l.radius = kBoltRadius;
        l.intensity = kBoltIntensity;
        l.intensity *= boltglow::lightGain();  // (mods\laser_glow: brighter bolt light, bolt_glow.cpp)
        l.owner = rd32(r + kBoltOwner);
        l.kind = boltColourKind(u8(rd8(r + kBoltFlags)), u8(rd8(r + kBoltKind)), l.owner);
        static constexpr float kRgb[3][3] = {{1.f, 0.22f, 0.15f}, {0.25f, 1.f, 0.3f}, {0.35f, 0.6f, 1.f}};
        for (int c = 0; c < 3; c++) l.rgb[c] = kRgb[l.kind][c];
        if (rd8(r + kBoltKind) == 3 || rd8(r + kBoltKind) == 4) l.rgb[0] = 1.f, l.rgb[1] = 0.35f, l.rgb[2] = 0.8f;  // (looks 3, 4: pink; kind stays 0)
        if (const u8 lk = rd8(r + kBoltKind); lk >= 5 && lk <= 7)  // (LaserLooks custom colours, objects::lookColour)
            if (const int col = objects::lookColour(lk); col >= 0)
                for (int c = 0; c < 3; c++) l.rgb[c] = float((col >> (16 - 8 * c)) & 0xFF) / 255.f;
        out.push_back(l);
    });
}

// the nearest first (the draw keeps the first max_lights)
void sortNearest(std::vector<gfx::FrameLight2>& out) {
    std::sort(out.begin(), out.end(), [](const gfx::FrameLight2& x, const gfx::FrameLight2& y) {
        return x.a[0] * x.a[0] + x.a[1] * x.a[1] + x.a[2] * x.a[2] < y.a[0] * y.a[0] + y.a[1] * y.a[1] + y.a[2] * y.a[2];
    });
}

// ---- Lua lights (light.add) ---------------------------------------------------------------------------------------------
// World space; one that follows an object rides on it (its matrix obj +0x84: 3 axis rows, the position +0x24), its
// offset along the object's own axes. Gone with Lua (reload) or with the object it follows.
struct LuaLight {
    float pos[3] = {}, to[3] = {}, rgb[3] = {1.f, 1.f, 1.f};
    float radius = 200.f, brightness = 1.f;
    bool line = false, block = false, on = true;
    u32 follow = 0;  // the object (0: none)
    float offset[3] = {}, toOffset[3] = {};
};
std::map<u32, LuaLight> s_luaLights;
u32 s_luaNext = 1;
constexpr size_t kMaxLuaLights = 128;

// where a followed object puts a point (offset along its axes), false: the object is gone
bool objectPoint(u32 obj, const float off[3], float out[3]) {
    if (!guestPtr(obj)) return false;
    const u32 m = obj + 0x84;
    for (int c = 0; c < 3; c++) {
        out[c] = rdf(m + 0x24 + 4 * c);
        for (int r = 0; r < 3; r++) out[c] += off[r] * rdf(m + 0xC * r + 4 * c);
    }
    return std::isfinite(out[0] + out[1] + out[2]);
}

void addLuaLights(const float m[12], std::vector<gfx::FrameLight2>& out) {
    for (auto it = s_luaLights.begin(); it != s_luaLights.end();) {
        LuaLight& L = it->second;
        float a[3] = {L.pos[0], L.pos[1], L.pos[2]}, b[3] = {L.to[0], L.to[1], L.to[2]};
        if (L.follow) {
            // (spawnedObject: still one of ours; an object that went takes its lights along)
            const u32 obj = worldspawn::spawnedFrom(double(L.follow));
            if (!obj || !objectPoint(obj, L.offset, a) || (L.line && !objectPoint(obj, L.toOffset, b))) {
                it = s_luaLights.erase(it);
                continue;
            }
        }
        ++it;
        if (!L.on || L.brightness <= 0.f) continue;
        gfx::FrameLight2 l;
        toView(m, a, l.a);
        toView(m, b, l.b);
        l.line = L.line;
        l.block = L.block && !L.line;
        l.radius = L.radius;
        l.intensity = L.brightness;
        for (int c = 0; c < 3; c++) l.rgb[c] = L.rgb[c];
        l.kind = 5;
        out.push_back(l);
    }
}

// ---- effect flashes (effects.cpp E2a, big_bolt.cpp) ----------------------------------------------------------------------
constexpr int kEffectSources = 3;  // effects.cpp, big_bolt.cpp, model_damage.cpp
std::vector<EffectLight> s_effectLights[kEffectSources];
void addEffectLights(const float m[12], std::vector<gfx::FrameLight2>& out) {
    for (const auto& list : s_effectLights) {
        for (const EffectLight& e : list) {
            if (e.brightness <= 0.f || e.radius <= 0.f) continue;
            gfx::FrameLight2 l;
            toView(m, e.pos, l.a);
            toView(m, e.pos, l.b);
            if (e.cone > 0.f) {  // (a spot: b = its direction, view space)
                for (int r = 0; r < 3; r++) l.b[r] = m[4 * r] * e.dir[0] + m[4 * r + 1] * e.dir[1] + m[4 * r + 2] * e.dir[2];
                const float n = std::sqrt(l.b[0] * l.b[0] + l.b[1] * l.b[1] + l.b[2] * l.b[2]);
                if (!(n > 1e-6f)) continue;
                for (float& v : l.b) v /= n;
                l.cone = std::clamp(e.cone, 0.02f, 0.995f);
            }
            l.radius = e.radius;
            l.intensity = e.brightness;
            for (int c = 0; c < 3; c++) l.rgb[c] = e.rgb[c];
            l.kind = 5;
            out.push_back(l);
        }
    }
}

// ---- engine glows -------------------------------------------------------------------------------------------------------
// The glows drawn since the last mark (pending) and the ones the passes light with (last: the pass before's)
struct Glow {
    float pos[3], rgb[3], size, brightness;
    int source;
    u32 owner;                // the ship (0 unknown, or too big to leave out)
    float hull[3], hullR;     // its bounding sphere: the centre from the ship's place, the radius
};
std::vector<Glow> s_glowsPending, s_glowsLast;
// GlowSpriteDraw's r3 as seen (lua.log): not a small type number but a guest record (0x7FDF....), probably the glow's
// own settings, its colour among them. lua.log dumps the first one's words to find the colour
u32 s_glowTypes[8] = {};
u32 s_glowTypeCount = 0;

RT_TUNE(kEngineReach, "lighting", "engine_reach", 3000.f, 0.f, 20000.f, 1.f,
        "engine glows farther from the camera than this (world units) give no light");
RT_TUNE(kEngineRadiusPerSize, "lighting", "engine_radius_per_size", 6.f, 0.f, 100.f, 1.f,
        "an engine glow's light reaches its sprite size times this (was 8)");
RT_TUNE(kEngineRadiusMin, "lighting", "engine_radius_min", 30.f, 0.f, 2000.f, 1.f,
        "an engine glow's light reaches at least this far (world units)");
RT_TUNE(kEngineRadiusMax, "lighting", "engine_radius_max", 250.f, 0.f, 5000.f, 1.f,
        "an engine glow's light reaches at most this far: big ships' engines (world units; was 700)");
RT_TUNE(kEngineIntensity, "lighting", "engine_brightness", 0.35f, 0.f, 10.f, 1.f,
        "an engine glow's light brightness, times the glow's own (was 0.6)");
RT_TUNE(kEngineSmallShip, "lighting", "engine_small_ship", 20.f, 0.f, 500.f, 1.f,
        "the engines of ships up to this big (bounding radius, world units) light the ground and big ships, but no ship "
        "that small: not their own hull, nor a wingman's (0 = they light every ship)");
constexpr u32 kMaxEngineLights = 64;

void addEngineLights(const float m[12], std::vector<gfx::FrameLight2>& out, u32& sprites, u32& flares) {
    // the glows drawn since the last pass; a pass that drew none (the frame's other part) keeps the last ones, but only
    // for a couple of passes: once nothing draws glows any more (the ship destroyed), their light goes too
    static u32 s_glowlessPasses = 0;
    if (!s_glowsPending.empty()) s_glowsLast.swap(s_glowsPending), s_glowlessPasses = 0;
    else if (++s_glowlessPasses > 3) s_glowsLast.clear();
    s_glowsPending.clear();
    sprites = flares = 0;
    const size_t first = out.size();
    for (const Glow& g : s_glowsLast) {
        gfx::FrameLight2 l;
        toView(m, g.pos, l.a);
        const float d2 = l.a[0] * l.a[0] + l.a[1] * l.a[1] + l.a[2] * l.a[2];
        if (!std::isfinite(d2) || d2 > kEngineReach * kEngineReach) continue;
        // as far as a glow of its size would light: a fighter's (size ~3) ~40, a capital ship's hundreds
        l.radius = std::clamp(g.size * kEngineRadiusPerSize, kEngineRadiusMin, std::max(kEngineRadiusMin, kEngineRadiusMax));
        l.intensity = std::clamp(g.brightness, 0.3f, 2.f) * kEngineIntensity;
        const float top = std::max({g.rgb[0], g.rgb[1], g.rgb[2], 1e-3f});
        for (int c = 0; c < 3; c++) l.rgb[c] = g.rgb[c] / top;
        l.b[0] = g.size;  // (a point light leaves b unused: the fog sizes the engine's halo by its sprite, fog_volume.cpp)
        l.kind = 4;
        if (g.owner && worldspawn::liveObject(g.owner)) {  // (where the ship is now: the glow is a pass old)
            const float at[3] = {rdf(g.owner + 0xA8) + g.hull[0], rdf(g.owner + 0xAC) + g.hull[1], rdf(g.owner + 0xB0) + g.hull[2]};
            toView(m, at, l.own);
            l.own[3] = g.hullR;
        }
        out.push_back(l);
        (g.source == 0 ? sprites : flares)++;
    }
    // the nearest kMaxEngineLights
    if (out.size() - first > kMaxEngineLights) {
        const auto dist = [](const gfx::FrameLight2& x) { return x.a[0] * x.a[0] + x.a[1] * x.a[1] + x.a[2] * x.a[2]; };
        std::nth_element(out.begin() + first, out.begin() + first + kMaxEngineLights, out.end(),
                         [&](const gfx::FrameLight2& x, const gfx::FrameLight2& y) { return dist(x) < dist(y); });
        out.resize(first + kMaxEngineLights);
    }
}

// The sun the shadows follow: the first sun record kSunPtr names after the engine comes on, kept until it goes off.
// Twin-sun maps (the Tatooine host) switch kSunPtr between two records within a frame, so each half of the picture
// took a different sun: two shadows of one ship, flickering. lua.log counts the other records seen
u32 s_sunRec = 0, s_otherSunRec = 0, s_otherSunCount = 0;

// a line to lua.log every 5 s while the pass runs: is it doing anything? (after the first time only with
// engine_scripts\log.json "lighting_stats" 1: ext.h logFlag, a developer tool)
std::chrono::steady_clock::time_point s_logAt{};
bool s_loggedOn = false;
bool s_statsLogged = false;  // the numbers logged once since the engine came on
void logNow(size_t bolts, u32 sprites, u32 flares, const float m[12]) {
    const auto now = std::chrono::steady_clock::now();
    if (now < s_logAt) return;
    s_logAt = now + std::chrono::seconds(5);
    if (s_statsLogged && !ext::logFlag("lighting_stats")) return;
    s_statsLogged = true;
    const gfx::LightingStats st = gfx::lightingStats();
    // the largest caster: its middle in the world (view -> world: R^T (v - t)), to find a shadow nothing seems to cast
    float bigR = 0.f, mid[3], w[3];
    gfx::shadowBiggestCaster(bigR, mid);
    for (int c = 0; c < 3; c++)
        w[c] = m[c] * (mid[0] - m[3]) + m[4 + c] * (mid[1] - m[7]) + m[8 + c] * (mid[2] - m[11]);
    const float bigD = std::sqrt(mid[0] * mid[0] + mid[1] * mid[1] + mid[2] * mid[2]);
    char types[64] = "";
    for (u32 i = 0, n = 0; i < s_glowTypeCount && n < sizeof types - 12; i++)
        n += snprintf(types + n, sizeof types - n, "%s%08X", i ? " " : "", s_glowTypes[i]);
    if (s_glowTypeCount && guestPtr(s_glowTypes[0])) {
        char words[16 * 30] = "";
        for (u32 i = 0, n = 0; i < 16 && n < sizeof words - 30; i++) {
            const u32 w = rd32(s_glowTypes[0] + 4 * i);
            n += snprintf(words + n, sizeof words - n, " +%02X %08X (%g)", 4 * i, w, rdf(s_glowTypes[0] + 4 * i));
        }
        rt::lua::log("lighting: glow record %08X:%s", s_glowTypes[0], words);
    }
    if (!s_glowsLast.empty()) {
        const Glow& g = s_glowsLast[0];
        rt::lua::log("lighting: first glow at world %.0f %.0f %.0f (size %.1f)", g.pos[0], g.pos[1], g.pos[2], g.size);
    }
    if (s_sunRec) {
        rt::lua::log("lighting: sun record %08X (dir %.2f %.2f %.2f)%s", s_sunRec, rdf(s_sunRec + 0x10), rdf(s_sunRec + 0x14),
                     rdf(s_sunRec + 0x18), s_otherSunCount ? "; another sun record seen, left out:" : "");
        if (s_otherSunCount)
            rt::lua::log("lighting:   %08X (dir %.2f %.2f %.2f), %u times", s_otherSunRec, rdf(s_otherSunRec + 0x10),
                         rdf(s_otherSunRec + 0x14), rdf(s_otherSunRec + 0x18), s_otherSunCount);
        s_otherSunCount = 0;
    }
    rt::lua::log("lighting: engine glows %u sprites (records %s), %u flares; view %s", sprites, types[0] ? types : "-", flares,
                 s_viewDiff < 0 ? "from GA(0x80095D80u) (the model view unreadable)"
                 : s_viewDiff > 1e-3f ? "differs from GA(0x80095D80u)" : "same as GA(0x80095D80u)");
    for (u32 i = 0; i < st.gameShown; i++) {
        const auto& g = st.game[i];
        rt::lua::log("lighting:   game light %.0f away (view %.0f %.0f %.0f), radius %.0f, colour %.2f %.2f %.2f x %.2f",
                     std::sqrt(g.pos[0] * g.pos[0] + g.pos[1] * g.pos[1] + g.pos[2] * g.pos[2]), g.pos[0], g.pos[1],
                     g.pos[2], g.radius, g.rgb[0], g.rgb[1], g.rgb[2], g.intensity);
    }
    rt::lua::log("lighting: %zu bolts this pass; last drawn %u lights (%u bolts, %u game lights), depth %s, normals %s, "
                 "god rays %s, shadows %s (%u caster triangles; largest caster radius %.0f, %.0f away, at world %.0f %.0f "
                 "%.0f; %u sky draws left out)",
                 bolts, st.lights, st.bolts, st.gameLights, st.depth ? "yes" : "no",
                 st.normals ? "yes" : "no (from the depth)", st.rays ? "on" : "off", st.shadows ? "on" : "off", st.casters,
                 bigR, bigD, w[0], w[1], w[2], gfx::shadowSkyDraws());
}

}  // namespace

void noteGlow(const float pos[3], float size, const float rgb[3], float brightness, int source, u32 type, u32 owner) {
    if (!s_loggedOn) return;  // (the engine is off: mark() logged "lighting: off" or never ran)
    if (s_glowsPending.size() >= 512 || !std::isfinite(pos[0] + pos[1] + pos[2]) || !std::isfinite(size)) return;
    Glow g{{pos[0], pos[1], pos[2]}, {rgb[0], rgb[1], rgb[2]}, size, brightness, source, 0, {}, 0.f};
    if (owner && kEngineSmallShip > 0.f && worldspawn::liveObject(owner)) {
        const cam::V3 at = cam::objPos(owner);
        cam::V3 mid;
        double r = 0.0;
        if (cam::objBound(owner, at, mid, r) && cam::finiteV(mid) && r > 0.0 && r <= kEngineSmallShip)
            g.owner = owner, g.hullR = float(r), g.hull[0] = float(mid.x - at.x), g.hull[1] = float(mid.y - at.y), g.hull[2] = float(mid.z - at.z);
    }
    // (rgb: the caller's; an engine glow's comes from its glow texture, terrain::glowColour. The record's +0x20 is
    // white on every glow type, which made every engine light and fog halo white: Dec 5 test bug 4)
    s_glowsPending.push_back(g);
    if (source == 0 && s_glowTypeCount < 8 && std::find(s_glowTypes, s_glowTypes + s_glowTypeCount, type) == s_glowTypes + s_glowTypeCount)
        s_glowTypes[s_glowTypeCount++] = type;
}

void setEffectLights(std::vector<EffectLight>&& lights, int source) {
    if (source >= 0 && source < kEffectSources) s_effectLights[source] = std::move(lights);
}

bool sunDirection(float out[3]) {
    const u32 sun = rd32(kSunPtr);
    if (!guestPtr(sun)) return false;
    const float g[3] = {rdf(sun + 0x10), rdf(sun + 0x14), rdf(sun + 0x18)};
    const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    if (!std::isfinite(len) || len <= 1e-6f) return false;
    const float sign = g[1] < 0 ? -1.f : 1.f;  // (above the ground: the record may hold the light's travel direction)
    for (int i = 0; i < 3; i++) out[i] = sign * g[i] / len;
    return true;
}

void mark() {
    const bool on = env::active() && gfxsettings::lighting();
    if (!on) {
        if (s_loggedOn) s_loggedOn = false, rt::lua::log("lighting: off");
        s_sunRec = 0;
        return;
    }
    if (!s_loggedOn) s_loggedOn = true, s_statsLogged = false, rt::lua::log("lighting: on (custom level)");
    float m[12];
    if (!readView(m)) return;
    gfx::LightingFrame f;
    // the sun: world direction towards it (the level's sun record), as terrain.cpp reads it
    u32 sun = rd32(kSunPtr);
    if (guestPtr(sun) && !s_sunRec) s_sunRec = sun;
    if (guestPtr(sun) && sun != s_sunRec) s_otherSunRec = sun, s_otherSunCount++;
    sun = s_sunRec;
    if (guestPtr(sun)) {
        const float g[3] = {rdf(sun + 0x10), rdf(sun + 0x14), rdf(sun + 0x18)};
        const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (std::isfinite(len) && len > 1e-6f) {
            const float sign = g[1] < 0 ? -1.f : 1.f;  // (above the ground)
            const float w[3] = {sign * g[0] / len, sign * g[1] / len, sign * g[2] / len};
            dirToView(m, w, f.sunDir);
            f.hasSun = true;
            // the shadow maps' world axes across the sun, and the camera (-R^T t) along them
            const float ref[3] = {std::abs(w[0]) < 0.9f ? 1.f : 0.f, 0.f, std::abs(w[0]) < 0.9f ? 0.f : 1.f};
            float x[3] = {ref[1] * w[2] - ref[2] * w[1], ref[2] * w[0] - ref[0] * w[2], ref[0] * w[1] - ref[1] * w[0]};
            const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
            for (float& v : x) v /= xl;
            const float y[3] = {w[1] * x[2] - w[2] * x[1], w[2] * x[0] - w[0] * x[2], w[0] * x[1] - w[1] * x[0]};
            dirToView(m, x, f.sunX);
            dirToView(m, y, f.sunY);
            float cam[3];
            for (int c = 0; c < 3; c++) cam[c] = -(m[c] * m[3] + m[4 + c] * m[7] + m[8 + c] * m[11]);
            const float* axes[3] = {x, y, w};
            for (int a = 0; a < 3; a++) f.camLight[a] = cam[0] * axes[a][0] + cam[1] * axes[a][1] + cam[2] * axes[a][2];
        }
    }
    readBolts(m, f.lights);
    const size_t bolts = f.lights.size();
    u32 sprites = 0, flares = 0;
    addEngineLights(m, f.lights, sprites, flares);
    addLuaLights(m, f.lights);
    shiplights::addSpotLights(m, f.lights);  // (ship lamps' cones, the game's own beams and glows: ship_lights.cpp)
    addEffectLights(m, f.lights);
    for (int i = 0; i < 12; i++) f.view[i] = m[i];
    sortNearest(f.lights);
    const u32 n = gfx::lightingQueue(std::move(f));
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
    wr32(0xCC008000, 0x7E000000u | gfx::kLightingMagic | n);
    logNow(bolts, sprites, flares, m);
}

}  // namespace rt::lighting

// ---- Lua: the light table ------------------------------------------------------------------------------------------------
namespace rt::lua::light {
namespace lt = rt::lighting;

void reset() {
    lt::s_luaLights.clear();
    shiplights::clear();  // (ship lights: ship_lights.cpp)
}

namespace {
bool vec3(const sol::object& o, float out[3]) {
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    const sol::optional<double> x = t[1], y = t[2], z = t[3];
    const sol::optional<double> xn = t["x"], yn = t["y"], zn = t["z"];
    const double v[3] = {x ? *x : xn ? *xn : NAN, y ? *y : yn ? *yn : NAN, z ? *z : zn ? *zn : NAN};
    for (int c = 0; c < 3; c++)
        if (!std::isfinite(v[c])) return false;
    for (int c = 0; c < 3; c++) out[c] = float(v[c]);
    return true;
}
// "#rrggbb" or { r, g, b } (0..1)
bool colour(const sol::object& o, float out[3]) {
    if (o.is<std::string>()) {
        const std::string h = o.as<std::string>();
        unsigned v = 0;
        if (h.size() != 7 || h[0] != '#' || std::sscanf(h.c_str() + 1, "%6x", &v) != 1) return false;
        for (int c = 0; c < 3; c++) out[c] = float((v >> (16 - 8 * c)) & 0xFF) / 255.f;
        return true;
    }
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    const sol::optional<double> r = t[1], g = t[2], b = t[3], rn = t["r"], gn = t["g"], bn = t["b"];
    const double v[3] = {r ? *r : rn ? *rn : NAN, g ? *g : gn ? *gn : NAN, b ? *b : bn ? *bn : NAN};
    for (int c = 0; c < 3; c++)
        if (!std::isfinite(v[c])) return false;
    for (int c = 0; c < 3; c++) out[c] = std::clamp(float(v[c]), 0.f, 1.f);
    return true;
}
// fills a light from a table's fields (those left out stay); "" or the reason it can't
std::string apply(const sol::table& t, lt::LuaLight& L) {
    if (const sol::object o = t["follow"]; o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() == sol::type::boolean && !o.as<bool>()) {
            L.follow = 0;
        } else {
            if (!o.is<double>()) return "follow must be an object (a world.spawn handle or camera.get_selected)";
            const u32 obj = rt::worldspawn::spawnedFrom(o.as<double>());
            if (!obj) return "follow: not a world.spawn object (or it is gone)";
            L.follow = rt::worldspawn::spawnedHandle(obj);
            if (!L.follow) return "follow: not a world.spawn object";
        }
    }
    if (const sol::object o = t["pos"]; o.valid() && o.get_type() != sol::type::lua_nil) {
        float v[3];
        if (!vec3(o, v)) return "pos must be { x, y, z }";
        for (int c = 0; c < 3; c++) (L.follow ? L.offset : L.pos)[c] = v[c];
    }
    if (const sol::object o = t["offset"]; o.valid() && o.get_type() != sol::type::lua_nil) {
        if (!vec3(o, L.offset)) return "offset must be { x, y, z }";
    }
    if (const sol::object o = t["to"]; o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() == sol::type::boolean && !o.as<bool>()) {
            L.line = false;
        } else {
            float v[3];
            if (!vec3(o, v)) return "to must be { x, y, z } (a line light's other end) or false";
            for (int c = 0; c < 3; c++) (L.follow ? L.toOffset : L.to)[c] = v[c];
            L.line = true;
        }
    }
    sol::object col = t["colour"];
    if (!col.valid() || col.get_type() == sol::type::lua_nil) col = t["color"];
    if (col.valid() && col.get_type() != sol::type::lua_nil && !colour(col, L.rgb))
        return "colour must be \"#rrggbb\" or { r, g, b } (0 - 1)";
    if (const sol::optional<double> v = t["radius"]) {
        if (!(*v > 0)) return "radius must be above 0";
        L.radius = float(std::min(*v, 5000.0));
    }
    if (const sol::optional<double> v = t["brightness"]) L.brightness = float(std::clamp(*v, 0.0, 8.0));
    if (const sol::optional<bool> v = t["block"]) L.block = *v;
    if (const sol::optional<bool> v = t["on"]) L.on = *v;
    return "";
}
sol::table describe(sol::state_view lv, u32 id, const lt::LuaLight& L) {
    sol::table out = lv.create_table();
    out["id"] = id;
    const float* p = L.follow ? L.offset : L.pos;
    out["pos"] = lv.create_table_with(1, p[0], 2, p[1], 3, p[2]);
    if (L.line) {
        const float* q = L.follow ? L.toOffset : L.to;
        out["to"] = lv.create_table_with(1, q[0], 2, q[1], 3, q[2]);
    }
    char hex[8];
    std::snprintf(hex, sizeof hex, "#%02x%02x%02x", int(L.rgb[0] * 255.f + 0.5f), int(L.rgb[1] * 255.f + 0.5f),
                  int(L.rgb[2] * 255.f + 0.5f));
    out["colour"] = std::string(hex);
    out["radius"] = L.radius;
    out["brightness"] = L.brightness;
    out["block"] = L.block;
    out["on"] = L.on;
    if (L.follow) out["follow"] = L.follow;
    return out;
}
}  // namespace

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("light");
    // light.add{ pos = {x, y, z}, colour = "#rrggbb", radius = 200, brightness = 1, to = {x, y, z} (a line light),
    //            follow = object (pos / to then along the object's axes), block = false (a hull in the way blocks it),
    //            on = true } -> id, or nil, why
    // A table with glow, blink, beam, spot or ground is a ship light instead: the game's own glow sprites, light beams
    // and ground light on any object, and a cone light (original levels too; ship_lights.cpp, LUA-API.md "Ship lights").
    t["add"] = [](sol::table spec, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lv(ts);
        if (shiplights::isShipSpec(spec)) {
            std::string why;
            const unsigned id = shiplights::add(spec, why);
            if (!id) return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, "light.add: " + why)};
            return {sol::make_object(lv, id), sol::make_object(lv, sol::lua_nil)};
        }
        if (lt::s_luaLights.size() >= lt::kMaxLuaLights)
            return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, std::string("light.add: 128 lights at most"))};
        lt::LuaLight L;
        const sol::object follow = spec["follow"];
        const bool following = follow.valid() && follow.get_type() == sol::type::number;
        const sol::object pos = spec["pos"];
        if (!following && (!pos.valid() || pos.get_type() == sol::type::lua_nil))
            return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, std::string("light.add: pos = { x, y, z } (or follow = object)"))};
        if (const std::string why = apply(spec, L); !why.empty())
            return {sol::make_object(lv, sol::lua_nil), sol::make_object(lv, "light.add: " + why)};
        const u32 id = lt::s_luaNext++;
        lt::s_luaLights[id] = L;
        return {sol::make_object(lv, id), sol::make_object(lv, sol::lua_nil)};
    };
    // light.set(id, { any of light.add's fields }) -> true, or false, why
    t["set"] = [](u32 id, sol::table spec, sol::this_state ts) -> std::tuple<bool, sol::object> {
        sol::state_view lv(ts);
        if (shiplights::isShipId(id)) {
            const std::string why = shiplights::set(id, spec);
            if (!why.empty()) return {false, sol::make_object(lv, "light.set: " + why)};
            return {true, sol::make_object(lv, sol::lua_nil)};
        }
        const auto it = lt::s_luaLights.find(id);
        if (it == lt::s_luaLights.end()) return {false, sol::make_object(lv, std::string("light.set: no such light"))};
        lt::LuaLight L = it->second;
        if (const std::string why = apply(spec, L); !why.empty())
            return {false, sol::make_object(lv, "light.set: " + why)};
        it->second = L;
        return {true, sol::make_object(lv, sol::lua_nil)};
    };
    // light.remove(id) -> true (it was there)
    t["remove"] = [](u32 id) { return shiplights::isShipId(id) ? shiplights::remove(id) : lt::s_luaLights.erase(id) > 0; };
    // light.clear(): every light.add light goes
    t["clear"] = [] {
        lt::s_luaLights.clear();
        shiplights::clear();
    };
    // light.get(id) -> { id, pos, to, colour, radius, brightness, block, on, follow } or nil (gone: removed, or its
    // object went)
    t["get"] = [](u32 id, sol::this_state ts) -> sol::object {
        sol::state_view lv(ts);
        if (shiplights::isShipId(id)) return shiplights::get(id, lv);
        const auto it = lt::s_luaLights.find(id);
        if (it == lt::s_luaLights.end()) return sol::make_object(lv, sol::lua_nil);
        return describe(lv, id, it->second);
    };
    // light.list([object | "player"]) -> { id, ... }: every light, or the ship lights on one object
    t["list"] = [](sol::object of, sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int n = 0;
        if (of.is<double>()) {
            shiplights::listInto(out, n, of.as<double>());
            return out;
        }
        if (of.is<std::string>() && of.as<std::string>() == "player") {
            shiplights::listInto(out, n, -1.0);
            return out;
        }
        for (const auto& [id, L] : lt::s_luaLights) out[++n] = id;
        shiplights::listInto(out, n, 0.0);
        return out;
    };
}

}  // namespace rt::lua::light
