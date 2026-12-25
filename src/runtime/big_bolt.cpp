// Big bolts, area blasts and cloud flashes: see big_bolt.h (LUA-API.md "Big bolts and blasts", mods\orbital_bombardment).
#include "big_bolt.h"
#include "control.h"
#include "game_addrs.h"
#include "hardpoints.h"
#include "lighting.h"
#include "lua_core.h"
#include "lua_menu.h"
#include "runtime.h"
#include "weather.h"
#include "world_spawn.h"
#include "game_funcs.h"
#include "gfx/fog_volume.h"
#include "gfx/gx_bridge.h"
#include "gfx/tex_dump.h"
#include "level_assets.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace rt::bigbolt {
namespace {
constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr size_t kMaxBolts = 96, kMaxBlasts = 32, kMaxFlashes = 32;
constexpr double kFadeAfter = 0.6;    // seconds a bolt's cloud flash lasts after it comes out
constexpr int kPuff = 2, kSolid = 5;  // particle atlas cells (gx_bridge.h): soft round puff, solid white
constexpr int kDefaultRgb = 0x3CFF4C;  // the superlaser's own green

// The opening scene's own pictures (art = "cutscene", research\superlaser\SUPERLASER-ART.md): the beam strip
// "temp2:deathstar" and the dish glows "Deathstarblast_" of the scene model cut09001, from the texture pool of the
// cutscene resource l09/01c01 (lvlPack02), each a CMPR colour picture + an I8 mask (its alpha). Read on a thread the first
// time a laser asks; until then (or when they can't be read) the plain look. Put together in one 256 x 256 picture
// (GX RGBA8): the beam (256 x 32) along the top, the pale glow (64 x 64) at (0, 64), the green one at (64, 64).
constexpr int kArtBeam = 100, kArtGlow = 101, kArtGlowGreen = 102;  // its cells (corner(): >= 100 go to the art batch)
constexpr u32 kArtSize = 256;
std::atomic<int> s_artState{0};  // 0 not asked, 1 reading, 2 ready, 3 failed
std::shared_ptr<const std::vector<u8>> s_art;
u32 s_artId = 0;


struct Bolt {
    int id = 0;
    bool launched = false, ground = false;
    double s[3] = {}, e[3] = {};  // from, to
    double dir[3] = {}, len = 0;  // unit direction, from to to
    double head = 0;              // how far the first bolt's head has flown
    double length = 600, gap = 400, speed = 3000, width = 1, cloudGlow = 1;
    int bolts = 1, rgb = 0xFF2A1A;
    bool light = true;
    lua::Callback onHit;
    bool hit = false;
    double since = 0;  // seconds since the first bolt arrived
    // the cloud layer it comes down through (distances along it where it enters the top and leaves the underside)
    bool clouds = false;
    double dTop = 0, dBase = 0, exitPos[3] = {};
    bool lastIn() const { return head - (bolts - 1) * (length + gap) - length >= len; }  // (its last bolt arrived)
};
struct Blast {
    double pos[3] = {}, radius = 200, damage = 400;
    u32 owner = kNone;
    bool hurtPlayer = true;
};
struct Flash {
    float pos[3] = {}, radius = 1500, rgb[3] = {1, 1, 1}, brightness = 6;
    double time = 0.6, age = 0;
};

// fx.superlaser: the Death Star's shot as the Battle of Endor opening scene times it (API\research\superlaser\SUPERLASER.md:
// scene l09/01c01 at 24 frames a second, the shot's frames 100-150). Seven thin beams from a ring round the dish pop in,
// meet at a focus point in front of it, the main beam reaches the target (frames 130-135) and is cut off at 146.
struct Laser {
    int id = 0;
    double s[3] = {}, e[3] = {};  // from (the dish), to
    bool sky = false;             // sky: a dish in the sky backdrop (which moves with the camera): drawn at the drawn
                                  // view's eye + skyDir x skyDist every frame, sized from skyDist (a constant size on screen)
    double skyDir[3] = {};        // sky: unit direction from the camera to the dish
    double skyDist = 6000;        // sky: how far out it is drawn (inside the far clip)
    bool faced = false;           // face / up given: the ring lies in the dish's own plane at fixed angles
    double face[3] = {}, up[3] = {};  // face: the dish's normal (out of it), up: where its first beam points (unit, up _|_ face)
    bool boltBeam = false;        // beam = "bolt": the main beam in fx.bolt's look (solid rim, white middle, round head)
    bool art = false;             // art = "cutscene": drawn with the opening scene's own pictures (when they're read)
    u32 target = kNone;           // a handle it follows until the beam arrives
    double pace = 1, width = 1, dish = 1, linger = 0;
    int rgb = 0x3CFF4C;
    bool sound = true, light = true;
    lua::Callback onHit, onEnd;
    double frame = 100;           // the scene's frame now
    bool hitDone = false, endDone = false;
    int soundsDone = 0;           // bits: the scene's sound keys played
};
constexpr size_t kMaxLasers = 8;
constexpr double kLaserFps = 24.0;
constexpr int kTributaryPop[7] = {102, 104, 107, 112, 113, 115, 119};  // frames the seven beams come in
struct LaserSound {
    int frame, id;
};
constexpr LaserSound kLaserSounds[] = {{105, 0x1F9}, {110, 0x1F9}, {115, 0x1F9}, {125, 0x1F8}, {150, 0x1F6}};  // charge x3, fire, hit
std::vector<Laser> s_lasers;

// fx.beam (2026-12-18, thread "Plan the B-wing converging laser mod"): a straight beam between two ends that Lua drives
// (fx.beam_set moves its ends and changes its look, fx.beam_stop fades it out). An end is a world point or rides an
// object: its handle and an offset in the object's own axes (right, up, forward, obj +0x84 / +0x90 / +0x9C, as
// fx.emitter's offset and world.to_world), found again every frame and again as it is drawn, so it stays on a ship that
// moves and turns. A riding end whose object is gone: the beam fades out. Drawn as fx.bolt's bolts are: a solid rim of
// its colour and a white core, with round glows on both ends; glow > 0 adds a soft glow round it.
struct BeamEnd {
    double p[3] = {};    // the world point (riding: where it was found last)
    double hd = 0;       // riding: the object (a handle, a world.spawn handle or an address); 0: a fixed point
    double off[3] = {};  // riding: the offset in its own axes
};
struct Beam {
    int id = 0;
    BeamEnd a, b;                        // from, to
    double width = 4;                    // world units (never thinner than a few pixels far off)
    double core = 0.45;                  // the white core's share of the width (0: none)
    double glow = 0;                     // a soft glow round it (0: none, the default; 1, 2: stronger)
    double alpha = 1;                    // 0..1
    double caps = 1;                     // the round glows on its ends (x width; 0: none)
    int rgb = 0xFF2A1A;
    bool light = true;                   // with the lighting engine on, its `to` end lights the world
    double age = 0, time = -1;           // time < 0: until stopped
    double fade = 0.15, fadeLeft = 0;    // fade: the seconds a stop / its time takes to fade it out
    bool fading = false;                 // fading out: gone when fadeLeft reaches 0
    // (2026-12-20, B-wing focus cannon part 2) bulges travelling from -> to, and an electric swirl round it
    double pulses = 0;                   // how many bulges ride it at once (0: none)
    double pulseSpeed = 1.5;             // trips a second (from -> to)
    double pulseSize = 4;                // a bulge's length (x width); it is 2.2 x width thick
    double swirl = 0;                    // electric arcs crackling along it (0: none; 1 normal, up to 4 more of them)
    double swirlWave = 0;                // one kink of an arc, world units (0: 5 x width)
    double swirlSpin = 9;                // how often the arcs change (x 2.2 times a second)
    double swirlRadius = 0.7;            // how far out from the middle the arcs reach (x width)
};
constexpr size_t kMaxBeams = 64;
std::vector<Beam> s_beams;

// a riding end's place now (false: its object is gone); a fixed one is where it is
bool beamEndNow(BeamEnd& e) {
    if (e.hd == 0) return true;
    const u32 obj = worldspawn::anyObject(e.hd);
    if (!obj) return false;
    double rows[3][3], pos[3];
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) rows[r][k] = pkf(obj + 0x84 + 0xC * r + 4 * k);
    for (u32 k = 0; k < 3; k++) pos[k] = pkf(obj + 0xA8 + 4 * k);
    double p[3];
    for (int k = 0; k < 3; k++) p[k] = pos[k] + e.off[0] * rows[0][k] + e.off[1] * rows[1][k] + e.off[2] * rows[2][k];
    if (!std::isfinite(p[0] + p[1] + p[2])) return false;
    for (int k = 0; k < 3; k++) e.p[k] = p[k];
    return true;
}
// its strength now: alpha, going down while it fades out
double beamAlpha(const Beam& b) {
    if (!b.fading) return b.alpha;
    return b.fade > 0 ? b.alpha * std::clamp(b.fadeLeft / b.fade, 0.0, 1.0) : 0.0;
}
// starts fading it out (at once with fade 0)
void beamFadeOut(Beam& b, double fade) {
    fade = std::max(fade, 0.0);
    if (b.fading && fade >= b.fadeLeft) return;  // (already going faster)
    b.fading = true, b.fade = fade, b.fadeLeft = fade;
}

