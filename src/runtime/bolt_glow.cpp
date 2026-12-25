// Laser bolt glow: see bolt_glow.h (LUA-API.md "Laser bolt glow", mods\laser_glow).
#include "bolt_glow.h"
#include "lua_core.h"
#include "bolt_end.h"
#include "bolt_pool.h"
#include "game_addrs.h"
#include "runtime.h"
#include "gfx/gx_bridge.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace rt::boltglow {
namespace {

// the bolt record (0x74 bytes, LaserBoltSetup 7FC6DF58; as lighting.cpp readBolts): every bank's (bolt_pool.h forEach)
constexpr u32 kFlags = 0x02, kLook = 0x03, kOwner = 0x08, kPos = 0x1C, kDir = 0x28, kLength = 0x44, kRange = 0x4C,
              kFlown = 0x60;
constexpr u8 kPlayerFlag = 0x04;
constexpr float kReach = 12000.f;   // bolts farther from the camera get no halo
constexpr float kWidth = 3.f;       // the inner halo's width at width 1 (world units; the bolt itself is about 1 wide)
constexpr float kMinScreen = 0.004f;  // and never thinner than this share of its distance (far bolts still glow)
constexpr int kCell = 4;            // the atlas's soft round puff (gx_bridge.cpp particleAtlas)

struct Settings {
    bool on = false;
    float strength = 1.f, width = 1.f, light = 1.f;
    int who = 0;  // 0 all, 1 the player's, 2 the AI's
} s;


}  // namespace

float lightGain() { return s.on ? s.light : 1.f; }

