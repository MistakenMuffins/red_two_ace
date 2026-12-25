// Our own ground for custom levels (terrain.h). Terrain rebuild steps T1 (plain shaded ground) and T2 (the game's
// layer textures).
#include "terrain.h"
#include "control.h"
#include "ship_nodes.h"

#include "custom_level.h"
#include "effects.h"
#include "environment.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "hi_detail.h"
#include "level_assets.h"
#include "lighting.h"
#include "lua_core.h"
#include "model_look.h"
#include "model_nodes.h"
#include "play_mode.h"
#include "runtime.h"
#include "scorch.h"
#include "weather.h"
#include "world_spawn.h"
#include "gfx/gx_bridge.h"
#include "gfx/tex_dump.h"

#include <nlohmann/json.hpp>
#include <png.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rt::terrain {
namespace {

constexpr gaddr::GameAddr kState = gaddr::kHeightTerrainState;  // +0 map count, +4 the 0x4D4-byte map headers
constexpr u32 kHeaderSize = 0x4D4;
constexpr gaddr::GameAddr kColorScale{0x80095FC0u};  // (r13 - 0x4DE0) the colour map's repeat, set by HeightTerrainInit from the level
// the near-ground extras (TevTerrainLightSetup? 0x7FD2F96C; r13 = 0x8009ADA0)
constexpr gaddr::GameAddr kDetailScale{0x80095FB8u};  // (r13 - 0x4DE8) the detail texture's repeat x 1/128 per model unit
constexpr gaddr::GameAddr kBumpScale{0x80095FBCu};    // (r13 - 0x4DE4) the normal matrix's scale (x HeightTerrainBumpScale)
constexpr gaddr::GameAddr kCloudScale{0x80093D88u};   // (r13 - 0x7018) the cloud texture's repeat / 128 (v: x [+4] as well)
constexpr gaddr::GameAddr kCloudSpeed{0x80093D90u};   // (r13 - 0x7010, - 0x700C) its scroll per frame time, u and v
constexpr gaddr::GameAddr kCloudOffset{0x800961D8u};  // (r13 - 0x4BC8, - 0x4BC4) its scroll now, u and v
constexpr gaddr::GameAddr kFrameTime{0x7FDE8288u};    // the frame time the game scrolls the clouds by (0x7FDF0000 - 0x8000 + 0x288)
constexpr gaddr::GameAddr kBumpLight7{0x80096191u};   // (r13 - 0x4C0F) byte: with [kBumpLight7Mode] == 1 the bump light is
constexpr gaddr::GameAddr kBumpLight7Mode{0x8009619Cu};  // light 7 at kBumpLight7Pos (view space), else light 0 (the sun)
constexpr gaddr::GameAddr kBumpLight7Pos{0x7FE05E60u};   // (TevTerrainBumpLight? 0x7FD2DB6C, TerrainBumpLight7Load? 0x7FD2DBAC)
constexpr gaddr::GameAddr kSunPtr{0x800961A0u};  // (r13 - 0x4C00) -> the level's sun (a 0x2C-byte light record, 0x7FE05E78 table):
                                     // +0x10 its world direction, +0x1C the same in view space (7FD2DE44, per camera)

Mode s_mode = Mode::Own;
Look s_look;
u32 s_chunksDrawn = 0;

// guest RAM: the game's code and data from 0x7E000000, MEM1 and the heap extension (runtime.h kGuestRamEnd)
bool guestAddr(u32 p) { return p >= 0x7E000000u && p < kGuestRamEnd; }

// The first map's header, or 0 (no heightmap: patch-terrain hosts such as Endurance)
u32 firstHeader() {
    if (rd32(kState) == 0) return 0;
    const u32 h = rd32(kState + 4);
    return guestPtr(h) ? h : 0;
}

// ---- the heights, built once per map ---------------------------------------------------------------------------
struct Built {
    u32 header = 0, dense = 0, tilesX = 0, tilesZ = 0;  // the key: a new map (or a reload) builds again
    std::string level;
    std::shared_ptr<const gfx::TerrainHeights> heights;
    std::shared_ptr<const gfx::TerrainSurface> surface;  // null: none found (the plain colour)
    std::shared_ptr<const gfx::PlanetMap> planetMap;     // the shader planet's colours (null: the plain colour)
    std::vector<float> chunkMin, chunkMax;  // per 64-cell chunk: its height range (culling, LOD, skirts)
    float edgeMin = 0, edgeMax = 0;         // the height range along the map's edges (the ground past them)
    u32 chunksX = 0, chunksZ = 0;
    float origin[3] = {};
    float cellX = 16.f, cellZ = 16.f;
};
Built s_built;
// another map's ground look (setGroundMap): build() uses it instead of the host's own textures while it fits the tiles
std::shared_ptr<const gfx::TerrainSurface> s_mapSurface;
u32 s_mapHeader = 0;      // the map it was made for, and in which level (another level starts with its own look)
std::string s_mapLevel;
int s_hostLevel = -1;  // the custom level's host (prepareGround): its own look needs no disc read
int s_groundMap = kGroundMapOwn;  // the map whose look our ground has (setGroundMap), kGroundMapOwn: the host's
// the look being read on a worker thread: the newest request wins (s_mapGen), older results are dropped
std::mutex s_mapMu;
u64 s_mapGen = 0;
u32 s_reshapedHeader = 0;  // the map whose shape isn't its own (its baked shadow is not drawn), 0 none
void paintChanged(bool painted);  // (the paint section: the game's samples changed; painted: by the paint window)
void outerReapply(u32 hdr, bool newBase);  // (the outer mountains section: the samples were rewritten; newBase: outside too)
bool s_keepLook = false;  // build(): keep the built look (textures, planet colours): a paint stroke changed only heights
// (the own ground textures section, below: the map's look with the level's PNG layers and texture paint over it)
std::shared_ptr<const gfx::TerrainSurface> dressFull(const std::shared_ptr<const gfx::TerrainSurface>& base);
void texTick();
SunInfo s_sun;  // last view's
PlanetInfo s_planet;  // last view's (planet())
double s_planetAt = 0;
bool s_planetView = false;      // last view: the shader planet instead of the ground (planetView())
double s_planetViewAt = 0;
float s_planetHideUnder = 0.f;  // in the planet view, objects under this height aren't drawn (hiddenUnderPlanet())
float s_planetBand = 0.f;       // last view: how far through the ground's fade (planetBand())
double s_planetBandAt = 0;
double s_planetOverlaidAt = -1;  // queueFrame: the planet last laid over the ground (planetOverlaid())

double nowSec() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::string s_texNote;  // what the last texture read found (terrain.info().textures; the same lines go to the log)

// A texture-read line: to debug\lua.log (and the session log) and to s_texNote (one line each)
void texNote(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    lua::log("terrain: %s", buf);
    if (!s_texNote.empty()) s_texNote += "\n";
    s_texNote += buf;
}
u64 s_version = 0;

// ---- the textures, read once per map ----------------------------------------------------------------------------
// HeightTerrainLoadLayers (0x7FD8AD84) leaves them in the terrain state: +0x84 the cut-out layer (the layer record's
// +0x1B flag; -1: none), +0xA8 MetaInfo (u32 per tile), +0xB0 Data_0 (the masks), +0xB4 MixInfo (count, then per
// mask its offset into Data_0; bit 31 = a double mask), +0xC4 the number of distinct textures, +0xC8 + layer: the
// layer's texture, +0xE8 their GXTexObjs (0x20 each: image0 at +8, image3 at +0xC), +0xEC per layer its 2 x 4 texture
// matrix (one more after them: the mask's, rewritten per tile by HeightTerrainTile? 0x7FCC068C).
// HeightTerrainMaterialSet (0x7FCC54E0) blends a tile's layers by its mask m (TEV): 1 layer: L0; 2: L0 * m.i +
// L1 * (1 - m.a); 3: L0 * m.i + L1 * m.a + L2 * (1 - m.i - m.a). Masks: GX I4 (single) or IA4 (double), 32 x 32, mips
// after; the mask's texel centres sit on the tile's corners (u = (0.96875 * x + 2) / 128 over the tile's 128 model
// units).
constexpr u32 kMaxTexSize = 1024;

u32 expand4(u32 v) { return v * 17; }
u32 expand5(u32 v) { return (v << 3) | (v >> 2); }
u32 expand6(u32 v) { return (v << 2) | (v >> 4); }
u32 expand3(u32 v) { return (v << 5) | (v << 2) | (v >> 1); }

// A GX texture's bytes for level 0 (tiled formats round up to whole blocks); 0: a format we don't read
u32 gxTexBytes(u32 fmt, u32 w, u32 h) {
    u32 bw, bh, bytes;
    switch (fmt) {
    case 0x0: case 0xE: bw = 8, bh = 8, bytes = 32; break;   // I4, CMPR
    case 0x1: case 0x2: bw = 8, bh = 4, bytes = 32; break;   // I8, IA4
    case 0x3: case 0x4: case 0x5: bw = 4, bh = 4, bytes = 32; break;  // IA8, RGB565, RGB5A3
    case 0x6: bw = 4, bh = 4, bytes = 64; break;             // RGBA8
    default: return 0;
    }
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bytes;
}

// Decodes a GX texture's level 0 to RGBA8 (row by row). False: a format we don't read.
bool gxDecode(u32 fmt, u32 w, u32 h, const u8* src, std::vector<u8>& out) {
    out.assign(size_t(w) * h * 4, 255);
    auto put = [&](u32 x, u32 y, u32 r, u32 g, u32 b, u32 a) {
        if (x >= w || y >= h) return;
        u8* d = &out[(size_t(y) * w + x) * 4];
        d[0] = u8(r), d[1] = u8(g), d[2] = u8(b), d[3] = u8(a);
    };
    auto be16 = [](const u8* p) { return u32(p[0]) << 8 | p[1]; };
    switch (fmt) {
    case 0x0:  // I4: 8 x 8 blocks, a nibble each, high first
        for (u32 by = 0; by < h; by += 8)
            for (u32 bx = 0; bx < w; bx += 8, src += 32)
                for (u32 i = 0; i < 64; i++) {
                    const u32 v = expand4(i & 1 ? src[i / 2] & 15 : src[i / 2] >> 4);
                    put(bx + i % 8, by + i / 8, v, v, v, v);
                }
        return true;
    case 0x1:  // I8: 8 x 4
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 8, src += 32)
                for (u32 i = 0; i < 32; i++) put(bx + i % 8, by + i / 8, src[i], src[i], src[i], src[i]);
        return true;
    case 0x2:  // IA4: 8 x 4, alpha in the high nibble
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 8, src += 32)
                for (u32 i = 0; i < 32; i++) {
                    const u32 v = expand4(src[i] & 15);
                    put(bx + i % 8, by + i / 8, v, v, v, expand4(src[i] >> 4));
                }
        return true;
    case 0x3:  // IA8: 4 x 4, alpha first
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 4, src += 32)
                for (u32 i = 0; i < 16; i++) put(bx + i % 4, by + i / 4, src[2 * i + 1], src[2 * i + 1], src[2 * i + 1], src[2 * i]);
        return true;
    case 0x4:  // RGB565: 4 x 4
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 4, src += 32)
                for (u32 i = 0; i < 16; i++) {
                    const u32 c = be16(src + 2 * i);
                    put(bx + i % 4, by + i / 4, expand5(c >> 11), expand6((c >> 5) & 63), expand5(c & 31), 255);
                }
        return true;
    case 0x5:  // RGB5A3: 4 x 4; top bit set: RGB555, else ARGB3444
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 4, src += 32)
                for (u32 i = 0; i < 16; i++) {
                    const u32 c = be16(src + 2 * i);
                    if (c & 0x8000)
                        put(bx + i % 4, by + i / 4, expand5((c >> 10) & 31), expand5((c >> 5) & 31), expand5(c & 31), 255);
                    else
                        put(bx + i % 4, by + i / 4, expand4((c >> 8) & 15), expand4((c >> 4) & 15), expand4(c & 15),
                            expand3((c >> 12) & 7));
                }
        return true;
    case 0x6:  // RGBA8: 4 x 4, AR pairs then GB pairs
        for (u32 by = 0; by < h; by += 4)
            for (u32 bx = 0; bx < w; bx += 4, src += 64)
                for (u32 i = 0; i < 16; i++)
                    put(bx + i % 4, by + i / 4, src[2 * i + 1], src[32 + 2 * i], src[32 + 2 * i + 1], src[2 * i]);
        return true;
    case 0xE:  // CMPR: 8 x 8 blocks of four 4 x 4 DXT1-style sub-blocks (big-endian colours, indices high bits first)
        for (u32 by = 0; by < h; by += 8)
            for (u32 bx = 0; bx < w; bx += 8)
                for (u32 sb = 0; sb < 4; sb++, src += 8) {
                    const u32 c0 = be16(src), c1 = be16(src + 2);
                    u32 pal[4][4];
                    auto rgb = [](u32 c, u32* o) { o[0] = expand5(c >> 11), o[1] = expand6((c >> 5) & 63), o[2] = expand5(c & 31), o[3] = 255; };
                    rgb(c0, pal[0]);
                    rgb(c1, pal[1]);
                    for (int k = 0; k < 3; k++) {
                        if (c0 > c1) {
                            pal[2][k] = (pal[0][k] * 5 + pal[1][k] * 3) / 8;
                            pal[3][k] = (pal[0][k] * 3 + pal[1][k] * 5) / 8;
                        } else {
                            pal[2][k] = (pal[0][k] + pal[1][k]) / 2;
                            pal[3][k] = pal[2][k];
                        }
                    }
                    pal[2][3] = 255;
                    pal[3][3] = c0 > c1 ? 255 : 0;
                    const u32 ox = bx + (sb & 1) * 4, oy = by + (sb >> 1) * 4;
                    for (u32 y = 0; y < 4; y++)
                        for (u32 x = 0; x < 4; x++) {
                            const u32 idx = (src[4 + y] >> (6 - 2 * x)) & 3;
                            put(ox + x, oy + y, pal[idx][0], pal[idx][1], pal[idx][2], pal[idx][3]);
                        }
                }
        return true;
    default: return false;
    }
}

// Bilinear resample (wrapping: the layers repeat) of an RGBA8 image to w x h
std::vector<u8> resample(const std::vector<u8>& src, u32 sw, u32 sh, u32 w, u32 h) {
    if (sw == w && sh == h) return src;
    std::vector<u8> out(size_t(w) * h * 4);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            const float fx = (float(x) + 0.5f) * float(sw) / float(w) - 0.5f, fy = (float(y) + 0.5f) * float(sh) / float(h) - 0.5f;
            const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
            const float ax = fx - float(x0), ay = fy - float(y0);
            auto at = [&](int xx, int yy, int c) {
                xx = ((xx % int(sw)) + int(sw)) % int(sw), yy = ((yy % int(sh)) + int(sh)) % int(sh);
                return float(src[(size_t(yy) * sw + xx) * 4 + c]);
            };
            for (int c = 0; c < 4; c++) {
                const float v = (at(x0, y0, c) * (1 - ax) + at(x0 + 1, y0, c) * ax) * (1 - ay) +
                                (at(x0, y0 + 1, c) * (1 - ax) + at(x0 + 1, y0 + 1, c) * ax) * ay;
                out[(size_t(y) * w + x) * 4 + c] = u8(std::clamp(v + 0.5f, 0.f, 255.f));
            }
        }
    return out;
}

u32 mipCount(u32 w, u32 h) {
    u32 n = 1;
    for (u32 m = std::max(w, h); m > 1; m >>= 1) n++;
    return n;
}

// Appends an RGBA8 image and its box-filtered mips (mips levels in all) to out
void appendMips(std::vector<u8> lvl, u32 w, u32 h, u32 mips, std::vector<u8>& out) {
    for (u32 m = 0; m < mips; m++) {
        out.insert(out.end(), lvl.begin(), lvl.end());
        if (m + 1 == mips) break;
        const u32 nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        std::vector<u8> next(size_t(nw) * nh * 4);
        for (u32 y = 0; y < nh; y++)
            for (u32 x = 0; x < nw; x++)
                for (u32 c = 0; c < 4; c++) {
                    const u32 x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                    const u32 y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                    next[(size_t(y) * nw + x) * 4 + c] =
                        u8((lvl[(size_t(y0) * w + x0) * 4 + c] + lvl[(size_t(y0) * w + x1) * 4 + c] +
                            lvl[(size_t(y1) * w + x0) * 4 + c] + lvl[(size_t(y1) * w + x1) * 4 + c] + 2) / 4);
                }
        lvl = std::move(next);
        w = nw, h = nh;
    }
}

// Decodes a GXTexObj's level 0 (image0 at +8, image3 at +0xC) to RGBA8. False: not readable.
bool readTexObj(u32 obj, std::vector<u8>& rgba, u32& w, u32& h, u32& fmt, u32& addr) {
    const u32 image0 = rd32(obj + 8), image3 = rd32(obj + 0xC);
    w = (image0 & 0x3FF) + 1, h = ((image0 >> 10) & 0x3FF) + 1, fmt = (image0 >> 20) & 0xF;
    addr = (image3 & 0xFFFFFF) << 5;
    const u32 bytes = gxTexBytes(fmt, w, h);
    const u8* data = bytes ? physPtr(addr, bytes) : nullptr;
    return data && gxDecode(fmt, w, h, data, rgba);
}

std::shared_ptr<const gfx::TerrainSurface> buildSurface(u32 hdr, u32 tilesX, u32 tilesZ) {
    const u32 st = kState;
    s_texNote.clear();
    const u32 layers = std::min<u32>(rd16(hdr + 0x47C), 16);
    const u32 unique = rd32(st + 0xC4);
    const u32 texObjs = rd32(st + 0xE8), mtx = rd32(st + 0xEC), meta = rd32(st + 0xA8);
    if (!layers || !unique || unique > 16 || !guestPtr(texObjs) || !guestPtr(mtx) || !guestPtr(meta)) {
        texNote("no layer textures (layers %u, textures %u): plain ground", layers, unique);
        return nullptr;
    }
    auto sf = std::make_shared<gfx::TerrainSurface>();
    // the layer textures, decoded, at the largest size among them
    std::vector<std::vector<u8>> imgs(unique);
    std::vector<u32> ws(unique), hs(unique);
    u32 W = 1, H = 1;
    for (u32 i = 0; i < unique; i++) {
        u32 w, h, fmt, addr;
        if (!readTexObj(texObjs + 0x20 * i, imgs[i], w, h, fmt, addr)) {
            texNote("layer texture %u: format %u %ux%u at %06X not readable: grey", i, fmt, w, h, addr);
            imgs[i].assign(4 * 4 * 4, 128);
            ws[i] = hs[i] = 4;
            continue;
        }
        ws[i] = w, hs[i] = h;
        W = std::max(W, std::min(w, kMaxTexSize)), H = std::max(H, std::min(h, kMaxTexSize));
    }
    sf->texW = W, sf->texH = H, sf->texLayers = unique;
    sf->texMips = mipCount(W, H);
    for (u32 i = 0; i < unique; i++) appendMips(resample(imgs[i], ws[i], hs[i], W, H), W, H, sf->texMips, sf->texels);
    // per layer: its matrix and texture
    for (u32 l = 0; l < layers; l++) {
        for (u32 k = 0; k < 8; k++) sf->layerMtx[l][k] = rdf(mtx + 0x20 * l + 4 * k);
        sf->layerTex[l] = std::min<u32>(rd8(st + 0xC8 + l), unique - 1);
    }
    const s32 cut = s32(rd32(st + 0x84));
    sf->cutout = cut >= 0 && u32(cut) < layers ? cut : -1;
    // per tile: its MetaInfo word
    sf->tilesX = tilesX, sf->tilesZ = tilesZ;
    sf->tiles.resize(size_t(tilesX) * tilesZ);
    for (size_t t = 0; t < sf->tiles.size(); t++) sf->tiles[t] = rd32(meta + 4 * u32(t));
    // the masks, into atlas layers
    const u32 mix = rd32(st + 0xB4), data = rd32(st + 0xB0);
    if (guestPtr(mix) && guestPtr(data)) {
        const u32 per = (gfx::kTerrainMaskAtlas / 32) * (gfx::kTerrainMaskAtlas / 32);
        sf->masks = std::min<u32>(rd32(mix), 0x10000);
        sf->maskLayers = (sf->masks + per - 1) / per;
        sf->maskTexels.assign(size_t(sf->maskLayers) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2, 0);
        std::vector<u8> rgba;
        for (u32 i = 0; i < sf->masks; i++) {
            const u32 off = rd32(mix + 4 + 4 * i);
            const bool dbl = off >> 31;
            const u32 fmt = dbl ? 0x2 : 0x0, bytes = gxTexBytes(fmt, 32, 32), addr = data + (off & 0x7FFFFFFF);
            std::vector<u8> raw(bytes);
            for (u32 k = 0; k < bytes; k++) raw[k] = u8(rd8(addr + k));
            gxDecode(fmt, 32, 32, raw.data(), rgba);
            const u32 layer = i / per, cell = i % per, row = gfx::kTerrainMaskAtlas / 32;
            const u32 ox = (cell % row) * 32, oy = (cell / row) * 32;
            u8* dst = &sf->maskTexels[size_t(layer) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2];
            for (u32 y = 0; y < 32; y++)
                for (u32 x = 0; x < 32; x++) {
                    u8* d = dst + (size_t(oy + y) * gfx::kTerrainMaskAtlas + ox + x) * 2;
                    d[0] = rgba[(y * 32 + x) * 4];      // intensity
                    d[1] = rgba[(y * 32 + x) * 4 + 3];  // alpha
                }
        }
    }
    // the colour map (HeightTerrainLoadExtraTex 0x7FD8B170: state +0x12C on, +0x130 its GXTexObj; scale [kColorScale]
    // / 128 per model unit, TevTerrainLightSetup? 0x7FD2F96C): TevTerrainColorMap 0x7FD301A8 multiplies the blended
    // layers by it, lerped towards white by vertex alpha 0 (TerrainFrame::fade: off near the camera)
    if (!rd8(st + 0x12C)) {
        texNote("colour map: off in this level");
    } else {
        std::vector<u8> rgba;
        u32 w = 0, h = 0, fmt = 0, addr = 0;
        const float scale = rdf(kColorScale) / 128.f;
        if (readTexObj(st + 0x130, rgba, w, h, fmt, addr) && std::isfinite(scale) && scale > 0) {
            sf->colorW = w, sf->colorH = h, sf->colorMips = mipCount(w, h), sf->colorScale = scale;
            double sum[3] = {};
            for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                for (int c = 0; c < 3; c++) sum[c] += rgba[i + c];
            const double n = double(std::max<size_t>(rgba.size() / 4, 1));
            texNote("colour map: format %u %ux%u, average colour %.0f %.0f %.0f", fmt, w, h, sum[0] / n, sum[1] / n,
                    sum[2] / n);
            appendMips(std::move(rgba), w, h, sf->colorMips, sf->colorTexels);
        } else {
            texNote("colour map: format %u %ux%u at %06X (scale %g) not readable: none", fmt, w, h, addr, scale);
        }
    }
    // the detail texture (state +0x10B on, +0x10C its GXTexObj, I4; scale [kDetailScale] / 128 per model unit) and
    // the cloud shadows (+0x150 on, +0x154, I4; TevTerrainCloudMtx? 0x7FD2FBA4: u = x [kCloudScale] / 128, v = z
    // [kCloudScale] [kCloudScale + 4] / 128, plus the scroll)
    if (rd8(st + 0x10B)) {
        std::vector<u8> rgba;
        u32 w = 0, h = 0, fmt = 0, addr = 0;
        const float scale = rdf(kDetailScale) / 128.f;
        if (readTexObj(st + 0x10C, rgba, w, h, fmt, addr) && std::isfinite(scale) && scale > 0) {
            sf->detailW = w, sf->detailH = h, sf->detailMips = mipCount(w, h), sf->detailScale = scale;
            texNote("detail texture (sand ripples): format %u %ux%u, scale %g", fmt, w, h, scale);
            appendMips(std::move(rgba), w, h, sf->detailMips, sf->detailTexels);
        } else {
            texNote("detail texture: format %u %ux%u at %06X (scale %g) not readable: none", fmt, w, h, addr, scale);
        }
    } else {
        texNote("detail texture: off in this level");
    }
    if (rd8(st + 0x150)) {
        std::vector<u8> rgba;
        u32 w = 0, h = 0, fmt = 0, addr = 0;
        const float su = rdf(kCloudScale) / 128.f, sv = rdf(kCloudScale) * rdf(kCloudScale + 4) / 128.f;
        if (readTexObj(st + 0x154, rgba, w, h, fmt, addr) && std::isfinite(su) && std::isfinite(sv)) {
            sf->cloudW = w, sf->cloudH = h, sf->cloudMips = mipCount(w, h);
            sf->cloudScale[0] = su, sf->cloudScale[1] = sv;
            texNote("cloud shadows: format %u %ux%u, scale %g x %g", fmt, w, h, su, sv);
            appendMips(std::move(rgba), w, h, sf->cloudMips, sf->cloudTexels);
        } else {
            texNote("cloud shadows: format %u %ux%u at %06X not readable: none", fmt, w, h, addr);
        }
    } else {
        texNote("cloud shadows: off in this level");
    }
    sf->version = ++s_version;
    texNote("textures: %u layers, %u textures at %ux%u (%u mips), %u masks, cut-out layer %d, colour map %ux%u "
            "(scale %g)",
            layers, unique, W, H, sf->texMips, sf->masks, sf->cutout, sf->colorW, sf->colorH, sf->colorScale);
    return sf;
}