// a laser's frame of reference: unit direction dish -> target, two across it, its length and ring size
struct LaserGeo {
    double dir[3], u[3], v[3], len, ring, beam, focus[3];  // ring: the dish's size, beam: the main beam's width
    double out[3];   // the way the ring's beams lean to meet (dir, or the dish's face)
    double bdir[3], blen;  // the main beam: focus -> target
};
// (from: the dish there instead of l.s)
bool laserGeo(const Laser& l, LaserGeo& g, const double* from = nullptr) {
    const double* s = from ? from : l.s;
    const double d[3] = {l.e[0] - s[0], l.e[1] - s[1], l.e[2] - s[2]};
    g.len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(g.len > 1.0) || !std::isfinite(g.len)) return false;
    for (int k = 0; k < 3; k++) g.dir[k] = d[k] / g.len;
    const double up[3] = {std::fabs(g.dir[1]) < 0.9 ? 0.0 : 1.0, std::fabs(g.dir[1]) < 0.9 ? 1.0 : 0.0, 0.0};
    g.u[0] = g.dir[1] * up[2] - g.dir[2] * up[1], g.u[1] = g.dir[2] * up[0] - g.dir[0] * up[2], g.u[2] = g.dir[0] * up[1] - g.dir[1] * up[0];
    const double ul = std::sqrt(g.u[0] * g.u[0] + g.u[1] * g.u[1] + g.u[2] * g.u[2]);
    for (double& x : g.u) x /= ul;
    g.v[0] = g.dir[1] * g.u[2] - g.dir[2] * g.u[1], g.v[1] = g.dir[2] * g.u[0] - g.dir[0] * g.u[2], g.v[2] = g.dir[0] * g.u[1] - g.dir[1] * g.u[0];
    for (int k = 0; k < 3; k++) g.out[k] = g.dir[k];
    if (l.faced) {  // (the ring on the dish's own plane: its beams keep their angles whatever the target)
        for (int k = 0; k < 3; k++) g.out[k] = l.face[k], g.u[k] = l.up[k];
        g.v[0] = l.face[1] * l.up[2] - l.face[2] * l.up[1], g.v[1] = l.face[2] * l.up[0] - l.face[0] * l.up[2], g.v[2] = l.face[0] * l.up[1] - l.face[1] * l.up[0];
    }
    // (sky: from its distance to the camera, so it keeps its size on screen as the sky's pictures do)
    const double base = l.sky ? l.skyDist * 0.02 : std::clamp(g.len * 0.02, 30.0, 1500.0);
    g.ring = base * l.dish;
    g.beam = base * 0.3 * l.width;
    for (int k = 0; k < 3; k++) g.focus[k] = s[k] + g.out[k] * g.ring * 1.3;
    const double b[3] = {l.e[0] - g.focus[0], l.e[1] - g.focus[1], l.e[2] - g.focus[2]};
    g.blen = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (!(g.blen > 1e-6)) return false;
    for (int k = 0; k < 3; k++) g.bdir[k] = b[k] / g.blen;
    return true;
}

// reads the scene's pictures and makes the 256 x 256 picture (artRequest's thread)
void artBuild() {
    struct Pic {
        const char *colour, *mask;
        u32 w, h, x, y;
    };
    static constexpr Pic kPics[] = {
        {"be7c6e850959d2cf17d5d958a93e5bbe3d9d6f6d", "e33d9d32da998604b6788910c67cd1b51394cf93", 256, 32, 0, 0},   // the beam
        {"df1cd1eab699d7716889d4cb574e96abb93834b2", "127cb089a67a3d854a733124db0bfb9c7e046bb1", 64, 64, 0, 64},   // pale glow
        {"745d798b22d3127697978dfcf5fd8a72ce1c9540", "78c9779559277e0dcd2028969819fe40daa5746f", 64, 64, 64, 64},  // green glow
    };
    const auto hash = [](const char* hex, u8 out[20]) {
        for (int i = 0; i < 20; i++) out[i] = u8(std::stoul(std::string(hex + 2 * i, 2), nullptr, 16));
    };
    const auto bytesOf = [](u32 fmt, u32 w, u32 h) {  // level 0 (CMPR 8 x 8 blocks, I8 8 x 4, 32 bytes each)
        const u32 bw = 8, bh = fmt == 14 ? 8 : 4;
        return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * 32;
    };
    std::vector<u8> lin(size_t(kArtSize) * kArtSize * 4, 0);
    for (const Pic& p : kPics) {
        u8 hc[20], hm[20];
        hash(p.colour, hc), hash(p.mask, hm);
        const std::vector<u8> c = assets::packPoolTexture("l09/01c01", hc, bytesOf(14, p.w, p.h));
        const std::vector<u8> m = assets::packPoolTexture("l09/01c01", hm, bytesOf(1, p.w, p.h));
        std::vector<u8> cr, mr;
        if (c.empty() || m.empty() || !gfx::texdump::decodeRgba(14, p.w, p.h, c.data(), 0, nullptr, 0, cr) ||
            !gfx::texdump::decodeRgba(1, p.w, p.h, m.data(), 0, nullptr, 0, mr)) {
            logf("bigbolt", "fx.superlaser art: the opening scene's pictures could not be read (l09/01c01): the plain look");
            s_artState = 3;
            return;
        }
        for (u32 y = 0; y < p.h; y++)
            for (u32 x = 0; x < p.w; x++) {
                const size_t i = (size_t(y) * p.w + x) * 4, o = ((size_t(p.y) + y) * kArtSize + p.x + x) * 4;
                lin[o] = cr[i], lin[o + 1] = cr[i + 1], lin[o + 2] = cr[i + 2], lin[o + 3] = mr[i];  // (alpha: the mask)
            }
    }
    auto tex = std::make_shared<std::vector<u8>>(lin.size());
    size_t o = 0;  // GX RGBA8: 4 x 4 tiles, 16 AR pairs then 16 GB pairs
    for (u32 ty = 0; ty < kArtSize; ty += 4)
        for (u32 tx = 0; tx < kArtSize; tx += 4) {
            for (u32 i = 0; i < 16; i++) {
                const size_t k = ((ty + i / 4) * size_t(kArtSize) + tx + i % 4) * 4;
                (*tex)[o++] = lin[k + 3], (*tex)[o++] = lin[k];
            }
            for (u32 i = 0; i < 16; i++) {
                const size_t k = ((ty + i / 4) * size_t(kArtSize) + tx + i % 4) * 4;
                (*tex)[o++] = lin[k + 1], (*tex)[o++] = lin[k + 2];
            }
        }
    s_art = std::move(tex);
    s_artState.store(2, std::memory_order_release);
}
// starts reading them once
void artRequest() {
    int expect = 0;
    if (!s_artState.compare_exchange_strong(expect, 1)) return;
    s_artId = gfx::newTextureId();
    std::thread(artBuild).detach();
}

std::vector<Bolt> s_bolts;
std::vector<Blast> s_blasts;
std::vector<Flash> s_flashes;
int s_nextId = 1;
u32 s_craft = 0;  // the player's craft when they were made (another: the mission changed, all dropped)
std::chrono::steady_clock::time_point s_last{};

// the cloud layer now: base, top (false: none worth lighting)
bool cloudLayer(double& base, double& top) {
    const weather::Clouds wc = weather::clouds();
    base = wc.base, top = wc.top;
    return weather::cloudCover() > 0.05f && top > base;
}

void rgbOf(int rgb, float out[3]) {
    for (int k = 0; k < 3; k++) out[k] = float((rgb >> (16 - 8 * k)) & 0xFF) / 255.f;
}

// a queued bolt starts: onto the ground, its direction, the cloud layer on its way. false: nothing to fly
bool launch(Ctx& c, Bolt& b) {
    b.launched = true;
    double gy = 0;
    if (b.ground && worldspawn::groundHeight(c, b.e[0], b.e[2], gy) && std::isfinite(gy)) b.e[1] = gy;
    const double d[3] = {b.e[0] - b.s[0], b.e[1] - b.s[1], b.e[2] - b.s[2]};
    b.len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(b.len > 1.0) || !std::isfinite(b.len)) return false;
    for (int k = 0; k < 3; k++) b.dir[k] = d[k] / b.len;
    double base = 0, top = 0;
    if (cloudLayer(base, top) && b.cloudGlow > 0 && b.dir[1] < -0.05 && b.s[1] > base && b.e[1] < base) {
        b.clouds = true;
        b.dTop = b.s[1] > top ? (top - b.s[1]) / b.dir[1] : 0.0;
        b.dBase = (base - b.s[1]) / b.dir[1];
        for (int k = 0; k < 3; k++) b.exitPos[k] = b.s[k] + b.dir[k] * b.dBase;
    }
    return true;
}

void blastNow(Ctx& c, const Blast& bl) {
    const std::vector<u32> hit = hardpoints::blastAt(c, bl.pos, bl.radius, bl.damage, bl.owner);
    // the player's craft, when the object list the blast walks doesn't have it
    const u32 craft = rd32(kPlayerPtr);
    if (!bl.hurtPlayer || !guestPtr(craft)) return;
    const u32 me = rd32(craft + 0x14);
    if (me == bl.owner || std::find(hit.begin(), hit.end(), me) != hit.end()) return;
    double d2 = 0;
    for (u32 k = 0; k < 3; k++) {
        const double v = double(pkf(craft + 0xA8 + 4 * k)) - bl.pos[k];
        d2 += v * v;
    }
    if (!std::isfinite(d2) || d2 >= bl.radius * bl.radius) return;
    const s32 amount = s32(std::lround(bl.damage * (1.0 - std::sqrt(d2) / bl.radius)));
    if (amount <= 0) return;
    ::rt::control::guestCall(c, gfn::ObjectDamageByHandle, me, u32(amount), bl.owner);
}

// how bright a bolt's cloud flash is now (0..1): rising while its head is inside the layer, brightest as it comes out
// of the underside, dying down after
double cloudFlash(const Bolt& b) {
    if (!b.clouds) return 0.0;
    const double h = std::min(b.head, b.len);
    if (h < b.dTop) return 0.0;
    if (h < b.dBase) return 0.35 + 0.65 * (h - b.dTop) / std::max(b.dBase - b.dTop, 1.0);
    const double after = (h - b.dBase) / std::max(b.speed, 1.0) + b.since;
    return std::max(0.0, 1.0 - after / kFadeAfter);
}