void draw() {
    if (!s.on || s.strength <= 0.f) return;
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if (!guestPtr(view)) return;
    float eye[3], rot[9];
    for (u32 i = 0; i < 3; i++) eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
    for (float v : eye)
        if (!std::isfinite(v)) return;
    const auto cam = [&](const float w[3], float out[3]) {
        const float rel[3] = {w[0] - eye[0], w[1] - eye[1], w[2] - eye[2]};
        for (int r = 0; r < 3; r++) out[r] = rot[r * 3] * rel[0] + rot[r * 3 + 1] * rel[1] + rot[r * 3 + 2] * rel[2];
    };
    gfx::ParticleBatch b;
    b.texture = 0, b.lit = 0.f, b.additive = true;
    const auto corner = [&](const float p[3], u32 col, float u, float v) {
        for (int k = 0; k < 3; k++) b.xyz.push_back(p[k]);
        b.rgba.push_back(col);
        constexpr float kInset = 0.5f / 128.f;  // (the bridge's 128 x 128 atlas, a 4 x 4 grid of cells)
        const float u0 = float(kCell % 4) * 0.25f + kInset, v0 = float(kCell / 4) * 0.25f + kInset, span = 0.25f - 2.f * kInset;
        b.st.push_back(u0 + u * span);
        b.st.push_back(v0 + v * span);
    };
    // a soft quad from a to e (camera space), w wide, facing the camera, reaching w / 2 past both ends (round ends)
    const auto glow = [&](const float a0[3], const float e0[3], float w, u32 col) {
        float d[3] = {e0[0] - a0[0], e0[1] - a0[1], e0[2] - a0[2]};
        const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        float a[3], e[3];
        if (dl > 1e-4f) {
            for (int k = 0; k < 3; k++) d[k] /= dl;
        } else {
            d[0] = 0, d[1] = 1, d[2] = 0;  // (a dot: a round glow)
        }
        for (int k = 0; k < 3; k++) a[k] = a0[k] - d[k] * 0.5f * w, e[k] = e0[k] + d[k] * 0.5f * w;
        float x[3] = {d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0]};
        const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        if (xl < 1e-6f) return;
        for (float& v : x) v *= 0.5f * w / xl;
        const float p0[3] = {a[0] + x[0], a[1] + x[1], a[2] + x[2]}, p1[3] = {a[0] - x[0], a[1] - x[1], a[2] - x[2]};
        const float p2[3] = {e[0] - x[0], e[1] - x[1], e[2] - x[2]}, p3[3] = {e[0] + x[0], e[1] + x[1], e[2] + x[2]};
        corner(p0, col, 0, 0), corner(p1, col, 1, 0), corner(p2, col, 1, 1), corner(p3, col, 0, 1);
    };
    const auto rgba = [](int rgb, float alpha) {
        return (u32(rgb) << 8) | u32(std::clamp(alpha, 0.f, 255.f));
    };
    boltpool::forEach([&](u32 r) {
        const u8 flags = u8(rd8(r + kFlags));
        const bool player = (flags & kPlayerFlag) != 0;
        if ((s.who == 1 && !player) || (s.who == 2 && player)) return;
        float pos[3], dir[3];
        for (u32 k = 0; k < 3; k++) pos[k] = rdf(r + kPos + 4 * k), dir[k] = rdf(r + kDir + 4 * k);
        const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        float len = rdf(r + kLength);
        if (!std::isfinite(dl) || !(dl > 1e-4f) || !std::isfinite(len) || len <= 0.f) return;  // (finished)
        len = std::min(len, 400.f);
        // fades with the bolt itself: over the last 5% of its range (LaserBoltUpdate fades it from 95%)
        float fade = 1.f;
        const float range = rdf(r + kRange), flown = rdf(r + kFlown);
        if (std::isfinite(range) && std::isfinite(flown) && range > 0.f) fade = std::clamp((range - flown) / (0.05f * range), 0.f, 1.f);
        if (fade <= 0.f) return;
        float tail[3];
        for (int k = 0; k < 3; k++) tail[k] = pos[k] - dir[k] / dl * len;
        float ch[3], ct[3];
        cam(pos, ch), cam(tail, ct);
        if (ch[2] > -1.f || ct[2] > -1.f) return;  // (behind the camera: it looks down -z)
        const float dist = std::sqrt(ch[0] * ch[0] + ch[1] * ch[1] + ch[2] * ch[2]);
        if (!std::isfinite(dist) || dist > kReach) return;
        const u8 look = u8(rd8(r + kLook));
        const int rgb = boltend::colourOf(look, flags, rd32(r + kOwner));
        const float big = look == 4 ? 2.f : 1.f;  // (the large pink bolt)
        const float w = std::max(kWidth * s.width * big, dist * kMinScreen);
        const float a = 255.f * fade;
        glow(ch, ct, w * 2.8f, rgba(rgb, a * 0.35f * s.strength));         // the wide soft halo
        glow(ch, ct, w, rgba(rgb, a * 0.9f * s.strength));                 // the bright inner glow
        glow(ch, ch, w * 2.2f, rgba(rgb, a * 0.8f * s.strength));          // the head
        glow(ch, ct, w * 0.35f, rgba(0xFFFFFF, a * 0.5f * s.strength));    // a hot white core
    });
    if (b.rgba.empty()) return;
    const u32 n = gfx::particleQueue(std::move(b));
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
    wr32(0xCC008000, 0x7E000000u | gfx::kParticleMagic | n);
}

}  // namespace rt::boltglow

namespace rt::lua::boltglow {
namespace g = rt::boltglow;

void reset() { g::s = g::Settings{}; }

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    // fx.bolt_glow([{on =, strength =, width =, light =, who =}]) -> the settings now (a table)
    ::rt::lua::apiTable(world.lua_state(), "fx")["bolt_glow"] = [](sol::optional<sol::table> opts, sol::this_state ts) {
        if (opts) {
            const sol::table& t = *opts;
            if (const sol::optional<bool> v = t["on"]; v) g::s.on = *v;
            if (const sol::optional<double> v = t["strength"]; v && std::isfinite(*v)) g::s.strength = float(std::clamp(*v, 0.0, 4.0));
            if (const sol::optional<double> v = t["width"]; v && std::isfinite(*v)) g::s.width = float(std::clamp(*v, 0.2, 5.0));
            if (const sol::optional<double> v = t["light"]; v && std::isfinite(*v)) g::s.light = float(std::clamp(*v, 0.0, 5.0));
            if (const sol::optional<std::string> v = t["who"]; v) g::s.who = *v == "player" ? 1 : *v == "ai" ? 2 : 0;
        }
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        out["on"] = g::s.on;
        out["strength"] = g::s.strength;
        out["width"] = g::s.width;
        out["light"] = g::s.light;
        out["who"] = g::s.who == 1 ? "player" : g::s.who == 2 ? "ai" : "all";
        return out;
    };
}

}  // namespace rt::lua::boltglow