// The shader planet's colours (gfx::PlanetMap): per tile what the ground looks like from far off, the blend
// HeightTerrainMaterialSet sets up (terrain_draw.cpp ground()) on the layers' average colours (their smallest mips)
// and the mask's average, times the colour map's average over the tile. So the ball has the map's own colours.
std::shared_ptr<const gfx::PlanetMap> buildPlanetMap(const gfx::TerrainSurface* sf) {
    if (!sf || !sf->tilesX || !sf->tilesZ || !sf->texLayers || sf->tiles.size() < size_t(sf->tilesX) * sf->tilesZ)
        return nullptr;
    // each texture layer's average: its last mip
    const size_t perLayer = [&] {
        size_t n = 0;
        for (u32 m = 0; m < sf->texMips; m++) n += size_t(std::max(1u, sf->texW >> m)) * std::max(1u, sf->texH >> m) * 4;
        return n;
    }();
    const size_t lastMip = size_t(std::max(1u, sf->texW >> (sf->texMips - 1))) * std::max(1u, sf->texH >> (sf->texMips - 1));
    std::vector<std::array<float, 3>> texAvg(sf->texLayers, {0.5f, 0.5f, 0.5f});
    for (u32 t = 0; t < sf->texLayers; t++) {
        const size_t at = perLayer * (t + 1) - lastMip * 4;
        if (at + lastMip * 4 > sf->texels.size()) continue;
        double sum[3] = {};
        for (size_t i = 0; i < lastMip; i++)
            for (int c = 0; c < 3; c++) sum[c] += sf->texels[at + i * 4 + c];
        for (int c = 0; c < 3; c++) texAvg[t][c] = float(sum[c] / (255.0 * double(lastMip)));
    }
    auto layerAvg = [&](u32 l) { return texAvg[std::min(sf->layerTex[std::min(l, 15u)], sf->texLayers - 1)]; };
    auto out = std::make_shared<gfx::PlanetMap>();
    out->w = sf->tilesX, out->h = sf->tilesZ;
    out->rgba.assign(size_t(out->w) * out->h * 4, 255);
    const u32 per = (gfx::kTerrainMaskAtlas / 32) * (gfx::kTerrainMaskAtlas / 32), row = gfx::kTerrainMaskAtlas / 32;
    for (u32 tz = 0; tz < sf->tilesZ; tz++)
        for (u32 tx = 0; tx < sf->tilesX; tx++) {
            const u32 info = sf->tiles[size_t(tz) * sf->tilesX + tx];
            const u32 count = info & 3, idx = info >> 16;
            // the mask's average intensity / alpha
            float mr = 1.f, mg = 0.f;
            if (count >= 2 && idx < sf->masks) {
                const u32 layer = idx / per, cell = idx % per, ox = (cell % row) * 32, oy = (cell / row) * 32;
                const size_t base = size_t(layer) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2;
                double r = 0, g = 0;
                for (u32 y = 0; y < 32; y++)
                    for (u32 x = 0; x < 32; x++) {
                        const size_t i = base + (size_t(oy + y) * gfx::kTerrainMaskAtlas + ox + x) * 2;
                        if (i + 1 < sf->maskTexels.size()) r += sf->maskTexels[i], g += sf->maskTexels[i + 1];
                    }
                mr = float(r / (255.0 * 1024.0)), mg = float(g / (255.0 * 1024.0));
            }
            float w[3] = {1.f, 0.f, 0.f};
            if (count == 2) w[0] = mr, w[1] = 1.f - mg, w[2] = 0.f;
            else if (count == 3) w[0] = mr, w[1] = mg, w[2] = std::clamp(1.f - mr - mg, 0.f, 1.f);
            float col[3] = {};
            for (u32 k = 0; k < 3; k++) {
                const auto a = layerAvg((info >> (4 + 4 * k)) & 15);
                for (int c = 0; c < 3; c++) col[c] += a[c] * w[k];
            }
            // the colour map over the tile (its 128 x 128 model units), from its mip nearest that size
            if (sf->colorW && sf->colorScale > 0 && !sf->colorTexels.empty()) {
                const float span = 128.f * sf->colorScale;  // the tile in colour map uv
                u32 m = 0, w0 = sf->colorW, h0 = sf->colorH;
                size_t at = 0;
                while (m + 1 < sf->colorMips && float(std::max(w0, h0)) * span > 2.f) {
                    at += size_t(w0) * h0 * 4;
                    w0 = std::max(1u, w0 / 2), h0 = std::max(1u, h0 / 2), m++;
                }
                const float u = (float(tx) + 0.5f) * span, v = (float(tz) + 0.5f) * span;
                const u32 px = u32(std::floor((u - std::floor(u)) * float(w0))) % w0;
                const u32 py = u32(std::floor((v - std::floor(v)) * float(h0))) % h0;
                const size_t i = at + (size_t(py) * w0 + px) * 4;
                if (i + 2 < sf->colorTexels.size())
                    for (int c = 0; c < 3; c++) col[c] *= float(sf->colorTexels[i + c]) / 255.f;
            }
            u8* d = &out->rgba[(size_t(tz) * out->w + tx) * 4];
            for (int c = 0; c < 3; c++) d[c] = u8(std::clamp(col[c] * 255.f + 0.5f, 0.f, 255.f));
        }
    // softened: tile by tile the colours alternate in a fine regular pattern (the masks), which from orbit showed as a
    // dotted grid and moire; two 5-tile box passes each way leave the map's real colour areas
    const u32 W = out->w, H = out->h;
    std::vector<float> a(size_t(W) * H * 3), b(a.size());
    for (size_t i = 0; i < size_t(W) * H; i++)
        for (int c = 0; c < 3; c++) a[i * 3 + c] = out->rgba[i * 4 + c];
    const auto pass = [&](const std::vector<float>& src, std::vector<float>& dst, bool alongX) {
        for (u32 y = 0; y < H; y++)
            for (u32 x = 0; x < W; x++)
                for (int c = 0; c < 3; c++) {
                    float sum = 0;
                    for (int k = -2; k <= 2; k++) {
                        const u32 xx = alongX ? u32(std::clamp(int(x) + k, 0, int(W) - 1)) : x;
                        const u32 yy = alongX ? y : u32(std::clamp(int(y) + k, 0, int(H) - 1));
                        sum += src[(size_t(yy) * W + xx) * 3 + c];
                    }
                    dst[(size_t(y) * W + x) * 3 + c] = sum / 5.f;
                }
    };
    for (int r = 0; r < 2; r++) pass(a, b, true), pass(b, a, false);
    std::vector<u8> lvl(size_t(W) * H * 4, 255);
    for (size_t i = 0; i < size_t(W) * H; i++)
        for (int c = 0; c < 3; c++) lvl[i * 4 + c] = u8(std::clamp(a[i * 3 + c] + 0.5f, 0.f, 255.f));
    out->mips = mipCount(W, H);
    out->rgba.clear();
    appendMips(std::move(lvl), W, H, out->mips, out->rgba);
    out->version = ++s_version;
    return out;
}

// Builds the whole map's heights in world units: the dense window from its samples, the rest of the map (rings,
// coarse in the game too) from each tile's height bounds, smoothed between tile corners.
// The map's baked sun shadow per sample, through the game's own lookup HeightTerrainShadowAt (0x7FCC71AC: record r3,
// map header r4, sample x r5 / z r6, step r7; it leaves 255 (lit) or 0 at record +4, decoding shadow_0's 8 x 8 blocks
// into its cache at 0x7FDF61E8 and honouring the header's per-tile detail flags +0x1B8 / +0x318). Empty when the map
// has no shadow_0 (state +0x80).
void buildShade(Ctx& c, u32 hdr, gfx::TerrainHeights& hts) {
    if (!guestAddr(rd32(kState + 0x80))) return;
    hts.shade.assign(size_t(hts.w) * hts.h, 255);
    const u32 rec = (c.r[1] - 0x100u) & ~0xFu;  // a scratch record in the gap below the caller's stack
    u32 lit = 0;
    // block by block, so the game's one-block cache is reused
    for (u32 bz = 0; bz < hts.h; bz += 8)
        for (u32 bx = 0; bx < hts.w; bx += 8)
            for (u32 z = bz; z < std::min(bz + 8, hts.h); z++)
                for (u32 x = bx; x < std::min(bx + 8, hts.w); x++) {
                    ::rt::control::guestCall(c, gfn::HeightTerrainShadowAt, {rec, hdr, x, z, 1});
                    const u8 v = u8(rd8(rec + 4));
                    hts.shade[size_t(z) * hts.w + x] = v;
                    lit += v != 0;
                }
    lua::log("terrain: baked sun shadow: %u of %u samples lit", lit, hts.w * hts.h);
}

void readSun(gfx::TerrainFrame* f);

// A sun shadow of our own for a reshaped ground (the map's baked one belongs to its old hills; 2026-12-12: the
// raised forest's lumps need their shadows to look leafy as Yavin's): from each sample of the dense window a ray
// towards the sun over the heights; 0 where it hits ground, 255 lit (as shadow_0). The rest of the map stays lit.
void marchShade(gfx::TerrainHeights& hts, float cx, float cz, u32 x0, u32 z0, u32 x1, u32 z1) {
    readSun(nullptr);
    const float* d = s_sun.dir;
    const float hl = std::sqrt(d[0] * d[0] + d[2] * d[2]);
    if (hl < 1e-3f || d[1] <= 0.f) return;
    x1 = std::min(x1, hts.w - 1), z1 = std::min(z1, hts.h - 1);
    if (x1 <= x0 || z1 <= z0) return;
    float maxY = -1e30f;
    for (u32 z = z0; z <= z1; z++)
        for (u32 x = x0; x <= x1; x++) maxY = std::max(maxY, hts.y[size_t(z) * hts.w + x]);
    hts.shade.assign(size_t(hts.w) * hts.h, 255);
    const float stepW = 0.75f * std::min(cx, cz), rise = d[1] / hl * stepW;
    const float sx = d[0] / hl * stepW / cx, sz = d[2] / hl * stepW / cz;
    const auto at = [&](float fx, float fz) {
        const u32 ix = u32(fx), iz = u32(fz);
        const float tx = fx - float(ix), tz = fz - float(iz);
        const float* r0 = &hts.y[size_t(iz) * hts.w + ix];
        const float* r1 = r0 + hts.w;
        return (r0[0] * (1 - tx) + r0[1] * tx) * (1 - tz) + (r1[0] * (1 - tx) + r1[1] * tx) * tz;
    };
    u32 dark = 0;
    for (u32 z = z0; z <= z1; z++)
        for (u32 x = x0; x <= x1; x++) {
            const float y0 = hts.y[size_t(z) * hts.w + x];
            float px = float(x), pz = float(z), yr = y0;
            for (int k = 0; k < 96; k++) {
                px += sx, pz += sz, yr += rise;
                if (yr > maxY || px < float(x0) || pz < float(z0) || px >= float(x1) || pz >= float(z1)) break;
                if (at(px, pz) > yr + 0.5f) {
                    hts.shade[size_t(z) * hts.w + x] = 0;
                    dark++;
                    break;
                }
            }
        }
    lua::log("terrain: own sun shadow for the reshaped ground: %u samples dark", dark);
}

void build(Ctx& c, u32 hdr) {
    Built b;
    b.header = hdr;
    b.dense = rd32(hdr + 0x90);
    b.tilesX = rd16(hdr + 0x34);
    b.tilesZ = rd16(hdr + 0x36);
    b.level = level::loadingId();  // (the level loading counts too: its first frames already wear its ground look)
    for (int i = 0; i < 3; i++) b.origin[i] = rdf(hdr + 4 * i);
    b.cellX = rdf(hdr + 0x24);
    b.cellZ = rdf(hdr + 0x2C);
    const float scale = rdf(hdr + 0x28);
    if (!(b.cellX > 0 && b.cellZ > 0) || !std::isfinite(scale) || !b.tilesX || !b.tilesZ || b.tilesX > 1024 ||
        b.tilesZ > 1024) {
        lua::log("terrain: map header %08X looks wrong (tiles %u x %u, cell %g x %g): no ground of ours", hdr, b.tilesX,
             b.tilesZ, b.cellX, b.cellZ);
        s_built = std::move(b);
        return;
    }
    const u32 W = b.tilesX, H = b.tilesZ;
    auto hts = std::make_shared<gfx::TerrainHeights>();
    hts->w = 8 * W + 1;
    hts->h = 8 * H + 1;
    hts->y.assign(size_t(hts->w) * hts->h, b.origin[1]);
    hts->version = ++s_version;

    // per tile: the middle of its height bounds (+0x134, 2 bytes a tile)
    const u32 bounds = rd32(hdr + 0x134);
    std::vector<float> mid(size_t(W) * H, 0.f);
    if (guestAddr(bounds))
        for (u32 t = 0; t < W * H; t++)
            mid[t] = 0.5f * (float(s8(rd8(bounds + 2 * t))) + float(s8(rd8(bounds + 2 * t + 1))));
    // tile corners: the average of the tiles that touch them
    std::vector<float> corner(size_t(W + 1) * (H + 1), 0.f);
    for (u32 j = 0; j <= H; j++)
        for (u32 i = 0; i <= W; i++) {
            float sum = 0;
            int n = 0;
            for (u32 tz = j ? j - 1 : 0; tz <= std::min(j, H - 1); tz++)
                for (u32 tx = i ? i - 1 : 0; tx <= std::min(i, W - 1); tx++) sum += mid[tz * W + tx], n++;
            corner[j * (W + 1) + i] = n ? sum / float(n) : 0.f;
        }
    for (u32 z = 0; z < hts->h; z++)
        for (u32 x = 0; x < hts->w; x++) {
            const u32 tx = std::min(x / 8, W - 1), tz = std::min(z / 8, H - 1);
            const float fx = float(x - 8 * tx) / 8.f, fz = float(z - 8 * tz) / 8.f;
            const float c00 = corner[tz * (W + 1) + tx], c10 = corner[tz * (W + 1) + tx + 1];
            const float c01 = corner[(tz + 1) * (W + 1) + tx], c11 = corner[(tz + 1) * (W + 1) + tx + 1];
            const float v = (c00 * (1 - fx) + c10 * fx) * (1 - fz) + (c01 * (1 - fx) + c11 * fx) * fz;
            hts->y[size_t(z) * hts->w + x] = b.origin[1] + v * scale;
        }
    // the dense window: the real samples (s8, row stride +0x30, (window * 8 + 1) each way)
    const u32 stride = rd16(hdr + 0x30), wx = rd16(hdr + 0x38), wz = rd16(hdr + 0x3A);
    const u32 ww = rd16(hdr + 0x40), wh = rd16(hdr + 0x42);
    u32 denseSamples = 0;
    if (guestAddr(b.dense) && stride && ww && wh) {
        for (u32 r = 0; r <= 8 * wh; r++) {
            const u32 z = 8 * wz + r;
            if (z >= hts->h) break;
            for (u32 c = 0; c <= 8 * ww && c < stride; c++) {
                const u32 x = 8 * wx + c;
                if (x >= hts->w) break;
                hts->y[size_t(z) * hts->w + x] = b.origin[1] + float(s8(rd8(b.dense + r * stride + c))) * scale;
                denseSamples++;
            }
        }
    }
    // chunk height ranges
    const u32 cells = gfx::kTerrainChunkCells;
    b.chunksX = (hts->w - 1 + cells - 1) / cells;
    b.chunksZ = (hts->h - 1 + cells - 1) / cells;
    b.chunkMin.assign(size_t(b.chunksX) * b.chunksZ, 1e30f);
    b.chunkMax.assign(size_t(b.chunksX) * b.chunksZ, -1e30f);
    for (u32 z = 0; z < hts->h; z++)
        for (u32 x = 0; x < hts->w; x++) {
            const float y = hts->y[size_t(z) * hts->w + x];
            // a sample on a chunk edge belongs to both chunks
            for (u32 cz = (z && z % cells == 0) ? z / cells - 1 : z / cells; cz <= std::min(z / cells, b.chunksZ - 1); cz++)
                for (u32 cx = (x && x % cells == 0) ? x / cells - 1 : x / cells; cx <= std::min(x / cells, b.chunksX - 1);
                     cx++) {
                    float& lo = b.chunkMin[cz * b.chunksX + cx];
                    float& hi = b.chunkMax[cz * b.chunksX + cx];
                    lo = std::min(lo, y);
                    hi = std::max(hi, y);
                }
        }
    b.edgeMin = 1e30f, b.edgeMax = -1e30f;
    for (u32 z = 0; z < hts->h; z++)
        for (u32 x = 0; x < hts->w; x++) {
            if (z && x && z + 1 < hts->h && x + 1 < hts->w) continue;
            const float y = hts->y[size_t(z) * hts->w + x];
            b.edgeMin = std::min(b.edgeMin, y);
            b.edgeMax = std::max(b.edgeMax, y);
        }
    if (hdr != s_reshapedHeader) buildShade(c, hdr, *hts);  // (reshaped: its hills' shadows would lie on other ground)
    else if (ww && wh) marchShade(*hts, b.cellX, b.cellZ, 8 * wx, 8 * wz, 8 * (wx + ww), 8 * (wz + wh));  // (our own)
    b.heights = std::move(hts);
    const bool mapLook = s_mapSurface && s_mapHeader == hdr && s_mapLevel == b.level && s_mapSurface->tilesX == W &&
                         s_mapSurface->tilesZ == H;
    if (s_keepLook && s_built.header == hdr && s_built.level == b.level && s_built.surface &&
        s_built.surface->tilesX == W && s_built.surface->tilesZ == H) {
        // (a paint stroke: only the heights changed, the look stays as it is)
        b.surface = s_built.surface;
        b.planetMap = s_built.planetMap;
    } else {
        b.surface = dressFull(mapLook ? s_mapSurface : buildSurface(hdr, W, H));
        b.planetMap = buildPlanetMap(b.surface.get());
    }
    lua::log("terrain: map %08X: %u x %u tiles, cell %g x %g, height scale %g, dense window %u,%u %ux%u (%u samples), "
                    "%u x %u chunks",
         hdr, W, H, b.cellX, b.cellZ, scale, wx, wz, ww, wh, denseSamples, b.chunksX, b.chunksZ);
    s_built = std::move(b);
}

}  // namespace

// ---- the ground's shape: its own heights, flat, or another map's (2026-12-05) ------------------------------
// The heightmap header's layout (TERRAIN.md 2): dense s8 samples +0x90 (row stride +0x30, window +0x38 / +0x3A first
// tile, +0x40 / +0x42 size in tiles), per-tile bounds +0x134 (2 bytes a tile: min, max of its 9 x 9 samples; 127, -128
// = no ground there, checked on every map of the disc), 4 LOD rings of 0x28 bytes at +0x94: 8 bytes of tile ranges,
// 8 u16 sizes (strip s is sizes[s] x sizes[s + 4] samples; Tatooine / Hoth / Academy ring 0 strips 25 x 401, 25 x
// 401, 449 x 25, 449 x 25, back to back), 4 strip pointers +0x18 (relocated by HeightTerrainRelocate 7FD8992C; on the
// disc offsets from the first header). Water (+0x47E on): +0x484 its block, +0 the water height in sample units.
// The game reads these samples for every height it needs (collision, AI, shadows), and our ground is built from them,
// so writing them changes the ground for everything at once, live.
namespace {
struct HeightSet {
    u32 tilesX = 0, tilesZ = 0, wx = 0, wz = 0, ww = 0, wh = 0;
    u16 ringSize[4][8] = {};
    float scale = 1.f;
    bool hasWater = false;
    float water = 0.f;  // sample units
    std::vector<s8> dense;  // (8 ww + 1) x (8 wh + 1), rows of 8 ww + 1
    std::array<std::vector<s8>, 16> strips;  // ring r strip s: [4 r + s]
    std::vector<s8> bounds;                  // 2 a tile
    u32 cols() const { return 8 * ww + 1; }
    u32 rows() const { return 8 * wh + 1; }
    bool sameLayout(const HeightSet& o) const {
        if (tilesX != o.tilesX || tilesZ != o.tilesZ || wx != o.wx || wz != o.wz || ww != o.ww || wh != o.wh) return false;
        for (int r = 0; r < 4; r++)
            for (int i = 0; i < 8; i++)
                if (ringSize[r][i] != o.ringSize[r][i]) return false;
        return true;
    }
    u32 stripLen(int r, int s) const { return u32(ringSize[r][s]) * ringSize[r][s + 4]; }
};

// One heightmap header's samples, through a reader of its bytes (guest memory or a disc file) and of its offsets
template <class R8, class R16, class R32, class Ptr>
bool readHeights(R8 r8, R16 r16, R32 r32, Ptr ptr, u32 hdr, HeightSet& out, std::string& why) {
    out = HeightSet{};
    out.tilesX = r16(hdr + 0x34), out.tilesZ = r16(hdr + 0x36);
    out.wx = r16(hdr + 0x38), out.wz = r16(hdr + 0x3A), out.ww = r16(hdr + 0x40), out.wh = r16(hdr + 0x42);
    const u32 stride = r16(hdr + 0x30);
    out.scale = bflt(r32(hdr + 0x28));
    if (!out.tilesX || !out.tilesZ || out.tilesX > 1024 || out.tilesZ > 1024 || !out.ww || !out.wh ||
        out.cols() > stride || !std::isfinite(out.scale) || out.scale <= 0.f) {
        why = "the map header looks wrong";
        return false;
    }
    const u32 dense = ptr(hdr, r32(hdr + 0x90));
    if (!dense) return why = "no dense samples", false;
    out.dense.resize(size_t(out.cols()) * out.rows());
    for (u32 r = 0; r < out.rows(); r++)
        for (u32 c = 0; c < out.cols(); c++) out.dense[size_t(r) * out.cols() + c] = s8(r8(dense + r * stride + c));
    for (int r = 0; r < 4; r++) {
        const u32 q = hdr + 0x94 + u32(r) * 0x28;
        for (int i = 0; i < 8; i++) out.ringSize[r][i] = u16(r16(q + 8 + 2 * u32(i)));
        for (int s = 0; s < 4; s++) {
            const u32 n = out.stripLen(r, s);
            if (!n) continue;
            const u32 p = ptr(hdr, r32(q + 0x18 + 4 * u32(s)));
            if (!p || n > (1u << 20)) return why = "a ring strip is missing", false;
            std::vector<s8>& st = out.strips[size_t(4 * r + s)];
            st.resize(n);
            for (u32 k = 0; k < n; k++) st[k] = s8(r8(p + k));
        }
    }
    const u32 bounds = ptr(hdr, r32(hdr + 0x134));
    if (!bounds) return why = "no tile bounds", false;
    out.bounds.resize(size_t(2) * out.tilesX * out.tilesZ);
    for (size_t k = 0; k < out.bounds.size(); k++) out.bounds[k] = s8(r8(bounds + u32(k)));
    if (r16(hdr + 0x47E)) {
        if (const u32 w = ptr(hdr, r32(hdr + 0x484))) {
            out.water = bflt(r32(w));
            out.hasWater = std::isfinite(out.water);
        }
    }
    return true;
}

bool readGuestHeights(u32 hdr, HeightSet& out, std::string& why) {
    return readHeights([](u32 a) { return rd8(a); }, [](u32 a) { return u32(rd16(a)); }, [](u32 a) { return rd32(a); },
                       [](u32, u32 p) { return guestAddr(p) ? p : 0u; }, hdr, out, why);
}

// a part's "dat" from the disc: +0x58 the number of heightmaps, +0x5C the offset of their headers (offsets inside
// a header count from there)
bool readDiscHeights(const std::vector<u8>& dat, HeightSet& out, std::string& why) {
    if (dat.size() < 0x60) return why = "the part has no level data", false;
    const auto in = [&](u32 a, u32 n) { return u64(a) + n <= dat.size(); };
    const auto b32 = [&](u32 a) -> u32 { return in(a, 4) ? u32(dat[a]) << 24 | u32(dat[a + 1]) << 16 | u32(dat[a + 2]) << 8 | dat[a + 3] : 0; };
    if (b32(0x58) == 0) return why = "that map has no heightmap", false;
    const u32 base = b32(0x5C);
    if (!in(base, kHeaderSize)) return why = "the heightmap header is cut off", false;
    return readHeights([&](u32 a) -> u32 { return in(a, 1) ? dat[a] : 0; },
                       [&](u32 a) -> u32 { return in(a, 2) ? u32(dat[a]) << 8 | dat[a + 1] : 0; }, b32,
                       [&, base](u32, u32 off) -> u32 { return off && in(base + off, 1) ? base + off : 0u; }, base, out,
                       why);
}

// Writes a height set of this map's own layout into the game's samples
void writeGuestHeights(u32 hdr, const HeightSet& h) {
    const u32 dense = rd32(hdr + 0x90), stride = rd16(hdr + 0x30);
    for (u32 r = 0; r < h.rows(); r++)
        for (u32 c = 0; c < h.cols(); c++) wr8(dense + r * stride + c, u8(h.dense[size_t(r) * h.cols() + c]));
    for (int r = 0; r < 4; r++)
        for (int s = 0; s < 4; s++) {
            const std::vector<s8>& st = h.strips[size_t(4 * r + s)];
            const u32 p = rd32(hdr + 0x94 + u32(r) * 0x28 + 0x18 + 4 * u32(s));
            if (st.empty() || !guestAddr(p) || !guestAddr(p + u32(st.size()) - 1)) continue;
            for (size_t k = 0; k < st.size(); k++) wr8(p + u32(k), u8(st[k]));
        }
    const u32 bounds = rd32(hdr + 0x134);
    if (guestAddr(bounds))
        for (size_t k = 0; k < h.bounds.size(); k++) wr8(bounds + u32(k), u8(h.bounds[k]));
}

// per tile of the dense window: the min and max of its 9 x 9 samples
void boundsFromDense(HeightSet& h) {
    for (u32 tz = 0; tz < h.wh; tz++)
        for (u32 tx = 0; tx < h.ww; tx++) {
            int lo = 127, hi = -128;
            for (u32 r = 8 * tz; r <= 8 * tz + 8; r++)
                for (u32 c = 8 * tx; c <= 8 * tx + 8; c++) {
                    const int v = h.dense[size_t(r) * h.cols() + c];
                    lo = std::min(lo, v), hi = std::max(hi, v);
                }
            const size_t t = size_t(h.wz + tz) * h.tilesX + (h.wx + tx);
            h.bounds[2 * t] = s8(lo), h.bounds[2 * t + 1] = s8(hi);
        }
}

// everything outside the dense window (the LOD rings and their tiles' bounds) at one height
void outsideAt(HeightSet& h, s8 v) {
    for (std::vector<s8>& st : h.strips) std::fill(st.begin(), st.end(), v);
    for (u32 tz = 0; tz < h.tilesZ; tz++)
        for (u32 tx = 0; tx < h.tilesX; tx++) {
            if (tx >= h.wx && tx < h.wx + h.ww && tz >= h.wz && tz < h.wz + h.wh) continue;
            const size_t t = size_t(tz) * h.tilesX + tx;
            h.bounds[2 * t] = h.bounds[2 * t + 1] = v;
        }
}

// The map's own heights with one height everywhere: the middle of its dense samples (most of its floor), at least 4
// steps over its water
HeightSet flatFrom(const HeightSet& own) {
    HeightSet h = own;
    std::array<u32, 256> count{};
    for (s8 v : own.dense) count[u8(int(v) + 128)]++;
    u32 seen = 0, mid = 0;
    for (u32 i = 0; i < 256; i++) {
        seen += count[i];
        if (seen * 2 >= own.dense.size()) {
            mid = i;
            break;
        }
    }
    int v = int(mid) - 128;
    if (own.hasWater) v = std::max(v, int(std::ceil(own.water)) + 4);
    const s8 b = s8(std::clamp(v, -127, 127));
    std::fill(h.dense.begin(), h.dense.end(), b);
    outsideAt(h, b);
    boundsFromDense(h);
    return h;
}

// Another map's heights on this map's layout. Heights keep their real size (sample x its height scale over ours),
// squeezed only when they wouldn't fit the 256 steps. Its sea bed stays (W2, 2026-12-10: water as in the
// originals) and waterLine gets its water line on our samples (NaN: it has no water): setHeights puts our water plane
// there, which is also the floor crafts skim (waterFloor). The line sits half a step between the samples under it and
// the ones over it (2026-12-10: at a whole step, the shore's flat cells at the line fought the water in blocks). Same layout (Tatooine, Hoth, the Maw, Academy): every
// sample, rings too. Otherwise its dense samples centred on ours (cut, or carried on from its edge), everything outside at the height of its edge.
HeightSet copyOnto(const HeightSet& src, const HeightSet& own, std::string& note, float& waterLine) {
    const int floorV = src.hasWater ? std::clamp(int(std::ceil(src.water)), -128, 127) : -128;
    int lo = 127, hi = -128;
    for (s8 v : src.dense) lo = std::min(lo, int(v)), hi = std::max(hi, int(v));
    if (src.hasWater) lo = std::min(lo, floorV), hi = std::max(hi, floorV);
    double k = double(src.scale) / own.scale;
    const double reach = std::max(std::abs(lo * k), std::abs(hi * k));
    const bool squeezed = reach > 127.0;
    if (squeezed) k *= 127.0 / reach;
    const auto map = [&](int v) { return s8(std::clamp(int(std::lround(v * k)), -128, 127)); };
    waterLine = src.hasWater ? float(std::floor(double(src.water) * k) + 0.5) : std::numeric_limits<float>::quiet_NaN();
    HeightSet h = own;
    if (src.sameLayout(own)) {
        for (size_t i = 0; i < h.dense.size(); i++) h.dense[i] = map(src.dense[i]);
        for (size_t i = 0; i < h.strips.size(); i++)
            for (size_t j = 0; j < h.strips[i].size(); j++) h.strips[i][j] = map(src.strips[i][j]);
        for (size_t t = 0; 2 * t + 1 < h.bounds.size(); t++) {
            const int a = src.bounds[2 * t], b = src.bounds[2 * t + 1];
            if (a > b) h.bounds[2 * t] = h.bounds[2 * t + 1] = map(floorV);  // (no ground there: its floor)
            else h.bounds[2 * t] = map(a), h.bounds[2 * t + 1] = map(b);
        }
        boundsFromDense(h);
    } else {
        const int ox = (int(src.cols()) - int(own.cols())) / 2, oz = (int(src.rows()) - int(own.rows())) / 2;
        for (u32 r = 0; r < h.rows(); r++)
            for (u32 c = 0; c < h.cols(); c++) {
                const int sr = std::clamp(int(r) + oz, 0, int(src.rows()) - 1), sc = std::clamp(int(c) + ox, 0, int(src.cols()) - 1);
                h.dense[size_t(r) * h.cols() + c] = map(src.dense[size_t(sr) * src.cols() + size_t(sc)]);
            }
        // the edge's middle height
        std::vector<s8> edge;
        for (u32 c = 0; c < h.cols(); c++) edge.push_back(h.dense[c]), edge.push_back(h.dense[size_t(h.rows() - 1) * h.cols() + c]);
        for (u32 r = 0; r < h.rows(); r++) edge.push_back(h.dense[size_t(r) * h.cols()]), edge.push_back(h.dense[size_t(r) * h.cols() + h.cols() - 1]);
        std::nth_element(edge.begin(), edge.begin() + edge.size() / 2, edge.end());
        outsideAt(h, edge[edge.size() / 2]);
        boundsFromDense(h);
    }
    char b[160];
    snprintf(b, sizeof b, "%s layout, heights x %.2f%s%s", src.sameLayout(own) ? "same" : "other", k,
             squeezed ? " (squeezed to fit)" : "", src.hasWater ? ", its water at its line" : "");
    note = b;
    return h;
}

// the maps whose heights can be copied (every heightmap on the disc but Bespin's: 105-unit cells, its clouds)
const std::vector<HeightSource> kSources = {
    {0, 1, "Tatooine"}, {3, 1, "Hoth"}, {4, 2, "Prisons of the Maw"}, {6, 1, "Kothlis"},
    {7, 1, "Imperial Academy"}, {12, 2, "Asteroid"}, {17, 1, "Coastline"}};

u32 s_ownHeader = 0;  // the map whose own heights s_own holds (prepareGround), 0 none
// the shape's water line (world y) when the copied map has water, NaN none (setHeights; W2)
float s_shapeWater = std::numeric_limits<float>::quiet_NaN();
HeightSet s_own;
int s_heights = kHeightsOwn;
std::map<int, std::shared_ptr<const HeightSet>> s_sourceCache;

std::shared_ptr<const HeightSet> sourceHeights(int level, std::string& why) {
    if (const auto it = s_sourceCache.find(level); it != s_sourceCache.end()) return it->second;
    const auto src = std::find_if(kSources.begin(), kSources.end(), [&](const HeightSource& s) { return s.level == level; });
    if (src == kSources.end()) return why = "no heightmap to copy from that level", nullptr;
    const std::vector<u8> dat = assets::partFile(src->level, src->part, "dat");
    if (dat.empty()) return why = "its map could not be read from the disc", nullptr;
    auto h = std::make_shared<HeightSet>();
    if (!readDiscHeights(dat, *h, why)) return nullptr;
    s_sourceCache[level] = h;
    return h;
}
}  // namespace