// this frame's lights (custom levels with the lighting engine on) and cloud flashes (the fog engine's 3D clouds)
void lights() {
    std::vector<lighting::EffectLight> ls;
    std::vector<fogvol::CloudFlash> fl;
    double base = 0, top = 0;
    const bool layer = cloudLayer(base, top);
    for (const Bolt& b : s_bolts) {
        if (!b.launched || !b.light) continue;
        float rgb[3];
        rgbOf(b.rgb, rgb);
        if (!b.hit) {  // its head
            lighting::EffectLight L;
            const double h = std::min(b.head, b.len);
            for (int k = 0; k < 3; k++) L.pos[k] = float(b.s[k] + b.dir[k] * h), L.rgb[k] = rgb[k];
            L.radius = float(900.0 * b.width), L.brightness = 5.f;
            ls.push_back(L);
        }
        const double g = cloudFlash(b) * b.cloudGlow;
        if (g <= 0.01 || !layer) continue;
        const double thick = top - base;
        fogvol::CloudFlash F;
        for (int k = 0; k < 3; k++) F.pos[k] = float(b.exitPos[k] + (k == 1 ? 0.3 * thick : 0.0)), F.rgb[k] = rgb[k];
        F.radius = float(900.0 + thick), F.brightness = float(6.0 * g);
        fl.push_back(F);
        lighting::EffectLight L;  // (and the world under it)
        for (int k = 0; k < 3; k++) L.pos[k] = float(b.exitPos[k]), L.rgb[k] = rgb[k];
        L.radius = 2500.f, L.brightness = float(2.0 * g);
        ls.push_back(L);
    }
    for (const Laser& l : s_lasers) {  // fx.superlaser: the hit glows while the main beam is on
        if (!l.light || l.frame < 133 || l.frame >= 150) continue;
        lighting::EffectLight L;
        for (int k = 0; k < 3; k++) L.pos[k] = float(l.e[k]);
        rgbOf(l.rgb, L.rgb);
        L.radius = float(3000.0 * l.width), L.brightness = l.frame < 146 ? 8.f : float(8.0 * (150.0 - l.frame) / 4.0);
        ls.push_back(L);
    }
    for (const Beam& bm : s_beams) {  // fx.beam: where it lands glows
        const double al = beamAlpha(bm);
        if (!bm.light || al <= 0.01) continue;
        lighting::EffectLight L;
        for (int k = 0; k < 3; k++) L.pos[k] = float(bm.b.p[k]);
        rgbOf(bm.rgb, L.rgb);
        L.radius = float(std::clamp(bm.width * 60.0, 150.0, 3000.0)), L.brightness = float(5.0 * al);
        ls.push_back(L);
    }
    for (const Flash& f : s_flashes) {  // env.cloud_flash
        const double g = std::max(0.0, 1.0 - f.age / std::max(f.time, 0.01));
        fogvol::CloudFlash F;
        for (int k = 0; k < 3; k++) F.pos[k] = f.pos[k], F.rgb[k] = f.rgb[k];
        F.radius = f.radius, F.brightness = float(f.brightness * g);
        fl.push_back(F);
    }
    std::sort(fl.begin(), fl.end(), [](const auto& x, const auto& y) { return x.brightness > y.brightness; });
    if (fl.size() > fogvol::kMaxCloudFlashes) fl.resize(fogvol::kMaxCloudFlashes);
    if (ls.size() > 32) ls.resize(32);
    lighting::setEffectLights(std::move(ls), 1);
    fogvol::setCloudFlashes(std::move(fl));
}

}  // namespace

void clear() {
    s_bolts.clear();
    s_lasers.clear();
    s_beams.clear();
    s_blasts.clear();
    s_flashes.clear();
    lighting::setEffectLights({}, 1);
    fogvol::setCloudFlashes({});
}

void frame(Ctx& c) {
    const auto now = std::chrono::steady_clock::now();
    double dt = s_last.time_since_epoch().count() ? std::chrono::duration<double>(now - s_last).count() : 0.0;
    s_last = now;
    if (s_bolts.empty() && s_blasts.empty() && s_flashes.empty() && s_lasers.empty() && s_beams.empty()) return;
    if (rd32(kPlayerPtr) != s_craft) {  // (the mission ended or changed)
        clear();
        return;
    }
    if (rd32(gaddr::kGameState) != 0) return;  // (paused, a cutscene: everything waits)
    dt = std::clamp(dt, 0.0, 0.1);
    for (const Blast& bl : s_blasts) blastNow(c, bl);
    s_blasts.clear();
    for (Flash& f : s_flashes) f.age += dt;
    std::erase_if(s_flashes, [](const Flash& f) { return f.age >= f.time; });
    // the bolts: start, fly, arrive (on_hit after the walk: it may make new bolts)
    std::vector<std::pair<lua::Callback, std::array<double, 3>>> hits;
    for (Bolt& b : s_bolts) {
        if (!b.launched) {
            if (!launch(c, b)) b.hit = true, b.since = kFadeAfter, b.head = 1e12;  // (nowhere to go: dropped below)
            continue;
        }
        b.head += b.speed * dt;  // (on after it arrives, until its last bolt is in)
        if (b.hit) b.since += dt;
        else if (b.head >= b.len) {
            b.hit = true, b.since = 0;
            if (b.onHit) hits.push_back({b.onHit, {b.e[0], b.e[1], b.e[2]}});
        }
    }
    std::erase_if(s_bolts, [](const Bolt& b) { return b.hit && b.since >= kFadeAfter && b.lastIn(); });
    // the superlasers: the scene's clock, its sounds, the hit (frame 135) and the end (150 + linger)
    std::vector<std::pair<lua::Callback, std::array<double, 4>>> laserHits;
    std::vector<lua::Callback> laserEnds;
    for (Laser& l : s_lasers) {
        if (l.target != kNone && !l.hitDone) {  // (it follows its target until the beam is there)
            if (const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, l.target); guestPtr(o))
                for (u32 k = 0; k < 3; k++) l.e[k] = pkf(o + 0xA8 + 4 * k);
        }
        l.frame += dt * kLaserFps / l.pace;
        if (l.sound)
            for (size_t i = 0; i < std::size(kLaserSounds); i++)
                if (!(l.soundsDone & (1 << i)) && l.frame >= kLaserSounds[i].frame) {
                    l.soundsDone |= 1 << i;
                    lua::menu::queueSound(kLaserSounds[i].id, 0x7F);
                }
        if (!l.hitDone && l.frame >= 135) {
            l.hitDone = true;
            if (l.onHit) laserHits.push_back({l.onHit, {l.e[0], l.e[1], l.e[2], l.target == kNone ? -1.0 : double(l.target)}});
        }
        if (!l.endDone && l.frame >= 150 + l.linger * kLaserFps / l.pace) {
            l.endDone = true;
            if (l.onEnd) laserEnds.push_back(l.onEnd);
        }
    }
    std::erase_if(s_lasers, [](const Laser& l) { return l.endDone; });
    // the beams: their riding ends found again (an object gone: it fades out), their time, their fade
    for (Beam& bm : s_beams) {
        if (!beamEndNow(bm.a) || !beamEndNow(bm.b)) beamFadeOut(bm, 0.1), bm.a.hd = bm.b.hd = 0;
        bm.age += dt;
        if (bm.fading) bm.fadeLeft -= dt;
        else if (bm.time >= 0 && bm.age >= bm.time) beamFadeOut(bm, bm.fade);
    }
    std::erase_if(s_beams, [](const Beam& bm) { return bm.fading && bm.fadeLeft <= 0; });
    lights();
    if (lua::started()) {
        for (const auto& [cb, p] : hits) lua::call(cb, p[0], p[1], p[2]);
        for (const auto& [cb, p] : laserHits) {
            if (p[3] < 0) lua::call(cb, p[0], p[1], p[2]);
            else lua::call(cb, p[0], p[1], p[2], p[3]);
        }
        for (const lua::Callback& cb : laserEnds) lua::call(cb);
    }
}

