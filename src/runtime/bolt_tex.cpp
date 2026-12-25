// Custom laser bolt colours (objects\ weapon files, LaserLooks "#RRGGBB"): the game draws its bolts with 5 textures,
// one per look (bolt +3: 0 green, 1 red, 2 ion blue, 3 pink, 4 large pink), loaded into texmaps 0-4 by
// LaserBoltsDraw? 7FC6ED24, and each bolt's display list picks its texmap by its look (7FC6E774: TREF0 = 0x40 | look;
// the look field has 3 bits). Looks 5-7 are ours: recoloured RGBA8 copies of the red texture, kept at the top of the
// heap extension (runtime.h kBoltTex) and loaded into texmaps 5-7 right after the game loads the red one.
#include "objects.h"
#include "game_addrs.h"
#include "runtime.h"
#include "game_funcs.h"
#include "lua_core.h"
#include "gfx/tex_dump.h"

#include <xxhash.h>

#include <algorithm>
#include <array>
#include <vector>

namespace rt::bolttex {
namespace {

// the 5 GXTexObj of the bolt looks (0x2C apart: the GXTexObj and the texture's own fields)
constexpr gaddr::GameAddr kLookTexObj{0x7FDF11C8u, 0xF4};
constexpr u32 kLookTexObjStride = 0x2C;
constexpr u32 kSourceLook = 1;  // red: a coloured streak with a white core
constexpr int kFirstCustom = 5, kCustoms = 3;
// our region: 3 GXTexObj (0x20 each), then one RGBA8 texture per look
constexpr u32 kSlotBytes = 0x10000;
constexpr u32 texObjOf(int slot) { return kBoltTex + 0x20 * u32(slot); }
constexpr u32 texDataOf(int slot) { return kBoltTex + 0x1000 + kSlotBytes * u32(slot); }
static_assert(0x1000 + kSlotBytes * kCustoms <= kBoltTexSize);

struct Slot {
    s32 rgb = -1;        // the colour its texture has
    u64 source = 0;      // the source texture's hash it was made from
    u32 sourceObj0 = 0;  // and its image0 (size, format)
};
std::array<Slot, kCustoms> s_slots;

// bytes of a texture's level 0 (its 32-byte blocks, as gx_bridge.cpp textureBytes)
u32 level0Bytes(u32 fmt, u32 w, u32 h) {
    u32 bw = 4, bh = 4, bytes = 32;
    if (fmt == 0 || fmt == 8 || fmt == 14) bw = 8, bh = 8;      // I4 C4 CMPR
    else if (fmt == 1 || fmt == 2 || fmt == 9) bw = 8, bh = 4;  // I8 IA4 C8
    else if (fmt == 6) bytes = 64;                              // RGBA8
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bytes;
}

u8 mix(double a, double b, double t) { return u8(std::clamp(a + (b - a) * t, 0.0, 255.0) + 0.5); }

}  // namespace

// The recolour of one texel: its brightest channel is how much colour it has (`v`), its dimmest how white it is
// (`w`): out = tint x v, moved toward white by w. The red texture's red streak takes the tint, its white core
// stays white; alpha is kept.
void recolour(const u8* in, u8* out, u32 texels, u32 rgb) {
    const double tint[3] = {double((rgb >> 16) & 0xFF), double((rgb >> 8) & 0xFF), double(rgb & 0xFF)};
    for (u32 i = 0; i < texels; i++, in += 4, out += 4) {
        const double v = std::max({in[0], in[1], in[2]}) / 255.0, w = std::min({in[0], in[1], in[2]}) / 255.0;
        for (int c = 0; c < 3; c++) out[c] = mix(tint[c] * v, 255.0 * v, w);
        out[3] = in[3];
    }
}

// RGBA8 rows -> the GameCube's RGBA8 tiles: 4x4 texel blocks, row by row; each block 32 bytes of AR pairs, then 32 of GB
void encodeRgba8(const u8* rgba, u32 w, u32 h, u8* out) {
    for (u32 by = 0; by < h; by += 4)
        for (u32 bx = 0; bx < w; bx += 4, out += 64)
            for (u32 k = 0; k < 16; k++) {
                const u32 x = bx + (k & 3), y = by + (k >> 2);
                const u8* p = x < w && y < h ? rgba + 4 * (y * w + x) : nullptr;
                out[2 * k] = p ? p[3] : 0, out[2 * k + 1] = p ? p[0] : 0;
                out[32 + 2 * k] = p ? p[1] : 0, out[33 + 2 * k] = p ? p[2] : 0;
            }
}

// (re)makes slot `s`'s texture and GXTexObj from the red look's GXTexObj when the colour or the source changed;
// false when it can't (the source in a format it doesn't decode, or too large)
static bool make(int s, u32 rgb, u32 srcObj) {
    // (GXLoadTexObjPreLoaded keeps each register's BP id in the top byte of the GXTexObj's words: the address is the
    // low 24 bits of image3, physical >> 5)
    const u32 image0 = rd32(srcObj + 0x08), image3 = rd32(srcObj + 0x0C) & 0xFFFFFF, fmt = (image0 >> 20) & 0xF;
    const u32 w = (image0 & 0x3FF) + 1, h = ((image0 >> 10) & 0x3FF) + 1;
    const u32 srcBytes = level0Bytes(fmt, w, h);
    const u8* src = physPtr(image3 << 5, srcBytes);
    static bool warned = false;
    if (!src) {
        if (!warned) warned = true, lua::log("bolt colours: the red bolt texture's address %08X is not in memory", image3 << 5);
        return false;
    }
    const u64 hash = XXH3_64bits(src, srcBytes);
    Slot& sl = s_slots[size_t(s)];
    if (sl.rgb == s32(rgb) && sl.source == hash && sl.sourceObj0 == image0) return true;
    const u32 outBytes = level0Bytes(6, w, h);
    std::vector<u8> rows;
    if (outBytes > kSlotBytes || !gfx::texdump::decodeRgba(fmt, w, h, src, 0, nullptr, 0, rows)) {
        if (!warned) lua::log("bolt colours: the red bolt texture (%ux%u, format %u) can't be recoloured", w, h, fmt), warned = true;
        return false;
    }
    std::vector<u8> tinted(rows.size());
    recolour(rows.data(), tinted.data(), w * h, rgb);
    u8* dst = physPtr(texDataOf(s) & 0x3FFFFFFF, outBytes);
    if (!dst) return false;
    encodeRgba8(tinted.data(), w, h, dst);
    // the GXTexObj: the red one's wrap and filters, as RGBA8 without mipmaps (min filter linear, LOD 0..0)
    const u32 obj = texObjOf(s);
    for (u32 k = 0; k < 0x20; k += 4) wr32(obj + k, rd32(srcObj + k));
    wr32(obj + 0x00, (rd32(srcObj + 0x00) & ~0xE0u) | (4u << 5));
    wr32(obj + 0x04, 0);
    wr32(obj + 0x08, (image0 & ~0x00F00000u) | (6u << 20));
    wr32(obj + 0x0C, (texDataOf(s) & 0x3FFFFFFF) >> 5);
    wr32(obj + 0x14, 6);
    wr16(obj + 0x1C, ((w + 3) / 4) * ((h + 3) / 4) * 2);  // (TMEM lines of 32 bytes: 2 per RGBA8 block)
    wr8(obj + 0x1E, 3);                                    // (load format: 32-bit texels)
    wr8(obj + 0x1F, rd8(srcObj + 0x1F) & ~0x03u);          // (no mipmaps, no palette)
    sl.rgb = s32(rgb), sl.source = hash, sl.sourceObj0 = image0;
    lua::log("bolt colours: #%06X is look %d (%ux%u, recoloured from format %u)", rgb, kFirstCustom + s, w, h, fmt);
    return true;
}

}  // namespace rt::bolttex

namespace rt {
// GXLoadTexObj 0x80035284 (hle, hooks.txt; GXTexObj r3, texmap r4): after the game loads the red bolt look into
// texmap 1 (LaserBoltsDraw?), the custom looks in use go into texmaps 5-7. Every other call is the game's own.
void hle_GXLoadTexObj(Ctx& c) {
    namespace b = bolttex;
    const u32 obj = c.r[3], map = c.r[4];
    gfn::GXLoadTexObj_orig(c);
    if (map != b::kSourceLook || obj != b::kLookTexObj + b::kLookTexObjStride * b::kSourceLook) return;
    for (int s = 0; s < b::kCustoms; s++) {
        const int rgb = objects::lookColour(b::kFirstCustom + s);
        if (rgb < 0 || !b::make(s, u32(rgb), obj)) continue;
        c.r[3] = b::texObjOf(s), c.r[4] = u32(b::kFirstCustom + s);
        gfn::GXLoadTexObj_orig(c);
    }
    c.r[3] = obj, c.r[4] = map;
}
}  // namespace rt