const std::vector<HeightSource>& heightSources() { return kSources; }
int heights() { return s_heights; }

std::string setHeights(int heights) {
    const u32 hdr = firstHeader();
    if (!hdr) return "this host has no heightmap ground";
    if (hdr != s_ownHeader) return "the map's own heights weren't kept (load the level again)";
    HeightSet h;
    std::string note;
    float waterLine = std::numeric_limits<float>::quiet_NaN();
    if (heights == kHeightsOwn) {
        h = s_own;
        note = "its own";
    } else if (heights == kHeightsFlat) {
        h = flatFrom(s_own);
        note = "flat at sample " + std::to_string(int(h.dense.empty() ? 0 : h.dense[0]));
    } else {
        std::string why;
        const std::shared_ptr<const HeightSet> src = sourceHeights(heights, why);
        if (!src) return why;
        h = copyOnto(*src, s_own, note, waterLine);
    }
    writeGuestHeights(hdr, h);
    s_heights = heights;
    // the copied map's water (W2): our water plane at its line, colours as they are; leaving a sea map for one
    // without turns off the water it had put there (unless it was moved since)
    const float before = s_shapeWater;
    s_shapeWater = std::isfinite(waterLine) ? bflt(rd32(hdr + 4)) + waterLine * bflt(rd32(hdr + 0x28))
                                            : std::numeric_limits<float>::quiet_NaN();
    if (std::isfinite(s_shapeWater)) s_look.water = true, s_look.waterHeight = s_shapeWater;
    else if (std::isfinite(before) && s_look.water && s_look.waterHeight == before) s_look.water = false;
    s_reshapedHeader = heights == kHeightsOwn ? 0 : hdr;
    paintChanged(false);  // (a shape drops the paint)
    outerReapply(hdr, true);  // (the shape rewrote the ground outside the window: the outer mountains go back on it)
    s_built = Built{};  // (our ground builds again from the new samples)
    lua::log("terrain: ground shape: map %08X now %s (%s)", hdr,
             heights == kHeightsOwn ? "its own heights" : heights == kHeightsFlat ? "flat" : ("l" + std::to_string(heights) + "'s heights").c_str(),
             note.c_str());
    return "";
}

std::string prepareGround(int host, int heights) {
    {
        std::lock_guard lk(s_mapMu);
        s_mapGen++;  // (drops a ground look still being read)
    }
    s_mapSurface.reset();
    s_groundMap = kGroundMapOwn;
    s_hostLevel = host;
    s_ownHeader = 0;
    s_heights = kHeightsOwn;
    s_reshapedHeader = 0;
    paintChanged(false);
    s_built = Built{};  // (built again at the next draw: a reload of the same level may have changed its heights)
    resetOuter();  // (the level sets its own, after its shape: custom_level.cpp)
    const u32 hdr = firstHeader();
    if (!hdr) return heights == kHeightsOwn ? "" : "this host has no heightmap ground";
    // the map's own heights: from the disc where it can be read (the samples in memory may still be a shape an earlier
    // start wrote, if the part stayed loaded), else as they are now
    std::string why;
    HeightSet guest;
    if (!readGuestHeights(hdr, guest, why)) return why;
    s_own = guest;
    const char* from = "memory";
    if (const auto src = std::find_if(kSources.begin(), kSources.end(), [&](const HeightSource& s) { return s.level == host; });
        src != kSources.end()) {
        HeightSet disc;
        std::string discWhy;
        if (readDiscHeights(assets::partFile(src->level, src->part, "dat"), disc, discWhy) && disc.sameLayout(guest))
            s_own = std::move(disc), s_own.hasWater = guest.hasWater, s_own.water = guest.water, from = "the disc";
    }
    s_ownHeader = hdr;
    s_shapeWater = std::numeric_limits<float>::quiet_NaN();
    lua::log("terrain: map %08X's own heights kept (from %s)", hdr, from);
    if (heights == kHeightsOwn) {
        // (as kept: undoes a shape an earlier start left in memory)
        writeGuestHeights(hdr, s_own);
        return "";
    }
    return setHeights(heights);
}

// ---- outer mountains (2026-12-16: the editable area ends in a sharp edge and the paint brush stops there;
// "reel in" mountains to that edge, out of bounds, a setting for how close) -------------------------------------------
// Everything outside the dense window (the editable area): the coarse LOD ring strips (the game's collision / AI
// heights there) and the per-tile bounds (our ground's shape there, build()) get a plain at the window's edge height
// out to DISTANCE, then mountains rising over RISE to HEIGHT, ridged noise of SIZE. The window itself is never touched.
// The ring strips' layout is worked out from the host's own heights (s_own): ring r's two long-side pairs, which of
// each pair is which side is checked against the samples they border (score logged); a layout that doesn't fit leaves
// the strips alone (our ground still shows the mountains, the game's collision there stays flat).
namespace {
Outer s_outer;
u32 s_outerBaseHdr = 0;   // the map s_outerBase was kept for, 0 none
HeightSet s_outerBase;    // the samples outside the window as they were before the mountains (off puts them back)
// where the ring strips lie (placeStrips), worked out once per map (the host's own heights don't change)
struct StripPlace {
    bool ok = false;
    int x0 = 0, z0 = 0, step = 1;  // the strip's sample 0, 0 in map cells (8 a tile), cells between samples
};
u32 s_placedFor = 0;
std::array<StripPlace, 16> s_places{};
std::string s_placeNote;

float outerHash(int x, int z) {
    u32 h = u32(x) * 374761393u + u32(z) * 668265263u + 0x9E3779B9u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xFFFF) / 65535.f;  // 0..1
}
float outerNoise(float x, float z) {  // value noise 0..1, cell 1
    const int x0 = int(std::floor(x)), z0 = int(std::floor(z));
    float fx = x - float(x0), fz = z - float(z0);
    fx = fx * fx * (3.f - 2.f * fx), fz = fz * fz * (3.f - 2.f * fz);
    const float a = outerHash(x0, z0) + (outerHash(x0 + 1, z0) - outerHash(x0, z0)) * fx;
    const float b = outerHash(x0, z0 + 1) + (outerHash(x0 + 1, z0 + 1) - outerHash(x0, z0 + 1)) * fx;
    return a + (b - a) * fz;
}
// ridged noise 0..1 (sharp crests) at world x, z
float outerRidge(float x, float z, float size) {
    float sum = 0, amp = 1, tot = 0, f = 1.f / std::max(100.f, size);
    for (int o = 0; o < 4; o++) {
        const float n = 1.f - std::abs(2.f * outerNoise(x * f + 31.7f * float(o), z * f - 17.3f * float(o)) - 1.f);
        sum += amp * n * n, tot += amp;
        amp *= 0.5f, f *= 2.f;
    }
    return sum / tot;
}

// where each ring strip lies (map cells), from the strips' sizes around the window, sides checked against own
std::array<StripPlace, 16> placeStrips(const HeightSet& own, std::string& note) {
    std::array<StripPlace, 16> out{};
    // own's samples by map cell as far as known (dense, then each placed ring), for the side checks
    const int W = int(own.tilesX) * 8 + 1, H = int(own.tilesZ) * 8 + 1;
    std::vector<int> known(size_t(W) * H, INT32_MIN);
    for (u32 r = 0; r < own.rows(); r++)
        for (u32 c = 0; c < own.cols(); c++) {
            const int x = int(8 * own.wx + c), z = int(8 * own.wz + r);
            if (x < W && z < H) known[size_t(z) * W + x] = own.dense[size_t(r) * own.cols() + c];
        }
    int ix0 = int(8 * own.wx), ix1 = int(8 * (own.wx + own.ww)), iz0 = int(8 * own.wz), iz1 = int(8 * (own.wz + own.wh));
    char b[96];
    for (int ring = 0; ring < 4; ring++) {
        // the long pair down the sides (few columns, many rows) and the pair across (many columns, few rows)
        int vs[2] = {-1, -1}, hs[2] = {-1, -1}, nv = 0, nh = 0;
        for (int s = 0; s < 4; s++) {
            const int cw = own.ringSize[ring][s], ch = own.ringSize[ring][s + 4];
            if (!cw || !ch || own.strips[size_t(4 * ring + s)].empty()) continue;
            if (cw < ch && nv < 2) vs[nv++] = s;
            else if (cw > ch && nh < 2) hs[nh++] = s;
        }
        if (nv != 2 || nh != 2) break;
        const int cw = own.ringSize[ring][vs[0]], ch = own.ringSize[ring][vs[0] + 4];
        if (ch < 2 || (iz1 - iz0) % (ch - 1)) { snprintf(b, sizeof b, " ring %d: rows don't fit;", ring), note += b; break; }
        const int step = (iz1 - iz0) / (ch - 1), thick = (cw - 1) * step;
        const int hw = own.ringSize[ring][hs[0]], hh = own.ringSize[ring][hs[0] + 4];
        if (hh != cw || (hw - 1) * step != ix1 - ix0 + 2 * thick) {
            snprintf(b, sizeof b, " ring %d: across pair doesn't fit;", ring), note += b;
            break;
        }
        // mean difference along the shared edge line for a strip placed at x0, z0 (vertical: column col; across: row)
        const auto score = [&](int s, int x0, int z0, bool vertical, int line) {
            const std::vector<s8>& st = own.strips[size_t(4 * ring + s)];
            const int sw = own.ringSize[ring][s], sh = own.ringSize[ring][s + 4];
            double sum = 0;
            int n = 0;
            for (int k = 0; k < (vertical ? sh : sw); k++) {
                const int c = vertical ? line : k, r = vertical ? k : line;
                const int x = x0 + c * step, z = z0 + r * step;
                if (x < 0 || z < 0 || x >= W || z >= H) continue;
                const int v = known[size_t(z) * W + x];
                if (v == INT32_MIN) continue;
                sum += std::abs(v - int(st[size_t(r) * sw + c])), n++;
            }
            return n ? sum / n : 1e9;
        };
        // left: x from ix0 - thick (its last column on ix0), right: from ix1 (its first column on ix1)
        const double vA = score(vs[0], ix0 - thick, iz0, true, cw - 1) + score(vs[1], ix1, iz0, true, 0);
        const double vB = score(vs[1], ix0 - thick, iz0, true, cw - 1) + score(vs[0], ix1, iz0, true, 0);
        const int left = vA <= vB ? vs[0] : vs[1], right = vA <= vB ? vs[1] : vs[0];
        const double hA = score(hs[0], ix0 - thick, iz0 - thick, false, cw - 1) + score(hs[1], ix0 - thick, iz1, false, 0);
        const double hB = score(hs[1], ix0 - thick, iz0 - thick, false, cw - 1) + score(hs[0], ix0 - thick, iz1, false, 0);
        const int top = hA <= hB ? hs[0] : hs[1], bottom = hA <= hB ? hs[1] : hs[0];
        const double fit = (std::min(vA, vB) + std::min(hA, hB)) / 4.0;
        snprintf(b, sizeof b, " ring %d: step %d, %d cells, edge fit %.1f;", ring, step, thick, fit), note += b;
        if (fit > 6.0) break;  // (not the layout guessed: leave this ring and the ones past it alone)
        out[size_t(4 * ring + left)] = {true, ix0 - thick, iz0, step};
        out[size_t(4 * ring + right)] = {true, ix1, iz0, step};
        out[size_t(4 * ring + top)] = {true, ix0 - thick, iz0 - thick, step};
        out[size_t(4 * ring + bottom)] = {true, ix0 - thick, iz1, step};
        for (int s = 0; s < 4; s++) {  // (known now: the next ring checks against this one)
            const StripPlace& p = out[size_t(4 * ring + s)];
            const std::vector<s8>& st = own.strips[size_t(4 * ring + s)];
            const int sw = own.ringSize[ring][s], sh = own.ringSize[ring][s + 4];
            for (int r = 0; r < sh; r++)
                for (int c = 0; c < sw; c++) {
                    const int x = p.x0 + c * p.step, z = p.z0 + r * p.step;
                    if (x >= 0 && z >= 0 && x < W && z < H) known[size_t(z) * W + x] = st[size_t(r) * sw + c];
                }
        }
        ix0 -= thick, ix1 += thick, iz0 -= thick, iz1 += thick;
    }
    return out;
}

// the outer heights (sample units) at map cell x, z, for the window's samples h
struct OuterField {
    const HeightSet& h;
    float cell, scale;
    float median = 0;
    float at(float x, float z) const {
        const float x0 = float(8 * h.wx), x1 = float(8 * (h.wx + h.ww)), z0 = float(8 * h.wz), z1 = float(8 * (h.wz + h.wh));
        const float dx = std::max({x0 - x, 0.f, x - x1}), dz = std::max({z0 - z, 0.f, z - z1});
        const float d = std::sqrt(dx * dx + dz * dz) * cell;  // world units past the window
        // the edge sample nearest the spot, blended to the edge's middle height as the plain goes out
        const int c = int(std::lround(std::clamp(x, x0, x1) - x0)), r = int(std::lround(std::clamp(z, z0, z1) - z0));
        const float edge = float(h.dense[size_t(std::clamp(r, 0, int(h.rows()) - 1)) * h.cols() + size_t(std::clamp(c, 0, int(h.cols()) - 1))]);
        const float plain = s_outer.distance + 1.f;
        float t = std::min(1.f, d / plain);
        t = t * t * (3.f - 2.f * t);
        const float base = edge + (median - edge) * t;
        float u = std::clamp((d - s_outer.distance) / std::max(1.f, s_outer.rise), 0.f, 1.f);
        u = u * u * (3.f - 2.f * u);
        const float wx = x * cell, wz = z * cell;
        const float ridge = outerRidge(wx, wz, s_outer.size);
        const float rough = std::clamp(s_outer.roughness, 0.f, 1.f);
        const float top = s_outer.height / scale * ((1.f - rough) + rough * (0.25f + 0.75f * ridge));
        return std::clamp(std::max(base, base + u * top), -128.f, 127.f);
    }
};

// the mountains onto the samples outside the window (s_outerBase kept first), or the base back when off
void applyOuter(u32 hdr, bool rebuild) {
    HeightSet h;
    std::string why;
    if (!readGuestHeights(hdr, h, why)) return (void)lua::log("terrain: outer mountains: %s", why.c_str());
    if (s_outerBaseHdr != hdr) s_outerBase = h, s_outerBaseHdr = hdr;
    // start from the ground as it was outside (the window is as it is now)
    h.strips = s_outerBase.strips;
    for (u32 tz = 0; tz < h.tilesZ; tz++)
        for (u32 tx = 0; tx < h.tilesX; tx++) {
            if (tx >= h.wx && tx < h.wx + h.ww && tz >= h.wz && tz < h.wz + h.wh) continue;
            const size_t t = size_t(tz) * h.tilesX + tx;
            h.bounds[2 * t] = s_outerBase.bounds[2 * t], h.bounds[2 * t + 1] = s_outerBase.bounds[2 * t + 1];
        }
    if (s_outer.on) {
        OuterField f{h, rdf(hdr + 0x24), h.scale};
        {  // the window's edge, middle height
            std::vector<s8> e;
            for (u32 c = 0; c < h.cols(); c++) e.push_back(h.dense[c]), e.push_back(h.dense[size_t(h.rows() - 1) * h.cols() + c]);
            for (u32 r = 0; r < h.rows(); r++) e.push_back(h.dense[size_t(r) * h.cols()]), e.push_back(h.dense[size_t(r) * h.cols() + h.cols() - 1]);
            std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
            f.median = float(e[e.size() / 2]);
        }
        // tiles: our ground draws the middle of each tile's bounds
        for (u32 tz = 0; tz < h.tilesZ; tz++)
            for (u32 tx = 0; tx < h.tilesX; tx++) {
                if (tx >= h.wx && tx < h.wx + h.ww && tz >= h.wz && tz < h.wz + h.wh) continue;
                float lo = 1e9f, hi = -1e9f;
                for (int j = 0; j <= 2; j++)
                    for (int i = 0; i <= 2; i++) {
                        const float v = f.at(float(8 * tx + 4 * i), float(8 * tz + 4 * j));
                        lo = std::min(lo, v), hi = std::max(hi, v);
                    }
                const size_t t = size_t(tz) * h.tilesX + tx;
                h.bounds[2 * t] = s8(std::lround(lo)), h.bounds[2 * t + 1] = s8(std::lround(hi));
            }
        // the ring strips: the game's own heights out there (collision, AI)
        // (worked out once per map: the host's own heights don't change)
        if (s_placedFor != hdr) {
            s_placeNote.clear();
            s_places = placeStrips(s_ownHeader == hdr ? s_own : h, s_placeNote);
            s_placedFor = hdr;
        }
        const std::array<StripPlace, 16>& places = s_places;
        const std::string& note = s_placeNote;
        int placed = 0;
        for (int ring = 0; ring < 4; ring++)
            for (int s = 0; s < 4; s++) {
                const StripPlace& p = places[size_t(4 * ring + s)];
                std::vector<s8>& st = h.strips[size_t(4 * ring + s)];
                if (!p.ok || st.empty()) continue;
                const int sw = h.ringSize[ring][s], sh = h.ringSize[ring][s + 4];
                for (int r = 0; r < sh; r++)
                    for (int c = 0; c < sw; c++)
                        st[size_t(r) * sw + c] = s8(std::lround(f.at(float(p.x0 + c * p.step), float(p.z0 + r * p.step))));
                placed++;
            }
        lua::log("terrain: outer mountains on (distance %.0f, height %.0f, rise %.0f): %d ring strips,%s", s_outer.distance,
                 s_outer.height, s_outer.rise, placed, note.c_str());
    }
    writeGuestHeights(hdr, h);
    if (rebuild) s_built = Built{};  // (a paint stroke rebuilds itself, its look kept)
}
}  // namespace

void resetOuter() {
    s_outer = Outer{};
    s_outerBaseHdr = 0;
    s_outerBase = HeightSet{};
    s_placedFor = 0;  // (another host may sit at the same address)
}
namespace {
void outerReapply(u32 hdr, bool newBase) {
    if (newBase) s_outerBaseHdr = 0;  // (the ground outside is new: kept again as it is now)
    if (s_outer.on) applyOuter(hdr, false);
}
}  // namespace
const Outer& outer() { return s_outer; }
std::string setOuter(const Outer& o) {
    const u32 hdr = firstHeader();
    if (!hdr) return "this host has no heightmap ground";
    Outer n = o;
    n.distance = std::clamp(n.distance, 0.f, 12000.f);
    n.height = std::clamp(n.height, 0.f, 400.f);
    n.rise = std::clamp(n.rise, 100.f, 8000.f);
    n.size = std::clamp(n.size, 200.f, 8000.f);
    n.roughness = std::clamp(n.roughness, 0.f, 1.f);
    const bool was = s_outer.on;
    s_outer = n;
    if (n.on || was) applyOuter(hdr, true);
    return "";
}

// ---- another map's ground look, live (2026-12-05: switching ground terrain "should be like adding/deleting an
// object. easy.") -------------------------------------------------------------------------------------------------
// What HeightTerrainInit builds from a map's part, made here from the disc instead: the layer textures (the header's
// layer records +0x480, 0x30 each: hash, width / height +0x14, mips +0x18, cut-out flag +0x1B, uv scale +0x1C / +0x20,
// rotation +0x24, offset +0x28 / +0x2C; always CMPR, HeightTerrainLoadLayers 0x7FD8AD84) found by hash in the level's
// texture pools, the per-tile MetaInfo words and the masks (mixmaps/MetaInfo_0, MixInfo_0, Data_0), and the colour /
// detail / cloud maps (HeightTerrainLoadExtraTex 0x7FD8B170: detail I4 +0x488 size, +0x494 mips, hash +0x498; colour
// CMPR +0x48C, +0x495, +0x4AC; cloud I4 +0x490, +0x496, +0x4C0). Only our ground draws it; the heights are untouched.
namespace {
// HeightTerrainInit 0x7FD8A8C0 stores these per-level values ([0x7FDE822C] = the level): the detail map's and the
// colour map's repeat (TerrainDetailScale? 0x7FC0806C, TerrainColourScale? 0x7FC080F8)
constexpr gaddr::GameAddr kDetailScales{0x7FDBA4BCu}, kColorScales{0x7FDBA524u};

// the layer's texture matrix as HeightTerrainLoadLayers builds it: scale (8 su, 8 sv), rotate about z by the record's
// degrees, the second column moved to the third (uv from x and z), the second row negated, all x 1 / 128, plus the
// offset, then translated by minus the texture origin (+0x478 / +0x47A); rows 0 and 1 of the 3 x 4
void layerMatrix(float su, float sv, float deg, float ou, float ov, float tx, float tz, float out[8]) {
    const float r = deg * 0.017453292f, c = std::cos(r), s = std::sin(r);
    float m[2][4] = {{8.f * su * c, 0.f, -8.f * sv * s, 0.f}, {-8.f * su * s, 0.f, -8.f * sv * c, 0.f}};
    for (auto& row : m)
        for (float& v : row) v *= 1.f / 128.f;
    m[0][3] += ou, m[1][3] += ov;
    for (auto& row : m) row[3] += row[0] * -tx + row[2] * -tz;
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 4; k++) out[4 * i + k] = m[i][k];
}

struct MapJob {
    HeightSource src;
    u32 tilesX = 0, tilesZ = 0;          // the host map's (the surface is laid out on its tiles)
    float detailScale = 0, colorScale = 0, cloudScale[2] = {};
};

// Builds the surface on any thread (disc reads, decoding); "" fine, else why not
std::string discSurface(const MapJob& job, gfx::TerrainSurface& sf, std::string& note) {
    const std::vector<u8> dat = assets::partFile(job.src.level, job.src.part, "dat");
    if (dat.size() < 0x60) return "its map could not be read from the disc";
    const auto in = [&](u32 a, u32 n) { return u64(a) + n <= dat.size(); };
    const auto b16 = [&](u32 a) -> u32 { return in(a, 2) ? u32(dat[a]) << 8 | dat[a + 1] : 0; };
    const auto b32 = [&](u32 a) -> u32 { return in(a, 4) ? u32(dat[a]) << 24 | u32(dat[a + 1]) << 16 | u32(dat[a + 2]) << 8 | dat[a + 3] : 0; };
    const auto bf = [&](u32 a) { return bflt(b32(a)); };
    const u32 base = b32(0x5C);
    if (!b32(0x58) || !in(base, kHeaderSize)) return "that map has no ground";
    // a texture by its hash: the level's shared part first, then the heightmap's own part
    const auto texture = [&](u32 hashAt, u32 fmt, u32 w, u32 h, std::vector<u8>& rgba) {
        const u32 bytes = gxTexBytes(fmt, w, h);
        if (!bytes || !in(hashAt, 20)) return false;
        for (const int p : {0, job.src.part}) {
            const std::vector<u8> raw = assets::poolTexture(job.src.level, p, &dat[hashAt], bytes);
            if (!raw.empty()) return gxDecode(fmt, w, h, raw.data(), rgba);
        }
        return false;
    };
    // the layers: each different hash one texture, in first-use order (as the game numbers them)
    const u32 layers = std::min<u32>(b16(base + 0x47C), 16), lt = base + b32(base + 0x480);
    if (!layers || !in(lt, layers * 0x30)) return "that map has no ground textures";
    std::vector<u32> firstUse;  // per texture: the record that has it first
    for (u32 l = 0; l < layers; l++) {
        u32 t = 0;
        while (t < firstUse.size() && memcmp(&dat[lt + 0x30 * firstUse[t]], &dat[lt + 0x30 * l], 20)) t++;
        if (t == firstUse.size()) firstUse.push_back(l);
        sf.layerTex[l] = t;
        const u32 q = lt + 0x30 * l;
        layerMatrix(bf(q + 0x1C), bf(q + 0x20), bf(q + 0x24), bf(q + 0x28), bf(q + 0x2C), float(b16(base + 0x478)),
                    float(b16(base + 0x47A)), sf.layerMtx[l]);
    }
    const u32 unique = u32(firstUse.size());
    std::vector<std::vector<u8>> imgs(unique);
    std::vector<u32> ws(unique, 4), hs(unique, 4);
    u32 W = 1, H = 1, missing = 0;
    for (u32 i = 0; i < unique; i++) {
        const u32 q = lt + 0x30 * firstUse[i], w = b16(q + 0x14), h = b16(q + 0x16);
        if (!w || !h || w > 4096 || h > 4096 || !texture(q, 0xE, w, h, imgs[i])) {
            imgs[i].assign(4 * 4 * 4, 128), missing++;
            continue;
        }
        ws[i] = w, hs[i] = h;
        W = std::max(W, std::min(w, kMaxTexSize)), H = std::max(H, std::min(h, kMaxTexSize));
    }
    if (missing == unique) return "its ground textures were not found on the disc";
    sf.texW = W, sf.texH = H, sf.texLayers = unique, sf.texMips = mipCount(W, H);
    for (u32 i = 0; i < unique; i++) appendMips(resample(imgs[i], ws[i], hs[i], W, H), W, H, sf.texMips, sf.texels);
    // (its cut-out layer would cut holes down to that map's water, which this map hasn't got)
    sf.cutout = -1;
    // per tile: its MetaInfo word, the map centred on this one's tiles (a smaller map's edge tiles carry on outwards)
    const std::vector<u8> meta = assets::partFile(job.src.level, job.src.part, "mixmaps/MetaInfo_0");
    const u32 sw = b16(base + 0x34), sh = b16(base + 0x36);
    if (!sw || !sh || meta.size() < size_t(sw) * sh * 4) return "its tile list could not be read";
    sf.tilesX = job.tilesX, sf.tilesZ = job.tilesZ;
    sf.tiles.resize(size_t(job.tilesX) * job.tilesZ);
    const int ox = int(std::floor((int(sw) - int(job.tilesX)) / 2.0)), oz = int(std::floor((int(sh) - int(job.tilesZ)) / 2.0));
    for (u32 z = 0; z < job.tilesZ; z++)
        for (u32 x = 0; x < job.tilesX; x++) {
            const u32 sx = u32(std::clamp(int(x) + ox, 0, int(sw) - 1)), sz = u32(std::clamp(int(z) + oz, 0, int(sh) - 1));
            const u8* m = &meta[(size_t(sz) * sw + sx) * 4];
            sf.tiles[size_t(z) * job.tilesX + x] = u32(m[0]) << 24 | u32(m[1]) << 16 | u32(m[2]) << 8 | m[3];
        }
    // the masks, into atlas layers (as buildSurface)
    const std::vector<u8> mix = assets::partFile(job.src.level, job.src.part, "mixmaps/MixInfo_0");
    const std::vector<u8> data = assets::partFile(job.src.level, job.src.part, "mixmaps/Data_0");
    if (mix.size() >= 4 && !data.empty()) {
        const auto m32 = [&](size_t a) { return u32(mix[a]) << 24 | u32(mix[a + 1]) << 16 | u32(mix[a + 2]) << 8 | mix[a + 3]; };
        const u32 per = (gfx::kTerrainMaskAtlas / 32) * (gfx::kTerrainMaskAtlas / 32), row = gfx::kTerrainMaskAtlas / 32;
        sf.masks = std::min<u32>(m32(0), std::min<u32>(u32(mix.size() / 4) - 1, 0x10000));
        sf.maskLayers = (sf.masks + per - 1) / per;
        sf.maskTexels.assign(size_t(sf.maskLayers) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2, 0);
        std::vector<u8> rgba;
        for (u32 i = 0; i < sf.masks; i++) {
            const u32 off = m32(4 + 4 * size_t(i));
            const bool dbl = off >> 31;
            const u32 fmt = dbl ? 0x2 : 0x0, bytes = gxTexBytes(fmt, 32, 32), at = off & 0x7FFFFFFF;
            if (u64(at) + bytes > data.size() || !gxDecode(fmt, 32, 32, &data[at], rgba)) continue;
            const u32 layer = i / per, cell = i % per, ox2 = (cell % row) * 32, oy2 = (cell / row) * 32;
            u8* dst = &sf.maskTexels[size_t(layer) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2];
            for (u32 y = 0; y < 32; y++)
                for (u32 x = 0; x < 32; x++) {
                    u8* d = dst + (size_t(oy2 + y) * gfx::kTerrainMaskAtlas + ox2 + x) * 2;
                    d[0] = rgba[(y * 32 + x) * 4];
                    d[1] = rgba[(y * 32 + x) * 4 + 3];
                }
        }
    }
    // the colour map, the detail map (sand ripples) and the cloud shadows
    const auto extra = [&](u32 sizeAt, u32 hashAt, u32 fmt, u32& w, u32& h, u32& mips, std::vector<u8>& texels) {
        const u32 tw = b16(base + sizeAt), th = b16(base + sizeAt + 2);
        std::vector<u8> rgba;
        if (!tw || !th || tw > 4096 || th > 4096 || !texture(base + hashAt, fmt, tw, th, rgba)) return false;
        w = tw, h = th, mips = mipCount(tw, th);
        appendMips(std::move(rgba), tw, th, mips, texels);
        return true;
    };
    if (job.colorScale > 0 && extra(0x48C, 0x4AC, 0xE, sf.colorW, sf.colorH, sf.colorMips, sf.colorTexels))
        sf.colorScale = job.colorScale;
    if (job.detailScale > 0 && extra(0x488, 0x498, 0x0, sf.detailW, sf.detailH, sf.detailMips, sf.detailTexels))
        sf.detailScale = job.detailScale;
    if (job.cloudScale[0] > 0 && extra(0x490, 0x4C0, 0x0, sf.cloudW, sf.cloudH, sf.cloudMips, sf.cloudTexels))
        sf.cloudScale[0] = job.cloudScale[0], sf.cloudScale[1] = job.cloudScale[1];
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "ground look of %s read from the disc: %u layers, %u textures at %ux%u (%u not found), %u masks, "
                  "colour map %ux%u, detail %ux%u, clouds %ux%u",
                  job.src.name, layers, unique, W, H, missing, sf.masks, sf.colorW, sf.colorH, sf.detailW, sf.detailH,
                  sf.cloudW, sf.cloudH);
    note = buf;
    return "";
}