// the camera's eye now (false: no view yet)
bool eyeNow(double out[3]) {
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if (!guestPtr(view)) return false;
    for (u32 i = 0; i < 3; i++) out[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// the bolts as glowing rods (as bolt_glow.cpp's halos: camera-facing quads, the particle batch, additive)
void draw() {
    if (s_bolts.empty() && s_lasers.empty() && s_beams.empty()) return;
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if (!guestPtr(view)) return;
    float eye[3], rot[9];
    for (u32 i = 0; i < 3; i++) eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
    for (float v : eye)
        if (!std::isfinite(v)) return;
    const auto cam = [&](const double w[3], float out[3]) {
        const float rel[3] = {float(w[0]) - eye[0], float(w[1]) - eye[1], float(w[2]) - eye[2]};
        for (int r = 0; r < 3; r++) out[r] = rot[r * 3] * rel[0] + rot[r * 3 + 1] * rel[1] + rot[r * 3 + 2] * rel[2];
    };
    gfx::ParticleBatch b, art;
    b.texture = 0, b.lit = 0.f, b.additive = true;
    const bool artReady = s_artState.load(std::memory_order_acquire) == 2;
    if (artReady) art.texture = 3, art.pic = s_art, art.picSize = kArtSize, art.picId = s_artId, art.lit = 0.f, art.additive = true;
    const auto corner = [&](const float p[3], u32 col, float u, float v, int cell) {
        if (cell >= kArtBeam) {  // (the scene's pictures: their own batch)
            for (int k = 0; k < 3; k++) art.xyz.push_back(p[k]);
            art.rgba.push_back(col);
            constexpr float kIn = 0.5f / float(kArtSize);
            if (cell == kArtBeam) {  // (along the strip: s; across: t)
                art.st.push_back(kIn + v * (1.f - 2.f * kIn));
                art.st.push_back(kIn + u * (32.f / kArtSize - 2.f * kIn));
            } else {
                const float s0 = cell == kArtGlow ? 0.f : 0.25f;
                art.st.push_back(s0 + kIn + u * (0.25f - 2.f * kIn));
                art.st.push_back(0.25f + kIn + v * (0.25f - 2.f * kIn));
            }
            return;
        }
        for (int k = 0; k < 3; k++) b.xyz.push_back(p[k]);
        b.rgba.push_back(col);
        constexpr float kInset = 0.5f / 128.f;  // (the bridge's 128 x 128 atlas, a 4 x 4 grid of cells)
        const float u0 = float(cell % 4) * 0.25f + kInset, v0 = float(cell / 4) * 0.25f + kInset, span = 0.25f - 2.f * kInset;
        b.st.push_back(u0 + u * span);
        b.st.push_back(v0 + v * span);
    };
    // a soft quad from a0 to e0 (camera space), w wide, facing the camera, reaching w / 2 past both ends
    const auto glow = [&](const float a0[3], const float e0[3], float w, u32 col, int cell = kPuff) {
        float d[3] = {e0[0] - a0[0], e0[1] - a0[1], e0[2] - a0[2]};
        const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl > 1e-4f) {
            for (float& v : d) v /= dl;
        } else {
            d[0] = 0, d[1] = 1, d[2] = 0;  // (a dot: a round glow)
        }
        float a[3], e[3];
        for (int k = 0; k < 3; k++) a[k] = a0[k] - d[k] * 0.5f * w, e[k] = e0[k] + d[k] * 0.5f * w;
        float x[3] = {d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0]};
        const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        if (xl < 1e-6f) return;
        for (float& v : x) v *= 0.5f * w / xl;
        const float p0[3] = {a[0] + x[0], a[1] + x[1], a[2] + x[2]}, p1[3] = {a[0] - x[0], a[1] - x[1], a[2] - x[2]};
        const float p2[3] = {e[0] - x[0], e[1] - x[1], e[2] - x[2]}, p3[3] = {e[0] + x[0], e[1] + x[1], e[2] + x[2]};
        corner(p0, col, 0, 0, cell), corner(p1, col, 1, 0, cell), corner(p2, col, 1, 1, cell), corner(p3, col, 0, 1, cell);
    };
    const auto rgba = [](int rgb, double alpha) { return (u32(rgb) << 8) | u32(std::clamp(alpha, 0.0, 255.0)); };
    // a world segment p..q kept on the camera's side of the cloud layer (from under it the blasts come out of it;
    // inside it, all of it); false: nothing left
    double base = 0, top = 0;
    const bool layer = cloudLayer(base, top);
    const auto clip = [&](double p[3], double q[3]) {
        if (!layer || (eye[1] >= base && eye[1] <= top)) return true;
        const bool under = eye[1] < base;
        const double y = under ? base : top;
        const auto keep = [&](const double v[3]) { return under ? v[1] <= y : v[1] >= y; };
        const bool kp = keep(p), kq = keep(q);
        if (kp && kq) return true;
        if (!kp && !kq) return false;
        double* out = kp ? q : p;
        const double* in = kp ? p : q;
        const double t = (y - in[1]) / (out[1] - in[1]);
        for (int k = 0; k < 3; k++) out[k] = in[k] + (out[k] - in[k]) * t;
        return true;
    };
    // a tapered strip from a0 (width wa) to e0 (width we), camera space, facing the camera, solid. soft (fx.beam,
    // 2026-12-18): the puff cell's middle row across it, the same all along: soft edges, no hard rim; round soft ends
    // (half a puff past each end)
    const auto strip = [&](const float a0[3], const float e0[3], float wa, float we, u32 col, int cell = kSolid, bool soft = false) {
        float d[3] = {e0[0] - a0[0], e0[1] - a0[1], e0[2] - a0[2]};
        const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl < 1e-4f) return;
        for (float& v : d) v /= dl;
        float x[3] = {d[1] * a0[2] - d[2] * a0[1], d[2] * a0[0] - d[0] * a0[2], d[0] * a0[1] - d[1] * a0[0]};
        const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        if (xl < 1e-6f) return;
        for (float& v : x) v /= xl;
        const float ha = 0.5f * wa, he = 0.5f * we;
        const float p0[3] = {a0[0] + x[0] * ha, a0[1] + x[1] * ha, a0[2] + x[2] * ha};
        const float p1[3] = {a0[0] - x[0] * ha, a0[1] - x[1] * ha, a0[2] - x[2] * ha};
        const float p2[3] = {e0[0] - x[0] * he, e0[1] - x[1] * he, e0[2] - x[2] * he};
        const float p3[3] = {e0[0] + x[0] * he, e0[1] + x[1] * he, e0[2] + x[2] * he};
        if (soft) {
            corner(p0, col, 0, 0.5f, kPuff), corner(p1, col, 1, 0.5f, kPuff), corner(p2, col, 1, 0.5f, kPuff), corner(p3, col, 0, 0.5f, kPuff);
            // round soft ends (2026-12-18: the square end showed): half a puff past each end, as wide as the strip
            const float b0[3] = {p0[0] - d[0] * ha, p0[1] - d[1] * ha, p0[2] - d[2] * ha};
            const float b1[3] = {p1[0] - d[0] * ha, p1[1] - d[1] * ha, p1[2] - d[2] * ha};
            corner(b0, col, 0, 0, kPuff), corner(b1, col, 1, 0, kPuff), corner(p1, col, 1, 0.5f, kPuff), corner(p0, col, 0, 0.5f, kPuff);
            const float f2[3] = {p2[0] + d[0] * he, p2[1] + d[1] * he, p2[2] + d[2] * he};
            const float f3[3] = {p3[0] + d[0] * he, p3[1] + d[1] * he, p3[2] + d[2] * he};
            corner(p3, col, 0, 0.5f, kPuff), corner(p2, col, 1, 0.5f, kPuff), corner(f2, col, 1, 1, kPuff), corner(f3, col, 0, 1, kPuff);
            return;
        }
        corner(p0, col, 0, 0, cell), corner(p1, col, 1, 0, cell), corner(p2, col, 1, 1, cell), corner(p3, col, 0, 1, cell);
    };
    // world p..q to camera space, kept on the camera's side of the cloud layer and in front of the camera, with
    // the share of p..q kept (ta..tb); false: nothing left
    const auto toCam = [&](const double p0[3], const double q0[3], float cp[3], float cq[3], double& ta, double& tb) {
        double p[3] = {p0[0], p0[1], p0[2]}, q[3] = {q0[0], q0[1], q0[2]};
        if (!clip(p, q)) return false;
        const double full = std::sqrt((q0[0] - p0[0]) * (q0[0] - p0[0]) + (q0[1] - p0[1]) * (q0[1] - p0[1]) +
                                      (q0[2] - p0[2]) * (q0[2] - p0[2]));
        const auto along = [&](const double v[3]) {
            return full > 1e-6 ? std::sqrt((v[0] - p0[0]) * (v[0] - p0[0]) + (v[1] - p0[1]) * (v[1] - p0[1]) +
                                           (v[2] - p0[2]) * (v[2] - p0[2])) / full
                               : 0.0;
        };
        ta = along(p), tb = along(q);
        cam(p, cp), cam(q, cq);
        if (cp[2] > -1.f && cq[2] > -1.f) return false;  // (behind the camera: it looks down -z)
        if (cp[2] > -1.f || cq[2] > -1.f) {
            const bool pOut = cp[2] > -1.f;
            float* o = pOut ? cp : cq;
            const float* i = pOut ? cq : cp;
            const float t = (-1.f - i[2]) / (o[2] - i[2]);
            for (int k = 0; k < 3; k++) o[k] = i[k] + (o[k] - i[k]) * t;
            if (pOut) ta = tb + (ta - tb) * t;
            else tb = ta + (tb - ta) * t;
        }
        return true;
    };
    // its width at a camera-space point: w, never thinner than a few pixels far off
    const auto widthAt = [&](const float c[3], float w) {
        return std::max(w, std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]) * 0.006f);
    };
    // one bolt as the picture (2026-12-09): a teardrop, round thick head, a long tail thinning to nothing; a
    // white middle inside a solid rim of its colour; no glow round it (the game's bloom and the lights do that)
    constexpr int kPieces = 12;
    const auto shape = [](double u) { return std::pow(std::max(0.0, 1.0 - u), 1.7); };  // u 0 head .. 1 tail end
    const auto teardrop = [&](const Bolt& bo, double front, float w) {
        const double drawnTo = std::min(front, bo.len);
        for (int j = 0; j < kPieces; j++) {
            const double u0 = double(j) / kPieces, u1 = double(j + 1) / kPieces;
            double d0 = front - u0 * bo.length, d1 = front - u1 * bo.length;  // (d0 nearer the head)
            if (d1 >= drawnTo || d0 <= 0.0) continue;
            double v0 = u0, v1 = u1;
            if (d0 > drawnTo) v0 = (front - drawnTo) / bo.length, d0 = drawnTo;
            if (d1 < 0.0) v1 = front / bo.length, d1 = 0.0;
            double p[3], q[3];
            for (int k = 0; k < 3; k++) p[k] = bo.s[k] + bo.dir[k] * d0, q[k] = bo.s[k] + bo.dir[k] * d1;
            float cp[3], cq[3];
            double ta = 0, tb = 1;
            if (!toCam(p, q, cp, cq, ta, tb)) continue;
            const double sa = shape(v0 + (v1 - v0) * ta), sb = shape(v0 + (v1 - v0) * tb);
            const float wa = widthAt(cp, w), wb = widthAt(cq, w);
            strip(cp, cq, wa * float(sa), wb * float(sb), rgba(bo.rgb, 255.0));
            strip(cp, cq, wa * float(sa) * 0.5f, wb * float(sb) * 0.5f, rgba(0xFFFFFF, 255.0));
        }
        if (front > bo.len || front < 0.0) return;  // the round head
        double h[3];
        for (int k = 0; k < 3; k++) h[k] = bo.s[k] + bo.dir[k] * front;
        double h2[3] = {h[0], h[1], h[2]};
        if (!clip(h, h2)) return;
        float ch[3];
        cam(h, ch);
        if (ch[2] > -1.f) return;
        const float wh = widthAt(ch, w);
        glow(ch, ch, wh * 1.05f, rgba(bo.rgb, 255.0));
        glow(ch, ch, wh * 0.6f, rgba(0xFFFFFF, 255.0));
    };
    const bool flatClouds = layer && !fogvol::cloudsTakeOver() && eye[1] < base;
    for (const Bolt& bo : s_bolts) {
        if (!bo.launched) continue;
        const float w = float(30.0 * bo.width);
        for (int i = 0; i < bo.bolts; i++) teardrop(bo, bo.head - i * (bo.length + bo.gap), w);
        // the flat clouds (no 3D cloud layer): a glow of its colour where it comes out of them
        const double cf = cloudFlash(bo) * bo.cloudGlow;
        if (flatClouds && cf > 0.01) {
            const double at[3] = {bo.exitPos[0], bo.exitPos[1] + 20.0, bo.exitPos[2]};
            float cx[3];
            cam(at, cx);
            if (cx[2] < -1.f) {
                glow(cx, cx, float((top - base + 900.0) * (0.7 + 0.3 * cf)), rgba(bo.rgb, 170.0 * std::min(cf, 1.0)));
            }
        }
    }
    // the superlasers (their scene's frame: see Laser)
    const auto seg = [&](const double p[3], const double q[3], float wp, float wq, u32 col, int cell = kSolid) {
        float cp[3], cq[3];
        double ta = 0, tb = 1;
        if (!toCam(p, q, cp, cq, ta, tb)) return;
        strip(cp, cq, std::max(wp, widthAt(cp, 0.f)), std::max(wq, widthAt(cq, 0.f)), col, cell);
    };
    const auto dot = [&](const double p[3], float w, u32 col, int cell = kPuff) {
        float cp[3];
        cam(p, cp);
        if (cp[2] < -1.f) glow(cp, cp, std::max(w, widthAt(cp, 0.f) * 3.f), col, cell);
    };
    for (const Laser& l : s_lasers) {
        double s[3] = {l.s[0], l.s[1], l.s[2]};
        if (l.sky)  // (the dish moves with the camera, as the sky backdrop it is in: from this view's own eye)
            for (int k = 0; k < 3; k++) s[k] = double(eye[k]) + l.skyDir[k] * l.skyDist;
        LaserGeo g;
        if (!laserGeo(l, g, s)) continue;
        const double f = l.frame;
        const bool beamsOn = f < 146;
        // art: the scene's pictures carry their own colours (white vertices; a colour given tints them)
        const bool sa = l.art && artReady;
        const int tint = l.rgb == kDefaultRgb ? 0xFFFFFF : l.rgb;
        // every layer is its own colour: they add up (additive), so where they overlap only its strongest channel
        // saturates and the middle stays bright green, never white
        // the dish glow: grows from frame 105 for the rest of the shot, fades after 150 (linger)
        if (f >= 105) {
            const double grow = std::min(1.0, (f - 105) / 45.0), fade = f < 150 ? 1.0 : std::max(0.0, 1.0 - (f - 150) / std::max(l.linger * kLaserFps / l.pace, 1.0));
            if (fade > 0 && sa) {  // (the scene's pale sprites round the dish, on the beams' ends, and a green one)
                dot(s, float(g.ring * (1.2 + 2.0 * grow)), rgba(tint, 200.0 * fade), kArtGlowGreen);
                dot(s, float(g.ring * (0.6 + 1.2 * grow)), rgba(tint, 160.0 * fade), kArtGlow);
                for (int k = 0; k < 7; k++) {  // (one on the outer end of each of the seven beams, from when it pops in)
                    if (f < kTributaryPop[k]) continue;
                    const double a = 6.2831853 * k / 7.0;
                    double p[3];
                    for (int j = 0; j < 3; j++) p[j] = s[j] + (g.u[j] * std::cos(a) + g.v[j] * std::sin(a)) * g.ring - g.out[j] * g.ring * 0.2;
                    dot(p, float(g.ring * 0.5 * (0.4 + grow)), rgba(tint, 180.0 * fade), kArtGlow);
                }
            } else if (fade > 0) {
                dot(s, float(g.ring * (0.6 + 1.6 * grow)), rgba(l.rgb, 130.0 * fade));
                dot(s, float(g.ring * (0.3 + 0.8 * grow)), rgba(l.rgb, 110.0 * fade));
                for (int k = 0; k < 9; k++) {  // (the pale sprites round the dish)
                    const double a = 6.2831853 * k / 9.0 + 0.3;
                    double p[3];
                    for (int j = 0; j < 3; j++) p[j] = s[j] + (g.u[j] * std::cos(a) + g.v[j] * std::sin(a)) * g.ring * 0.8;
                    dot(p, float(g.ring * 0.35 * (0.4 + grow)), rgba(l.rgb, 100.0 * fade));
                }
            }
        }
        if (!beamsOn) continue;
        // the seven tributary beams, ring -> focus, each from its frame on
        for (int k = 0; k < 7; k++) {
            if (f < kTributaryPop[k]) continue;
            const double a = 6.2831853 * k / 7.0;
            double p[3];
            for (int j = 0; j < 3; j++) p[j] = s[j] + (g.u[j] * std::cos(a) + g.v[j] * std::sin(a)) * g.ring - g.out[j] * g.ring * 0.2;
            const float w = float(g.ring * 0.07);
            if (sa) {  // (the strip's glow is in the picture: wider than its core)
                seg(p, g.focus, w * 3.f, w * 2.f, rgba(tint, 255.0), kArtBeam);
                continue;
            }
            seg(p, g.focus, w, w * 0.6f, rgba(l.rgb, 255.0));
            seg(p, g.focus, w * 0.3f, w * 0.15f, rgba(l.rgb, 140.0));
        }
        // the focus where they meet: grows ~15 x over frames 121-122
        if (f >= 121) {
            const float fw = float(g.ring * (f < 122 ? 0.1 + 0.4 * (f - 121) : 0.5));
            if (sa) dot(g.focus, fw * 2.f, rgba(tint, 255.0), kArtGlow);
            else dot(g.focus, fw, rgba(l.rgb, 220.0));
        }
        // the main beam: reaches out over frames 130-135, then holds until it is cut off at 146
        if (f >= 130) {
            const double reach = std::min(1.0, (f - 130) / 5.0);
            double head[3];
            for (int j = 0; j < 3; j++) head[j] = g.focus[j] + g.bdir[j] * g.blen * reach;
            const float w = float(g.beam);
            if (sa) {  // (the scene's beam strip from the focus to the head; a glow on its head while it reaches out)
                seg(g.focus, head, w * 3.f, w * 3.f, rgba(tint, 255.0), kArtBeam);
                if (reach < 1.0) dot(head, w * 2.f, rgba(tint, 255.0), kArtGlow);
            } else if (l.boltBeam) {  // (fx.bolt's look: a solid rim of its colour, a white middle, a round head)
                seg(g.focus, head, w, w, rgba(l.rgb, 255.0));
                seg(g.focus, head, w * 0.5f, w * 0.5f, rgba(0xFFFFFF, 255.0));
                if (reach < 1.0) dot(head, w * 1.05f, rgba(l.rgb, 255.0)), dot(head, w * 0.6f, rgba(0xFFFFFF, 255.0));
            } else {
                seg(g.focus, head, w, w, rgba(l.rgb, 190.0));
                seg(g.focus, head, w * 0.6f, w * 0.6f, rgba(l.rgb, 130.0));
                seg(g.focus, head, w * 0.2f, w * 0.2f, rgba(l.rgb, 120.0));
            }
            if (reach >= 1.0) {
                if (sa) dot(l.e, float(g.beam * 6.0), rgba(tint, 255.0), kArtGlow);
                else dot(l.e, float(g.beam * 4.0), rgba(l.rgb, 200.0));
            }
        }
    }
    // the beams (fx.beam): ends found again as they are drawn (the ships have moved since the frame), then fx.bolt's
    // look (2026-12-18: a solid rim of its colour and a white middle); glow > 0: soft all through instead (layered
    // soft strips, colour and white middle included: no edge anywhere); round glows on the ends
    for (Beam& bm : s_beams) {
        const double al = beamAlpha(bm);
        if (al <= 0.004) continue;
        beamEndNow(bm.a), beamEndNow(bm.b);
        float cp[3], cq[3];
        double ta = 0, tb = 1;
        if (!toCam(bm.a.p, bm.b.p, cp, cq, ta, tb)) continue;
        const float w = float(bm.width), wa = widthAt(cp, w), wb = widthAt(cq, w);
        if (bm.glow > 0) {
            // soft all through (2026-12-18: no visible edge anywhere): layered soft strips, widest and faintest
            // first, then the colour and a white middle, each fading to nothing at its own sides
            strip(cp, cq, wa * 4.f, wb * 4.f, rgba(bm.rgb, 40.0 * bm.glow * al), kPuff, true);
            strip(cp, cq, wa * 2.5f, wb * 2.5f, rgba(bm.rgb, 60.0 * bm.glow * al), kPuff, true);
            strip(cp, cq, wa * 1.6f, wb * 1.6f, rgba(bm.rgb, 255.0 * al), kPuff, true);
            strip(cp, cq, wa * 1.6f, wb * 1.6f, rgba(bm.rgb, 255.0 * al), kPuff, true);
            if (bm.core > 0)
                strip(cp, cq, wa * float(bm.core) * 1.6f, wb * float(bm.core) * 1.6f, rgba(0xFFFFFF, 255.0 * al), kPuff, true);
        } else {
            strip(cp, cq, wa, wb, rgba(bm.rgb, 255.0 * al));
            if (bm.core > 0) strip(cp, cq, wa * float(bm.core), wb * float(bm.core), rgba(0xFFFFFF, 255.0 * al));
        }
        // bulges (part 2): soft swellings sliding from -> to, faded in and out at the ends
        if (bm.pulses >= 1) {
            double dir[3] = {bm.b.p[0] - bm.a.p[0], bm.b.p[1] - bm.a.p[1], bm.b.p[2] - bm.a.p[2]};
            const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (len > 1e-3) {
                for (double& v : dir) v /= len;
                const int n = int(bm.pulses);
                for (int i = 0; i < n; i++) {
                    const double u = std::fmod(bm.age * bm.pulseSpeed + double(i) / n, 1.0);
                    const double half = std::min(0.5 * bm.pulseSize * bm.width, 0.25 * len);
                    double p[3], q[3];
                    for (int k = 0; k < 3; k++) {
                        const double m = bm.a.p[k] + dir[k] * len * u;
                        p[k] = m - dir[k] * half, q[k] = m + dir[k] * half;
                    }
                    float c0[3], c1[3];
                    double t0 = 0, t1 = 1;
                    if (!toCam(p, q, c0, c1, t0, t1)) continue;
                    const double in = std::sin(3.14159265 * u);  // (nothing at the ends: no pop)
                    const float pw = widthAt(c0, float(bm.width));
                    glow(c0, c1, pw * 2.2f, rgba(bm.rgb, 230.0 * al * in));
                    glow(c0, c1, pw * 1.0f, rgba(0xFFFFFF, 160.0 * al * in));
                }
            }
        }
        // electric arcs (part 2; 2026-12-20: smaller and random all along, not a regular twist): short
        // jagged crackles scattered along the beam, each a few kinks long, at random angles round it, re-drawn ~20 times
        // a second. Camera space, from the drawn (clipped) part's `from` end, the first 400 kinks
        if (bm.swirl > 0) {
            float d[3] = {cq[0] - cp[0], cq[1] - cp[1], cq[2] - cp[2]};
            const float L = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (L > 1e-3f) {
                for (float& v : d) v /= L;
                const float mid[3] = {(cp[0] + cq[0]) * 0.5f, (cp[1] + cq[1]) * 0.5f, (cp[2] + cq[2]) * 0.5f};
                float e1[3] = {d[1] * mid[2] - d[2] * mid[1], d[2] * mid[0] - d[0] * mid[2], d[0] * mid[1] - d[1] * mid[0]};
                const float l1 = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
                if (l1 > 1e-6f) {
                    for (float& v : e1) v /= l1;
                    const float e2[3] = {d[1] * e1[2] - d[2] * e1[1], d[2] * e1[0] - d[0] * e1[2], d[0] * e1[1] - d[1] * e1[0]};
                    const float step = float(bm.swirlWave > 0 ? bm.swirlWave : 5.0 * bm.width);  // one kink
                    const int kinks = std::min(400, int(L / step));
                    const float r0 = float(bm.swirlRadius * bm.width);
                    const u32 tick = u32(bm.age * std::max(1.0, std::abs(bm.swirlSpin) * 2.2));  // (a new pattern ~20 x a second)
                    const auto hash = [](u32 x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return float(x & 0xFFFF) / 65535.f; };
                    const u32 seed = u32(bm.id) * 0x9E3779B9u ^ tick * 0x85EBCA6Bu;
                    // a kink's point: along the beam at j, out at a random angle and distance (0 .. r0)
                    const auto kink = [&](int j, u32 arc, float out[3]) {
                        const float th = 6.2831853f * hash(seed ^ u32(j) * 0xC2B2AE35u ^ arc);
                        const float r = r0 * (0.25f + 0.75f * hash(seed ^ u32(j) * 0x27D4EB2Fu ^ arc * 3u));
                        const float s0 = step * (float(j) + 0.6f * (hash(seed ^ u32(j) * 0x165667B1u) - 0.5f));
                        for (int k = 0; k < 3; k++) out[k] = cp[k] + d[k] * s0 + r * (std::cos(th) * e1[k] + std::sin(th) * e2[k]);
                    };
                    // arcs start at random kinks (about one in 3), 2-4 kinks long; more of them with swirl > 1
                    const float startOdds = std::clamp(0.22f * float(bm.swirl), 0.f, 0.9f);
                    for (int j = 0; j + 1 < kinks; j++) {
                        const u32 arc = u32(j) * 0x2545F491u;
                        if (hash(seed ^ arc ^ 0xA5A5A5u) > startOdds) continue;
                        const int len = 2 + int(hash(seed ^ arc ^ 0x5A5Au) * 3.f);
                        float prev[3];
                        kink(j, arc, prev);
                        for (int m = 1; m <= len && j + m < kinks; m++) {
                            float pnt[3];
                            kink(j + m, arc, pnt);
                            const float sw = widthAt(pnt, float(bm.width) * 0.12f);
                            const double a2 = std::min(255.0, 230.0 * al * (0.55 + 0.45 * hash(seed ^ arc ^ u32(m))));
                            strip(prev, pnt, sw * 3.f, sw * 3.f, rgba(bm.rgb, a2 * 0.55), kPuff, true);
                            strip(prev, pnt, sw, sw, rgba(0xFFE8E0, a2), kPuff, true);
                            for (int k = 0; k < 3; k++) prev[k] = pnt[k];
                        }
                    }
                }
            }
        }
        if (bm.caps <= 0) continue;
        for (const double* e : {bm.a.p, bm.b.p}) {
            float ce[3];
            cam(e, ce);
            if (ce[2] > -1.f) continue;
            const float we = widthAt(ce, w) * float(bm.caps);
            glow(ce, ce, we * 2.2f, rgba(bm.rgb, 200.0 * al));
            glow(ce, ce, we * 1.1f, rgba(0xFFFFFF, 220.0 * al));
        }
    }
    for (gfx::ParticleBatch* q : {&b, &art}) {
        if (q->rgba.empty()) continue;
        const u32 n = gfx::particleQueue(std::move(*q));
        wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
        wr32(0xCC008000, 0x7E000000u | gfx::kParticleMagic | n);
    }
}

}  // namespace rt::bigbolt