struct MapDone {
    u64 gen = 0;
    int level = kGroundMapOwn;
    std::shared_ptr<gfx::TerrainSurface> sf;
    std::string why, note;
    bool done = false;
} s_mapDone;

void adoptMap(int map, std::shared_ptr<gfx::TerrainSurface> sf) {
    sf->version = ++s_version;
    s_mapSurface = std::move(sf);
    s_mapHeader = firstHeader();
    // (read during a custom level's load: currentId is still "" then, and its first build, once it runs, dropped the
    //  look as another level's: a saved Kothlis ground came back as Tatooine sand, 2026-12-08)
    s_mapLevel = level::loadingId();
    s_groundMap = map;
    if (s_built.heights) {  // (only the look changes: the heights, chunks and shadow stay)
        s_built.surface = dressFull(s_mapSurface);
        s_built.planetMap = buildPlanetMap(s_built.surface.get());
    }
}
}  // namespace

int groundMap() { return s_groundMap; }

std::string setGroundMap(int map, bool wait) {
    const u32 hdr = firstHeader();
    if (!hdr) return "this host has no heightmap ground";
    {
        std::lock_guard lk(s_mapMu);
        s_mapGen++;  // (drops a read still running)
    }
    if (map == kGroundMapOwn || map == s_hostLevel) {
        if (!s_mapSurface) return "";
        s_mapSurface.reset();
        s_groundMap = kGroundMapOwn;
        s_built = Built{};  // (built again from the host's own textures)
        lua::log("terrain: ground look: the map's own");
        return "";
    }
    const auto src = std::find_if(kSources.begin(), kSources.end(), [&](const HeightSource& s) { return s.level == map; });
    if (src == kSources.end()) return "no ground map to take from that level";
    MapJob job;
    job.src = *src;
    job.tilesX = rd16(hdr + 0x34), job.tilesZ = rd16(hdr + 0x36);
    if (map >= 0 && map < 20) job.detailScale = rdf(kDetailScales + 4 * u32(map)) / 128.f,
                                  job.colorScale = rdf(kColorScales + 4 * u32(map)) / 128.f;
    job.cloudScale[0] = rdf(kCloudScale) / 128.f, job.cloudScale[1] = rdf(kCloudScale) * rdf(kCloudScale + 4) / 128.f;
    if (wait) {
        auto sf = std::make_shared<gfx::TerrainSurface>();
        std::string note;
        if (const std::string why = discSurface(job, *sf, note); !why.empty()) return why;
        lua::log("terrain: %s", note.c_str());
        adoptMap(map, std::move(sf));
        return "";
    }
    u64 gen;
    {
        std::lock_guard lk(s_mapMu);
        gen = s_mapGen;
    }
    std::thread([job, gen, map] {
        auto sf = std::make_shared<gfx::TerrainSurface>();
        std::string why, note;
        try {
            why = discSurface(job, *sf, note);
        } catch (...) {
            why = "reading it failed";
        }
        std::lock_guard lk(s_mapMu);
        if (gen != s_mapGen) return;
        s_mapDone = MapDone{gen, map, why.empty() ? std::move(sf) : nullptr, why, note, true};
    }).detach();
    return "";
}

// (each frame, game thread: a finished read goes in)
void pollGroundMap() {
    MapDone d;
    {
        std::lock_guard lk(s_mapMu);
        if (!s_mapDone.done) return;
        d = std::move(s_mapDone);
        s_mapDone = MapDone{};
        if (d.gen != s_mapGen) return;
    }
    if (!d.sf) {
        lua::log("terrain: ground look of l%02d: %s", d.level, d.why.c_str());
        return;
    }
    lua::log("terrain: %s", d.note.c_str());
    adoptMap(d.level, std::move(d.sf));
}

// ---- painting the heights (terrain.h; a tool's paint window submits the strokes) -----------------------------------
// The window paints a copy of the dense samples; a stroke comes back here (submitPaint, render thread) and is written
// at the next drawn frame (paintTick, game thread): the dense samples and the tile bounds into the game's heightmap
// (collision, AI and the ground's height queries use them at once), then our ground's heights are built again with its
// look kept. The baked sun shadow is dropped (it was baked for the old hills), as for a copied shape.
namespace {
std::mutex s_paintMu;
std::shared_ptr<const PaintGrid> s_paintGrid;  // (s_paintMu) what the window paints on
bool s_paintStale = true;                      // the game's samples changed: publish again (game thread)
bool s_painted = false;                        // the samples are the paint window's, not the shape's
u64 s_paintGen = 0;
struct PaintJob {
    u64 gen = 0;
    std::vector<s8> samples;
    bool on = false;
} s_paintJob;  // (s_paintMu)
std::atomic<bool> s_paintOpen{false};
std::atomic<bool> s_brushOn{false};
std::atomic<double> s_paintSeen{-1.0};  // nowSec() of the last paintTick (our ground drawn): the grid is current
// raised areas (trees FOREST, 2026-12-12: Yavin's jungle is raised ground under the canopy): squares of samples
// lifted over the ground they had before the first raise (s_areaBase), or put back to it; applied in paintTick, one
// rebuild a frame
struct AreaReq {
    std::vector<float> pts;  // x, z pairs (world)
    float half = 32.f;       // half the square's side (world units)
    float by = 0.f;          // world units over the base
    float slope = 0.f;       // raise: the height runs down to the base over this far past the square, rounded (0: a wall)
    float bumps = 0.f;       // raise: lumps up and down this far (world units) on the raised top
    bool reset = false;
};
// Yavin's jungle top (l17 part 1 heightmap, measured 2026-12-12): samples 88-127 (x 0.65), lumps 2-4 samples (32-64
// units) wide, +- 10-13 units. The lumps are Yavin's own (2026-12-12: noise "still just looks like lumpy ground"):
// a 64 x 64 sample patch of its jungle top (dense row 495, column 31: all over 80 there), less its mean, tiled
// mirrored; value noise (3 and 1.5 samples) when the disc's map can't be read. In world units for bumps 12; fixed per
// spot, so strokes agree
constexpr int kLumpN = 64;
float yavinLump(int c, int r) {
    static std::vector<float> s_patch;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        std::string why;
        if (const std::shared_ptr<const HeightSet> y = sourceHeights(17, why);
            y && y->cols() >= 31 + kLumpN && y->rows() >= 495 + kLumpN) {
            std::vector<float> p(size_t(kLumpN) * kLumpN);
            float mean = 0;
            for (int j = 0; j < kLumpN; j++)
                for (int i = 0; i < kLumpN; i++) mean += p[size_t(j) * kLumpN + i] = float(y->dense[size_t(495 + j) * y->cols() + 31 + i]);
            mean /= float(p.size());
            float lo = 1e9f;
            for (float& v : p) v = (v - mean) * y->scale, lo = std::min(lo, v);
            if (lo > -60.f) s_patch = std::move(p);  // (a sane patch: lumps, not a cliff)
        }
        lua::log("terrain: forest lumps: %s", s_patch.empty() ? ("noise (" + why + ")").c_str() : "Yavin's jungle top");
    }
    if (s_patch.empty()) return NAN;
    const auto m = [](int v) {
        v = ((v % (2 * kLumpN)) + 2 * kLumpN) % (2 * kLumpN);
        return v < kLumpN ? v : 2 * kLumpN - 1 - v;
    };
    return s_patch[size_t(m(r)) * kLumpN + m(c)];
}
float lumpNoise(int c, int r) {
    const auto hash = [](int x, int z) {
        u32 h = u32(x) * 374761393u + u32(z) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return float((h ^ (h >> 16)) & 0xFFFF) / 32767.5f - 1.f;
    };
    const auto octave = [&](float x, float z) {
        const int x0 = int(std::floor(x)), z0 = int(std::floor(z));
        float fx = x - float(x0), fz = z - float(z0);
        fx = fx * fx * (3.f - 2.f * fx), fz = fz * fz * (3.f - 2.f * fz);
        const float a = hash(x0, z0) + (hash(x0 + 1, z0) - hash(x0, z0)) * fx;
        const float b = hash(x0, z0 + 1) + (hash(x0 + 1, z0 + 1) - hash(x0, z0 + 1)) * fx;
        return a + (b - a) * fz;
    };
    return 0.7f * octave(float(c) / 3.f, float(r) / 3.f) + 0.3f * octave(float(c) / 1.5f + 17.f, float(r) / 1.5f + 31.f);
}
std::vector<AreaReq> s_areaReqs;
std::vector<s8> s_areaBase;  // the samples before any raise (cleared when a paint stroke or a new map changes them)
u32 s_areaBaseHdr = 0;
void paintChanged(bool painted) {
    s_painted = painted;
    s_paintStale = true;
}
}  // namespace

bool painted() { return s_painted; }
std::shared_ptr<const PaintGrid> paintGrid() {
    if (nowSec() - s_paintSeen.load() > 1.0) return nullptr;  // (our ground isn't drawn: no custom level, or left it)
    std::lock_guard lk(s_paintMu);
    return s_paintGrid;
}
void submitPaint(u64 gen, std::vector<s8> samples) {
    std::lock_guard lk(s_paintMu);
    s_paintJob.gen = gen, s_paintJob.samples = std::move(samples), s_paintJob.on = true;
}
int areaChange(const std::vector<float>& pts, float half, float by, bool reset, float slope, float bumps) {
    if (!ownActive() || pts.size() < 2) return 0;
    AreaReq q;
    q.pts = pts, q.half = std::max(half, 1.f), q.by = by, q.reset = reset, q.slope = std::clamp(slope, 0.f, 2000.f);
    q.bumps = std::clamp(bumps, 0.f, 200.f);
    s_areaReqs.push_back(std::move(q));
    return int(pts.size() / 2);
}
int areaTexture(const std::vector<float>& pts, float half, int layer) {
    const u32 hdr = firstHeader();
    if (!ownActive() || !hdr || pts.size() < 2) return 0;
    const float cx = rdf(hdr + 0x24), cz = rdf(hdr + 0x2C), ox = rdf(hdr + 0x00), oz = rdf(hdr + 0x08);
    if (!(cx > 0) || !(cz > 0)) return 0;
    textureStroke(true);
    for (size_t i = 0; i + 1 < pts.size(); i += 2)
        textureDab((pts[i] - ox) / cx, (pts[i + 1] - oz) / cz, half * 1.3f / cx, layer);
    textureStroke(false);
    return int(pts.size() / 2);
}
bool paintOpen() { return s_paintOpen.load(); }
void setPaintOpen(bool on) { s_paintOpen = on; }
bool brushOn() { return s_brushOn.load(); }
void setBrushOn(bool on) { s_brushOn = on; }

std::string heightmapPng() {
    const std::string thumb = level::thumbnailPath(level::currentId());  // (<the level's folder>\thumbnail.png)
    if (thumb.empty()) return "";
    const std::u8string u = (std::filesystem::path(std::u8string(thumb.begin(), thumb.end())).parent_path() / "terrainHeightmap.png").u8string();
    return std::string(u.begin(), u.end());
}

namespace {
// the game's dense samples, as the window's grid
void publishGrid(u32 hdr) {
    s_paintStale = false;
    HeightSet h;
    std::string why;
    std::shared_ptr<PaintGrid> g;
    if (readGuestHeights(hdr, h, why)) {
        g = std::make_shared<PaintGrid>();
        g->cols = h.cols(), g->rows = h.rows();
        g->samples = std::move(h.dense);
        g->cell[0] = rdf(hdr + 0x24), g->cell[1] = rdf(hdr + 0x2C);
        g->origin[0] = rdf(hdr + 0x00) + float(8 * h.wx) * g->cell[0];
        g->origin[1] = rdf(hdr + 0x08) + float(8 * h.wz) * g->cell[1];
        g->baseY = rdf(hdr + 0x04), g->scale = h.scale;
        g->hasWater = h.hasWater, g->water = h.water;
        g->tilesX = h.tilesX, g->tilesZ = h.tilesZ, g->windowX = h.wx, g->windowZ = h.wz;
        g->gen = ++s_paintGen;
        g->heightmapPng = heightmapPng();
    } else {
        lua::log("terrain: paint: the heights can't be read (%s)", why.c_str());
    }
    std::lock_guard lk(s_paintMu);
    s_paintGrid = std::move(g);
}

// writes a painted dense window into the game's samples (its own size only), the tiles' bounds from it
bool writePainted(u32 hdr, const std::vector<s8>& samples, std::string& why) {
    HeightSet h;
    if (!readGuestHeights(hdr, h, why)) return false;
    if (samples.size() != h.dense.size()) return why = "the paint is for another map size", false;
    h.dense = samples;
    boundsFromDense(h);
    writeGuestHeights(hdr, h);
    s_reshapedHeader = hdr;  // (the baked shadow belongs to the old hills)
    paintChanged(true);
    outerReapply(hdr, false);  // (the plain past the window follows the painted edge)
    return true;
}

// once per drawn frame (queueFrame), before the ground is built: a stroke from the window, a grid to publish
void paintTick(Ctx& c, u32 hdr) {
    s_paintSeen = nowSec();
    PaintJob job;
    {
        std::lock_guard lk(s_paintMu);
        if (s_paintJob.on) job = std::move(s_paintJob), s_paintJob = PaintJob{};
        if (s_paintGrid && s_paintGrid->gen != s_paintGen) s_paintStale = true;
    }
    static u32 s_lastHeader = 0;
    static std::string s_lastLevel;
    if (hdr != s_lastHeader || level::currentId() != s_lastLevel) {
        s_lastHeader = hdr, s_lastLevel = level::currentId();
        s_paintStale = true;
    }
    if (job.on) s_areaBase.clear();  // (the window's stroke is the new base)
    bool areas = false;
    if (!s_areaReqs.empty()) {
        std::vector<AreaReq> reqs;
        reqs.swap(s_areaReqs);
        HeightSet h;
        std::string why;
        if (readGuestHeights(hdr, h, why)) {
            if (s_areaBaseHdr != hdr || s_areaBase.size() != h.dense.size()) s_areaBase = h.dense, s_areaBaseHdr = hdr;
            const float cx = rdf(hdr + 0x24), cz = rdf(hdr + 0x2C);
            const float ox = rdf(hdr + 0x00) + float(8 * h.wx) * cx, oz = rdf(hdr + 0x08) + float(8 * h.wz) * cz;
            const int cols = int(h.cols()), rows = int(h.rows());
            for (const AreaReq& q : reqs) {
                const int up = int(std::lround(q.by / h.scale));
                const float reach = q.half + (q.reset ? 0.f : q.slope);
                for (size_t i = 0; i + 1 < q.pts.size(); i += 2) {
                    const float px = q.pts[i], pz = q.pts[i + 1];
                    const int c0 = std::max(0, int(std::ceil((px - reach - ox) / cx))),
                              c1 = std::min(cols - 1, int(std::floor((px + reach - ox) / cx)));
                    const int r0 = std::max(0, int(std::ceil((pz - reach - oz) / cz))),
                              r1 = std::min(rows - 1, int(std::floor((pz + reach - oz) / cz)));
                    for (int r = r0; r <= r1; r++)
                        for (int c = c0; c <= c1; c++) {
                            const size_t k = size_t(r) * cols + c;
                            const int base = s_areaBase[k];
                            float t = 1.f;
                            if (!q.reset && q.slope > 0) {  // (past the square: down a smooth slope, round at the corners)
                                const float dx = std::max(0.f, std::abs(ox + float(c) * cx - px) - q.half),
                                            dz = std::max(0.f, std::abs(oz + float(r) * cz - pz) - q.half);
                                t = 1.f - std::min(1.f, std::sqrt(dx * dx + dz * dz) / q.slope);
                                t = t * t * (3.f - 2.f * t);
                            }
                            float bump = 0.f;
                            if (q.bumps > 0) {
                                const int gc = int(h.wx) * 8 + c, gr = int(h.wz) * 8 + r;
                                const float yl = yavinLump(gc, gr);
                                bump = (std::isnan(yl) ? lumpNoise(gc, gr) * 12.f : yl) * (q.bumps / 12.f) / h.scale;
                            }
                            // (a sample holds -128..127: a top that would pass it comes down to leave the lumps room,
                            // else they were cut off flat; 2026-12-12 "idk why it still looks flat")
                            const int room = int(std::ceil(q.bumps / h.scale));
                            const int top = std::max(0, std::min(up, 127 - room - base));
                            const int lift = int(std::lround((float(top) + bump) * t));
                            const s8 v = q.reset ? s8(base) : s8(std::max(int(h.dense[k]), std::clamp(base + lift, -128, 127)));
                            if (v != h.dense[k]) h.dense[k] = v, areas = true;
                        }
                }
            }
            if (areas) {
                boundsFromDense(h);
                writeGuestHeights(hdr, h);
                s_reshapedHeader = hdr;
                paintChanged(true);
            }
        } else {
            lua::log("terrain: raise_area: %s", why.c_str());
        }
    }
    if (job.on && job.gen == s_paintGen) {
        std::string why;
        if (writePainted(hdr, job.samples, why)) {
            // our ground again from the new samples, its look kept (a few ms, not the textures' read)
            s_keepLook = true;
            build(c, hdr);
            s_keepLook = false;
        } else {
            lua::log("terrain: paint: %s", why.c_str());
        }
    } else if (job.on) {
        lua::log("terrain: paint: a stroke for an older ground was dropped");
    }
    if (areas) {
        s_keepLook = true;
        build(c, hdr);
        s_keepLook = false;
    }
    if (s_paintStale && (s_paintOpen.load() || s_brushOn.load() || job.on)) publishGrid(hdr);
}
}  // namespace

std::vector<u8> paintedFile() {
    const u32 hdr = firstHeader();
    HeightSet h;
    std::string why;
    if (!s_painted || !hdr || !readGuestHeights(hdr, h, why)) return {};
    std::vector<u8> out = {'R', '2', 'H', 'M', u8(h.cols() >> 8), u8(h.cols()), u8(h.rows() >> 8), u8(h.rows())};
    for (s8 v : h.dense) out.push_back(u8(v));
    return out;
}

std::string loadPainted(const std::vector<u8>& file) {
    const u32 hdr = firstHeader();
    if (!hdr) return "this host has no heightmap ground";
    if (file.size() < 8 || file[0] != 'R' || file[1] != '2' || file[2] != 'H' || file[3] != 'M') return "not a painted heightmap";
    const u32 cols = u32(file[4]) << 8 | file[5], rows = u32(file[6]) << 8 | file[7];
    if (size_t(cols) * rows + 8 != file.size()) return "the file is cut off";
    std::vector<s8> samples(file.begin() + 8, file.end());
    std::string why;
    HeightSet h;
    if (!readGuestHeights(hdr, h, why)) return why;
    if (h.cols() != cols || h.rows() != rows) return "painted for another map size";
    if (!writePainted(hdr, samples, why)) return why;
    s_built = Built{};  // (the level's start: built in full at the first draw)
    lua::log("terrain: painted heights loaded (%u x %u samples)", cols, rows);
    return "";
}

// ---- own ground textures (2026-12-08: "how do I do my own textures for custom missions"; PNG layers were chosen
// plus painting where they go) ------------------------------------------------------------------------------------------
// textures\layer_N.png in the level's folder (N 0-15) replaces the map's layer N (its own spot on the ground, its own
// texture scale), or adds a new layer past the map's own (scaled like layer 0, or textures\textures.json
// {"layer_12": {"repeat": 512}}: model units per repeat, 16 a cell). The paint (8 cells a tile, one per heightmap cell)
// says which layer covers a cell; a painted cell beats the map's own layout. Each tile it touches gets its own blend
// of up to 3 layers and its own mask (in atlas layers after the map's own masks), soft over about a cell, as the game
// blends its own tiles (HeightTerrainMaterialSet: terrain_draw.cpp ground()). The look over the map's is "dressed":
// the base stays as it was read (s_dressBase), each change makes a new surface from the last one.
namespace {
constexpr u32 kTexCells = 8;          // paint cells a tile, each way
constexpr u8 kUnpainted = 255;
constexpr u32 kNoSlot = 0xFFFFFFFFu;
constexpr u32 kMaxOwnTex = 1024;      // the largest a PNG layer is kept (bigger: scaled down)
constexpr size_t kTexUndoDepth = 40;
struct OwnLayer {
    std::vector<u8> rgba;
    u32 w = 0, h = 0;
    float repeat = 0;  // model units per repeat, 0: the map's (its own layer's, or layer 0's for a new one)
    bool hasMtx = false;
    float mtx[8] = {};  // (hasMtx) its own model position -> uv, as TerrainSurface::layerMtx (the forest layer: Yavin's)
};
std::map<int, OwnLayer> s_ownLayers;  // layer -> its PNG
std::string s_texDir;                 // the level's folder they came from (UTF-8; "" none)
std::vector<u8> s_texPaint;           // (s_texW x s_texH) cells: the painted layer or kUnpainted
u32 s_texW = 0, s_texH = 0;
std::shared_ptr<const gfx::TerrainSurface> s_dressBase;  // the map's own look (as read)
std::shared_ptr<const gfx::TerrainSurface> s_dressed;    // ours over it (null: the base as it is)
std::vector<u32> s_tileSlot;           // per tile its own mask slot (kNoSlot: none)
std::vector<u32> s_freeSlots;
u32 s_nextSlot = 0;
bool s_dressStale = false;             // dress again in full at the next drawn frame
bool s_planetStale = false;            // the shader planet's colours, once the stroke ends
double s_texPublished = 0;
int s_texDirty[4] = {0, 0, -1, -1};    // tiles x0, z0, x1, z1 (x1 < x0: none)
// from the brush (render thread) to texTick (game thread), in order
struct TexReq {
    enum Kind { Begin, Dab, End, Undo, Redo } kind = Dab;
    float x = 0, z = 0, r = 0;
    int layer = 0;
};
std::mutex s_texMu;
std::vector<TexReq> s_texReqs;         // (s_texMu)
std::vector<TexLayer> s_layerInfo;     // (s_texMu) what the brush offers
using CellEdit = std::vector<std::pair<u32, u8>>;  // cell, its value before
std::vector<CellEdit> s_texUndo, s_texRedo;
std::unordered_map<u32, u8> s_strokeOld;  // the stroke's cells as they were
bool s_inStroke = false;

std::filesystem::path u8path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

bool readPngRgba(const std::filesystem::path& p, std::vector<u8>& rgba, u32& w, u32& h) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, bytes.data(), bytes.size())) return false;
    img.format = PNG_FORMAT_RGBA;
    w = img.width, h = img.height;
    rgba.assign(PNG_IMAGE_SIZE(img), 0);
    if (w < 1 || h < 1 || !png_image_finish_read(&img, nullptr, rgba.data(), 0, nullptr)) {
        png_image_free(&img);
        return false;
    }
    return true;
}

// the map's own layer count: the highest layer its tiles use, + 1
u32 layerCountOf(const gfx::TerrainSurface& sf) {
    u32 n = 1;
    for (u32 info : sf.tiles) {
        const u32 count = std::clamp<u32>(info & 3, 1, 3);
        for (u32 k = 0; k < count; k++) n = std::max(n, ((info >> (4 + 4 * k)) & 15) + 1);
    }
    return n;
}

size_t texLayerBytes(const gfx::TerrainSurface& sf) {
    size_t n = 0;
    for (u32 m = 0; m < sf.texMips; m++) n += size_t(std::max(1u, sf.texW >> m)) * std::max(1u, sf.texH >> m) * 4;
    return n;
}

// per texture its average colour (its last mip)
std::vector<std::array<u8, 3>> textureAverages(const gfx::TerrainSurface& sf) {
    std::vector<std::array<u8, 3>> out(sf.texLayers, std::array<u8, 3>{128, 128, 128});
    if (!sf.texMips) return out;
    const size_t per = texLayerBytes(sf);
    const size_t last = size_t(std::max(1u, sf.texW >> (sf.texMips - 1))) * std::max(1u, sf.texH >> (sf.texMips - 1));
    for (u32 t = 0; t < sf.texLayers; t++) {
        const size_t at = per * (t + 1) - last * 4;
        if (at + last * 4 > sf.texels.size()) continue;
        double s[3] = {};
        for (size_t i = 0; i < last; i++)
            for (int c = 0; c < 3; c++) s[c] += sf.texels[at + i * 4 + c];
        for (int c = 0; c < 3; c++) out[t][c] = u8(std::clamp(s[c] / double(last), 0.0, 255.0));
    }
    return out;
}

void publishLayerInfo(const gfx::TerrainSurface& sf, u32 layers) {
    const auto avg = textureAverages(sf);
    std::vector<TexLayer> info;
    for (u32 l = 0; l < layers && l < 16; l++) {
        TexLayer t;
        t.layer = int(l);
        const u32 tex = std::min(sf.layerTex[l], sf.texLayers ? sf.texLayers - 1 : 0);
        if (tex < avg.size()) t.rgb[0] = avg[tex][0], t.rgb[1] = avg[tex][1], t.rgb[2] = avg[tex][2];
        t.own = s_ownLayers.count(int(l)) != 0;
        info.push_back(t);
    }
    std::lock_guard lk(s_texMu);
    s_layerInfo = std::move(info);
}

constexpr u32 kMaskPer = (gfx::kTerrainMaskAtlas / 32) * (gfx::kTerrainMaskAtlas / 32), kMaskRow = gfx::kTerrainMaskAtlas / 32;
size_t maskTexel(u32 slot, u32 x, u32 y) {
    const u32 layer = slot / kMaskPer, cell = slot % kMaskPer, ox = (cell % kMaskRow) * 32, oy = (cell / kMaskRow) * 32;
    return size_t(layer) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2 + (size_t(oy + y) * gfx::kTerrainMaskAtlas + ox + x) * 2;
}

u32 takeSlot(gfx::TerrainSurface& sf, u32 tile) {
    if (s_tileSlot[tile] != kNoSlot) return s_tileSlot[tile];
    u32 slot;
    if (!s_freeSlots.empty()) {
        slot = s_freeSlots.back();
        s_freeSlots.pop_back();
    } else {
        if (s_nextSlot > 0xFFFF) return kNoSlot;  // (16 bits in the tile's word)
        slot = s_nextSlot++;
    }
    const u32 need = slot / kMaskPer + 1;
    if (need > sf.maskLayers) {
        sf.maskTexels.resize(size_t(need) * gfx::kTerrainMaskAtlas * gfx::kTerrainMaskAtlas * 2, 0);
        sf.maskLayers = need;
    }
    sf.masks = std::max(sf.masks, slot + 1);
    s_tileSlot[tile] = slot;
    return slot;
}
void dropSlot(u32 tile) {
    if (s_tileSlot[tile] == kNoSlot) return;
    s_freeSlots.push_back(s_tileSlot[tile]);
    s_tileSlot[tile] = kNoSlot;
}

// the map's own blend at a mask texel of a tile (weights per layer)
void baseWeights(const gfx::TerrainSurface& base, u32 tile, u32 x, u32 y, float w[16]) {
    const u32 info = base.tiles[tile];
    const u32 count = info & 3, idx = info >> 16;
    const u32 l0 = (info >> 4) & 15, l1 = (info >> 8) & 15, l2 = (info >> 12) & 15;
    if (count < 2) {
        w[l0] += 1.f;
        return;
    }
    float r = 1.f, g = 1.f;
    if (idx < base.masks) {
        const size_t i = maskTexel(idx, x, y);
        if (i + 1 < base.maskTexels.size()) r = base.maskTexels[i] / 255.f, g = base.maskTexels[i + 1] / 255.f;
    }
    if (count == 2) {
        w[l0] += r, w[l1] += 1.f - g;
    } else {
        w[l0] += r, w[l1] += g, w[l2] += std::max(0.f, 1.f - r - g);
    }
}

u8 paintAt(int cx, int cz) {
    cx = std::clamp(cx, 0, int(s_texW) - 1), cz = std::clamp(cz, 0, int(s_texH) - 1);
    return s_texPaint[size_t(cz) * s_texW + size_t(cx)];
}

// one tile's word and mask from the paint over the map's own blend
void dressTile(gfx::TerrainSurface& sf, const gfx::TerrainSurface& base, u32 tx, u32 tz) {
    const u32 tile = tz * sf.tilesX + tx;
    // (a texel's bilinear look reaches one cell past the tile)
    bool touched = false;
    for (int z = int(tz * kTexCells) - 1; z <= int(tz * kTexCells + kTexCells) && !touched; z++)
        for (int x = int(tx * kTexCells) - 1; x <= int(tx * kTexCells + kTexCells); x++)
            if (z >= 0 && x >= 0 && z < int(s_texH) && x < int(s_texW) && paintAt(x, z) != kUnpainted) {
                touched = true;
                break;
            }
    if (!touched) {
        sf.tiles[tile] = base.tiles[tile];
        dropSlot(tile);
        return;
    }
    static std::vector<std::array<float, 16>> wts(32 * 32);
    float sum[16] = {};
    for (u32 y = 0; y < 32; y++)
        for (u32 x = 0; x < 32; x++) {
            // the texel's spot in cells (texel centres on the tile's corners: terrain_draw.cpp ground())
            const float gx = float(tx * kTexCells) + float(x) * 8.f / 31.f, gz = float(tz * kTexCells) + float(y) * 8.f / 31.f;
            const float fx = gx - 0.5f, fz = gz - 0.5f;
            const int x0 = int(std::floor(fx)), z0 = int(std::floor(fz));
            const float ax = fx - float(x0), az = fz - float(z0);
            float pw[16] = {}, p = 0.f;
            const float bw[4] = {(1 - ax) * (1 - az), ax * (1 - az), (1 - ax) * az, ax * az};
            const int ox[4] = {0, 1, 0, 1}, oz[4] = {0, 0, 1, 1};
            for (int k = 0; k < 4; k++) {
                const u8 v = paintAt(x0 + ox[k], z0 + oz[k]);
                if (v != kUnpainted && v < 16) pw[v] += bw[k], p += bw[k];
            }
            float ow[16] = {};
            if (p < 0.999f) baseWeights(base, tile, x, y, ow);
            auto& w = wts[y * 32 + x];
            for (int l = 0; l < 16; l++) {
                w[l] = ow[l] * (1.f - p) + pw[l];
                sum[l] += w[l];
            }
        }
    // the three layers that cover the most
    int top[3] = {-1, -1, -1};
    for (int l = 0; l < 16; l++) {
        if (sum[l] <= 0.f) continue;
        for (int k = 0; k < 3; k++)
            if (top[k] < 0 || sum[l] > sum[top[k]]) {
                for (int m = 2; m > k; m--) top[m] = top[m - 1];
                top[k] = l;
                break;
            }
    }
    if (top[0] < 0) top[0] = 0;
    const float total = sum[0] + sum[1] + sum[2] + sum[3] + sum[4] + sum[5] + sum[6] + sum[7] + sum[8] + sum[9] + sum[10] +
                        sum[11] + sum[12] + sum[13] + sum[14] + sum[15];
    int n = 1;
    for (int k = 1; k < 3; k++)
        if (top[k] >= 0 && sum[top[k]] > total * 0.002f) n = k + 1;
    const u32 l0 = u32(top[0]), l1 = u32(n > 1 ? top[1] : top[0]), l2 = u32(n > 2 ? top[2] : l1);
    const u32 slot = n > 1 ? takeSlot(sf, tile) : kNoSlot;
    if (slot == kNoSlot) {  // (one layer, or out of mask room: the one that covers the most)
        dropSlot(tile);
        sf.tiles[tile] = 1u | l0 << 4 | l0 << 8 | l0 << 12;
        return;
    }
    for (u32 y = 0; y < 32; y++)
        for (u32 x = 0; x < 32; x++) {
            const auto& w = wts[y * 32 + x];
            float a = w[l0], b = w[l1], c = n > 2 ? w[l2] : 0.f;
            float s = a + b + c;
            if (s <= 1e-6f) a = 1.f, b = c = 0.f, s = 1.f;
            const size_t i = maskTexel(slot, x, y);
            if (n == 2) {  // L0 x R + L1 x (1 - G)
                const u8 v = u8(std::lround(255.f * a / s));
                sf.maskTexels[i] = v, sf.maskTexels[i + 1] = v;
            } else {       // L0 x R + L1 x G + L2 x (1 - R - G)
                const int r = int(std::lround(255.f * a / s)), g = std::min(255 - r, int(std::lround(255.f * b / s)));
                sf.maskTexels[i] = u8(r), sf.maskTexels[i + 1] = u8(g);
            }
        }
    sf.tiles[tile] = u32(n) | l0 << 4 | l1 << 8 | l2 << 12 | slot << 16;
}

void dressTiles(gfx::TerrainSurface& sf, const gfx::TerrainSurface& base, int x0, int z0, int x1, int z1) {
    x0 = std::max(x0, 0), z0 = std::max(z0, 0);
    x1 = std::min(x1, int(sf.tilesX) - 1), z1 = std::min(z1, int(sf.tilesZ) - 1);
    for (int z = z0; z <= z1; z++)
        for (int x = x0; x <= x1; x++) dressTile(sf, base, u32(x), u32(z));
}

// the whole look again: the PNG layers in, every painted tile blended
std::shared_ptr<const gfx::TerrainSurface> dressFull(const std::shared_ptr<const gfx::TerrainSurface>& base) {
    s_dressBase = base;
    s_dressed.reset();
    if (!base || !base->tilesX || !base->tilesZ || base->tiles.size() != size_t(base->tilesX) * base->tilesZ) return base;
    const u32 W = base->tilesX * kTexCells, H = base->tilesZ * kTexCells;
    if (s_texW != W || s_texH != H) {
        if (!s_texPaint.empty() && std::any_of(s_texPaint.begin(), s_texPaint.end(), [](u8 v) { return v != kUnpainted; }))
            lua::log("terrain: texture paint for %u x %u cells dropped (this ground has %u x %u)", s_texW, s_texH, W, H);
        s_texW = W, s_texH = H;
        s_texPaint.assign(size_t(W) * H, kUnpainted);
        s_texUndo.clear(), s_texRedo.clear();
    }
    const u32 baseLayers = layerCountOf(*base);
    u32 layers = baseLayers;
    for (const auto& [l, o] : s_ownLayers) layers = std::max(layers, u32(l) + 1);
    const bool painted = std::any_of(s_texPaint.begin(), s_texPaint.end(), [](u8 v) { return v != kUnpainted; });
    if (s_ownLayers.empty() && !painted) {
        publishLayerInfo(*base, layers);
        return base;
    }
    auto sf = std::make_shared<gfx::TerrainSurface>(*base);
    if (!s_ownLayers.empty() && base->texLayers) {
        // one size for all (the largest, up to kMaxOwnTex): the map's textures scaled from their level 0
        u32 tw = base->texW, th = base->texH;
        for (const auto& [l, o] : s_ownLayers) tw = std::max(tw, std::min(o.w, kMaxOwnTex)), th = std::max(th, std::min(o.h, kMaxOwnTex));
        sf->texW = tw, sf->texH = th, sf->texMips = mipCount(tw, th);
        sf->texels.clear();
        const size_t per = texLayerBytes(*base);
        for (u32 t = 0; t < base->texLayers; t++) {
            const std::vector<u8> lvl0(base->texels.begin() + std::ptrdiff_t(per * t),
                                       base->texels.begin() + std::ptrdiff_t(per * t + size_t(base->texW) * base->texH * 4));
            appendMips(resample(lvl0, base->texW, base->texH, tw, th), tw, th, sf->texMips, sf->texels);
        }
        u32 tex = base->texLayers;
        for (const auto& [l, o] : s_ownLayers) {
            appendMips(resample(o.rgba, o.w, o.h, tw, th), tw, th, sf->texMips, sf->texels);
            sf->layerTex[l] = tex++;
            if (u32(l) >= baseLayers) std::memcpy(sf->layerMtx[l], base->layerMtx[0], sizeof sf->layerMtx[l]);
            if (o.hasMtx) std::memcpy(sf->layerMtx[l], o.mtx, sizeof o.mtx);
            if (o.repeat > 0) {  // (model units per repeat, along x and z)
                float m[8] = {1.f / o.repeat, 0, 0, 0, 0, 0, 1.f / o.repeat, 0};
                std::memcpy(sf->layerMtx[l], m, sizeof m);
            }
        }
        sf->texLayers = tex;
    }
    // the masks: ours after the map's own atlas layers (those never change: terrain_draw.cpp uploads only ours again)
    sf->maskKeep = base->maskLayers;
    s_nextSlot = base->maskLayers * kMaskPer;
    s_freeSlots.clear();
    s_tileSlot.assign(base->tiles.size(), kNoSlot);
    dressTiles(*sf, *base, 0, 0, int(sf->tilesX) - 1, int(sf->tilesZ) - 1);
    sf->version = ++s_version;
    sf->baseVersion = sf->version;
    publishLayerInfo(*sf, layers);
    s_dressed = sf;
    return sf;
}

// the paint's changes on the last dressed look (tiles in s_texDirty)
void dressDirty() {
    if (s_texDirty[2] < s_texDirty[0] || !s_dressBase) return;
    const int x0 = s_texDirty[0], z0 = s_texDirty[1], x1 = s_texDirty[2], z1 = s_texDirty[3];
    s_texDirty[0] = 0, s_texDirty[1] = 0, s_texDirty[2] = -1, s_texDirty[3] = -1;
    if (!s_dressed) {  // (the first paint: dressed in full)
        s_built.surface = dressFull(s_dressBase);
        s_planetStale = true;
        return;
    }
    auto sf = std::make_shared<gfx::TerrainSurface>(*s_dressed);
    dressTiles(*sf, *s_dressBase, x0, z0, x1, z1);
    sf->version = ++s_version;  // (baseVersion stays: only the tiles and our masks go up again)
    s_dressed = sf;
    s_built.surface = sf;
}

void markTiles(int cx0, int cz0, int cx1, int cz1) {
    // (a cell's look reaches one cell into the tiles around it)
    const int x0 = (cx0 - 1) / int(kTexCells), z0 = (cz0 - 1) / int(kTexCells);
    const int x1 = (cx1 + 1) / int(kTexCells), z1 = (cz1 + 1) / int(kTexCells);
    if (s_texDirty[2] < s_texDirty[0]) {
        s_texDirty[0] = std::max(x0, 0), s_texDirty[1] = std::max(z0, 0), s_texDirty[2] = x1, s_texDirty[3] = z1;
        return;
    }
    s_texDirty[0] = std::min(s_texDirty[0], std::max(x0, 0)), s_texDirty[1] = std::min(s_texDirty[1], std::max(z0, 0));
    s_texDirty[2] = std::max(s_texDirty[2], x1), s_texDirty[3] = std::max(s_texDirty[3], z1);
}

void setCell(u32 i, u8 v) {
    if (s_texPaint[i] == v) return;
    if (s_inStroke && !s_strokeOld.count(i)) s_strokeOld[i] = s_texPaint[i];
    s_texPaint[i] = v;
}

// undo / redo: the cells back, the step onto the other list
void stepBack(std::vector<CellEdit>& from, std::vector<CellEdit>& to) {
    if (from.empty() || s_inStroke) return;
    CellEdit e = std::move(from.back()), back;
    from.pop_back();
    int x0 = 1 << 30, z0 = 1 << 30, x1 = -1, z1 = -1;
    for (const auto& [i, v] : e) {
        if (i >= s_texPaint.size()) continue;
        back.emplace_back(i, s_texPaint[i]);
        s_texPaint[i] = v;
        const int x = int(i % s_texW), z = int(i / s_texW);
        x0 = std::min(x0, x), z0 = std::min(z0, z), x1 = std::max(x1, x), z1 = std::max(z1, z);
    }
    to.push_back(std::move(back));
    if (x1 >= 0) markTiles(x0, z0, x1, z1);
    s_planetStale = true;
}

// game thread, each drawn frame with our ground built (queueFrame)
void texTick() {
    if (s_dressStale && s_dressBase) {
        s_dressStale = false;
        s_built.surface = dressFull(s_dressBase);
        s_built.planetMap = buildPlanetMap(s_built.surface.get());
    }
    std::vector<TexReq> reqs;
    {
        std::lock_guard lk(s_texMu);
        reqs.swap(s_texReqs);
    }
    bool ended = false;
    for (const TexReq& q : reqs) {
        if (s_texPaint.empty() || !s_dressBase) break;
        switch (q.kind) {
        case TexReq::Begin:
            s_inStroke = true;
            s_strokeOld.clear();
            break;
        case TexReq::End:
            if (s_inStroke && !s_strokeOld.empty()) {
                CellEdit e(s_strokeOld.begin(), s_strokeOld.end());
                s_texUndo.push_back(std::move(e));
                if (s_texUndo.size() > kTexUndoDepth) s_texUndo.erase(s_texUndo.begin());
                s_texRedo.clear();
            }
            s_inStroke = false;
            s_strokeOld.clear();
            ended = true;
            break;
        case TexReq::Undo: stepBack(s_texUndo, s_texRedo), ended = true; break;
        case TexReq::Redo: stepBack(s_texRedo, s_texUndo), ended = true; break;
        case TexReq::Dab: {
            const u8 v = q.layer < 0 ? kUnpainted : u8(std::min(q.layer, 15));
            const float r = std::max(q.r, 0.5f);
            const int x0 = std::max(0, int(std::floor(q.x - r - 0.5f))), x1 = std::min(int(s_texW) - 1, int(std::ceil(q.x + r)));
            const int z0 = std::max(0, int(std::floor(q.z - r - 0.5f))), z1 = std::min(int(s_texH) - 1, int(std::ceil(q.z + r)));
            if (x1 < x0 || z1 < z0) break;
            for (int z = z0; z <= z1; z++)
                for (int x = x0; x <= x1; x++) {
                    const float dx = float(x) + 0.5f - q.x, dz = float(z) + 0.5f - q.z;
                    const bool in = r < 1.f ? (std::abs(dx) <= 0.5f && std::abs(dz) <= 0.5f) : dx * dx + dz * dz <= r * r;
                    if (in) setCell(u32(z) * s_texW + u32(x), v);
                }
            markTiles(x0, z0, x1, z1);
            s_planetStale = true;
            break;
        }
        }
    }
    const double now = nowSec();
    if (s_texDirty[2] >= s_texDirty[0] && (ended || !s_inStroke || now - s_texPublished > 0.15)) {
        dressDirty();
        s_texPublished = now;
    }
    if (s_planetStale && !s_inStroke && s_texDirty[2] < s_texDirty[0]) {
        s_planetStale = false;
        s_built.planetMap = buildPlanetMap(s_built.surface.get());
    }
}

// the folder's PNG layers (and textures.json) into s_ownLayers; a note for the log
std::string readOwnLayers() {
    s_ownLayers.clear();
    if (s_texDir.empty()) return "no level folder";
    const std::filesystem::path dir = u8path(s_texDir) / "textures";
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        std::filesystem::create_directories(dir, ec);  // (made for the PNGs to go in)
        return "no PNGs yet (textures folder made)";
    }
    nlohmann::json cfg;
    if (std::ifstream f(dir / "textures.json"); f) {
        try {
            f >> cfg;
        } catch (...) {
            lua::log("terrain: textures\\textures.json isn't JSON it can read (left out)");
            cfg = nlohmann::json();
        }
    }
    std::string note;
    for (int l = 0; l < 16; l++) {
        const std::string name = "layer_" + std::to_string(l);
        const std::filesystem::path p = dir / (name + ".png");
        if (!std::filesystem::exists(p, ec)) continue;
        OwnLayer o;
        if (!readPngRgba(p, o.rgba, o.w, o.h)) {
            note += name + ".png can't be read; ";
            continue;
        }
        if (cfg.is_object() && cfg.contains(name) && cfg[name].is_object() && cfg[name].contains("repeat") && cfg[name]["repeat"].is_number())
            o.repeat = std::clamp(cfg[name]["repeat"].get<float>(), 8.f, 100000.f);
        char t[96];
        std::snprintf(t, sizeof t, "%s.png %ux%u%s; ", name.c_str(), o.w, o.h, o.repeat > 0 ? " (own repeat)" : "");
        note += t;
        s_ownLayers[l] = std::move(o);
    }
    return note.empty() ? "no layer_N.png in textures" : note;
}

// ---- the forest layer (2026-12-12: the forest "looks good on (most) maps, not just 1 specific map texture"; the pick:
// Yavin's jungle top everywhere plus a tint slider): Yavin's (l17 part 1) layer 0, the texture of its raised
// jungle (every high tile of its map wears layer 0 alone), read from the disc and added to any map's ground as layer
// kForestLayer (over a PNG of that number), with Yavin's own scale. FOREST TINT (0-1) blends its colours, and the
// trees' and canopy's (trees.cpp), from Yavin's own towards the map's main ground layer's average colour.
constexpr int kForestLayer = 15;
std::vector<u8> s_forestRaw;  // Yavin's level 0, RGBA ("" not read yet)
u32 s_forestW = 0, s_forestH = 0;
float s_forestMtx[8] = {};
float s_forestAvg[3] = {78, 84, 52};
bool s_forestTried = false, s_forestOn = false;
float s_forestTintAmt = 0.f;

bool forestRead() {
    if (!s_forestRaw.empty()) return true;
    if (s_forestTried) return false;
    s_forestTried = true;
    const u32 hdr = firstHeader();
    const auto src = std::find_if(kSources.begin(), kSources.end(), [](const HeightSource& s) { return s.level == 17; });
    if (!hdr || src == kSources.end()) return false;
    MapJob job;
    job.src = *src;
    job.tilesX = rd16(hdr + 0x34), job.tilesZ = rd16(hdr + 0x36);
    gfx::TerrainSurface sf;
    std::string note;
    if (const std::string why = discSurface(job, sf, note); !why.empty()) {
        lua::log("terrain: forest layer: Yavin's ground can't be read (%s)", why.c_str());
        return false;
    }
    const u32 t = sf.layerTex[0];
    const size_t per = texLayerBytes(sf), n = size_t(sf.texW) * sf.texH * 4;
    if (!sf.texW || !sf.texH || t >= sf.texLayers || per * t + n > sf.texels.size()) {
        lua::log("terrain: forest layer: Yavin's layer 0 has no texture");
        return false;
    }
    s_forestRaw.assign(sf.texels.begin() + std::ptrdiff_t(per * t), sf.texels.begin() + std::ptrdiff_t(per * t + n));
    s_forestW = sf.texW, s_forestH = sf.texH;
    std::memcpy(s_forestMtx, sf.layerMtx[0], sizeof s_forestMtx);
    double s[3] = {};
    for (size_t i = 0; i < n; i += 4)
        for (int c = 0; c < 3; c++) s[c] += s_forestRaw[i + c];
    for (int c = 0; c < 3; c++) s_forestAvg[c] = float(s[c] / double(n / 4));
    lua::log("terrain: forest layer: Yavin's jungle top %ux%u read", s_forestW, s_forestH);
    return true;
}

// the map's main ground layer (the one most tiles wear first): its average colour
bool mapGroundAverage(float out[3]) {
    const std::shared_ptr<const gfx::TerrainSurface> base = s_dressBase;
    if (!base || base->tiles.empty()) return false;
    std::array<u32, 16> count{};
    for (u32 w : base->tiles) count[(w >> 4) & 15]++;
    const u32 l = u32(std::max_element(count.begin(), count.end()) - count.begin());
    const auto avg = textureAverages(*base);
    const u32 t = base->layerTex[l];
    if (t >= avg.size()) return false;
    for (int c = 0; c < 3; c++) out[c] = float(avg[t][c]);
    return true;
}

// the forest's colour factor (1, 1, 1: Yavin's own)
void forestFactor(float f[3]) {
    f[0] = f[1] = f[2] = 1.f;
    float m[3];
    if (s_forestTintAmt <= 0.f || !mapGroundAverage(m)) return;
    for (int c = 0; c < 3; c++)
        f[c] = 1.f + (std::clamp(m[c] / std::max(s_forestAvg[c], 1.f), 0.25f, 3.f) - 1.f) * s_forestTintAmt;
}

// the forest layer (tinted) into the own layers, the ground dressed again
void forestApply() {
    if (!s_forestOn || !forestRead()) return;
    float f[3];
    forestFactor(f);
    OwnLayer o;
    o.w = s_forestW, o.h = s_forestH, o.rgba = s_forestRaw;
    for (size_t i = 0; i < o.rgba.size(); i += 4)
        for (int c = 0; c < 3; c++) o.rgba[i + c] = u8(std::clamp(float(o.rgba[i + c]) * f[c], 0.f, 255.f));
    o.hasMtx = true;
    std::memcpy(o.mtx, s_forestMtx, sizeof o.mtx);
    s_ownLayers[kForestLayer] = std::move(o);
    s_dressStale = true;
}
}  // namespace

int forestLayer() {
    s_forestOn = true;
    if (!forestRead()) return -1;
    forestApply();
    return kForestLayer;
}
void setForestTint(float t) {
    t = std::clamp(t, 0.f, 1.f);
    if (t == s_forestTintAmt) return;
    s_forestTintAmt = t;
    forestApply();
}
float forestTint() { return s_forestTintAmt; }
bool forestTintFactor(float f[3]) {
    forestFactor(f);
    return f[0] != 1.f || f[1] != 1.f || f[2] != 1.f;
}

std::string loadGroundTextures(const std::string& dir) {
    s_texDir = dir;
    s_forestOn = false;  // (on again when its paint is in texturepaint.r2t)
    s_texPaint.clear(), s_texW = s_texH = 0;
    s_texUndo.clear(), s_texRedo.clear();
    s_inStroke = false;
    std::string note = readOwnLayers();
    if (!dir.empty()) {  // texturepaint.r2t: "R2TP", u16 cols, u16 rows (big endian), then runs of (u8 value, u16 count)
        std::ifstream f(u8path(dir) / "texturepaint.r2t", std::ios::binary);
        if (f) {
            const std::vector<u8> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (b.size() >= 8 && b[0] == 'R' && b[1] == '2' && b[2] == 'T' && b[3] == 'P') {
                const u32 w = u32(b[4]) << 8 | b[5], h = u32(b[6]) << 8 | b[7];
                std::vector<u8> cells;
                cells.reserve(size_t(w) * h);
                for (size_t i = 8; i + 2 < b.size() && cells.size() < size_t(w) * h; i += 3)
                    cells.insert(cells.end(), std::min<size_t>(u32(b[i + 1]) << 8 | b[i + 2], size_t(w) * h - cells.size()), b[i]);
                if (cells.size() == size_t(w) * h) {
                    s_texPaint = std::move(cells), s_texW = w, s_texH = h;
                    note += " texturepaint.r2t loaded";
                    s_forestOn = std::find(s_texPaint.begin(), s_texPaint.end(), u8(kForestLayer)) != s_texPaint.end();
                } else {
                    note += " texturepaint.r2t is cut off (left out)";
                }
            } else {
                note += " texturepaint.r2t isn't a texture paint file (left out)";
            }
        }
    }
    if (s_forestOn) forestApply(), note += " + the forest layer";
    s_dressStale = true;
    return note;
}

std::string reloadGroundTextures() {
    const std::string note = readOwnLayers();
    forestApply();
    s_dressStale = true;
    return note;
}

bool texturePainted() {
    return std::any_of(s_texPaint.begin(), s_texPaint.end(), [](u8 v) { return v != kUnpainted; });
}

std::vector<u8> texturePaintFile() {
    if (!texturePainted() || !s_texW || !s_texH) return {};
    std::vector<u8> out = {'R', '2', 'T', 'P', u8(s_texW >> 8), u8(s_texW), u8(s_texH >> 8), u8(s_texH)};
    for (size_t i = 0; i < s_texPaint.size();) {
        size_t n = 1;
        while (i + n < s_texPaint.size() && s_texPaint[i + n] == s_texPaint[i] && n < 0xFFFF) n++;
        out.push_back(s_texPaint[i]), out.push_back(u8(n >> 8)), out.push_back(u8(n));
        i += n;
    }
    return out;
}

std::vector<TexLayer> textureLayers() {
    std::lock_guard lk(s_texMu);
    return s_layerInfo;
}
void textureStroke(bool begin) {
    std::lock_guard lk(s_texMu);
    TexReq q;
    q.kind = begin ? TexReq::Begin : TexReq::End;
    s_texReqs.push_back(q);
}
void textureDab(float cx, float cz, float radius, int layer) {
    std::lock_guard lk(s_texMu);
    TexReq q;
    q.kind = TexReq::Dab, q.x = cx, q.z = cz, q.r = radius, q.layer = layer;
    s_texReqs.push_back(q);
}
void textureUndo(bool redo) {
    std::lock_guard lk(s_texMu);
    TexReq q;
    q.kind = redo ? TexReq::Redo : TexReq::Undo;
    s_texReqs.push_back(q);
}
std::string groundTexturesDir() {
    if (s_texDir.empty()) return "";
    const std::u8string u = (u8path(s_texDir) / "textures").u8string();
    return std::string(u.begin(), u.end());
}