// ---- Lua: fx.bolt / bolt_stop / blast / beam, world.raycast, env.cloud_flash -----------------------------------------------------------------
namespace rt::lua::bigbolt {
namespace bb = rt::bigbolt;
namespace {
// a point: {x, y, z} or {x = , y = , z = }
bool pointOf(const sol::object& o, double out[3]) {
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    const sol::optional<double> x = t["x"], y = t["y"], z = t["z"], a = t[1], b = t[2], c = t[3];
    if (x && y && z) out[0] = *x, out[1] = *y, out[2] = *z;
    else if (a && b && c) out[0] = *a, out[1] = *b, out[2] = *c;
    else return false;
    return std::isfinite(out[0] + out[1] + out[2]);
}
// "#rrggbb" or 0xRRGGBB; false: neither
bool colourOf(const sol::object& o, int& rgb) {
    if (o.is<double>()) {
        const double v = o.as<double>();
        if (!(v >= 0 && v <= 0xFFFFFF)) return false;
        rgb = int(v);
        return true;
    }
    if (!o.is<std::string>()) return false;
    const std::string s = o.as<std::string>();
    if (s.size() != 7 || s[0] != '#' || s.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
    rgb = int(std::stoul(s.substr(1), nullptr, 16));
    return true;
}
double num(const sol::table& t, const char* key, double def, double lo, double hi) {
    const sol::optional<double> v = t[key];
    return v && std::isfinite(*v) ? std::clamp(*v, lo, hi) : def;
}
// a new thing in this mission (the mission changed since the last: the old ones go)
void sameMission() {
    const u32 craft = rd32(bb::kPlayerPtr);
    if (craft != bb::s_craft) bb::clear(), bb::s_craft = craft;
}
}  // namespace

void reset() { bb::clear(); }

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    // fx.bolt{...} -> id, or nil and why (big_bolt.h)
    ::rt::lua::apiTable(world.lua_state(), "fx")["bolt"] = [](sol::table o, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        if (bb::s_bolts.size() >= bb::kMaxBolts) return fail("96 bolts in the air already");
        bb::Bolt b;
        if (!pointOf(o["from"], b.s)) return fail("from = {x, y, z}");
        if (!pointOf(o["to"], b.e)) return fail("to = {x, y, z}");
        if (const sol::object c = o["colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, b.rgb)) return fail("colour is \"#rrggbb\" or 0xRRGGBB");
        b.width = num(o, "width", 1, 0.1, 10);
        b.length = num(o, "length", 600, 10, 30000) * std::sqrt(b.width);
        b.gap = b.length * 0.67;
        b.bolts = int(num(o, "bolts", 1, 1, 12));
        b.speed = num(o, "speed", 3000, 100, 60000);
        b.cloudGlow = num(o, "cloud_glow", 1, 0, 4);
        if (const sol::optional<bool> v = o["ground"]; v) b.ground = *v;
        if (const sol::optional<bool> v = o["light"]; v) b.light = *v;
        if (const sol::optional<sol::protected_function> f = o["on_hit"]; f) b.onHit = makeCallback(*f);
        sameMission();
        b.id = bb::s_nextId++;
        bb::s_bolts.push_back(std::move(b));
        return {sol::make_object(ts, bb::s_bolts.back().id), sol::make_object(ts, sol::lua_nil)};
    };
    // fx.bolt_stop([id]) -> true / false: gone at once (no on_hit)
    ::rt::lua::apiTable(world.lua_state(), "fx")["bolt_stop"] = [](sol::optional<int> id) {
        const size_t n = bb::s_bolts.size();
        std::erase_if(bb::s_bolts, [&](const bb::Bolt& b) { return !id || b.id == *id; });
        return bb::s_bolts.size() != n;
    };
    // fx.superlaser{from | sky, to | target, time, width, dish, face, up, beam, art, colour, sound, light, linger, on_hit, on_end} -> id, or nil and why
    // (sky: true, or {dir = {x, y, z}} / {yaw, pitch}, with distance: the dish is in the sky backdrop, a direction from the camera)
    ::rt::lua::apiTable(world.lua_state(), "fx")["superlaser"] = [](sol::table o, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        if (bb::s_lasers.size() >= bb::kMaxLasers) return fail("8 superlasers at once already");
        bb::Laser l;
        const sol::object skyO = o["sky"];
        if (skyO.is<sol::table>() || (skyO.is<bool>() && skyO.as<bool>())) {
            // the sky: a direction from the camera (sky.dir, sky.yaw / pitch, else from - the camera's eye now)
            double eye[3], d[3] = {};
            if (!bb::eyeNow(eye)) return fail("sky: no camera yet");
            const sol::table st = skyO.is<sol::table>() ? skyO.as<sol::table>() : sol::table();
            sol::optional<double> yaw, pitch;
            if (st.valid()) yaw = st.get<sol::optional<double>>("yaw"), pitch = st.get<sol::optional<double>>("pitch");
            if (st.valid() && pointOf(st["dir"], d)) {
                // (as given)
            } else if (yaw) {  // (degrees: yaw 0 looks along +z, 90 along +x; pitch up)
                const double y = *yaw * 3.14159265358979 / 180.0, q = (pitch ? *pitch : 0.0) * 3.14159265358979 / 180.0;
                d[0] = std::sin(y) * std::cos(q), d[1] = std::sin(q), d[2] = std::cos(y) * std::cos(q);
            } else if (double f[3]; pointOf(o["from"], f)) {
                for (int k = 0; k < 3; k++) d[k] = f[k] - eye[k];
            } else {
                return fail("sky: sky = {dir = {x, y, z}} or {yaw, pitch}, or from = {x, y, z}");
            }
            const double dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (!(dl > 1e-9) || !std::isfinite(dl)) return fail("sky: no direction");
            l.sky = true;
            l.skyDist = st.valid() ? num(st, "distance", 6000, 500, 20000) : 6000;
            for (int k = 0; k < 3; k++) l.skyDir[k] = d[k] / dl, l.s[k] = eye[k] + l.skyDir[k] * l.skyDist;
        } else if (!pointOf(o["from"], l.s)) {
            return fail("from = {x, y, z}");
        }
        if (const sol::optional<double> t = o["target"]; t) {
            const u32 obj = ::rt::worldspawn::anyObject(*t);
            if (!obj) return fail("target: no such object");
            l.target = pk32(obj + 0x14);
            for (u32 k = 0; k < 3; k++) l.e[k] = pkf(obj + 0xA8 + 4 * k);
        } else if (!pointOf(o["to"], l.e)) {
            return fail("to = {x, y, z} or target = handle");
        }
        bb::LaserGeo g;
        if (!bb::laserGeo(l, g)) return fail("from and to are the same point");
        if (const sol::object c = o["colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, l.rgb)) return fail("colour is \"#rrggbb\" or 0xRRGGBB");
        l.pace = num(o, "time", 1, 0.1, 20);
        l.width = num(o, "width", 1, 0.1, 20);
        l.dish = num(o, "dish", 1, 0.1, 20);
        if (double fc[3], uw[3]; pointOf(o["face"], fc)) {  // (the dish's plane: face, and up for its first beam)
            const double fl = std::sqrt(fc[0] * fc[0] + fc[1] * fc[1] + fc[2] * fc[2]);
            if (!(fl > 1e-9)) return fail("face: not a direction");
            for (double& x : fc) x /= fl;
            if (!pointOf(o["up"], uw)) uw[0] = 0, uw[1] = 1, uw[2] = 0;
            const double dd = uw[0] * fc[0] + uw[1] * fc[1] + uw[2] * fc[2];
            for (int k = 0; k < 3; k++) uw[k] -= fc[k] * dd;
            double ul = std::sqrt(uw[0] * uw[0] + uw[1] * uw[1] + uw[2] * uw[2]);
            if (!(ul > 1e-6)) return fail("up: along face");
            for (int k = 0; k < 3; k++) l.face[k] = fc[k], l.up[k] = uw[k] / ul;
            l.faced = true;
        }
        if (const sol::optional<std::string> bs = o["beam"]; bs) {
            if (*bs == "bolt") l.boltBeam = true;
            else if (*bs != "glow") return fail("beam is \"glow\" or \"bolt\"");
        }
        if (const sol::optional<std::string> as = o["art"]; as) {
            if (*as == "cutscene") l.art = true, bb::artRequest();
            else if (*as != "plain") return fail("art is \"plain\" or \"cutscene\"");
        }
        l.linger = num(o, "linger", 0, 0, 30);
        if (const sol::optional<bool> v = o["sound"]; v) l.sound = *v;
        if (const sol::optional<bool> v = o["light"]; v) l.light = *v;
        if (const sol::optional<sol::protected_function> f = o["on_hit"]; f) l.onHit = makeCallback(*f);
        if (const sol::optional<sol::protected_function> f = o["on_end"]; f) l.onEnd = makeCallback(*f);
        sameMission();
        l.id = bb::s_nextId++;
        bb::s_lasers.push_back(std::move(l));
        return {sol::make_object(ts, bb::s_lasers.back().id), sol::make_object(ts, sol::lua_nil)};
    };
    // fx.superlaser_stop([id]) -> true / false: gone at once (no on_hit, no on_end)
    ::rt::lua::apiTable(world.lua_state(), "fx")["superlaser_stop"] = [](sol::optional<int> id) {
        const size_t n = bb::s_lasers.size();
        std::erase_if(bb::s_lasers, [&](const bb::Laser& l) { return !id || l.id == *id; });
        return bb::s_lasers.size() != n;
    };
    // fx.blast{x, y, z, radius, damage, owner, hurt_player} -> true, or false and why (next frame)
    ::rt::lua::apiTable(world.lua_state(), "fx")["blast"] = [](sol::table o) -> std::tuple<bool, std::string> {
        if (bb::s_blasts.size() >= bb::kMaxBlasts) return {false, "32 blasts waiting already"};
        bb::Blast bl;
        const sol::optional<double> x = o["x"], y = o["y"], z = o["z"];
        if (!x || !y || !z || !std::isfinite(*x + *y + *z)) return {false, "x, y, z: where"};
        bl.pos[0] = *x, bl.pos[1] = *y, bl.pos[2] = *z;
        bl.radius = num(o, "radius", 200, 1, 5000);
        bl.damage = num(o, "damage", 400, 0, 100000);
        if (const sol::optional<double> h = o["owner"]; h) bl.owner = u32(int64_t(*h));
        if (const sol::optional<bool> v = o["hurt_player"]; v) bl.hurtPlayer = *v;
        sameMission();
        bb::s_blasts.push_back(bl);
        return {true, ""};
    };
    // ---- fx.beam (2026-12-18): a straight beam Lua drives; ends are points or ride objects (big_bolt.h) ----
    // an end: {x, y, z} / {x =, y =, z =}, or {attach = handle [, offset = {right, up, forward}]}
    const auto endOf = [](const sol::object& o, bb::BeamEnd& e) -> bool {
        if (!o.is<sol::table>()) return false;
        const sol::table t = o.as<sol::table>();
        if (const sol::optional<double> h = t["attach"]; h) {
            if (!::rt::worldspawn::anyObject(*h)) return false;
            e.hd = *h;
            double off[3] = {0, 0, 0};
            if (const sol::object oo = t["offset"]; oo.valid() && oo != sol::lua_nil && !pointOf(oo, off)) return false;
            for (int k = 0; k < 3; k++) e.off[k] = off[k];
            return bb::beamEndNow(e);
        }
        e.hd = 0;
        return pointOf(o, e.p);
    };
    // the look and time fields fx.beam and fx.beam_set share; "" or why
    const auto lookOf = [](const sol::table& o, bb::Beam& b) -> std::string {
        if (const sol::object c = o["colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, b.rgb)) return "colour is \"#rrggbb\" or 0xRRGGBB";
        b.width = num(o, "width", b.width, 0.05, 2000);
        b.core = num(o, "core", b.core, 0, 1);
        b.glow = num(o, "glow", b.glow, 0, 4);
        b.alpha = num(o, "alpha", b.alpha, 0, 1);
        b.caps = num(o, "caps", b.caps, 0, 10);
        b.fade = num(o, "fade", b.fade, 0, 30);
        if (const sol::optional<bool> v = o["light"]; v) b.light = *v;
        b.pulses = std::floor(num(o, "pulses", b.pulses, 0, 16));
        b.pulseSpeed = num(o, "pulse_speed", b.pulseSpeed, 0, 20);
        b.pulseSize = num(o, "pulse_size", b.pulseSize, 0.5, 40);
        b.swirl = num(o, "swirl", b.swirl, 0, 4);
        b.swirlWave = num(o, "swirl_wave", b.swirlWave, 0, 5000);
        b.swirlSpin = num(o, "swirl_spin", b.swirlSpin, 0.5, 60);
        b.swirlRadius = num(o, "swirl_radius", b.swirlRadius, 0.2, 10);
        if (const sol::optional<double> t = o["time"]; t && std::isfinite(*t)) b.time = *t <= 0 ? -1.0 : std::min(*t, 3600.0), b.age = 0;
        return "";
    };
    // fx.beam{from, to, width, colour, core, glow, alpha, caps, light, time, fade, pulses, pulse_speed, pulse_size,
    //         swirl, swirl_wave, swirl_spin, swirl_radius} -> id, or nil and why
    ::rt::lua::apiTable(world.lua_state(), "fx")["beam"] = [endOf, lookOf](sol::table o, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        if (bb::s_beams.size() >= bb::kMaxBeams) return fail("64 beams already");
        bb::Beam b;
        if (!endOf(o["from"], b.a)) return fail("from = {x, y, z} or {attach = handle, offset = {x, y, z}} (an object that is there)");
        if (!endOf(o["to"], b.b)) return fail("to = {x, y, z} or {attach = handle, offset = {x, y, z}} (an object that is there)");
        if (const std::string why = lookOf(o, b); !why.empty()) return fail(why);
        sameMission();
        b.id = bb::s_nextId++;
        bb::s_beams.push_back(b);
        return {sol::make_object(ts, b.id), sol::make_object(ts, sol::lua_nil)};
    };
    // fx.beam_set(id, {from, to, width, colour, core, glow, alpha, caps, light, time, fade}) -> true, or false and why
    ::rt::lua::apiTable(world.lua_state(), "fx")["beam_set"] = [endOf, lookOf](int id, sol::table o) -> std::tuple<bool, std::string> {
        for (bb::Beam& b : bb::s_beams) {
            if (b.id != id) continue;
            if (b.fading) return {false, "it is fading out"};
            bb::Beam n = b;
            if (const sol::object f = o["from"]; f.valid() && f != sol::lua_nil && !endOf(f, n.a)) return {false, "from = {x, y, z} or {attach = handle, offset = {x, y, z}}"};
            if (const sol::object t = o["to"]; t.valid() && t != sol::lua_nil && !endOf(t, n.b)) return {false, "to = {x, y, z} or {attach = handle, offset = {x, y, z}}"};
            if (const std::string why = lookOf(o, n); !why.empty()) return {false, why};
            b = n;
            return {true, ""};
        }
        return {false, "no such beam"};
    };
    // fx.beam_stop([id [, fade]]) -> true / false: fades out over fade s (default its own fade; 0 at once); no id: all
    ::rt::lua::apiTable(world.lua_state(), "fx")["beam_stop"] = [](sol::optional<int> id, sol::optional<double> fade) {
        bool any = false;
        for (bb::Beam& b : bb::s_beams)
            if (!id || b.id == *id) bb::beamFadeOut(b, fade && std::isfinite(*fade) ? *fade : b.fade), any = true;
        return any;
    };
    // fx.beams() -> { {id, from = {x, y, z}, to = {x, y, z}, fading}, ... }
    ::rt::lua::apiTable(world.lua_state(), "fx")["beams"] = [](sol::this_state ts) {
        sol::state_view L(ts);
        sol::table out = L.create_table();
        int i = 1;
        for (const bb::Beam& b : bb::s_beams)
            out[i++] = L.create_table_with("id", b.id, "from", L.create_table_with(1, b.a.p[0], 2, b.a.p[1], 3, b.a.p[2]),
                                           "to", L.create_table_with(1, b.b.p[0], 2, b.b.p[1], 3, b.b.p[2]), "fading", b.fading);
        return out;
    };
    // world.raycast{from, to | dir + range, objects = true, ground = true, ignore = {handles}, ignore_player = true}
    // (or world.raycast(from, to)) -> {x, y, z, nx, ny, nz, distance, kind, handle} at the first thing the line meets,
    // or nil. The game's own test, CollisionSweep 0x7FCACD0C through its CollisionRay 0x7FCACF80 wrapper, as a laser bolt
    // asks it (flags 2 objects + 4 / 8 world shapes, the bolts' category list r2 - 0x6684), so the hook's solid placed models,
    // sprite tree trunks, SOLID shields and a custom level's water count too. kind: "ground", "water" or "object"
    // (handle: its game handle). Any time Lua runs on the game thread (worldspawn::luaCtx).
    world["raycast"] = [](sol::object a, sol::object bo, sol::this_state ts) -> sol::object {
        sol::state_view L(ts);
        const auto none = [&]() { return sol::make_object(ts, sol::lua_nil); };
        double p0[3], p1[3];
        bool objects = true, ground = true, ignorePlayer = true;
        std::vector<u32> ignore;
        if (pointOf(a, p0) && pointOf(bo, p1)) {
            // (two points)
        } else if (a.is<sol::table>()) {
            const sol::table o = a.as<sol::table>();
            if (!pointOf(o["from"], p0)) return none();
            if (!pointOf(o["to"], p1)) {
                double d[3];
                if (!pointOf(o["dir"], d)) return none();
                const double dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (!(dl > 1e-9)) return none();
                const double range = num(o, "range", 5000, 1, 100000);
                for (int k = 0; k < 3; k++) p1[k] = p0[k] + d[k] / dl * range;
            }
            if (const sol::optional<bool> v = o["objects"]; v) objects = *v;
            if (const sol::optional<bool> v = o["ground"]; v) ground = *v;
            if (const sol::optional<bool> v = o["ignore_player"]; v) ignorePlayer = *v;
            if (const sol::optional<sol::table> ig = o["ignore"]; ig)
                for (const auto& kv : *ig)
                    if (kv.second.is<double>() && ignore.size() < 16)
                        if (const u32 obj = ::rt::worldspawn::anyObject(kv.second.as<double>())) ignore.push_back(pk32(obj + 0x14));
        } else {
            return none();
        }
        if (!objects && !ground) return none();
        const double d[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!(len > 1e-3) || !std::isfinite(len) || !std::isfinite(p0[0] + p0[1] + p0[2])) return none();
        if (ignorePlayer)
            if (const u32 craft = rd32(bb::kPlayerPtr); guestPtr(craft) && ignore.size() < 16) ignore.push_back(pk32(craft + 0x14));
        Ctx& c = ::rt::worldspawn::luaCtx();
        // our data below the caller's stack (the callee's frame starts 0x200 under it): start, dir, record, handles
        const u32 base = (c.r[1] - 0x400u) & ~0xFu;
        const u32 start = base, dir = base + 0x10, rec = base + 0x20, list = base + 0x80;
        for (u32 k = 0; k < 3; k++) wrf(start + 4 * k, p0[k]), wrf(dir + 4 * k, d[k] / len);
        for (u32 i = 0; i < 0x60; i += 4) wr32(rec + i, 0);
        for (size_t i = 0; i < ignore.size(); i++) wr32(list + 4 * u32(i), ignore[i]);
        // ground: 0x4 + 0x8, both world-shape handlers. 0x4 is the levels' heightmap ground (the test a laser bolt makes
        // once on its first frame, LaserBoltFirstFrame? 7FC6DD2C -> 7FCACFA4 flags 4); 0x8 alone found only water and
        // world dummies (2026-12-20: the focus cannon's beam went through Kothlis' ground)
        const u32 flags = (objects ? 0x2u : 0u) | (ground ? 0xCu : 0u);
        const u32 hit = ::rt::control::guestCall(c, gfn::CollisionRay, {start, dir, flags, rec, c.r[2] - 0x6684u, 1u, list, u32(ignore.size())},
                                                 {len}, base);
        if ((hit & 0xFF) == 0) return none();
        double pt[3], nr[3];
        for (u32 k = 0; k < 3; k++) pt[k] = pkf(rec + 4 * k), nr[k] = pkf(rec + 0x24 + 4 * k);
        if (!std::isfinite(pt[0] + pt[1] + pt[2])) return none();
        const u32 kind = pk32(rec + 0x50), surface = pk32(rec + 0x4C);
        sol::table out = L.create_table_with("x", pt[0], "y", pt[1], "z", pt[2], "nx", nr[0], "ny", nr[1], "nz", nr[2],
                                             "distance", double(pkf(rec + 0x40)));
        if (kind == 1) {
            out["kind"] = surface == 4 ? "water" : "ground";
        } else {
            out["kind"] = "object";
            out["handle"] = double(pk32(rec + 0x58));
        }
        return sol::object(out);
    };
    sol::object eo = lua["env"];
    sol::table env = eo.is<sol::table>() ? eo.as<sol::table>() : lua.create_named_table("env");
    // env.cloud_flash{x, y, z, radius, colour, brightness, time} -> true, or false and why
    env["cloud_flash"] = [](sol::table o) -> std::tuple<bool, std::string> {
        if (bb::s_flashes.size() >= bb::kMaxFlashes) return {false, "32 flashes already"};
        bb::Flash f;
        const sol::optional<double> x = o["x"], y = o["y"], z = o["z"];
        if (!x || !y || !z || !std::isfinite(*x + *y + *z)) return {false, "x, y, z: where"};
        f.pos[0] = float(*x), f.pos[1] = float(*y), f.pos[2] = float(*z);
        int rgb = 0xFFFFFF;
        if (const sol::object c = o["colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, rgb)) return {false, "colour is \"#rrggbb\" or 0xRRGGBB"};
        bb::rgbOf(rgb, f.rgb);
        f.radius = float(num(o, "radius", 1500, 10, 20000));
        f.brightness = float(num(o, "brightness", 6, 0, 50));
        f.time = num(o, "time", 0.6, 0.05, 30);
        sameMission();
        bb::s_flashes.push_back(f);
        return {true, ""};
    };
}

}  // namespace rt::lua::bigbolt