namespace {
const Built* ensureBuilt(Ctx& c, u32 hdr) {
    if (s_built.header != hdr || s_built.dense != rd32(hdr + 0x90) || s_built.tilesX != rd16(hdr + 0x34) ||
        s_built.tilesZ != rd16(hdr + 0x36) || s_built.level != level::loadingId())
        build(c, hdr);
    return s_built.heights ? &s_built : nullptr;
}

// ---- per drawn view ---------------------------------------------------------------------------------------------
// HeightTerrainBumpScale (0x7FCC64A4; called by HeightTerrainGxSetup 0x7FCC1888, which our ground skips): the sand
// ripples' strength from how close the camera is to the ground (rays from the eye: 0.8 + clamp(nearest - 17.5, 0,
// 40) / 40 x [0x80095FC4]); the game scales its ground's normal matrix by it x [kBumpScale], and with it the emboss
// shift. Our own call, state as it stands (reads only).
float s_lastBumpScale = 1.f;
float bumpScale(Ctx& c) {
    Ctx after;
    ::rt::control::guestCall(c, [](Ctx&) {}, gfn::HeightTerrainBumpScale, &after);
    const double v = after.f[1];
    s_lastBumpScale = std::isfinite(v) && v > 0 && v < 100 ? float(v) : 1.f;
    return s_lastBumpScale;
}

// The shader planet (Look::orbit): from the swap point in the cloud layer (planetSwap of the way from its base to its
// top; 3000 without a layer) up to orbitClimb over the top a planet of planetRadius is drawn behind the ground while
// the ground fades out over it (2026-12-05: seen from low down the planet zoomed in looked bad, so it is never
// shown close: seen from at least a tenth of orbitLook, climbing in even log steps to orbitLook at the band's end).
// Sideways it turns under the eye as the eye moves (one world unit = one unit of its surface), with the map's middle
// at its planet-local +y. Past the band's middle objects under the layer's base (2500 without a layer) aren't drawn
// (hiddenUnderPlanet). Returns how much of the ground still draws over it: 1 = all (no planet: under the swap point,
// or the planet off), 0 = none.
gfx::PlanetFrame s_planetOverlay;  // queuePlanet -> queueFrame: the planet over the fading ground
float queuePlanet(const gfx::TerrainFrame& f, const Built& b, const float eye[3], float far) {
    const weather::Clouds cl = weather::clouds();
    const bool layer = cl.top > cl.base;
    const float top = layer ? float(cl.top) : 3000.f, base = layer ? float(cl.base) : 3000.f;
    const float swapY = base + std::clamp(s_look.planetSwap, 0.f, 1.f) * (top - base);
    if (!s_look.orbit || !(eye[1] > swapY)) {
        s_planetBand = 0.f;
        return 1.f;
    }
    const auto smooth = [](float t) {
        t = std::clamp(t, 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    };
    // the ground's usual height (the chunks' lows), for the height the climb starts from
    float ground = b.origin[1];
    if (!b.chunkMin.empty()) {
        double sum = 0;
        for (float v : b.chunkMin) sum += v;
        ground = float(sum / double(b.chunkMin.size()));
    }
    const float climb = std::max(10.f, s_look.orbitClimb), end = std::max(top + climb, swapY + 10.f);
    const float band = smooth((eye[1] - swapY) / (end - swapY));
    const float h0 = std::max({swapY - ground, 0.1f * s_look.orbitLook, 100.f}), h1 = std::max(s_look.orbitLook, h0);
    const float height = std::exp(std::log(h0) + (std::log(h1) - std::log(h0)) * band);
    // (the flat clouds, Rebel Strike's way: the ground gives way in one step at the deck, inside its white-out)
    const float groundLeft = weather::flatClouds() ? 0.f : 1.f - band;
    s_planetBand = band;
    s_planetBandAt = nowSec();
    const float orbitT = smooth((eye[1] - top) / climb);
    const float radius = std::max(s_look.planetRadius, 1000.f);

    gfx::PlanetFrame p;
    p.map = s_look.textures ? b.planetMap : nullptr;
    for (int i = 0; i < 12; i++) p.view[i] = f.view[i];
    p.height = height;
    p.radius = radius;
    const float cx = f.origin[0] + float(b.heights->w - 1) * f.cellX * 0.5f;
    const float cz = f.origin[2] + float(b.heights->h - 1) * f.cellZ * 0.5f;
    p.mapCentre[0] = cx, p.mapCentre[1] = cz;
    p.mapOrigin[0] = f.origin[0], p.mapOrigin[1] = f.origin[2];
    p.tileSize[0] = 8.f * f.cellX, p.tileSize[1] = 8.f * f.cellZ;
    p.mapRadius = std::hypot(float(b.heights->w - 1) * f.cellX, float(b.heights->h - 1) * f.cellZ) * 0.5f;
    // planet-local = spin x world: turns world up to the eye's spot (its offset from the map's middle, as an arc
    // on the ball), about the line across that offset
    const auto spinFor = [&](float ox, float oz, float m[9]) {
        const float d = std::sqrt(ox * ox + oz * oz), a = d / radius;
        const float k[3] = {d > 1e-3f ? oz / d : 0.f, 0.f, d > 1e-3f ? -ox / d : 0.f};
        const float ca = std::cos(a), sa = std::sin(a);
        const float kx[9] = {0, -k[2], k[1], k[2], 0, -k[0], -k[1], k[0], 0};
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) m[r * 3 + c] = (r == c ? ca : 0.f) + sa * kx[r * 3 + c] + (1.f - ca) * k[r] * k[c];
    };
    spinFor(eye[0] - cx, eye[2] - cz, p.spin);
    // the clouds: the weather's cover, drifting with the wind (faster than the wind itself: from orbit a real day's
    // drift is invisible), fading in over the cloud top as the 3D layer fades out (fog_volume.cpp)
    static double s_last = nowSec();
    static double s_drift[2] = {};
    const double now = nowSec();
    double dt = now - s_last;
    s_last = now;
    if (!(dt >= 0.0 && dt < 0.5)) dt = 0.0;
    dt *= double(std::clamp(s_look.cloudSpeed, 0.f, 5.f));  // (WORLD > PLANET CLOUD SPEED: the drift and the shapes)
    const weather::Precip pr = weather::precip();
    // (2026-12-05 16:27 "clouds moving too": 30 units a second was invisible from orbit; now ~900 + the wind)
    s_drift[0] = std::fmod(s_drift[0] + pr.windX * 400.0 * dt + 900.0 * dt, 2.0 * 3.14159265 * double(radius));
    s_drift[1] = std::fmod(s_drift[1] + pr.windZ * 400.0 * dt + 250.0 * dt, 2.0 * 3.14159265 * double(radius));
    static double s_cloudTime = 0;
    s_cloudTime = std::fmod(s_cloudTime + dt, 100000.0);
    p.cloudTime = float(s_cloudTime);
    spinFor(eye[0] - cx + float(s_drift[0]), eye[2] - cz + float(s_drift[1]), p.cloudSpin);
    // (always plenty: 2026-12-05 wanted clouds on the planet, then more; more with the weather's own cover)
    // (full from the swap on: the planet itself fades in over the ground; 14:44 saw no clouds mid-descent)
    // (WORLD > PLANET CLOUDS: its own amount instead, 2026-12-08)
    p.cover = !s_look.globeClouds         ? 0.f
              : s_look.cloudCover >= 0.f ? std::min(s_look.cloudCover, 1.f)
                                         : std::max(float(weather::cloudCover()), 0.65f);
    p.relief = std::clamp(s_look.relief, 0.f, 3.f);
    p.glint = std::clamp(s_look.glint, 0.f, 3.f);
    for (int i = 0; i < 3; i++) p.sunDir[i] = s_sun.dir[i];
    p.hasSun = true;
    for (int i = 0; i < 3; i++) p.ambientColor[i] = f.ambientColor[i];
    p.hasAmbientColor = f.hasAmbientColor;
    for (int i = 0; i < 3; i++) p.color[i] = s_look.color[i], p.tint[i] = s_look.tint[i];
    p.night = s_look.night;
    p.haze = s_look.haze;
    p.sunset = s_look.sunset;
    for (int i = 0; i < 3; i++) p.hazeColor[i] = s_look.hazeColor[i];
    p.ocean = s_look.ocean;
    for (int i = 0; i < 3; i++) p.oceanColor[i] = s_look.oceanColor[i];
    const weather::Space sp = weather::space();
    p.glow = s_look.haze * orbitT * float(std::max(sp.glowBrightness, 0.0));
    p.glowWidth = 0.045f * float(std::max(sp.glowSize, 0.0));  // (13:42: 2% was a bit small)

    // for weather.cpp (the sun setting behind the planet) and fog_volume.cpp: the same ball
    // brought in to inside the far plane, so it looks the same from the eye
    const float k = 0.35f * far / (height + radius);
    s_planet.on = true;
    s_planet.centre[0] = eye[0], s_planet.centre[1] = eye[1] - k * (height + radius), s_planet.centre[2] = eye[2];
    s_planet.radius[0] = s_planet.radius[1] = k * radius;
    s_planet.haze = s_look.haze * band;
    for (int i = 0; i < 3; i++) s_planet.hazeColor[i] = s_look.hazeColor[i];
    // (how far the planet has taken over: the ground's fade, so the 3D cloud layer (fog_volume.cpp, 1 - orbitT) fades
    // out as the planet's own clouds fade in with it instead of both gone through the band; 2026-12-05 14:44)
    s_planet.orbitT = band;
    s_planetAt = now;
    s_planetView = groundLeft < 0.5f;
    s_planetViewAt = now;
    s_planetHideUnder = layer ? base : 2500.f;
    s_chunksDrawn = 0;

    if (groundLeft < 1.f) {  // the fade: the ground is drawn opaque and this copy goes over it (queueFrame)
        s_planetOverlay = p;
        s_planetOverlay.overlay = 1.f - groundLeft;
    }
    const u32 n = gfx::planetQueue(std::move(p));
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kPlanetMagic | n);
    return groundLeft;
}

// view: the game's view (HeightTerrainDraw's r3): world -> view 3 x 4 at +0x74 (as the game hands it to GX through
// 0x7FCC1888), the far plane at +0x128.
// the ground as it is drawn now: the map's heights and look built for the level (once per map / level / look)
const Built* readyGround(Ctx& c) {
    const u32 hdr = firstHeader();
    if (!hdr) return nullptr;
    pollGroundMap();
    paintTick(c, hdr);
    const Built* b = ensureBuilt(c, hdr);
    if (b) texTick();  // (the texture paint and PNG layers onto the built look)
    return b;
}

// the level's sun direction (world, towards the sun: light 7 sits at it x 1e10) into s_sun, and the ambient colour into
// f when given. Read once per view (queueFrame) rather than from whatever light the stream last loaded (that changes
// from draw to draw); without our ground (a WORLD: SPACE level: no heightmap, no queueFrame) sun() reads it itself, so
// the drawn space sun follows the level's (and env.set_sun_position's) light. Not found: a sun high in the south-west,
// so the sun light still shapes the ground.
double s_sunReadAt = -1;
void readSun(gfx::TerrainFrame* f) {
    s_sunReadAt = nowSec();
    float d[3] = {-0.5f, 0.75f, 0.43f};
    s_sun.found = false;
    const u32 sunBlock = rd32(kSunPtr);
    if (guestPtr(sunBlock)) {
        const float g[3] = {rdf(sunBlock + 0x10), rdf(sunBlock + 0x14), rdf(sunBlock + 0x18)};
        const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (std::isfinite(len) && len > 1e-6f) {
            s_sun.found = true;
            // towards the sun, which is above the ground (the block may hold the light's travel direction instead)
            const float sign = g[1] < 0 ? -1.f : 1.f;
            for (int i = 0; i < 3; i++) d[i] = sign * g[i] / len;
        }
        if (f) {
            const u32 rgba = rd32(sunBlock + 8);
            for (int i = 0; i < 3; i++) f->ambientColor[i] = float((rgba >> (24 - 8 * i)) & 0xFF) / 255.f;
            f->hasAmbientColor = (rgba & 0xFFFFFF00u) != 0;
        }
    }
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int i = 0; i < 3; i++) s_sun.dir[i] = d[i] / len;
}
void queueFrame(Ctx& c, u32 view) {
    const Built* b = readyGround(c);
    if (!b) return;
    gfx::TerrainFrame f;
    for (int i = 0; i < 12; i++) f.view[i] = rdf(view + 0x74 + 4 * i);
    const float* m = f.view;
    // the eye: -R^T t
    const float eye[3] = {-(m[0] * m[3] + m[4] * m[7] + m[8] * m[11]), -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]),
                          -(m[2] * m[3] + m[6] * m[7] + m[10] * m[11])};
    float far = rdf(view + 0x128);
    if (!(far > 0) || !std::isfinite(far)) far = 40000.f;
    f.heights = b->heights;
    if (s_look.textures) f.surface = b->surface;
    f.shadows = s_look.shadows;
    f.outer = s_look.outer;
    f.mountains = s_look.mountains;
    f.curve = s_look.curve;
    f.far = far;
    f.night = s_look.night;
    f.origin[0] = b->origin[0] + s_look.shiftX * b->cellX;
    f.origin[1] = b->origin[1];
    f.origin[2] = b->origin[2] + s_look.shiftZ * b->cellZ;
    f.cellX = b->cellX;
    f.cellZ = b->cellZ;
    for (int i = 0; i < 3; i++) f.color[i] = s_look.color[i], f.tint[i] = s_look.tint[i];
    f.water = s_look.water;
    f.waterY = s_look.waterHeight;
    for (int i = 0; i < 3; i++) f.waterColor[i] = s_look.waterColor[i];
    f.waterClear = s_look.waterClear, f.waterWaves = s_look.waterWaves, f.waterGlint = s_look.glint;
    f.waterLava = s_look.waterLava;
    f.time = float(std::fmod(nowSec(), 3600.0));
    f.ambient = s_look.ambient;
    f.sun = s_look.sun;
    readSun(&f);
    for (int r = 0; r < 3; r++)
        f.sunDir[r] = m[4 * r] * s_sun.dir[0] + m[4 * r + 1] * s_sun.dir[1] + m[4 * r + 2] * s_sun.dir[2];
    f.hasSun = true;
    // over the swap point: the shader planet behind the ground, the ground fading out over it
    f.alpha = queuePlanet(f, *b, eye, far);
    if (f.alpha <= 0.002f) return;
    f.planetH = f.alpha < 1.f && s_planetOverlay.radius > 0.f ? s_planetOverlay.height / s_planetOverlay.radius : 0.f;
    if (f.alpha >= 1.f) s_planetView = false;

    // the near-ground extras (TevTerrainLight 0x7FD303AC)
    const gfx::TerrainSurface* sf = f.surface.get();
    f.camModel[0] = (eye[0] - f.origin[0]) / f.cellX * 16.f;
    f.camModel[1] = (eye[2] - f.origin[2]) / f.cellZ * 16.f;
    f.fade = s_look.fade;
    f.patchesNear = s_look.patchesNear;
    f.morphLevels = std::min<u32>(rd32(kState + 0x18), 4);
    for (u32 l = 0; l < f.morphLevels; l++) {
        f.morphStart[l] = rdf(kState + 0x4C + 4 * l), f.morphScale[l] = rdf(kState + 0x5C + 4 * l);
        if (!std::isfinite(f.morphStart[l]) || !std::isfinite(f.morphScale[l])) f.morphStart[l] = f.morphScale[l] = 0;
    }
    if (s_look.detail && sf && sf->detailW && rd8(kState + 0x10B)) {
        f.detail = true;
        // the game's NBT dummy (127/64: s8 normals have 6 fraction bits): tangent model +z, binormal model +x, through
        // its normal matrix (the view's rotation x [kBumpScale] x HeightTerrainBumpScale)
        const float k = rdf(kBumpScale) * bumpScale(c) * (127.f / 64.f);
        for (int r = 0; r < 3; r++) f.bumpT[r] = m[4 * r + 2] * k, f.bumpB[r] = m[4 * r] * k;
        if (rd8(kBumpLight7) && rd32(kBumpLight7Mode) == 1) {
            for (int i = 0; i < 3; i++) f.bumpLight[i] = rdf(kBumpLight7Pos + 4 * i);
            f.bumpLight[3] = 1.f;
        } else {
            for (int i = 0; i < 3; i++) f.bumpLight[i] = f.sunDir[i];
            f.bumpLight[3] = 0.f;
        }
    }
    if (s_look.clouds && sf && sf->cloudW && rd8(kState + 0x150)) {
        f.clouds = true;
        // the game scrolls them in TevTerrainLightSetup? 0x7FD2F96C, which our ground skips: here instead
        if (s_mode == Mode::Own) {
            const float dt = rdf(kFrameTime);
            if (std::isfinite(dt) && dt > 0 && dt < 1)
                for (u32 i = 0; i < 2; i++) {
                    float o = rdf(kCloudOffset + 4 * i) - dt * rdf(kCloudSpeed + 4 * i);
                    if (!std::isfinite(o)) o = 0;
                    o = std::fmod(o, 1024.f);
                    wr32(kCloudOffset + 4 * i, fbits(o));
                }
        }
        f.cloudOffset[0] = rdf(kCloudOffset), f.cloudOffset[1] = rdf(kCloudOffset + 4);
    }

    const u32 cells = gfx::kTerrainChunkCells;
    const float lod = std::max(100.f, s_look.lodDistance);
    // the planet (terrain_draw.cpp bend(), the same sums): flat inside the circle through the map's corners, past it
    // the ground bends around a sphere of radius f.curve, heights kept along its normal
    const float cx0 = f.origin[0] + float(b->heights->w - 1) * f.cellX * 0.5f;
    const float cz0 = f.origin[2] + float(b->heights->h - 1) * f.cellZ * 0.5f;
    f.flatRadius = std::hypot(float(b->heights->w - 1) * f.cellX, float(b->heights->h - 1) * f.cellZ) * 0.5f;
    // the bent ground's outline as a squashed sphere: flatRadius + curve across, curve up, where the eye sees it
    // (the shader planet's own when it is drawn: queuePlanet)
    if (f.alpha >= 1.f) s_planet.on = f.curve > 0;
    if (f.alpha >= 1.f && s_planet.on) {
        const float c[3] = {cx0, f.origin[1] - f.curve, cz0};
        for (int i = 0; i < 3; i++) s_planet.centre[i] = c[i];
        s_planet.radius[0] = f.flatRadius + f.curve;
        s_planet.radius[1] = f.curve;
        s_planet.haze = 0.f;  // (under the swap point: the atmosphere glow belongs to the shader planet)
        for (int i = 0; i < 3; i++) s_planet.hazeColor[i] = s_look.hazeColor[i];
        s_planet.orbitT = 0.f;
        s_planetAt = nowSec();
    }
    auto bend = [&](float x, float y, float z, float out[3]) {
        out[0] = x, out[1] = y, out[2] = z;
        const float vx = x - cx0, vz = z - cz0, d = std::sqrt(vx * vx + vz * vz);
        if (f.curve <= 0 || d <= f.flatRadius) return;
        const float th = std::min((d - f.flatRadius) / f.curve, 3.14159f);
        const float rad = f.curve + y - f.origin[1];
        const float hd = f.flatRadius + rad * std::sin(th);
        out[0] = cx0 + vx / d * hd, out[2] = cz0 + vz / d * hd;
        out[1] = f.origin[1] - f.curve + rad * std::cos(th);
    };
    // past the edges: as many chunks as reach the far plane (flat), or round the planet as far as the eye can see over
    // its horizon. The planet: the flat disc (flatRadius) and past it a bend of radius curve round the circle at depth
    // curve under the disc's edge. Seen from the eye's height over that bend, the horizon lies acos(R / (R + h)) round
    // it, and the highest ground past the edge (edge + mountains) shows from acos(R / (R + hMax)) further; nothing past
    // that is in view (2026-12-09: the ring was 160 chunks each side every time, 121k chunks bent, ~10 ms a frame)
    const float chunkW = float(cells) * std::min(f.cellX, f.cellZ);
    const float halfSide = std::min(float(b->heights->w - 1) * f.cellX, float(b->heights->h - 1) * f.cellZ) * 0.5f;
    float seen = f.flatRadius + 3.14159f * f.curve;  // (the bent ground's far side: the most there is)
    if (f.curve > 0) {
        const float R = f.curve;
        const float u = std::max(std::hypot(eye[0] - cx0, eye[2] - cz0) - f.flatRadius, 0.f);  // past the disc
        const float v = eye[1] - (f.origin[1] - R);  // over the bend's centre circle
        const float hEye = std::max(std::sqrt(u * u + v * v) - R, 1.f);
        const float hMax = std::max(b->edgeMax + f.mountains - f.origin[1], 1.f);
        const float footArc = R * std::atan2(u, std::max(v, 1.f));  // the eye's own spot, round the bend
        const float viewArc = R * (std::acos(R / (R + hEye)) + std::acos(R / (R + hMax)));
        seen = std::min(seen, f.flatRadius + footArc + viewArc * 1.15f + 2.f * chunkW);
    }
    const float reach = f.curve > 0 ? seen - halfSide : far;
    const s32 ring = f.outer ? s32(std::min(160.f, std::ceil(std::max(reach, 0.f) / chunkW))) : 0;
    // The bent boxes of the chunks past the edge depend only on the map and the look, not on the eye: worked out once
    // for the whole 160-chunk ring and kept (bending 8 corners of every ring chunk each draw cost ~10 ms a frame)
    struct RingBox {
        float bmin[3], bmax[3];
        float centre[3], radius;
    };
    struct GroupSphere {
        float centre[3], radius;
    };
    static std::vector<RingBox> s_ring;
    static std::vector<GroupSphere> s_groups;
    static std::array<float, 12> s_ringKey{};
    constexpr s32 kRingMax = 160, kGroup = 8;
    const s32 ringW = s32(b->chunksX) + 2 * kRingMax;
    if (f.outer) {
        const std::array<float, 12> key{f.origin[0], f.origin[1], f.origin[2], f.cellX, f.cellZ, f.curve, f.flatRadius,
                                        b->edgeMin, b->edgeMax + f.mountains, float(b->chunksX), float(b->chunksZ),
                                        float(cells)};
        if (key != s_ringKey || s_ring.size() != size_t(ringW) * size_t(s32(b->chunksZ) + 2 * kRingMax)) {
            s_ringKey = key;
            s_ring.assign(size_t(ringW) * size_t(s32(b->chunksZ) + 2 * kRingMax), RingBox{});
            const float lo = b->edgeMin, hi = b->edgeMax + f.mountains;
            for (s32 cz = -kRingMax; cz < s32(b->chunksZ) + kRingMax; cz++)
                for (s32 cx = -kRingMax; cx < s32(b->chunksX) + kRingMax; cx++) {
                    const float x0 = f.origin[0] + float(cx * s32(cells)) * f.cellX, x1 = x0 + float(cells) * f.cellX;
                    const float z0 = f.origin[2] + float(cz * s32(cells)) * f.cellZ, z1 = z0 + float(cells) * f.cellZ;
                    RingBox& rb = s_ring[size_t(cz + kRingMax) * size_t(ringW) + size_t(cx + kRingMax)];
                    for (int a = 0; a < 3; a++) rb.bmin[a] = 1e30f, rb.bmax[a] = -1e30f;
                    for (int k = 0; k < 8; k++) {
                        float c[3];
                        bend(k & 1 ? x1 : x0, k & 2 ? hi : lo, k & 4 ? z1 : z0, c);
                        for (int a = 0; a < 3; a++) rb.bmin[a] = std::min(rb.bmin[a], c[a]), rb.bmax[a] = std::max(rb.bmax[a], c[a]);
                    }
                    float r2 = 0.f;
                    for (int a = 0; a < 3; a++) {
                        rb.centre[a] = (rb.bmin[a] + rb.bmax[a]) * 0.5f;
                        const float h = (rb.bmax[a] - rb.bmin[a]) * 0.5f;
                        r2 += h * h;
                    }
                    rb.radius = std::sqrt(r2);
                }
            // and per 8 x 8 of them one sphere round their boxes: a group wholly behind the eye or beside the view is
            // skipped without testing its 64 chunks (most of the ring, which has ~10k-20k chunks in reach with the
            // planet bend)
            const s32 ringH = s32(b->chunksZ) + 2 * kRingMax, gw = (ringW + kGroup - 1) / kGroup;
            s_groups.assign(size_t(gw) * size_t((ringH + kGroup - 1) / kGroup), GroupSphere{});
            for (s32 gz = 0; gz * kGroup < ringH; gz++)
                for (s32 gx = 0; gx < gw; gx++) {
                    float lo3[3] = {1e30f, 1e30f, 1e30f}, hi3[3] = {-1e30f, -1e30f, -1e30f};
                    for (s32 z = gz * kGroup; z < std::min((gz + 1) * kGroup, ringH); z++)
                        for (s32 x = gx * kGroup; x < std::min((gx + 1) * kGroup, ringW); x++) {
                            const RingBox& rb = s_ring[size_t(z) * size_t(ringW) + size_t(x)];
                            for (int a = 0; a < 3; a++) lo3[a] = std::min(lo3[a], rb.bmin[a]), hi3[a] = std::max(hi3[a], rb.bmax[a]);
                        }
                    GroupSphere& g = s_groups[size_t(gz) * size_t(gw) + size_t(gx)];
                    float r2 = 0.f;
                    for (int a = 0; a < 3; a++) {
                        g.centre[a] = (lo3[a] + hi3[a]) * 0.5f;
                        const float h = (hi3[a] - lo3[a]) * 0.5f;
                        r2 += h * h;
                    }
                    g.radius = std::sqrt(r2);
                }
        }
    }
    // the view's sides (gfx/terrain_draw.cpp keeps the last drawn projection's half-angle tangents, widescreen
    // included): a chunk wholly outside the left, right, top or bottom of the view isn't queued. Before the first draw:
    // only behind / beyond as before
    float tanX = 0.f, tanY = 0.f;
    const bool sides = gfx::terrainViewTan(tanX, tanY);
    if (sides) tanX *= 1.1f, tanY *= 1.1f;  // (room for the boost camera's wider view changing between frames)
    const float sideX = 1.f / std::sqrt(1.f + tanX * tanX), sideY = 1.f / std::sqrt(1.f + tanY * tanY);
    f.chunks.reserve(size_t(b->chunksX + 2 * ring) * (b->chunksZ + 2 * ring) / 4);
    // a bounding sphere (world centre, radius) that can be in view: not wholly behind the camera (view space looks down
    // -z), past the far plane (past the edge everything is drawn, at the far depth past the far plane: terrain_draw.cpp)
    // or beside the view
    const auto inView = [&](const float centre[3], float r) {
        const float vx = m[0] * centre[0] + m[1] * centre[1] + m[2] * centre[2] + m[3];
        const float vy = m[4] * centre[0] + m[5] * centre[1] + m[6] * centre[2] + m[7];
        const float vz = m[8] * centre[0] + m[9] * centre[1] + m[10] * centre[2] + m[11];
        if (vz - r >= 1.f) return false;
        if (vz + r <= -far && !f.outer) return false;
        return !(sides && ((vx + vz * tanX) * sideX > r || (-vx + vz * tanX) * sideX > r || (vy + vz * tanY) * sideY > r ||
                           (-vy + vz * tanY) * sideY > r));
    };
    const auto chunk = [&](s32 cx, s32 cz) {
        const bool inside = cx >= 0 && cz >= 0 && cx < s32(b->chunksX) && cz < s32(b->chunksZ);
        const float x0 = f.origin[0] + float(cx * s32(cells)) * f.cellX, x1 = x0 + float(cells) * f.cellX;
        const float z0 = f.origin[2] + float(cz * s32(cells)) * f.cellZ, z1 = z0 + float(cells) * f.cellZ;
        // round the planet: nothing past what the eye can see over its horizon
        if (!inside && f.curve > 0) {
            const float nx = std::max({x0 - cx0, 0.f, cx0 - x1}), nz = std::max({z0 - cz0, 0.f, cz0 - z1});
            if (std::sqrt(nx * nx + nz * nz) > seen) return;
        }
        float lo, hi;
        float bmin[3], bmax[3], centre[3], radius;
        if (inside) {
            lo = b->chunkMin[cz * b->chunksX + cx], hi = b->chunkMax[cz * b->chunksX + cx];
            // the box's corners where they are drawn (bent), and their bounds
            for (int a = 0; a < 3; a++) bmin[a] = 1e30f, bmax[a] = -1e30f;
            for (int k = 0; k < 8; k++) {
                float c[3];
                bend(k & 1 ? x1 : x0, k & 2 ? hi : lo, k & 4 ? z1 : z0, c);
                for (int a = 0; a < 3; a++) bmin[a] = std::min(bmin[a], c[a]), bmax[a] = std::max(bmax[a], c[a]);
            }
            float r2 = 0.f;
            for (int a = 0; a < 3; a++) {
                centre[a] = (bmin[a] + bmax[a]) * 0.5f;
                const float h = (bmax[a] - bmin[a]) * 0.5f;
                r2 += h * h;
            }
            radius = std::sqrt(r2);
        } else {
            lo = b->edgeMin, hi = b->edgeMax + f.mountains;
            const RingBox& rb = s_ring[size_t(cz + kRingMax) * size_t(ringW) + size_t(cx + kRingMax)];
            for (int a = 0; a < 3; a++) bmin[a] = rb.bmin[a], bmax[a] = rb.bmax[a], centre[a] = rb.centre[a];
            radius = rb.radius;
        }
        const float skirt = std::min((hi - lo) * 0.5f, 2000.f);
        // the box's bounding sphere, widened by the skirt (and its step)
        if (!inView(centre, radius + std::max(skirt, 4.f) + 2.f * float(gfx::kTerrainMaxStep))) return;
        // the distance from the eye to the chunk's (bent) box sets its step
        const float dx = std::max({bmin[0] - eye[0], 0.f, eye[0] - bmax[0]});
        const float dy = std::max({bmin[1] - eye[1], 0.f, eye[1] - bmax[1]});
        const float dz = std::max({bmin[2] - eye[2], 0.f, eye[2] - bmax[2]});
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        u32 step = 1;
        while (step < gfx::kTerrainMaxStep && d >= lod * float(step)) step *= 2;
        if (inside) step = std::min(step, 16u);
        f.chunks.push_back({cx * s32(cells), cz * s32(cells), step, std::max(4.f, skirt + float(step) * 2.f)});
    };
    // by groups of 8 x 8 chunks (s_groups): a group wholly past the edge is tested as one sphere first
    const s32 xEnd = s32(b->chunksX) + ring, zEnd = s32(b->chunksZ) + ring, gw = (ringW + kGroup - 1) / kGroup;
    const float ringPad = std::max(std::min((b->edgeMax + f.mountains - b->edgeMin) * 0.5f, 2000.f), 4.f) +
                          2.f * float(gfx::kTerrainMaxStep);
    for (s32 gz = (kRingMax - ring) / kGroup; gz * kGroup - kRingMax < zEnd; gz++)
        for (s32 gx = (kRingMax - ring) / kGroup; gx * kGroup - kRingMax < xEnd; gx++) {
            const s32 z0 = std::max(gz * kGroup - kRingMax, -ring), z1 = std::min((gz + 1) * kGroup - kRingMax, zEnd);
            const s32 x0 = std::max(gx * kGroup - kRingMax, -ring), x1 = std::min((gx + 1) * kGroup - kRingMax, xEnd);
            if (x1 <= 0 || x0 >= s32(b->chunksX) || z1 <= 0 || z0 >= s32(b->chunksZ)) {  // (ring only: f.outer)
                if (f.curve > 0) {
                    const float wx0 = f.origin[0] + float(x0 * s32(cells)) * f.cellX, wx1 = f.origin[0] + float(x1 * s32(cells)) * f.cellX;
                    const float wz0 = f.origin[2] + float(z0 * s32(cells)) * f.cellZ, wz1 = f.origin[2] + float(z1 * s32(cells)) * f.cellZ;
                    const float nx = std::max({wx0 - cx0, 0.f, cx0 - wx1}), nz = std::max({wz0 - cz0, 0.f, cz0 - wz1});
                    if (std::sqrt(nx * nx + nz * nz) > seen) continue;
                }
                const GroupSphere& g = s_groups[size_t(gz) * size_t(gw) + size_t(gx)];
                if (!inView(g.centre, g.radius + ringPad)) continue;
            }
            for (s32 cz = z0; cz < z1; cz++)
                for (s32 cx = x0; cx < x1; cx++) chunk(cx, cz);
        }
    s_chunksDrawn = u32(f.chunks.size());
    if (f.chunks.empty()) return;
    const bool overlay = f.alpha < 1.f;
    const u32 n = gfx::terrainQueue(std::move(f));
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kTerrainMagic | n);
    if (overlay) {  // the planet over the (opaque) ground, as much as the ground has faded
        const u32 m = gfx::planetQueue(std::move(s_planetOverlay));
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | gfx::kPlanetMagic | m);
        s_planetOverlaidAt = nowSec();
        weather::drawOverPlanet();  // (the entry effect and re-entry puffs: over the planet, not under it)
    }
}

// The map whose walk and level vertices wait for their first reader this frame (hle_HeightTerrainDraw; 0 none) and
// the frame it was set in (gfx::frames)
u32 s_vertsMap = 0;
u64 s_vertsFrame = 0;

}  // namespace

// The walk and the level vertices of one map for the ground's decals, without the game's LOD morph: its vertex
// writer (HeightTerrainVtxMorph? 7FCC23F0, from HeightTerrainRecordStrips?) lerps each level's heights towards the
// coarser level's by distance (state +0x4C[level] start, +0x5C[level] scale), while our ground has no morph. The
// burn marks and footprints, drawn on those vertices, floated over our ground or sank into it with distance and
// flickered as they crossed the bands (2026-12-14, Defend the Ion Cannon). Scale 0 = no morph; put back after
// (our ground's shader reads the band for its near fade, read earlier in the frame by queueFrame).
void buildGroundVerts(Ctx& c, u32 map) {
    u32 scale[4];  // (as stored)
    for (u32 l = 0; l < 4; l++) scale[l] = rd32(kState + 0x5C + 4 * l), wr32(kState + 0x5C + 4 * l, 0);
    ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = map; }, gfn::HeightTerrainWalk);
    ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = map; }, gfn::HeightTerrainLevelsDraw);
    for (u32 l = 0; l < 4; l++) wr32(kState + 0x5C + 4 * l, scale[l]);
}

void groundVertsNeeded(Ctx& c) {
    const u32 map = s_vertsMap;
    if (!map) return;
    s_vertsMap = 0;
    if (gfx::frames() > s_vertsFrame + 2) return;  // (set before a level ended: that map is gone)
    buildGroundVerts(c, map);
}

void prebuild(Ctx& c) {
    const Built* b = readyGround(c);
    lua::log("terrain: ground built before the level's first frame (%s)", b ? b->level.c_str() : "no map");
}

Mode mode() { return s_mode; }
void setMode(Mode m) { s_mode = m; }
const char* modeName(Mode m) { return m == Mode::Game ? "game" : m == Mode::Both ? "both" : "own"; }
bool parseMode(const std::string& s, Mode& m) {
    if (s == "own") m = Mode::Own;
    else if (s == "game") m = Mode::Game;
    else if (s == "both") m = Mode::Both;
    else return false;
    return true;
}
Look& look() { return s_look; }

// level.json "planet" (WORLD > PLANET, 2026-12-08): only what differs from Look's defaults
nlohmann::ordered_json planetJson() {
    const Look d;
    const Look& l = s_look;
    nlohmann::ordered_json o = nlohmann::ordered_json::object();
    const auto r2 = [](float v) { return std::round(double(v) * 100.0) / 100.0; };
    const auto num = [&](const char* k, float v, float def) {
        if (std::fabs(v - def) > 1e-4f * std::max(1.f, std::fabs(def))) o[k] = r2(v);
    };
    const auto col = [&](const char* k, const float* v, const float* def) {
        bool same = true;
        for (int i = 0; i < 3; i++) same = same && std::lround(v[i] * 255) == std::lround(def[i] * 255);
        if (same) return;
        char text[8];
        std::snprintf(text, sizeof text, "#%02x%02x%02x", int(std::lround(std::clamp(v[0], 0.f, 1.f) * 255)),
                      int(std::lround(std::clamp(v[1], 0.f, 1.f) * 255)), int(std::lround(std::clamp(v[2], 0.f, 1.f) * 255)));
        o[k] = text;
    };
    if (l.orbit != d.orbit) o["on"] = l.orbit;
    num("radius", l.planetRadius, d.planetRadius);
    num("swap", l.planetSwap, d.planetSwap);
    num("climb", l.orbitClimb, d.orbitClimb);
    num("look", l.orbitLook, d.orbitLook);
    num("night", l.night, d.night);
    num("haze", l.haze, d.haze);
    col("haze_color", l.hazeColor, d.hazeColor);
    num("sunset", l.sunset, d.sunset);
    num("ocean", l.ocean, d.ocean);
    col("ocean_color", l.oceanColor, d.oceanColor);
    if (l.globeClouds != d.globeClouds) o["clouds"] = l.globeClouds;
    if ((l.cloudCover < 0.f) != (d.cloudCover < 0.f) || (l.cloudCover >= 0.f && std::fabs(l.cloudCover - d.cloudCover) > 1e-4f))
        o["cloud_cover"] = l.cloudCover < 0.f ? -1.0 : r2(l.cloudCover);
    num("cloud_speed", l.cloudSpeed, d.cloudSpeed);
    num("relief", l.relief, d.relief);
    num("glint", l.glint, d.glint);
    if (o.empty()) return nullptr;
    return o;
}

void applyPlanetJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    Look& l = s_look;
    const auto num = [&](const char* k, float& out, float lo, float hi) {
        if (j.contains(k) && j[k].is_number()) out = std::clamp(j[k].get<float>(), lo, hi);
    };
    const auto col = [&](const char* k, float* out) {
        if (!j.contains(k) || !j[k].is_string()) return;
        unsigned r = 0, g = 0, b = 0;
        if (std::sscanf(j[k].get<std::string>().c_str(), "#%02x%02x%02x", &r, &g, &b) == 3)
            out[0] = float(r) / 255.f, out[1] = float(g) / 255.f, out[2] = float(b) / 255.f;
    };
    if (j.contains("on") && j["on"].is_boolean()) l.orbit = j["on"].get<bool>();
    num("radius", l.planetRadius, 10000.f, 5000000.f);
    num("swap", l.planetSwap, 0.f, 1.f);
    num("climb", l.orbitClimb, 10.f, 20000.f);
    num("look", l.orbitLook, 1000.f, 2000000.f);
    num("night", l.night, 0.f, 1.f);
    num("haze", l.haze, 0.f, 1.f);
    col("haze_color", l.hazeColor);
    num("sunset", l.sunset, 0.f, 1.f);
    num("ocean", l.ocean, 0.f, 1.f);
    col("ocean_color", l.oceanColor);
    if (j.contains("clouds") && j["clouds"].is_boolean()) l.globeClouds = j["clouds"].get<bool>();
    if (j.contains("cloud_cover") && j["cloud_cover"].is_number()) {
        const float c = j["cloud_cover"].get<float>();
        l.cloudCover = c < 0.f ? -1.f : std::min(c, 1.f);
    }
    num("cloud_speed", l.cloudSpeed, 0.f, 5.f);
    num("relief", l.relief, 0.f, 3.f);
    num("glint", l.glint, 0.f, 3.f);
}

// level.json "water" (2026-12-09): when it is on; off: false when the ground shape brings water (a copied sea
// map), else null (none)
nlohmann::ordered_json waterJson() {
    const Look& l = s_look;
    if (!l.water) return std::isfinite(s_shapeWater) ? nlohmann::ordered_json(false) : nlohmann::ordered_json();
    const auto r2 = [](float v) { return std::round(double(v) * 100.0) / 100.0; };
    nlohmann::ordered_json o = nlohmann::ordered_json::object();
    o["height"] = r2(l.waterHeight);
    char text[8];
    std::snprintf(text, sizeof text, "#%02x%02x%02x", int(std::lround(std::clamp(l.waterColor[0], 0.f, 1.f) * 255)),
                  int(std::lround(std::clamp(l.waterColor[1], 0.f, 1.f) * 255)),
                  int(std::lround(std::clamp(l.waterColor[2], 0.f, 1.f) * 255)));
    o["color"] = text;
    o["clear"] = r2(l.waterClear);
    o["waves"] = r2(l.waterWaves);
    if (l.waterLava) o["style"] = "lava";
    if (l.waterHaze > 0.f) o["haze"] = r2(l.waterHaze);
    return o;
}

void applyWaterJson(const nlohmann::json& j) {
    Look& l = s_look;
    if (j.is_null()) return;  // (as the ground shape left it: its sea map's water, or none)
    l.water = j.is_object();
    if (!l.water) return;
    if (j.contains("height") && j["height"].is_number()) l.waterHeight = std::clamp(j["height"].get<float>(), -100000.f, 100000.f);
    if (j.contains("color") && j["color"].is_string()) {
        unsigned r = 0, g = 0, b = 0;
        if (std::sscanf(j["color"].get<std::string>().c_str(), "#%02x%02x%02x", &r, &g, &b) == 3)
            l.waterColor[0] = float(r) / 255.f, l.waterColor[1] = float(g) / 255.f, l.waterColor[2] = float(b) / 255.f;
    }
    if (j.contains("clear") && j["clear"].is_number()) l.waterClear = std::clamp(j["clear"].get<float>(), 0.f, 1.f);
    if (j.contains("waves") && j["waves"].is_number()) l.waterWaves = std::clamp(j["waves"].get<float>(), 0.f, 3.f);
    l.waterLava = j.contains("style") && j["style"].is_string() && j["style"].get<std::string>() == "lava";
    l.waterHaze = j.contains("haze") && j["haze"].is_number() ? std::clamp(j["haze"].get<float>(), 0.f, 1.f) : 0.f;
}

SunInfo sun() {
    if (nowSec() - s_sunReadAt > 0.05) readSun(nullptr);  // (no ground drawn this frame: space)
    return s_sun;
}
PlanetInfo planet() {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    PlanetInfo p = s_planet;
    p.on = p.on && now - s_planetAt < 0.2;
    return p;
}

bool ownActive() { return s_mode != Mode::Game && level::viewDistance() > 0 && firstHeader() != 0; }

bool waterFloor(double& y) {
    if (!s_look.water || !ownActive()) return false;
    y = s_look.waterHeight;
    return true;
}
bool waterIsLava() {
    double y;
    return s_look.waterLava && waterFloor(y);
}
bool waterHaze(float& y, float& strength) {
    double wy;
    if (!(s_look.waterHaze > 0.f) || !waterFloor(wy)) return false;
    y = float(wy), strength = s_look.waterHaze;
    return true;
}

// Ship wakes (W4, 2026-12-10): the player's craft and every object world.spawn made, low over the water and
// moving, throw spray off the water under them (effect file "water_wake", objects\effects\water_wake.json), more the
// lower and faster. Speed from the move since the last frame, so a paused game (or a parked craft) throws none.
namespace {
struct WakeSeen {
    double p[3] = {0, 0, 0};
    int frame = -1, cool = 0;
};
std::unordered_map<u32, WakeSeen> s_wakes;
int s_wakeFrame = 0;
constexpr double kWakeHeight = 60.0;    // highest over the water that still throws spray (world units)
constexpr double kWakeMinStep = 1.5;    // slowest move a frame that does (world units; ~90 / s at 60 frames)
}  // namespace

void waterFrame(Ctx&) {
    double wy;
    if (!waterFloor(wy) || s_look.waterLava) {  // (lava throws no spray)
        s_wakes.clear();
        return;
    }
    const int f = ++s_wakeFrame;
    const auto wake = [&](u32 obj) {
        const double p[3] = {double(bflt(rd32(obj + 0xA8))), double(bflt(rd32(obj + 0xAC))), double(bflt(rd32(obj + 0xB0)))};
        if (!std::isfinite(p[0] + p[1] + p[2])) return;
        WakeSeen& w = s_wakes[obj];
        const bool fresh = w.frame == f - 1;
        const double dx = p[0] - w.p[0], dz = p[2] - w.p[2];
        std::copy(p, p + 3, w.p), w.frame = f;
        if (!fresh || w.cool-- > 0) return;
        const double over = p[1] - wy, step = std::sqrt(dx * dx + dz * dz);
        if (over < -5.0 || over > kWakeHeight || step < kWakeMinStep || step > 200.0) return;  // (200: a jump, not a move)
        const double low = 1.0 - std::clamp(over / kWakeHeight, 0.0, 1.0);
        const double fast = std::clamp(step / 8.0, 0.3, 1.5);
        const double at[3] = {p[0], wy + 1.0, p[2]};
        const double back[3] = {-dx / step, 0.0, -dz / step};
        effects::play("water_wake", at, (0.4 + 0.8 * low) * fast, 1.0, back);
        w.cool = low > 0.6 ? 1 : low > 0.3 ? 2 : 4;  // (every 2nd frame skimming, every 5th at the top of the band)
    };
    if (const u32 craft = peekGuest32(gaddr::kPlayer); guestPtr(craft) && !playmode::craftless()) wake(craft);
    for (const auto& [obj, cls] : ::rt::worldspawn::spawnedObjects())
        if (guestPtr(obj)) wake(obj);
    if (s_wakes.size() > 512)  // (objects gone: forget the ones not seen for a while)
        for (auto it = s_wakes.begin(); it != s_wakes.end();) it = f - it->second.frame > 600 ? s_wakes.erase(it) : std::next(it);
}

bool info(Info& out) {
    out = {};
    if (level::viewDistance() <= 0) return false;
    const u32 hdr = firstHeader();
    if (!hdr) return false;
    out.maps = rd32(kState);
    out.tilesX = rd16(hdr + 0x34);
    out.tilesZ = rd16(hdr + 0x36);
    out.denseX = rd16(hdr + 0x38);
    out.denseZ = rd16(hdr + 0x3A);
    out.denseW = rd16(hdr + 0x40);
    out.denseH = rd16(hdr + 0x42);
    for (int i = 0; i < 3; i++) out.origin[i] = rdf(hdr + 4 * i);
    out.cellX = rdf(hdr + 0x24);
    out.heightScale = rdf(hdr + 0x28);
    out.cellZ = rdf(hdr + 0x2C);
    out.chunksDrawn = s_chunksDrawn;
    out.sun = s_sun;
    out.textures = s_texNote;
    return true;
}

static std::string s_gxFile;  // set by dump(): where gxCapture writes the GX state

std::string dump() {
    const u32 hdr = level::viewDistance() > 0 ? firstHeader() : 0;
    const Built* b = hdr && s_built.header == hdr && s_built.heights ? &s_built : nullptr;
    if (!b || !b->surface) return {};
    const gfx::TerrainSurface& sf = *b->surface;
    namespace fs = std::filesystem;
    const std::string dirUtf8 = lua::debugDir() + "/terrain";
    const fs::path dir(std::u8string(dirUtf8.begin(), dirUtf8.end()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    auto file = [&](const std::string& name) {
        const std::u8string u = (dir / name).u8string();
        return std::string(u.begin(), u.end());
    };
    // the texture layers (level 0 of each), the colour map, the masks (R intensity, G alpha)
    const u8* src = sf.texels.data();
    for (u32 l = 0; l < sf.texLayers; l++) {
        gfx::texdump::writePng(file("texture_" + std::to_string(l) + ".png"), sf.texW, sf.texH, src);
        u32 w = sf.texW, h = sf.texH;
        for (u32 m = 0; m < sf.texMips; m++, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) src += size_t(w) * h * 4;
    }
    if (sf.colorW) gfx::texdump::writePng(file("colour_map.png"), sf.colorW, sf.colorH, sf.colorTexels.data());
    for (u32 l = 0; l < sf.maskLayers; l++) {
        const size_t n = size_t(gfx::kTerrainMaskAtlas) * gfx::kTerrainMaskAtlas;
        std::vector<u8> rgba(n * 4, 255);
        const u8* m = sf.maskTexels.data() + n * 2 * l;
        for (size_t i = 0; i < n; i++) rgba[4 * i] = m[2 * i], rgba[4 * i + 1] = m[2 * i + 1], rgba[4 * i + 2] = 0;
        gfx::texdump::writePng(file("masks_" + std::to_string(l) + ".png"), gfx::kTerrainMaskAtlas,
                               gfx::kTerrainMaskAtlas, rgba.data());
    }
    // the numbers: per layer its texture and matrix, then per tile its MetaInfo word
    FILE* f = nullptr;
#ifdef _WIN32
    f = _wfopen((dir / "terrain.txt").wstring().c_str(), L"w");
#else
    f = fopen((dir / "terrain.txt").c_str(), "w");
#endif
    if (f) {
        std::fprintf(f, "level %s, map %08X: %u x %u tiles, origin %g %g %g, cell %g x %g\n", level::currentId().c_str(),
                     hdr, sf.tilesX, sf.tilesZ, b->origin[0], b->origin[1], b->origin[2], b->cellX, b->cellZ);
        std::fprintf(f, "%s\n", s_texNote.c_str());
        std::fprintf(f, "state +0x10B detail %u (scale [80095FB8] %g), +0x12C colour %u (scale [80095FC0] %g), "
                        "+0x150 second I4 %u\n",
                     rd8(kState + 0x10B), rdf(GA(0x80095FB8u)), rd8(kState + 0x12C), rdf(kColorScale), rd8(kState + 0x150));
        std::fprintf(f, "near-ground extras: bump scale [80095FBC] %g x HeightTerrainBumpScale %g (last view), bump "
                        "light %s (byte [80096191] %u, [8009619C] %u, light 7 at %g %g %g), clouds scale %g %g speed %g %g "
                        "offset %g %g, frame time %g\n",
                     rdf(kBumpScale), s_lastBumpScale, rd8(kBumpLight7) && rd32(kBumpLight7Mode) == 1 ? "7" : "0 (sun)",
                     rd8(kBumpLight7), rd32(kBumpLight7Mode), rdf(kBumpLight7Pos), rdf(kBumpLight7Pos + 4),
                     rdf(kBumpLight7Pos + 8), rdf(kCloudScale), rdf(kCloudScale + 4), rdf(kCloudSpeed),
                     rdf(kCloudSpeed + 4), rdf(kCloudOffset), rdf(kCloudOffset + 4), rdf(kFrameTime));
        std::fprintf(f, "LOD morph (vertex alpha 0 = 1 - morph): coarsest level [state +0x18] %u, its band %g / %g;",
                     rd32(kState + 0x18), rdf(kState + 0x6C), rdf(kState + 0x70));
        for (u32 l = 0; l < 4; l++)
            std::fprintf(f, " level %u start %g scale %g (band %g-%g units)", l, rdf(kState + 0x4C + 4 * l),
                         rdf(kState + 0x5C + 4 * l), std::sqrt(std::max(0.f, rdf(kState + 0x4C + 4 * l))) / 16.f,
                         std::sqrt(std::max(0.f, rdf(kState + 0x4C + 4 * l) +
                                                     (rdf(kState + 0x5C + 4 * l) > 0 ? 1.f / rdf(kState + 0x5C + 4 * l) : 0.f))) /
                             16.f);
        std::fprintf(f, " (model units, 16 a cell; the bands in cells)\n");
        const u32 layers = std::min<u32>(rd16(hdr + 0x47C), 16);
        for (u32 l = 0; l < layers; l++) {
            const float* m = sf.layerMtx[l];
            std::fprintf(f, "layer %u: texture %u, matrix (%g %g %g %g) (%g %g %g %g)\n", l, sf.layerTex[l], m[0], m[1],
                         m[2], m[3], m[4], m[5], m[6], m[7]);
        }
        std::fprintf(f, "tiles (x z: layers A B C, mask; tile x covers world x origin + x * 8 * cell):\n");
        for (u32 z = 0; z < sf.tilesZ; z++)
            for (u32 x = 0; x < sf.tilesX; x++) {
                const u32 t = sf.tiles[size_t(z) * sf.tilesX + x];
                std::fprintf(f, "%u %u: %u  %u %u %u  %u\n", x, z, t & 3, (t >> 4) & 15, (t >> 8) & 15, (t >> 12) & 15,
                             t >> 16);
            }
        std::fclose(f);
    }
    // the game's light registers, raw; its GX state is written after its next own ground draw (gxCapture)
    auto open = [&](const char* name, const wchar_t* wmode, const char* mode) -> FILE* {
#ifdef _WIN32
        (void)mode;
        return _wfopen((dir / name).wstring().c_str(), wmode);
#else
        (void)wmode;
        return fopen((dir / name).c_str(), mode);
#endif
    };
    if (FILE* l = open("game_light.txt", L"w", "w")) {
        std::fprintf(l, "COLOR0A0 ambient [800953E8] %08X, material [800953EC] %08X\n", rd32(GA(0x800953E8u)),
                     rd32(GA(0x800953ECu)));
        std::fprintf(l, "light masks [800961A8] %08X [800961AC] %08X, count [80096198] %u, sun record [800961A0] %08X\n",
                     rd32(GA(0x800961A8u)), rd32(GA(0x800961ACu)), rd32(GA(0x80096198u)), rd32(GA(0x800961A0u)));
        for (u32 i = 0; i < 8; i++) {
            const u32 r = GA(0x7FE05E78u) + 0x2C * i;
            std::fprintf(l, "light %u:", i);
            for (u32 k = 0; k < 0x2C; k += 4) std::fprintf(l, " %08X", rd32(r + k));
            std::fprintf(l, "\n");
        }
        std::fclose(l);
    }
    s_gxFile = file("game_gx.txt");
    lua::log("terrain: dumped the ground textures to %s (game_gx.txt follows with the game's next own ground draw: "
             "GROUND GAME or BOTH)", dirUtf8.c_str());
    return dirUtf8;
}

// After the game's own ground draw: writes the GX state a dump asked for (game_gx.txt), once.
void gxCapture() {
    if (s_gxFile.empty()) return;
    const std::string text = gfx::gxSnapshot();
    const std::u8string u(s_gxFile.begin(), s_gxFile.end());
    s_gxFile.clear();
#ifdef _WIN32
    FILE* f = _wfopen(std::filesystem::path(u).wstring().c_str(), L"w");
#else
    FILE* f = fopen(std::filesystem::path(u).c_str(), "w");
#endif
    if (!f) return;
    std::fputs(text.c_str(), f);
    std::fclose(f);
    lua::log("terrain: wrote the game's GX state after its ground draw (game_gx.txt)");
}

bool planetView() { return s_planetView && nowSec() - s_planetViewAt < 0.2; }

float planetBand() { return nowSec() - s_planetBandAt < 0.2 ? s_planetBand : 0.f; }
bool planetOverlaid() { return nowSec() - s_planetOverlaidAt < 0.2; }

// Entry / exit wobble (2026-12-05: "a strong wobble, but not affect steering"): through the ground's fade band
// (planetBand, strongest half way) the player's craft shakes on screen. hle CraftDraw (hle_game.cpp) brackets
// the craft's whole Draw: its own matrix (+0x84: 4x3 rows = its axes, position +0xA8) is turned about its middle for
// the draw and put back right after, so the model, its shadow and its engine glows shake together while flight,
// steering and the camera never see it. (Round 1 turned single model draws near the craft: only the shadow's matched)
namespace {
u32 s_wobbleCraft = 0;
float s_wobbleSaved[9];
}  // namespace
void craftWobbleBegin(u32 craft) {
    s_wobbleCraft = 0;
    const float band = planetBand();
    if (band <= 0.f || !guestPtr(craft)) return;
    const float s = std::sin(3.14159f * std::clamp(band, 0.f, 1.f));
    const double t = nowSec();
    // mostly a roll round the craft's forward axis (row 2, as +0x9C): the wings rock, the nose barely moves
    // (2026-12-05 14:19: less, the tip wobbled too much). Half way: roll up to ~6 degrees, pitch / yaw ~1
    const float k = s * 0.0174533f;
    const float a = k * 4.f * float(std::sin(t * 19.0) + 0.5 * std::sin(t * 31.7 + 1.3));    // roll (Rz)
    const float b = k * 0.6f * float(std::sin(t * 17.3 + 0.7) + 0.45 * std::sin(t * 41.9));  // pitch (Rx)
    const float c = k * 0.4f * float(std::sin(t * 13.1 + 2.1) + 0.4 * std::sin(t * 29.3 + 0.4));  // yaw (Ry)
    const float ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b), cc = std::cos(c), sc = std::sin(c);
    const float W[3][3] = {{cc * ca, -cc * sa, sc},  // Rx(b) Ry(c) Rz(a)
                           {sb * sc * ca + cb * sa, -sb * sc * sa + cb * ca, -sb * cc},
                           {-cb * sc * ca + sb * sa, cb * sc * sa + sb * ca, cb * cc}};
    const u32 m = craft + 0x84;
    for (int i = 0; i < 9; i++) s_wobbleSaved[i] = rdf(m + 4 * i);
    for (int r = 0; r < 3; r++)  // the rows are the craft's axes: mix them
        for (int col = 0; col < 3; col++) {
            float v = 0.f;
            for (int j = 0; j < 3; j++) v += W[r][j] * s_wobbleSaved[3 * j + col];
            wr32(m + 4 * (3 * r + col), fbits(v));
        }
    s_wobbleCraft = craft;
    static bool logged = false;
    if (!logged) {
        logged = true;
        lua::log("terrain: entry wobble on the player's craft %08X (draw only)", craft);
    }
}
void craftWobbleEnd() {
    if (!s_wobbleCraft) return;
    for (int i = 0; i < 9; i++) wr32(s_wobbleCraft + 0x84 + 4 * i, fbits(s_wobbleSaved[i]));
    s_wobbleCraft = 0;
}

bool hiddenUnderPlanet(float y) { return planetView() && std::isfinite(y) && y < s_planetHideUnder; }

bool glowColour(u32 type, float rgb[3]) {
    if (!guestPtr(type)) return false;
    struct Seen { bool ok; float rgb[3]; };
    static std::unordered_map<u64, Seen> s_seen;  // by record and texture address: a new level brings new textures
    const u64 key = (u64(type) << 32) | rd32(type + 0xC);
    if (const auto it = s_seen.find(key); it != s_seen.end()) {
        for (int i = 0; i < 3; i++) rgb[i] = it->second.rgb[i];
        return it->second.ok;
    }
    Seen out{false, {1.f, 1.f, 1.f}};
    std::vector<u8> px;
    u32 w = 0, h = 0, fmt = 0, addr = 0;
    if (readTexObj(type, px, w, h, fmt, addr) && w * h <= 512u * 512u) {
        // the tint, not the white-hot core: pixels count by alpha x how coloured they are; a grey texture falls
        // back to its plain alpha-weighted mean. Scaled so the strongest channel is 1 (brightness comes from f4)
        double tint[3] = {}, tw = 0, mean[3] = {}, mw = 0;
        for (size_t i = 0; i + 3 < px.size(); i += 4) {
            const double r = px[i], g = px[i + 1], b = px[i + 2], a = px[i + 3] / 255.0;
            const double chroma = (std::max({r, g, b}) - std::min({r, g, b})) / 255.0;
            mean[0] += r * a, mean[1] += g * a, mean[2] += b * a, mw += a;
            tint[0] += r * a * chroma, tint[1] += g * a * chroma, tint[2] += b * a * chroma, tw += a * chroma;
        }
        const double* src = tw > 0.02 * mw ? tint : mean;
        const double peak = std::max({src[0], src[1], src[2]});
        if (mw > 0 && peak > 0) {
            for (int i = 0; i < 3; i++) out.rgb[i] = float(src[i] / peak);
            out.ok = true;
        }
    }
    lua::log("terrain: glow type %08X texture %08X (%ux%u fmt %u): light colour %s %.2f %.2f %.2f", type, addr, w, h,
             fmt, out.ok ? "from the texture" : "unreadable, default", out.rgb[0], out.rgb[1], out.rgb[2]);
    s_seen.emplace(key, out);
    for (int i = 0; i < 3; i++) rgb[i] = out.rgb[i];
    return out.ok;
}

}  // namespace rt::terrain

// HeightTerrainDraw (0x7FCC163C; hooks.txt; view r3): per heightmap (state 0x7FDF5E60, 0x4D4-byte headers):
//   7FCBD414 (view + 0x138, map)   view footprint       7FCC0F24 (view, map)   view in grid space
//   7FCC8E10 (state + 0x174)                           HeightTerrainSpans 7FCBD92C ()  the span table
//   HeightTerrainWalk 7FCBE5F0 (map)                   HeightTerrainLevelsDraw 7FCC0284 (map): the LOD vertices
//   -- the bookkeeping above runs in every mode --     HeightTerrainGxSetup 7FCC1888 (view): matrices, vertex formats
//   HeightTerrainMaterial 7FCC53E4 (map): layer textures   HeightTerrainTiles 7FCC0A00 (view, map): the tiles
//   HeightTerrainRestore 7FCC54B8 ()                   HeightTerrainShadowPass? 7FCC5B88 (map) when state +0x88
// In a custom level (terrain.h ownActive) the draws (the second half) are skipped and our ground goes in their place;
// "both" runs the game's whole body and then ours.
namespace rt {
void hle_HeightTerrainDraw(Ctx& c) {
    terrain::s_vertsMap = 0;
    if (!terrain::ownActive()) {
        gfn::HeightTerrainDraw_orig(c);
        terrain::gxCapture();
        return;
    }
    const u32 view = c.r[3];
    if (terrain::mode() == terrain::Mode::Both) {
        gfn::HeightTerrainDraw_orig(c);
        terrain::gxCapture();
        terrain::queueFrame(c, view);
        return;
    }
    const u32 maps = rd32(terrain::kState), base = rd32(terrain::kState + 4);
    for (u32 i = 0; i < maps && i < 4; i++) {
        const u32 map = base + i * terrain::kHeaderSize;
        ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = view + 0x138, k.r[4] = map; }, gfn::HeightTerrainFootprint);
        ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = view, k.r[4] = map; }, gfn::HeightTerrainViewToGrid);
        ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = terrain::kState + 0x174; }, gfn::HeightTerrainFrameBegin);
        ::rt::control::guestCall(c, [](Ctx&) {}, gfn::HeightTerrainSpans);
        // the walk and the levels' vertices (written to memory, not drawn): the ground's decals draw the heightmap's
        // own triangles from them (burn marks under wrecks, BurnMarkDrawOnGround? 7FC81128 -> HeightTerrainDecalDraw?
        // 7FCC1C6C; ground marks, footprints through HeightTerrainDecalCell? 7FCC1B8C). Skipped, they drew last frames'
        // stale vertices: dark marks stacked up into the air and flashing (2026-12-13). With one map they wait for the
        // first of those readers this frame (terrain::groundVertsNeeded): a level without marks never builds them
        // (25-35% of the game thread in an empty level, uncapped). Several maps share the span table: built here.
        if (maps == 1) {
            terrain::s_vertsMap = map;
            terrain::s_vertsFrame = gfx::frames();
            continue;
        }
        terrain::buildGroundVerts(c, map);
    }
    // the game's ground GX setup (HeightTerrainGxSetup, HeightTerrainMaterial: matrices, TEV, the ground's lights) and
    // HeightTerrainRestore, without the tiles. Skipping them left light 7 as the last frame's models had it, and our
    // ground (its sun from light 7, gx_bridge.cpp terrainMarker) went lighter and darker with whatever ship drew last;
    // the "both" mode (the game's whole body) never flickered
    if (maps) {
        ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = view; }, gfn::HeightTerrainGxSetup);
        ::rt::control::guestCall(c, [&](Ctx& k) { k.r[3] = base; }, gfn::HeightTerrainMaterial);
    }
    terrain::queueFrame(c, view);
    if (maps) ::rt::control::guestCall(c, [](Ctx&) {}, gfn::HeightTerrainRestore);
}
// The readers of the walk and the level vertices (hle_HeightTerrainDraw): the first one this frame builds them.
// HeightTerrainDecalDraw? (centre r3, radius f1): burn marks; HeightTerrainDecalCell? (map r3, level r4, x r5, z r6,
// ...): every decal cell, whoever draws it; HeightTerrainWaterDraw? (view r3, map r4): the game's water on maps that have it
void hle_HeightTerrainDecalDraw(Ctx& c) {
    terrain::groundVertsNeeded(c);
    gfn::HeightTerrainDecalDraw_orig(c);
}
void hle_HeightTerrainDecalCell(Ctx& c) {
    terrain::groundVertsNeeded(c);
    gfn::HeightTerrainDecalCell_orig(c);
}
void hle_HeightTerrainWaterDraw(Ctx& c) {
    terrain::groundVertsNeeded(c);
    gfn::HeightTerrainWaterDraw_orig(c);
}
// GroundMorphOffset 7FCB50C0 (x f1, z f2) -> f1: how far the game's own ground is drawn moved up or down at (x, z) by
// its LOD morph (0 near the camera, growing with distance). Ground-standing objects (Hoth ion cannons, OBJtatooine*
// props: their Draw adds it to y for the draw only) follow the game's drawn ground with it. Our ground (ownActive,
// not "both") has no such morph, so they sank into it with distance and popped back up nearer (2026-12-12):
// 0 there.
void hle_GroundMorphOffset(Ctx& c) {
    if (terrain::ownActive() && terrain::mode() != terrain::Mode::Both) {
        c.f[1] = c.ps1[1] = 0.0;
        return;
    }
    gfn::GroundMorphOffset_orig(c);
}

// The shader planet's view (terrain.h planetView): models, glows and flares under the cloud layer's base aren't
// drawn (the ground they stand on isn't either). Matrices: 3x4 rows, the position at +0xC / +0x1C / +0x2C
namespace {
bool hiddenAt(u32 mtx) { return rt::guestPtr(mtx) && terrain::hiddenUnderPlanet(::rt::rdf(mtx + 0x1C)); }
}  // namespace

// ModelDraw (0x7FC11DDC; hooks.txt; every object's Draw, 230 calls): (model instance handle r3, mode r4 0/1, world
// matrix r5, flags r6, alpha f1). It concats the camera's view ([0x7FDE9AD0 + 0x3418] + 0x74) with the matrix, keeps
// the view depth at instance +0x214, picks the LOD (ModelLodSelect) and draws the meshes (ModelDrawMeshes? 0x7FD25E08)
// A model in the space zone (over the cloud top, 3000 without a layer) is bracketed by gfx::kSpaceLightMagic, so a
// night / dusk light filter (environment.cpp) doesn't darken it seen from the ground (2026-12-04). In the shader
// planet's view a model under the layer isn't drawn (r3 0: as the game's own "nothing drawn")
void hle_ModelDraw(Ctx& c) {
    if (hiddenAt(c.r[5])) {
        c.r[3] = 0;
        return;
    }
    bool space = false;
    if (const u32 mtx = c.r[5]; env::active() && rt::guestPtr(mtx)) {
        const weather::Clouds cl = weather::clouds();
        const float top = cl.top > cl.base ? float(cl.top) : 3000.f;
        space = ::rt::rdf(mtx + 0x1C) > top;
    }
    const auto marker = [](u32 v) {
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | gfx::kSpaceLightMagic | v);
    };
    // the Ship Editor's ship (ship_nodes.h): its triangles kept for clicking on the hull
    const bool pick = ::rt::shipnodes::drawIsTarget(c.r[3], c.r[5]);
    const auto pickMarker = [](u32 v) {
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | gfx::kPickHullMagic | v);
    };
    // a model look (model_look.h: world.set_look, menu.ship look): its triangles drawn as lines by the bridge
    u32 lookSlot = 0;
    const bool look = ::rt::looks::drawLook(c.r[3], c.r[5], lookSlot);
    const auto lookMarker = [](u32 v) {
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | v);
    };
    if (space) marker(0);
    if (pick) pickMarker(0);
    // scorch marks (scorch.h: fx.scorch, mods\scorch_marks): drawn as it is, the bridge draws the burns over it
    u32 scorchSlot = 0;
    const bool hasScorch = !look && ::rt::scorch::drawBegin(c.r[3], c.r[5], scorchSlot);
    if (look) lookMarker(gfx::kWireMagic | lookSlot);
    if (hasScorch) lookMarker(gfx::kScorchMagic | scorchSlot);
    ::rt::modelnodes::drawBegin(c.r[3]);  // (world.set_node_hidden: those nodes collapsed for the draw)
    // hi-detail ships in cutscenes (hi_detail.h): the ship's hangar model drawn in place of its flight model
    const ::rt::hidetail::Swap hd = ::rt::hidetail::beginDraw(c);
    gfn::ModelDraw_orig(c);
    ::rt::hidetail::endDraw(c, hd);
    ::rt::modelnodes::drawEnd();
    if (hasScorch) lookMarker(gfx::kScorchEnd);
    if (look) lookMarker(gfx::kWireEnd);
    if (pick) pickMarker(1);
    if (space) marker(1);
}

// ModelInstDraw (0x7FC134DC; hooks.txt; 56 Draw methods, their pass 0): (model instance handle r3, world matrix r4,
// LOD flags r5 (ModelDraw's result), alpha f1): the model's glows (engine glows) from its node poses (7FC12734 with
// the matrix) through 0x7FD3D15C. Not drawn under the layer in the shader planet's view
void hle_ModelInstDraw(Ctx& c) {
    if (hiddenAt(c.r[4])) return;
    if (::rt::hidetail::skipInstDraw(c.r[3])) return;  // (hi_detail.h: the ship drew its hangar model)
    gfn::ModelInstDraw_orig(c);
}

// FlareAdd (0x7FD1FFA4; hooks.txt): (position r3, direction r4, size f1, bucket r5, r g b r6-r8, flag r9) queues a glow
// sprite for FlaresDraw? 0x7FD20118. The AI crafts' engine glow (OBJrebelPilot+::Draw 0x7FD1FB00, pass 4) is one,
// at the craft's position (+0xA8) along its direction (+0x9C). Not queued under the layer in the shader planet's view,
// nor for a powered-down craft (world.set_power)
void hle_FlareAdd(Ctx& c) {
    const u32 pos = c.r[3];
    if (::rt::worldspawn::unpowered(pos - 0xA8)) return;  // (world.set_power: a powered-down craft's glow; pos is its +0xA8)
    if (rt::guestPtr(pos)) {
        const float p[3] = {::rt::rdf(pos), ::rt::rdf(pos + 4), ::rt::rdf(pos + 8)};
        if (terrain::hiddenUnderPlanet(p[1])) return;
        // the lighting engine: the flare lights what is near it (lighting.h)
        float rgb[3] = {float(c.r[6] & 0xFF), float(c.r[7] & 0xFF), float(c.r[8] & 0xFF)};
        for (float& v : rgb) v /= 255.f;
        lighting::noteGlow(p, float(c.f[1]), rgb, 1.f, 1, 0, pos - 0xA8);
    }
    gfn::FlareAdd_orig(c);
}

// GlowFxDraw (0x7FC7618C; hooks.txt; 15 Draw methods, e.g. OBJstarDestroyer::Draw pass 2 with its +0x204 / +0x458):
// (glow FX r3, parent object matrix r4 (obj +0x84: 4x3 rows, position +0x24, scale +0x40), pass r5): per glow node
// ModelNodeMatrix(parent, node) and GlowSpriteDraw at that spot. These are the engine glows. Not drawn under the layer
// in the shader planet's view, nor for a powered-down object (world.set_power)
static u32 s_glowOwner = 0;  // the object whose glows GlowFxDraw is drawing (0 none)
void hle_GlowFxDraw(Ctx& c) {
    if (::rt::worldspawn::unpowered(c.r[4] - 0x84)) return;  // (world.set_power: a powered-down object's engine glows; r4 is its +0x84)
    if (const u32 m = c.r[4]; rt::guestPtr(m) && terrain::hiddenUnderPlanet(::rt::rdf(m + 0x28))) return;
    s_glowOwner = c.r[4] - 0x84;
    gfn::GlowFxDraw_orig(c);
    s_glowOwner = 0;
}

// GlowSpriteDraw (0x7FC75C98; hooks.txt): (glow type r3, node object matrix r4, width f1, f2, push along the node's
// forward axis f3, brightness f4): one engine glow sprite
void hle_GlowSpriteDraw(Ctx& c) {
    if (const u32 m = c.r[4]; rt::guestPtr(m)) {  // the lighting engine: the glow lights what is near it (lighting.h)
        const float p[3] = {::rt::rdf(m + 0x24), ::rt::rdf(m + 0x28), ::rt::rdf(m + 0x2C)};
        // the light's colour comes from the sprite's own texture (the GXTexObj at the start of the type record r3):
        // its +0x20 TEV colour is set to white by 7FC69494, so it says nothing (Dec 5 test bug 4).
        // 2026-12-05: the glows' light should match the engines' colours
        float rgb[3] = {1.f, 0.55f, 0.4f};
        if (float t[3]; terrain::glowColour(c.r[3], t))
            for (int i = 0; i < 3; i++) rgb[i] = t[i];
        lighting::noteGlow(p, float(c.f[1]), rgb, float(c.f[4]), 0, c.r[3], s_glowOwner);
    }
    gfn::GlowSpriteDraw_orig(c);
}
}  // namespace rt

// ---- Lua: the terrain table ------------------------------------------------------------------------------------
namespace rt::lua::terrain {
namespace tr = rt::terrain;

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("terrain");
    // terrain.get_mode() -> "own" | "game" | "both"
    t["get_mode"] = [] { return std::string(tr::modeName(tr::mode())); };
    // terrain.set_mode("own" | "game" | "both") -> true | false, why
    t["set_mode"] = [](const std::string& m, sol::this_state ts) -> std::tuple<bool, sol::object> {
        tr::Mode mode;
        if (!tr::parseMode(m, mode))
            return {false, sol::make_object(ts, std::string("terrain.set_mode: \"own\", \"game\" or \"both\""))};
        tr::setMode(mode);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // terrain.heightmap_png() -> the path IMPORT reads (the running custom level's folder\terrainHeightmap.png), nil none
    t["heightmap_png"] = []() -> sol::optional<std::string> {
        std::string p = tr::heightmapPng();
        if (p.empty()) return sol::nullopt;
        return p;
    };
    // terrain.painted() -> true when the ground's samples were painted (SAVE writes them to the level's heights.s8)
    t["painted"] = [] { return tr::painted(); };
    // terrain.set_outer{ on = true, distance = 0, height = 250, rise = 1500, size = 1800, roughness = 0.6 } (any left out:
    // as now) -> true | false, why: mountains in the out-of-bounds ground past the editable area (2026-12-16); SAVE
    // keeps them (level.json "ground"."outer"). terrain.get_outer() -> { on, distance, height, rise, size, roughness }
    t["set_outer"] = [](const sol::table& o, sol::this_state ts) -> std::tuple<bool, sol::object> {
        tr::Outer n = tr::outer();
        n.on = o.get_or("on", n.on);
        n.distance = float(o.get_or("distance", double(n.distance)));
        n.height = float(o.get_or("height", double(n.height)));
        n.rise = float(o.get_or("rise", double(n.rise)));
        n.size = float(o.get_or("size", double(n.size)));
        n.roughness = float(o.get_or("roughness", double(n.roughness)));
        const std::string why = tr::setOuter(n);
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        return {false, sol::make_object(ts, why)};
    };
    t["get_outer"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        const tr::Outer& o = tr::outer();
        return lua.create_table_with("on", o.on, "distance", o.distance, "height", o.height, "rise", o.rise, "size", o.size,
                                     "roughness", o.roughness);
    };
    // terrain.reload_textures() -> what it found: reads the level's textures\layer_N.png again (2026-12-08: own
    // ground textures; the paint stays)
    t["reload_textures"] = [] { return tr::reloadGroundTextures(); };
    // terrain.textures_folder() -> the running custom level's textures folder (it may not exist yet), nil none
    t["textures_folder"] = []() -> sol::optional<std::string> {
        std::string p = tr::groundTexturesDir();
        if (p.empty()) return sol::nullopt;
        return p;
    };
    // terrain.texture_layers() -> { {layer = 0, r, g, b (0-255 average colour), own = true when a PNG}, ... }
    t["texture_layers"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        for (const tr::TexLayer& l : tr::textureLayers())
            out[i++] = lv.create_table_with("layer", l.layer, "r", int(l.rgb[0]), "g", int(l.rgb[1]), "b", int(l.rgb[2]), "own", l.own);
        return out;
    };
    // terrain.raise_area(points, size, by) / terrain.reset_area(points, size) -> how many points: squares of `size` (world
    // units a side) round each {x1, z1, x2, z2, ...} point lifted to `by` over the ground they had before the first
    // raise, or put back to it (trees FOREST, 2026-12-12). Heights, collision and SAVE (heights.s8) follow next frame
    const auto points = [](const sol::table& t) {
        std::vector<float> v;
        for (size_t i = 1; i <= t.size(); i++) v.push_back(t.get_or(i, 0.f));
        return v;
    };
    // (slope: optional, world units the edge runs down over past the squares, rounded; 0 / left out: a straight wall.
    // bumps: optional, lumps up and down that far on the raised top, as Yavin's jungle (about 12); 0 / left out: flat)
    // terrain.forest_layer() -> the layer number of Yavin's jungle top (added to this map's ground from the disc; FOREST
    // paints it), or nil when it can't be read. terrain.set_forest_tint(0-1) / forest_tint(): its colours, and the
    // trees' and canopy's, from Yavin's own (0) towards this map's main ground colour (1); SAVE keeps it
    t["forest_layer"] = []() -> sol::optional<int> {
        const int l = tr::forestLayer();
        if (l < 0) return sol::nullopt;
        return l;
    };
    t["set_forest_tint"] = [](float v) { tr::setForestTint(v); return tr::forestTint(); };
    t["forest_tint"] = [] { return tr::forestTint(); };
    t["raise_area"] = [points](const sol::table& p, float size, float by, sol::optional<float> slope, sol::optional<float> bumps) {
        return tr::areaChange(points(p), size * 0.5f, by, false, slope.value_or(0.f), bumps.value_or(0.f));
    };
    t["reset_area"] = [points](const sol::table& p, float size) { return tr::areaChange(points(p), size * 0.5f, 0.f, true); };
    // terrain.paint_area(points, size, layer) -> how many points: the ground texture layer (texture_layers; -1 = the
    // map's own) painted over those squares, one UNDO step (SAVE writes texturepaint.r2t)
    t["paint_area"] = [points](const sol::table& p, float size, int layer) { return tr::areaTexture(points(p), size * 0.5f, layer); };
    // terrain.texture_painted() -> true when texture paint is on the ground (SAVE writes texturepaint.r2t)
    t["texture_painted"] = [] { return tr::texturePainted(); };
    // terrain.dump() -> the folder (debug\\terrain) or nil: the ground's textures, masks and numbers as files
    t["dump"] = []() -> sol::optional<std::string> {
        std::string d = tr::dump();
        if (d.empty()) return sol::nullopt;
        return d;
    };
    // terrain.info() -> { maps, tiles_x, tiles_z, dense = {x, z, w, h}, origin = {x, y, z}, cell_x, cell_z,
    //                     height_scale, chunks, own, sun = {found, x, y, z}, textures } or nil (no custom level, or
    //                     its host has no heightmap)
    t["info"] = [](sol::this_state ts) -> sol::object {
        tr::Info in;
        if (!tr::info(in)) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table o = lua.create_table();
        o["maps"] = in.maps;
        o["tiles_x"] = in.tilesX;
        o["tiles_z"] = in.tilesZ;
        o["dense"] = lua.create_table_with("x", in.denseX, "z", in.denseZ, "w", in.denseW, "h", in.denseH);
        o["origin"] = lua.create_table_with("x", in.origin[0], "y", in.origin[1], "z", in.origin[2]);
        o["cell_x"] = in.cellX;
        o["cell_z"] = in.cellZ;
        o["height_scale"] = in.heightScale;
        o["chunks"] = in.chunksDrawn;
        o["own"] = tr::ownActive();
        o["sun"] = lua.create_table_with("found", in.sun.found, "x", in.sun.dir[0], "y", in.sun.dir[1], "z", in.sun.dir[2]);
        o["textures"] = in.textures;
        return o;
    };
    // terrain.get_look() -> { textures, shadows, color = {r, g, b} (0-255), ambient, sun, lod, shift_x, shift_z, outer,
    //                     mountains, curve, orbit, planet_swap, planet_radius, orbit_climb, orbit_look, night, haze,
    //                     haze_color, detail, clouds, fade, globe_clouds, ocean, ocean_color, sunset,
    //                     cloud_cover, cloud_speed, relief, glint, tint = {r, g, b} (multipliers) }
    t["get_look"] = [](sol::this_state ts) {
        const tr::Look& l = tr::look();
        sol::state_view lua(ts);
        sol::table o = lua.create_table();
        o["textures"] = l.textures;
        o["shadows"] = l.shadows;
        o["color"] = lua.create_table_with(1, std::lround(l.color[0] * 255), 2, std::lround(l.color[1] * 255), 3,
                                           std::lround(l.color[2] * 255));
        o["ambient"] = l.ambient;
        o["sun"] = l.sun;
        o["lod"] = l.lodDistance;
        o["shift_x"] = l.shiftX;
        o["shift_z"] = l.shiftZ;
        o["outer"] = l.outer;
        o["mountains"] = l.mountains;
        o["curve"] = l.curve;
        o["orbit"] = l.orbit;
        o["orbit_climb"] = l.orbitClimb;
        o["orbit_look"] = l.orbitLook;
        o["planet_swap"] = l.planetSwap;
        o["planet_radius"] = l.planetRadius;
        o["night"] = l.night;
        o["haze"] = l.haze;
        o["haze_color"] = lua.create_table_with(1, std::lround(l.hazeColor[0] * 255), 2, std::lround(l.hazeColor[1] * 255),
                                                3, std::lround(l.hazeColor[2] * 255));
        o["detail"] = l.detail;
        o["clouds"] = l.clouds;
        o["fade"] = l.fade;
        o["patches_near"] = l.patchesNear;
        o["globe_clouds"] = l.globeClouds;
        o["ocean"] = l.ocean;
        o["ocean_color"] = lua.create_table_with(1, std::lround(l.oceanColor[0] * 255), 2, std::lround(l.oceanColor[1] * 255),
                                                 3, std::lround(l.oceanColor[2] * 255));
        o["sunset"] = l.sunset;
        o["cloud_cover"] = l.cloudCover;
        o["cloud_speed"] = l.cloudSpeed;
        o["relief"] = l.relief;
        o["glint"] = l.glint;
        o["tint"] = lua.create_table_with(1, l.tint[0], 2, l.tint[1], 3, l.tint[2]);
        o["water"] = l.water;
        o["water_height"] = l.waterHeight;
        o["water_color"] = lua.create_table_with(1, std::lround(l.waterColor[0] * 255), 2, std::lround(l.waterColor[1] * 255),
                                                 3, std::lround(l.waterColor[2] * 255));
        o["water_clear"] = l.waterClear;
        o["water_waves"] = l.waterWaves;
        o["water_style"] = l.waterLava ? "lava" : "water";
        o["water_haze"] = l.waterHaze;
        return o;
    };
    // terrain.set_look{ textures, shadows, color = {r, g, b} or "#rrggbb", ambient, sun, lod, shift_x, shift_z, outer,
    // mountains, curve, orbit, planet_swap, planet_radius, orbit_climb, orbit_look, night, haze, haze_color, detail,
    // clouds, fade, globe_clouds, ocean, ocean_color, sunset } (any left out: as now; color is the plain ground's, with
    // textures off or none found; outer: the ground past the map's edge; mountains: their height 0-20000; curve: the
    // bent ground's radius past the map, 0 = flat or 2000-1000000; orbit: the shader planet over the cloud layer
    // (planet_swap 0-1 of the way up the layer the ground gives way to it; planet_radius 10000-5000000; seen from a height
    // climbing to orbit_look (1000-2000000) at orbit_climb (10-20000) units over the layer's top); night: how dark the
    // planet's side away from the sun gets, 0-1; haze: the atmosphere glow round its edge, 0-1, in haze_color ({r, g, b}
    // 0-255 or "#rrggbb"); detail: the sand ripples; clouds: the cloud shadows; fade: the game's near / far fade between
    // ripples and colour map; on the shader planet: globe_clouds = the cloud cover as clouds on it, ocean = its share
    // under sea 0-1 in ocean_color, sunset = the orange of the atmosphere edge at the day / night line 0-1; tint =
    // {r, g, b} 0-2 each, the textures and the planet's map colours times it, 1, 1, 1 = as they are; cloud_cover = the
    // planet's own cloud amount 0-1 (-1 = the weather's), cloud_speed 0-5 how fast they drift and change, relief 0-3 the
    // mountain shading, glint 0-3 the sun on its water)
    t["set_look"] = [](sol::table in) {
        tr::Look& l = tr::look();
        const sol::optional<std::string> style = in["water_style"];  // "water" / "lava" (2026-12-16); else nothing changes
        if (style && *style != "water" && *style != "lava") return false;
        if (sol::optional<bool> v = in["textures"]) l.textures = *v;
        if (sol::optional<bool> v = in["shadows"]) l.shadows = *v;
        // a colour: {r, g, b} 0-255 or "#rrggbb"
        const auto colour = [](const sol::object& c, float out[3]) {
            if (c.is<std::string>()) {
                unsigned r = 0, g = 0, b = 0;
                if (std::sscanf(c.as<std::string>().c_str(), "#%02x%02x%02x", &r, &g, &b) == 3)
                    out[0] = float(r) / 255.f, out[1] = float(g) / 255.f, out[2] = float(b) / 255.f;
            } else if (c.is<sol::table>()) {
                sol::table ct = c.as<sol::table>();
                for (int i = 0; i < 3; i++) out[i] = std::clamp(float(ct[i + 1].get_or(255.0) / 255.0), 0.f, 1.f);
            }
        };
        colour(in["color"], l.color);
        colour(in["haze_color"], l.hazeColor);
        colour(in["ocean_color"], l.oceanColor);
        if (sol::optional<double> v = in["ambient"]) l.ambient = std::clamp(float(*v), 0.f, 4.f);
        if (sol::optional<double> v = in["sun"]) l.sun = std::clamp(float(*v), 0.f, 4.f);
        if (sol::optional<double> v = in["lod"]) l.lodDistance = std::clamp(float(*v), 100.f, 40000.f);
        if (sol::optional<double> v = in["shift_x"]) l.shiftX = std::clamp(float(*v), -64.f, 64.f);
        if (sol::optional<double> v = in["shift_z"]) l.shiftZ = std::clamp(float(*v), -64.f, 64.f);
        if (sol::optional<bool> v = in["outer"]) l.outer = *v;
        if (sol::optional<double> v = in["mountains"]) l.mountains = std::clamp(float(*v), 0.f, 20000.f);
        if (sol::optional<double> v = in["curve"]) l.curve = *v <= 0 ? 0.f : std::clamp(float(*v), 2000.f, 1000000.f);
        if (sol::optional<bool> v = in["orbit"]) l.orbit = *v;
        if (sol::optional<double> v = in["orbit_climb"]) l.orbitClimb = std::clamp(float(*v), 10.f, 20000.f);
        if (sol::optional<double> v = in["orbit_look"]) l.orbitLook = std::clamp(float(*v), 1000.f, 2000000.f);
        if (sol::optional<double> v = in["planet_swap"]) l.planetSwap = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<double> v = in["planet_radius"]) l.planetRadius = std::clamp(float(*v), 10000.f, 5000000.f);
        if (sol::optional<double> v = in["night"]) l.night = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<double> v = in["haze"]) l.haze = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<bool> v = in["detail"]) l.detail = *v;
        if (sol::optional<bool> v = in["clouds"]) l.clouds = *v;
        if (sol::optional<bool> v = in["fade"]) l.fade = *v;
        if (sol::optional<bool> v = in["patches_near"]) l.patchesNear = *v;
        if (sol::optional<bool> v = in["globe_clouds"]) l.globeClouds = *v;
        if (sol::optional<double> v = in["ocean"]) l.ocean = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<double> v = in["sunset"]) l.sunset = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<double> v = in["cloud_cover"]) l.cloudCover = *v < 0 ? -1.f : std::min(float(*v), 1.f);
        if (sol::optional<double> v = in["cloud_speed"]) l.cloudSpeed = std::clamp(float(*v), 0.f, 5.f);
        if (sol::optional<double> v = in["relief"]) l.relief = std::clamp(float(*v), 0.f, 3.f);
        if (sol::optional<double> v = in["glint"]) l.glint = std::clamp(float(*v), 0.f, 3.f);
        // the water (2026-12-09): water on / off, water_height (world y), water_color, water_clear 0-1,
        // water_waves 0-3
        if (sol::optional<bool> v = in["water"]) l.water = *v;
        if (sol::optional<double> v = in["water_height"]) l.waterHeight = std::clamp(float(*v), -100000.f, 100000.f);
        colour(in["water_color"], l.waterColor);
        if (sol::optional<double> v = in["water_clear"]) l.waterClear = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<double> v = in["water_waves"]) l.waterWaves = std::clamp(float(*v), 0.f, 3.f);
        if (style) l.waterLava = *style == "lava";
        if (sol::optional<double> v = in["water_haze"]) l.waterHaze = std::clamp(float(*v), 0.f, 1.f);
        if (sol::optional<sol::table> v = in["tint"])
            for (int i = 0; i < 3; i++) l.tint[i] = std::clamp(float((*v)[i + 1].get_or(1.0)), 0.f, 2.f);
        return true;
    };
}

}  // namespace rt::lua::terrain
