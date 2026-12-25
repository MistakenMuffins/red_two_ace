// Rogue Leader's own models as .glb files: see rl_import.h.
#include "rl_import.h"

#include "gfx/tex_dump.h"
#include "level_assets.h"
#include "lua_core.h"
#include "mods.h"
#include "rs_import.h"
#include "runtime.h"
#include "weapon_models.h"

#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace rt::rlimport {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

constexpr int kVersion = 6;  // (in the cache stamp: a new converter makes the files again; 2: the smeared-uv fix; 3: the
                             // hull's detail map baked in, hidden layers dropped: BUGS-AND-FIXES 2.37; 4: the SD's domes, Attached;
                             // 5: misread packets left out, misread(); 6: other layouts tried for them, layoutsOf)
constexpr size_t kMaxTriangles = 20000;  // weapon_models.cpp's per model (full / lod1 over it: refused)
constexpr float kCreaseDeg = 50.f;     // normals: faces meeting at a sharper angle keep their own
const char* const kDetails[] = {"low", "far", "full", "lod1"};

#ifndef RLLOG  // (the offline harness, debug\lowpoly\harness.cpp, prints the simplifier's steps with it)
#define RLLOG(...)
#endif

// how each simplified detail is made
struct Budget {
    size_t tris;      // the whole model (soft: simplifying stops at the error bound, pruning at maxPrune)
    u32 maxTex;       // textures halved down to this
    float uvWeight;   // meshopt attribute weight of the uvs
    float maxErr;     // no collapse moves the surface more than this x the model's radius
    float minPrune;   // parts (connected pieces) smaller than this x the radius always go ...
    float maxPrune;   // ... and bigger ones up to this, step by step, while the model is still over budget
    float layerGap;   // hidden layers this close (x the radius) to the surface over them dropped (dropHidden)
    size_t keepTris;  // the keep box's parts (Extras: the SD's bridge tower), simplified apart to about this (0: not) ...
    float keepErr;    // ... moving the surface at most this x the radius
};
Budget budgetOf(const std::string& detail, size_t sourceTris) {
    if (detail == "far") return {800, 256, 0.5f, 0.02f, 0.02f, 0.12f, 0.008f, 200, 0.006f};
    return {sourceTris > 50000 ? 4000u : 3000u, 512, 1.f, 0.012f, 0.005f, 0.06f, 0.003f, 0, 0.f};  // (@low keeps the tower as it is)
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// big-endian reads that give 0 past the end
struct Be {
    const u8* d = nullptr;
    size_t n = 0;
    u8 b(size_t o) const { return o < n ? d[o] : 0; }
    u16 h(size_t o) const { return o + 2 <= n ? u16(d[o] << 8 | d[o + 1]) : 0; }
    u32 w(size_t o) const { return o + 4 <= n ? u32(d[o]) << 24 | u32(d[o + 1]) << 16 | u32(d[o + 2]) << 8 | d[o + 3] : 0; }
    float f(size_t o) const {
        const u32 v = w(o);
        float r;
        std::memcpy(&r, &v, 4);
        return r;
    }
    std::string str(size_t o, size_t max) const {
        std::string s;
        for (size_t i = 0; i < max && o + i < n && d[o + i]; i++) s += char(d[o + i]);
        return s;
    }
};

// ---- _ge: render lists, packets, display lists (r2_export_models.py) -------------------------------------------------
//   +4 / +8: the opaque and transparent render lists: root +4 -> material groups {next, u16 material, entries}, each
//   entry {next, packet, u16 mesh, u16 node}. A packet: +4 flags (low half: its LOD, 0 the most detailed), +0x10
//   positions, +0x14 normals, +0x18 colours, +0x1C uvs (s16 / 256), +0x20 bounds (+0x0C radius, +0x10 centre), +0x24
//   display list, +0x28 its size. Vertices are in model space (these ships have no joints: LOW-POLY.md).

struct Packet {
    int pass, mat;
    u32 pk;
};
std::vector<Packet> renderList(const Be& ge) {
    std::vector<Packet> out;
    for (int pass = 0; pass < 2; pass++) {
        const u32 root = ge.w(4 + 4 * size_t(pass));
        if (!root || u64(root) + 8 > ge.n) continue;
        std::set<u32> seen;
        for (u32 g = ge.w(root + 4); g && !seen.count(g) && u64(g) + 12 <= ge.n; g = ge.w(g)) {
            seen.insert(g);
            std::set<u32> seen2;
            for (u32 e = ge.w(g + 8); e && !seen2.count(e) && u64(e) + 12 <= ge.n; e = ge.w(e)) {
                seen2.insert(e);
                const u32 pk = ge.w(e + 4);
                if (u64(pk) + 44 <= ge.n) out.push_back({pass, int(ge.h(g + 4)), pk});
            }
        }
    }
    return out;
}

struct Attr {
    char kind;  // 'p' position, 'u' uv, other: skipped
    int size;   // index bytes
};
// a packet's vertex layout: position, normal (x3 with 0x10000000: normal, binormal, tangent), an 8-bit colour index
// with 0x40000000 (the Mon Cal ships: GX order puts it before the uv; LOW-POLY.md), uv with 0x80000000; 0x10000 /
// 0x20000 / 0x80000: 16-bit position / normal / uv indices
std::vector<Attr> layoutOf(int pos, int normals, int nsize, bool colour, int uv) {
    std::vector<Attr> L{{'p', pos}};
    for (int i = 0; i < normals; i++) L.push_back({'n', nsize});
    if (colour) L.push_back({'c', 1});
    if (uv) L.push_back({'u', uv});
    return L;
}
std::vector<Attr> layoutOf(u32 flags) {
    return layoutOf((flags & 0x10000) ? 2 : 1, (flags & 0x10000000) ? 3 : 1, (flags & 0x20000) ? 2 : 1, (flags & 0x40000000) != 0,
                    (flags & 0x80000000u) ? ((flags & 0x80000) ? 2 : 1) : 0);
}
// the flags' layout first, then every other one (index sizes 1 / 2, one normal or three, with or without the colour
// index, uv index none / 1 / 2 bytes): a packet whose flags' layout reads as shards (misread) is tried with these
// (the Mon Cal hangar's walls, flags D0090000, 2026-12-11)
std::vector<std::vector<Attr>> layoutsOf(u32 flags) {
    std::vector<std::vector<Attr>> out{layoutOf(flags)};
    for (int pos : {1, 2})
        for (int normals : {1, 3})
            for (int nsize : {1, 2})
                for (bool colour : {false, true})
                    for (int uv : {0, 1, 2}) {
                        std::vector<Attr> L = layoutOf(pos, normals, nsize, colour, uv);
                        const auto same = [&](const std::vector<Attr>& o) {
                            return o.size() == L.size() && std::equal(o.begin(), o.end(), L.begin(), [](const Attr& a, const Attr& b) {
                                       return a.kind == b.kind && a.size == b.size;
                                   });
                        };
                        if (std::none_of(out.begin(), out.end(), same)) out.push_back(std::move(L));
                    }
    return out;
}

struct Vtx {
    u32 pos;
    int uv;  // -1: none
};
// the display list's triangles (false: it does not parse with this layout)
bool trianglesOf(const Be& dl, const std::vector<Attr>& L, std::vector<std::array<Vtx, 3>>& tris) {
    size_t stride = 0;
    for (const Attr& a : L) stride += size_t(a.size);
    for (size_t p = 0; p < dl.n;) {
        const u8 c = dl.d[p];
        if (c == 0) {
            p++;
            continue;
        }
        const u8 prim = c & 0xF8;
        if ((prim != 0x80 && prim != 0x90 && prim != 0x98 && prim != 0xA0 && prim != 0xA8 && prim != 0xB0 && prim != 0xB8) || p + 3 > dl.n)
            return false;
        const size_t n = dl.h(p + 1);
        p += 3;
        if (p + n * stride > dl.n) return false;
        std::vector<Vtx> vs(n);
        for (size_t i = 0; i < n; i++) {
            size_t q = p + i * stride;
            Vtx v{0, -1};
            for (const Attr& a : L) {
                const u32 x = a.size == 1 ? dl.d[q] : dl.h(q);
                if (a.kind == 'p') v.pos = x;
                else if (a.kind == 'u') v.uv = int(x);
                q += size_t(a.size);
            }
            vs[i] = v;
        }
        p += n * stride;
        if (prim == 0x90)
            for (size_t i = 0; i + 2 < n; i += 3) tris.push_back({vs[i], vs[i + 1], vs[i + 2]});
        else if (prim == 0x98)
            for (size_t i = 0; i + 2 < n; i++) tris.push_back(i % 2 == 0 ? std::array<Vtx, 3>{vs[i], vs[i + 1], vs[i + 2]} : std::array<Vtx, 3>{vs[i + 1], vs[i], vs[i + 2]});
        else if (prim == 0xA0)
            for (size_t i = 1; i + 1 < n; i++) tris.push_back({vs[0], vs[i], vs[i + 1]});
        else if (prim == 0x80)
            for (size_t i = 0; i + 3 < n; i += 4) tris.push_back({vs[i], vs[i + 1], vs[i + 2]}), tris.push_back({vs[i], vs[i + 2], vs[i + 3]});
    }
    return true;
}

// the packet's n positions: floats, or s16 fixed point with 0-14 fraction bits, each format that fits its bounds
// (score <= 0.35), best first (read_positions; none when nothing fits: rare, the SD's 4 tiny packets)
using Points = std::vector<std::array<float, 3>>;
std::vector<Points> positionsOf(const Be& ge, u32 pk, u32 n) {
    std::vector<std::pair<double, Points>> fits;
    const u32 at = ge.w(pk + 0x10), bb = ge.w(pk + 0x20);
    const bool hasCentre = u64(bb) + 28 <= ge.n;
    const double radius = u64(bb) + 16 <= ge.n ? double(ge.f(bb + 12)) : 0.0;
    double centre[3] = {0, 0, 0};
    if (hasCentre)
        for (int i = 0; i < 3; i++) centre[i] = ge.f(bb + 16 + 4 * size_t(i));
    Points pts;
    const auto consider = [&](bool isFloat) {
        double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
        for (const auto& p : pts)
            for (int i = 0; i < 3; i++) {
                if (!(std::fabs(p[size_t(i)]) <= 1e6)) return;
                mn[i] = std::min(mn[i], double(p[size_t(i)])), mx[i] = std::max(mx[i], double(p[size_t(i)]));
            }
        double ext = std::max({mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]});
        if (!(ext > 0)) ext = 1e-6;
        double score = isFloat ? 0 : 1;
        if (hasCentre) {
            score = 0;
            for (int i = 0; i < 3; i++) score += std::fabs((mn[i] + mx[i]) / 2 - centre[i]);
            score /= ext;
            if (radius > 0) {
                score += std::fabs(ext / 2 - radius) / std::max(radius, ext) * 0.5;
                if (ext / 2 > radius * 2.2 + 0.01) score += 10;  // (bigger than its bounding sphere: the wrong format)
            }
        }
        if (score <= 0.35) fits.push_back({score, pts});
    };
    if (u64(at) + u64(n) * 12 <= ge.n) {
        pts.clear();
        for (u32 i = 0; i < n; i++) pts.push_back({ge.f(at + i * 12), ge.f(at + i * 12 + 4), ge.f(at + i * 12 + 8)});
        consider(true);
    }
    if (u64(at) + u64(n) * 6 <= ge.n)
        for (int frac = 0; frac < 15; frac++) {
            const float s = 1.f / float(1 << frac);
            pts.clear();
            for (u32 i = 0; i < n; i++)
                pts.push_back({float(s16(ge.h(at + i * 6))) * s, float(s16(ge.h(at + i * 6 + 2))) * s, float(s16(ge.h(at + i * 6 + 4))) * s});
            consider(false);
        }
    std::stable_sort(fits.begin(), fits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<Points> out;
    for (auto& f : fits) out.push_back(std::move(f.second));
    return out;
}

struct Corner {
    float p[3], uv[2];
};
using Parts = std::map<std::pair<int, int>, std::vector<Corner>>;  // (pass, material) -> triangles (3 corners each)

// The LOD levels the packets use, most detailed first
std::vector<u32> lodsOf(const Be& ge, const std::vector<Packet>& rl) {
    std::set<u32> s;
    for (const Packet& p : rl) s.insert(ge.w(p.pk + 4) & 0xFFFF);
    return {s.begin(), s.end()};
}

// A packet read with the wrong layout or position format gives triangles joining random points: shards as big as the
// whole packet (the Mon Cal hangar's lambert34, 2026-12-11: 444 triangles on 117 points, median edge 63 units across
// 125, crossing the room). A real mesh's edges are a small part of its size (the same hangar's walls: 0.5-2.3 of 93;
// the most in any made model, simplified @far ones included, 0.38, all small parts).
// true: a packet of 24+ triangles whose median edge is over kShardShare of its bounds' largest side
constexpr float kShardShare = 0.45f;
bool misread(const std::vector<std::array<Vtx, 3>>& tris, const Points& pts, float& share) {
    share = 0;
    if (tris.size() < 24) return false;  // (a few big quads: a floor, a sign, a beam)
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    std::vector<float> edges;
    edges.reserve(tris.size());
    for (const auto& t : tris) {
        for (const Vtx& v : t)
            for (int i = 0; i < 3; i++) mn[i] = std::min(mn[i], pts[v.pos][size_t(i)]), mx[i] = std::max(mx[i], pts[v.pos][size_t(i)]);
        float d2 = 0;
        for (int i = 0; i < 3; i++) d2 += (pts[t[1].pos][size_t(i)] - pts[t[0].pos][size_t(i)]) * (pts[t[1].pos][size_t(i)] - pts[t[0].pos][size_t(i)]);
        edges.push_back(std::sqrt(d2));
    }
    const float ext = std::max({mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]});
    if (!(ext > 0)) return false;
    std::nth_element(edges.begin(), edges.begin() + edges.size() / 2, edges.end());
    share = edges[edges.size() / 2] / ext;
    return share > kShardShare;
}

Parts decodeLod(const Be& ge, const std::vector<Packet>& rl, u32 lod) {
    Parts parts;
    for (const Packet& e : rl) {
        const u32 flags = ge.w(e.pk + 4), dl = ge.w(e.pk + 0x24), dls = ge.w(e.pk + 0x28), uvAt = ge.w(e.pk + 0x1C);
        if ((flags & 0xFFFF) != lod || !(dl > 0 && u64(dl) + dls <= ge.n)) continue;
        // the flags' layout and the best-fitting position format; when that reads as shards, the other layouts and
        // formats until one doesn't (none: the packet is left out)
        std::vector<std::array<Vtx, 3>> tris;
        Points pts;
        float firstShare = -1;
        int tried = 0;
        bool found = false;
        for (const std::vector<Attr>& L : layoutsOf(flags)) {
            std::vector<std::array<Vtx, 3>> t;
            if (!trianglesOf(Be{ge.d + dl, dls}, L, t) || t.empty()) continue;
            u32 maxPos = 0;
            for (const auto& tri : t)
                for (const Vtx& v : tri) maxPos = std::max(maxPos, v.pos);
            for (Points& p : positionsOf(ge, e.pk, maxPos + 1)) {
                float share = 0;
                const bool bad = misread(t, p, share);
                if (firstShare < 0) firstShare = share;
                if (!bad) {
                    tris = std::move(t), pts = std::move(p), found = true;
                    break;
                }
                tried++;
            }
            if (found || firstShare < 0) break;  // (the flags' layout fits, or it didn't parse at all: as before)
        }
        if (!found) {
            if (firstShare >= 0)
                logf("rl_import", "packet %08X (material %d, flags %08X): misread (median edge %.0f%% of its size), no other layout reads it: left out",
                     e.pk, e.mat, flags, firstShare * 100.f);
            continue;
        }
        if (tried > 0)
            logf("rl_import", "packet %08X (material %d, flags %08X, %zu triangles): misread with its flags' layout (median edge %.0f%%); read with "
                 "another layout or position format", e.pk, e.mat, flags, tris.size(), firstShare * 100.f);
        std::vector<Corner>& out = parts[{e.pass, e.mat}];
        for (const auto& t : tris)
            for (const Vtx& v : t) {
                Corner c{};
                for (int i = 0; i < 3; i++) c.p[i] = pts[v.pos][size_t(i)];
                if (v.uv >= 0 && uvAt && u64(uvAt) + u64(v.uv) * 4 + 4 <= ge.n) {
                    c.uv[0] = float(s16(ge.h(uvAt + u32(v.uv) * 4))) / 256.f;
                    c.uv[1] = float(s16(ge.h(uvAt + u32(v.uv) * 4 + 2))) / 256.f;
                }
                out.push_back(c);
            }
    }
    for (auto it = parts.begin(); it != parts.end();) it = it->second.empty() ? parts.erase(it) : std::next(it);
    return parts;
}

// ---- _si: "ABME", count, 272-byte materials: name[16], +0x18 colour, +0x30 texture count, +0x34 slots of 0x34 bytes
// {u16 w, u16 h, u8 mips, u8 GX format, ..., +0x14 the 20-byte hash the texture pools know it by} ----------------------

struct TexRef {
    u32 w = 0, h = 0, fmt = 0;
    u8 hash[20] = {};
};
struct Material {
    std::string name;
    u8 colour[4] = {204, 204, 204, 255};
    bool hasTex = false, hasDetail = false;
    TexRef tex;     // the first texture (the uvs')
    // a second, I4 map (the Star Destroyer's hull, lambert26 / lambert27: a tiling grey panel pattern as big as the hull
    // texture, mean 0.74; +0x28 a small float, 0.0049, maybe its scale on the hull?): from afar it averages out, so its mean
    // is multiplied into the first (convert)
    TexRef detail;
};
std::vector<Material> materialsOf(const Be& si) {
    std::vector<Material> mats;
    if (si.n < 8 || std::memcmp(si.d, "ABME", 4) != 0) return mats;
    const auto slotOf = [&](size_t slot, TexRef& t) {
        t.w = si.h(slot), t.h = si.h(slot + 2), t.fmt = si.b(slot + 5);
        std::memcpy(t.hash, si.d + slot + 0x14, 20);
        return t.w && t.h && t.w <= 2048 && t.h <= 2048;
    };
    for (u32 i = 0, n = si.w(4); i < n && 8 + size_t(i + 1) * 272 <= si.n; i++) {
        const size_t m = 8 + size_t(i) * 272;
        Material mt;
        mt.name = si.str(m, 16);
        for (int c = 0; c < 4; c++) mt.colour[c] = si.b(m + 0x18 + size_t(c));
        const u32 count = si.w(m + 0x30);
        mt.hasTex = count >= 1 && slotOf(m + 0x34, mt.tex);
        mt.hasDetail = mt.hasTex && count >= 2 && slotOf(m + 0x34 + 0x34, mt.detail) && mt.detail.fmt == 0;  // (I4)
        mats.push_back(mt);
    }
    return mats;
}

u32 texBytes(u32 w, u32 h, u32 fmt) {  // (level 0, as r2tex.tex_size)
    u32 bw = 4, bh = 4, bpp = 16;
    switch (fmt) {
    case 0: case 8: case 14: bw = 8, bh = 8, bpp = 4; break;
    case 1: case 2: case 9: bw = 8, bh = 4, bpp = 8; break;
    case 6: bpp = 32; break;
    default: break;
    }
    return ((w + bw - 1) / bw * bw) * ((h + bh - 1) / bh * bh) * bpp / 8;
}

// a texture as RGBA8 rows: from the model's own resource's pools, its level's, then any level's (the game looks in
// every registered pool: level_assets.h)
bool textureOf(const TexRef& m, const assets::ModelRef& ref, std::vector<u8>& rgba) {
    const u32 bytes = texBytes(m.w, m.h, m.fmt);
    std::vector<std::pair<int, int>> where{{ref.level, ref.part}};
    for (int p = 0; p < 16; p++) where.push_back({ref.level, p});
    for (int l = 0; l <= 16; l++) where.push_back({l, 0});
    std::set<std::pair<int, int>> tried;
    for (const auto& [l, p] : where) {
        if (!tried.insert({l, p}).second) continue;
        const std::vector<u8> data = assets::poolTexture(l, p, m.hash, bytes);
        if (!data.empty()) return gfx::texdump::decodeRgba(m.fmt, m.w, m.h, data.data(), 0, nullptr, 0, rgba);
    }
    return false;
}

// halved (2 x 2 averages) until neither side is over max
void shrink(std::vector<u8>& px, u32& w, u32& h, u32 max) {
    while (w > max || h > max) {
        const u32 nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        std::vector<u8> out(size_t(nw) * nh * 4);
        for (u32 y = 0; y < nh; y++)
            for (u32 x = 0; x < nw; x++)
                for (u32 c = 0; c < 4; c++) {
                    u32 sum = 0;
                    for (u32 dy = 0; dy < 2; dy++)
                        for (u32 dx = 0; dx < 2; dx++) {
                            const u32 sx = std::min(w - 1, x * 2 + dx), sy = std::min(h - 1, y * 2 + dy);
                            sum += px[(size_t(sy) * w + sx) * 4 + c];
                        }
                    out[(size_t(y) * nw + x) * 4 + c] = u8((sum + 2) / 4);
                }
        px.swap(out), w = nw, h = nh;
    }
}

// ---- meshes: welded, simplified (meshoptimizer), normals --------------------------------------------------------

constexpr size_t kVtx = 5;  // floats a vertex: x y z u v
struct Mesh {
    int pass = 0, mat = 0;
    std::vector<float> v;
    std::vector<u32> idx;
    double area = 0;
    size_t tris() const { return idx.size() / 3; }
    size_t verts() const { return v.size() / kVtx; }
};

double triArea(const float* a, const float* b, const float* c, float n[3] = nullptr) {
    const double u[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
    const double w[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
    const double x[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
    const double l = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    if (n)
        for (int i = 0; i < 3; i++) n[i] = l > 0 ? float(x[i] / l) : 0.f;
    return 0.5 * l;
}

// the corners as an indexed mesh (equal position + uv: one vertex), triangles with no area left out (strip stitching)
Mesh weld(int pass, int mat, const std::vector<Corner>& cs) {
    Mesh m;
    m.pass = pass, m.mat = mat;
    std::vector<float> raw(cs.size() * kVtx);
    for (size_t i = 0; i < cs.size(); i++) std::memcpy(&raw[i * kVtx], &cs[i], sizeof(float) * kVtx);
    std::vector<u32> remap(cs.size());
    const size_t nv = meshopt_generateVertexRemap(remap.data(), nullptr, cs.size(), raw.data(), cs.size(), sizeof(float) * kVtx);
    m.v.resize(nv * kVtx);
    meshopt_remapVertexBuffer(m.v.data(), raw.data(), cs.size(), sizeof(float) * kVtx, remap.data());
    for (size_t t = 0; t + 2 < cs.size(); t += 3) {
        const u32 a = remap[t], b = remap[t + 1], c = remap[t + 2];
        if (a == b || b == c || a == c) continue;
        const double ar = triArea(&m.v[a * kVtx], &m.v[b * kVtx], &m.v[c * kVtx]);
        if (!(ar > 1e-6)) continue;
        m.idx.insert(m.idx.end(), {a, b, c});
        m.area += ar;
    }
    return m;
}

// down to about `target` triangles with meshopt_simplifyWithAttributes, the uvs as attributes. Texture seams (vertices
// that share a position but not a uv: weld keeps them apart) are only ever collapsed along the seam, so each side keeps
// its own uvs; nothing is removed whole (greebles go before this: prune) and no collapse may move the surface more than
// maxErr model units. It can stop short of the target: a soft budget (never meshopt_simplifySloppy, which ignores seams
// and smeared the textures into streaks: BUGS-AND-FIXES 2.36)
void simplify(Mesh& m, size_t target, float uvWeight, float maxErr) {
    if (m.tris() <= target) return;
    const float weights[2] = {uvWeight, uvWeight};
    float err = 0;
    std::vector<u32> out(m.idx.size());
    out.resize(meshopt_simplifyWithAttributes(out.data(), m.idx.data(), m.idx.size(), m.v.data(), m.verts(), sizeof(float) * kVtx,
                                              m.v.data() + 3, sizeof(float) * kVtx, weights, 2, nullptr, target * 3, maxErr,
                                              meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive, &err));
    RLLOG("  mat %d: %zu -> %zu (target %zu, err %.2f)", m.mat, m.tris(), out.size() / 3, target, err);
    m.idx.swap(out);
}

// the meshes' surface areas again (after pruning)
void measure(Mesh& m) {
    m.area = 0;
    for (size_t t = 0; t + 2 < m.idx.size(); t += 3) m.area += triArea(&m.v[m.idx[t] * kVtx], &m.v[m.idx[t + 1] * kVtx], &m.v[m.idx[t + 2] * kVtx]);
}

// The whole model's connected parts (triangles joined by a shared corner position, across materials and texture seams),
// each with the diagonal of its bounding box: comp[mesh][triangle] -> part, size[part]
struct Pieces {
    std::vector<std::vector<u32>> comp;
    std::vector<float> size;
    std::vector<std::array<float, 6>> box;  // (lo xyz, hi xyz)
};
Pieces piecesOf(const std::vector<Mesh>& ms) {
    std::unordered_map<u64, u32> posId;  // (exact position bits) -> id
    std::vector<std::vector<u32>> vid(ms.size());
    std::vector<std::array<float, 3>> pos;
    for (size_t i = 0; i < ms.size(); i++) {
        vid[i].resize(ms[i].verts());
        for (size_t v = 0; v < ms[i].verts(); v++) {
            const float* p = &ms[i].v[v * kVtx];
            u32 bits[3];
            std::memcpy(bits, p, 12);
            const u64 key = (u64(bits[0]) * 0x9E3779B97F4A7C15ull) ^ (u64(bits[1]) * 0xC2B2AE3D27D4EB4Full) ^ (u64(bits[2]) * 0x165667B19E3779F9ull);
            const auto [it, fresh] = posId.emplace(key, u32(pos.size()));
            if (fresh) pos.push_back({p[0], p[1], p[2]});
            vid[i][v] = it->second;
        }
    }
    std::vector<u32> up(pos.size());
    for (u32 i = 0; i < up.size(); i++) up[i] = i;
    const auto root = [&](u32 x) {
        while (up[x] != x) x = up[x] = up[up[x]];
        return x;
    };
    for (size_t i = 0; i < ms.size(); i++)
        for (size_t t = 0; t + 2 < ms[i].idx.size(); t += 3) {
            const u32 a = root(vid[i][ms[i].idx[t]]);
            for (int k = 1; k < 3; k++) {
                const u32 b = root(vid[i][ms[i].idx[t + size_t(k)]]);
                if (a != b) up[b] = a;
            }
        }
    Pieces out;
    std::unordered_map<u32, u32> id;
    std::vector<std::array<float, 6>> box;
    out.comp.resize(ms.size());
    for (size_t i = 0; i < ms.size(); i++)
        for (size_t t = 0; t + 2 < ms[i].idx.size(); t += 3) {
            const auto [it, fresh] = id.emplace(root(vid[i][ms[i].idx[t]]), u32(box.size()));
            if (fresh) box.push_back({1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});
            out.comp[i].push_back(it->second);
            for (int k = 0; k < 3; k++) {
                const float* p = &ms[i].v[ms[i].idx[t + size_t(k)] * kVtx];
                for (int a = 0; a < 3; a++) box[it->second][a] = std::min(box[it->second][a], p[a]), box[it->second][3 + a] = std::max(box[it->second][3 + a], p[a]);
            }
        }
    out.box = box;
    for (const auto& b : box) out.size.push_back(std::sqrt((b[3] - b[0]) * (b[3] - b[0]) + (b[4] - b[1]) * (b[4] - b[1]) + (b[5] - b[2]) * (b[5] - b[2])));
    return out;
}

// the parts smaller than `size` model units removed (greebles: the SD's 88k triangles under 4 square units)
void prune(std::vector<Mesh>& ms, const Pieces& pc, float size) {
    for (size_t i = 0; i < ms.size(); i++) {
        std::vector<u32> keep;
        for (size_t t = 0; t < pc.comp[i].size(); t++)
            if (pc.size[pc.comp[i][t]] >= size) keep.insert(keep.end(), ms[i].idx.begin() + std::ptrdiff_t(t * 3), ms[i].idx.begin() + std::ptrdiff_t(t * 3 + 3));
        ms[i].idx.swap(keep);
        measure(ms[i]);
    }
}

// Hidden layers. The Star Destroyer's hull has plates lying on it or a unit or two over it (0.5% of @low's surface
// exactly coplanar with another, 4.6% within 2 units: debug\lowpoly\coplanar.py), and simplifying moves each layer on
// its own by up to its error bound, so the two cross into a patchwork, and coplanar ones z-fight (BUGS-AND-FIXES 2.37).
// A triangle under others is dropped when at least 85% of it is covered by triangles nearly parallel to it (2 degrees)
// within gap of its plane, on the outside of it (farther from the model's middle; exactly coplanar: the bigger one
// counts as under). Partly covered ones stay (no holes).
void dropHidden(std::vector<Mesh>& ms, float gap) {
    if (!(gap > 0)) return;
    struct T {
        u32 mesh, tri;
        float n[3], d, area, lo[3], hi[3], mid[3];
    };
    std::vector<T> ts;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 i = 0; i < ms.size(); i++)
        for (u32 t = 0; t * 3 + 2 < ms[i].idx.size(); t++) {
            const float* p[3];
            for (int k = 0; k < 3; k++) p[k] = &ms[i].v[ms[i].idx[t * 3 + u32(k)] * kVtx];
            T x{i, t, {}, 0, 0, {}, {}, {}};
            x.area = float(triArea(p[0], p[1], p[2], x.n));
            if (!(x.area > 0)) continue;
            int ax = 0;  // (the normal's sign: its biggest component positive, so both sides of a plate share it)
            for (int a = 1; a < 3; a++)
                if (std::fabs(x.n[a]) > std::fabs(x.n[ax])) ax = a;
            if (x.n[ax] < 0)
                for (float& c : x.n) c = -c;
            for (int a = 0; a < 3; a++) {
                x.lo[a] = std::min({p[0][a], p[1][a], p[2][a]}), x.hi[a] = std::max({p[0][a], p[1][a], p[2][a]});
                x.mid[a] = (p[0][a] + p[1][a] + p[2][a]) / 3.f;
                lo[a] = std::min(lo[a], x.lo[a]), hi[a] = std::max(hi[a], x.hi[a]);
            }
            x.d = x.n[0] * p[0][0] + x.n[1] * p[0][1] + x.n[2] * p[0][2];
            ts.push_back(x);
        }
    const auto cellOf = [](const float n[3], int dx, int dy, int dz) {  // (normals in steps of 1/30: about 2 degrees)
        return u64(u32(std::lround(n[0] * 30.f) + dx + 64)) << 16 | u64(u32(std::lround(n[1] * 30.f) + dy + 64)) << 8 |
               u64(u32(std::lround(n[2] * 30.f) + dz + 64));
    };
    std::unordered_map<u64, std::vector<u32>> cells;
    for (u32 i = 0; i < ts.size(); i++) cells[cellOf(ts[i].n, 0, 0, 0)].push_back(i);
    const float centre[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    // a triangle's corners in the plane of the normal's biggest axis, counter-clockwise
    const auto flat = [&](const T& x, int ax, std::array<std::array<float, 2>, 3>& out) {
        const int u = ax == 0 ? 1 : 0, v = ax == 2 ? 1 : 2;
        for (int k = 0; k < 3; k++) {
            const float* p = &ms[x.mesh].v[ms[x.mesh].idx[x.tri * 3 + u32(k)] * kVtx];
            out[size_t(k)] = {p[u], p[v]};
        }
        const float a2 = (out[1][0] - out[0][0]) * (out[2][1] - out[0][1]) - (out[2][0] - out[0][0]) * (out[1][1] - out[0][1]);
        if (a2 < 0) std::swap(out[1], out[2]);
    };
    std::vector<float> covered(ts.size(), 0.f);
    for (u32 i = 0; i < ts.size(); i++) {
        const T& a = ts[i];
        int ax = 0;
        for (int k = 1; k < 3; k++)
            if (std::fabs(a.n[k]) > std::fabs(a.n[ax])) ax = k;
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    const auto c = cells.find(cellOf(a.n, dx, dy, dz));
                    if (c == cells.end()) continue;
                    for (const u32 j : c->second) {
                        if (j <= i) continue;  // (each pair once)
                        const T& b = ts[j];
                        if (std::fabs(b.d - a.d) > gap || a.n[0] * b.n[0] + a.n[1] * b.n[1] + a.n[2] * b.n[2] < 0.9994f) continue;
                        bool apart = false;
                        for (int k = 0; k < 3; k++) apart = apart || a.lo[k] > b.hi[k] + gap || b.lo[k] > a.hi[k] + gap;
                        if (apart) continue;
                        // the overlap: a clipped by b's edges (Sutherland-Hodgman), its area back in 3D
                        std::array<std::array<float, 2>, 3> A, B;
                        flat(a, ax, A), flat(b, ax, B);
                        std::vector<std::array<float, 2>> poly(A.begin(), A.end()), next;
                        for (int e = 0; e < 3 && poly.size() >= 3; e++) {
                            const auto& p0 = B[size_t(e)];
                            const auto& p1 = B[size_t((e + 1) % 3)];
                            const auto side = [&](const std::array<float, 2>& q) {
                                return (p1[0] - p0[0]) * (q[1] - p0[1]) - (p1[1] - p0[1]) * (q[0] - p0[0]);
                            };
                            next.clear();
                            for (size_t k = 0; k < poly.size(); k++) {
                                const auto& q0 = poly[k];
                                const auto& q1 = poly[(k + 1) % poly.size()];
                                const float s0 = side(q0), s1 = side(q1);
                                if (s0 >= 0) next.push_back(q0);
                                if ((s0 >= 0) != (s1 >= 0)) {
                                    const float t = s0 / (s0 - s1);
                                    next.push_back({q0[0] + (q1[0] - q0[0]) * t, q0[1] + (q1[1] - q0[1]) * t});
                                }
                            }
                            poly.swap(next);
                        }
                        if (poly.size() < 3) continue;
                        float a2 = 0;
                        for (size_t k = 0; k < poly.size(); k++)
                            a2 += poly[k][0] * poly[(k + 1) % poly.size()][1] - poly[(k + 1) % poly.size()][0] * poly[k][1];
                        const float overlap = std::fabs(a2) / 2.f / std::fabs(a.n[ax]);
                        // which is under: the one nearer the middle along the normal (coplanar: the bigger)
                        float out = 0;
                        for (int k = 0; k < 3; k++) out += a.n[k] * ((a.mid[k] + b.mid[k]) / 2 - centre[k]);
                        const float rise = (b.d - a.d) * (out >= 0 ? 1.f : -1.f);  // (> 0: b is outside a)
                        const bool aUnder = std::fabs(rise) < gap * 1e-3f ? a.area >= b.area : rise > 0;
                        covered[aUnder ? i : j] += overlap;
                    }
                }
    }
    std::vector<std::vector<bool>> drop(ms.size());
    for (u32 i = 0; i < ms.size(); i++) drop[i].assign(ms[i].tris(), false);
    size_t dropped = 0;
    for (u32 i = 0; i < ts.size(); i++)
        if (covered[i] >= 0.85f * ts[i].area) drop[ts[i].mesh][ts[i].tri] = true, dropped++;
    for (u32 i = 0; i < ms.size(); i++) {
        std::vector<u32> keep;
        for (u32 t = 0; t < ms[i].tris(); t++)
            if (!drop[i][t]) keep.insert(keep.end(), ms[i].idx.begin() + std::ptrdiff_t(t * 3), ms[i].idx.begin() + std::ptrdiff_t(t * 3 + 3));
        ms[i].idx.swap(keep);
    }
    RLLOG(" hidden layers (gap %.1f units): %zu triangles dropped", gap, dropped);
}

// vertex cache order, then the vertices it still uses in first-use order
void tidy(Mesh& m) {
    meshopt_optimizeVertexCache(m.idx.data(), m.idx.data(), m.idx.size(), m.verts());
    std::vector<float> v(m.v.size());
    const size_t nv = meshopt_optimizeVertexFetch(v.data(), m.idx.data(), m.idx.size(), m.v.data(), m.verts(), sizeof(float) * kVtx);
    v.resize(nv * kVtx);
    m.v.swap(v);
}

// the triangles' budgets: shared by surface area; parts under minTris of it dropped (their share goes to the rest);
// a part with fewer triangles than its share keeps them all (the rest shared again)
std::vector<size_t> budgets(const std::vector<Mesh>& ms, size_t total, size_t minTris) {
    std::vector<size_t> out(ms.size(), 0);
    std::vector<bool> open(ms.size(), true);
    for (int pass = 0; pass < 4; pass++) {
        double area = 0;
        size_t left = total;
        for (size_t i = 0; i < ms.size(); i++) {
            if (open[i]) area += ms[i].area;
            else left -= std::min(left, out[i]);
        }
        if (!(area > 0)) break;
        bool changed = false;
        for (size_t i = 0; i < ms.size(); i++) {
            if (!open[i]) continue;
            const size_t share = size_t(double(left) * ms[i].area / area);
            if (share < minTris) open[i] = false, out[i] = 0, changed = true;
            else if (ms[i].tris() <= share) open[i] = false, out[i] = ms[i].tris(), changed = true;
            else out[i] = share;
        }
        if (!changed) break;
    }
    return out;
}

// A part ready for the glb: per vertex position, normal (faces within kCreaseDeg of each other share theirs), uv
struct Out {
    int pass = 0, mat = 0;
    std::vector<float> pos, nrm, uv;
    std::vector<u32> idx;
};
Out withNormals(const Mesh& m) {
    Out o;
    o.pass = m.pass, o.mat = m.mat;
    const size_t nv = m.verts(), nt = m.tris();
    std::vector<float> fn(nt * 3);
    std::vector<double> fa(nt);
    for (size_t t = 0; t < nt; t++)
        fa[t] = triArea(&m.v[m.idx[t * 3] * kVtx], &m.v[m.idx[t * 3 + 1] * kVtx], &m.v[m.idx[t * 3 + 2] * kVtx], &fn[t * 3]);
    // the faces round each position (uv seams split vertices, not the surface)
    std::vector<float> p3(nv * 3);
    for (size_t i = 0; i < nv; i++) std::memcpy(&p3[i * 3], &m.v[i * kVtx], sizeof(float) * 3);
    std::vector<u32> group(nv);
    const size_t ng = meshopt_generateVertexRemap(group.data(), nullptr, nv, p3.data(), nv, sizeof(float) * 3);
    std::vector<std::vector<u32>> faces(ng);
    for (size_t t = 0; t < nt; t++)
        for (int k = 0; k < 3; k++) faces[group[m.idx[t * 3 + size_t(k)]]].push_back(u32(t));
    const float cosC = std::cos(kCreaseDeg * 3.14159265f / 180.f);
    std::unordered_map<u64, u32> made;  // (vertex, quantized normal) -> output vertex
    for (size_t t = 0; t < nt; t++)
        for (int k = 0; k < 3; k++) {
            const u32 v = m.idx[t * 3 + size_t(k)];
            double n[3] = {0, 0, 0};
            for (const u32 f : faces[group[v]]) {
                const float d = fn[f * 3] * fn[t * 3] + fn[f * 3 + 1] * fn[t * 3 + 1] + fn[f * 3 + 2] * fn[t * 3 + 2];
                if (d >= cosC)
                    for (int i = 0; i < 3; i++) n[i] += fn[f * 3 + size_t(i)] * fa[f];
            }
            const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            float q[3];
            for (int i = 0; i < 3; i++) q[i] = l > 0 ? float(n[i] / l) : fn[t * 3 + size_t(i)];
            u64 key = v;
            for (int i = 0; i < 3; i++) key = key * 1031 + u64(std::lround((q[i] + 1.f) * 500.f));  // (1/500 steps)
            const auto [it, fresh] = made.emplace(key, u32(o.pos.size() / 3));
            if (fresh) {
                o.pos.insert(o.pos.end(), &m.v[v * kVtx], &m.v[v * kVtx] + 3);
                o.uv.insert(o.uv.end(), &m.v[v * kVtx + 3], &m.v[v * kVtx + 5]);
                o.nrm.insert(o.nrm.end(), q, q + 3);
            }
            o.idx.push_back(it->second);
        }
    return o;
}

// ---- the glb --------------------------------------------------------------------------------------------------------

bool glbOf(const std::string& name, const std::vector<Out>& parts, const std::vector<Material>& mats,
           const std::map<int, std::vector<u8>>& pngs, std::vector<u8>& glb) {
    std::vector<u8> bin;
    json bufferViews = json::array(), accessors = json::array(), materials = json::array(), images = json::array(),
         textures = json::array(), primitives = json::array();
    const auto view = [&](const void* data, size_t n, int target) {
        while (bin.size() % 4) bin.push_back(0);
        json bv = {{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", n}};
        if (target) bv["target"] = target;
        bin.insert(bin.end(), static_cast<const u8*>(data), static_cast<const u8*>(data) + n);
        bufferViews.push_back(bv);
        return int(bufferViews.size()) - 1;
    };
    std::map<int, int> texOf;  // material -> glTF texture
    for (const auto& [mi, png] : pngs) {
        images.push_back({{"bufferView", view(png.data(), png.size(), 0)}, {"mimeType", "image/png"}, {"name", mats[size_t(mi)].name}});
        textures.push_back({{"source", int(images.size()) - 1}});
        texOf[mi] = int(textures.size()) - 1;
    }
    for (const Out& p : parts) {
        if (p.idx.empty()) continue;
        const size_t nv = p.pos.size() / 3;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < nv; i++)
            for (int a = 0; a < 3; a++) lo[a] = std::min(lo[a], p.pos[i * 3 + size_t(a)]), hi[a] = std::max(hi[a], p.pos[i * 3 + size_t(a)]);
        accessors.push_back({{"bufferView", view(p.pos.data(), p.pos.size() * 4, 34962)}, {"componentType", 5126}, {"count", nv},
                             {"type", "VEC3"}, {"min", {lo[0], lo[1], lo[2]}}, {"max", {hi[0], hi[1], hi[2]}}});
        const int posAcc = int(accessors.size()) - 1;
        accessors.push_back({{"bufferView", view(p.nrm.data(), p.nrm.size() * 4, 34962)}, {"componentType", 5126}, {"count", nv}, {"type", "VEC3"}});
        const int nrmAcc = int(accessors.size()) - 1;
        accessors.push_back({{"bufferView", view(p.uv.data(), p.uv.size() * 4, 34962)}, {"componentType", 5126}, {"count", nv}, {"type", "VEC2"}});
        const int uvAcc = int(accessors.size()) - 1;
        if (nv <= 0xFFFF) {
            std::vector<u16> i16(p.idx.begin(), p.idx.end());
            accessors.push_back({{"bufferView", view(i16.data(), i16.size() * 2, 34963)}, {"componentType", 5123}, {"count", i16.size()}, {"type", "SCALAR"}});
        } else {
            accessors.push_back({{"bufferView", view(p.idx.data(), p.idx.size() * 4, 34963)}, {"componentType", 5125}, {"count", p.idx.size()}, {"type", "SCALAR"}});
        }
        const int idxAcc = int(accessors.size()) - 1;
        const Material* m = p.mat >= 0 && size_t(p.mat) < mats.size() ? &mats[size_t(p.mat)] : nullptr;
        json pbr = {{"metallicFactor", 0.0}, {"roughnessFactor", 0.85}};
        if (const auto t = texOf.find(p.mat); t != texOf.end()) pbr["baseColorTexture"] = {{"index", t->second}}, pbr["baseColorFactor"] = {1.0, 1.0, 1.0, 1.0};
        else if (m) pbr["baseColorFactor"] = {m->colour[0] / 255.0, m->colour[1] / 255.0, m->colour[2] / 255.0, 1.0};
        else pbr["baseColorFactor"] = {0.8, 0.8, 0.8, 1.0};
        json mat = {{"name", m ? m->name : "mat" + std::to_string(p.mat)}, {"pbrMetallicRoughness", pbr}, {"doubleSided", true}};
        if (p.pass == 1) mat["alphaMode"] = "BLEND";
        materials.push_back(mat);
        primitives.push_back({{"attributes", {{"POSITION", posAcc}, {"NORMAL", nrmAcc}, {"TEXCOORD_0", uvAcc}}}, {"indices", idxAcc},
                              {"material", int(materials.size()) - 1}, {"mode", 4}});
    }
    if (primitives.empty()) return false;
    while (bin.size() % 4) bin.push_back(0);
    json j = {{"asset", {{"version", "2.0"}, {"generator", "red_two rl_import (from the player's Rogue Leader disc)"}}},
              {"scene", 0},
              {"scenes", {{{"nodes", {0}}}}},
              {"nodes", {{{"name", name}, {"mesh", 0}}}},
              {"meshes", {{{"name", name}, {"primitives", primitives}}}},
              {"materials", materials},
              {"accessors", accessors},
              {"bufferViews", bufferViews},
              {"buffers", {{{"byteLength", bin.size()}}}}};
    if (!images.empty()) j["images"] = images, j["textures"] = textures;
    rsimport::glbBytes(j.dump(), std::move(bin), glb);
    return true;
}

bool writeFile(const fs::path& out, const std::vector<u8>& bytes, std::string& why) {
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    const fs::path tmp = out.parent_path() / (out.filename().native() + fs::path(".tmp").native());
    {
        std::ofstream f(tmp, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        if (!f) return why = "could not write " + utf8Of(tmp), false;
    }
    fs::rename(tmp, out, ec);
    if (ec) return why = "could not write " + utf8Of(out), false;
    return true;
}

// ---- one model: _ge / _si bytes -> the .glb (no disc access: the offline harness, debug\lowpoly\, runs this too) ---

using TexFn = std::function<bool(const TexRef&, std::vector<u8>& rgba)>;  // a texture as RGBA8

// The _su's locator nodes (lowpoly_scan.py su_nodes): node (from 1) -> its position in model space; joints left out.
// Header: +0 node table (u16 per node, with 0x8000 a parent word before it; 0xFFFF ends), +0x1C node count, +0x2C / +0x30
// locator count / offset (0x68-byte records: rotatePivot floats 9-11 + translate 22-24), +0x34 joint count
std::map<int, std::array<float, 3>> nodesOf(const Be& su) {
    std::map<int, std::array<float, 3>> out;
    if (su.n < 0x40) return out;
    const u32 count = su.w(0x1C), nloc = su.w(0x2C), locAt = su.w(0x30);
    int node = 0;
    for (size_t o = su.w(0); node < int(count) && o + 2 <= su.n; o += 2) {
        const u16 v = su.h(o);
        if (v == 0xFFFF) break;
        if (v & 0x8000) continue;  // (the parent)
        node++;
        const u32 i = v & 0xFFF;
        if (v & 0x4000 || i >= nloc || u64(locAt) + u64(i + 1) * 0x68 > su.n) continue;
        const size_t r = locAt + size_t(i) * 0x68;
        out[node] = {su.f(r + 36) + su.f(r + 88), su.f(r + 40) + su.f(r + 92), su.f(r + 44) + su.f(r + 96)};
    }
    return out;
}

// A part the game places on the model as an object of its own (so not in its _ge): the Star Destroyer's shield
// generator domes and belly dome (OBJstarDestroyer::Init? 7FD96A14: gfxsdballleft / right / big on nodes 16 / 17 / 18,
// the bridge's comm deck on 19; AttachChildrenToNodes). Without them the SD has no domes (2026-12-11: "keep the 2
// shield bubbles on the SD ... can be seen from far far away"). Added at `at`, simplified on their own budget.
struct Attached {
    std::string name;
    Be ge, si;
    float at[3];
    size_t lowTris, farTris;  // 0: not at this detail
};
struct AttachedPart {
    const char* model;
    int node;
    size_t lowTris, farTris;
};
constexpr AttachedPart kSdParts[] = {{"gfxSDBallLeft", 16, 220, 90}, {"gfxSDBallRight", 17, 220, 90}, {"gfxSDBallBig", 18, 160, 60},
                                     {"sdCommDeck", 19, 60, 0}};
// what convert adds for one model: its attached parts, and a box whose parts (by their middle) are pruned only as
// greebles (minPrune), never by the growing prune that keeps a model in budget (the SD's bridge tower: its walls are
// strips under 100 units that @far's prune took, leaving the tower's decks floating)
struct Extras {
    std::vector<Attached> attached;
    bool hasKeep = false;
    float keepLo[3] = {}, keepHi[3] = {};
};
// the SD's: the parts on nodes 16-19 (kSdParts) and the tower top round them (the domes +-40 in x, from 40 under the
// bridge up, 180 aft of it to 20 forward)
Extras sdExtras(const std::map<int, std::array<float, 3>>& nodes) {
    Extras ex;
    const auto l = nodes.find(16), r = nodes.find(17), b = nodes.find(19);
    if (l != nodes.end() && r != nodes.end() && b != nodes.end()) {
        ex.hasKeep = true;
        const float lo[3] = {std::min(l->second[0], r->second[0]) - 40, b->second[1] - 40, b->second[2] - 180};
        const float hi[3] = {std::max(l->second[0], r->second[0]) + 40, 1e30f, b->second[2] + 20};
        std::memcpy(ex.keepLo, lo, sizeof lo), std::memcpy(ex.keepHi, hi, sizeof hi);
    }
    return ex;
}

bool convert(const std::string& name, const Be& ge, const Be& si, const std::string& detail, const TexFn& texture,
             std::vector<u8>& glb, std::string& why, std::string& note, const Extras& ex = {}) {
    const std::vector<Packet> rl = renderList(ge);
    const std::vector<u32> lods = lodsOf(ge, rl);
    if (lods.empty()) return why = name + ": no render list", false;
    if (detail == "lod1" && lods.size() < 2) return why = name + " has one LOD only (no lod1)", false;
    const Parts corners = decodeLod(ge, rl, detail == "lod1" ? lods[1] : lods[0]);
    std::vector<Mesh> meshes;
    size_t source = 0;
    for (const auto& [key, cs] : corners) {
        meshes.push_back(weld(key.first, key.second, cs));
        source += meshes.back().tris();
    }
    if (!source) return why = name + ": no triangles decoded", false;
    const bool simplified = detail == "low" || detail == "far";
    const Budget bud = simplified ? budgetOf(detail, source) : Budget{kMaxTriangles, 1024, 0, 0};
    if (!simplified && source > kMaxTriangles)
        return why = name + " @" + detail + ": " + std::to_string(source) + " triangles, more than the " + std::to_string(kMaxTriangles) +
                     " a model may have (use @low)", false;
    if (simplified) {
        float radius = 0;  // (round the origin: the scale of the error bound, the prune sizes and the layer gap)
        for (const Mesh& m : meshes)
            for (size_t i = 0; i < m.v.size(); i += kVtx) radius = std::max(radius, std::sqrt(m.v[i] * m.v[i] + m.v[i + 1] * m.v[i + 1] + m.v[i + 2] * m.v[i + 2]));
        // greebles first (whole small parts), then simplify; while that stays over budget (texture seams and the error
        // bound stop it), prune bigger parts and go again from the source
        const Pieces pc = piecesOf(meshes);
        std::vector<bool> kept(pc.box.size(), false);
        size_t nKept = 0;
        if (ex.hasKeep && bud.keepTris)
            for (size_t i = 0; i < kept.size(); i++) {
                bool in = true;
                for (int a = 0; a < 3; a++) {
                    const float mid = (pc.box[i][size_t(a)] + pc.box[i][size_t(a) + 3]) / 2;
                    in = in && mid >= ex.keepLo[a] && mid <= ex.keepHi[a];
                }
                kept[i] = in, nKept += in;
            }
        // the keep box's parts: only the greebles pruned, simplified apart (their own budget and a tighter bound), the
        // rest made without them (prune sees them as size 0)
        std::vector<Mesh> keepMs;
        Pieces rest = pc;
        if (nKept) {
            keepMs = meshes;
            Pieces inBox = pc;
            for (size_t i = 0; i < kept.size(); i++) (kept[i] ? rest : inBox).size[i] = 0;
            prune(keepMs, inBox, bud.minPrune * radius);
            const std::vector<size_t> kb = budgets(keepMs, bud.keepTris, 8);
            size_t kt = 0;
            for (size_t i = 0; i < keepMs.size(); i++) {
                if (!kb[i]) keepMs[i].idx.clear();
                else simplify(keepMs[i], kb[i], bud.uvWeight, bud.keepErr * radius);
                kt += keepMs[i].tris();
            }
            RLLOG(" keep box: %zu parts -> %zu triangles", nKept, kt);
        }
        const std::vector<Mesh> src = meshes;
        for (float p = bud.minPrune;; p *= 1.4f) {
            meshes = src;
            prune(meshes, rest, std::min(p, bud.maxPrune) * radius);
            const std::vector<size_t> b = budgets(meshes, bud.tris, detail == "far" ? 24 : 16);
            size_t total = 0;
            RLLOG(" prune %.3f x radius (%.1f units)", std::min(p, bud.maxPrune), std::min(p, bud.maxPrune) * radius);
            for (size_t i = 0; i < meshes.size(); i++) {
                if (!b[i]) meshes[i].idx.clear();
                else simplify(meshes[i], b[i], bud.uvWeight, bud.maxErr * radius);
                total += meshes[i].tris();
            }
            RLLOG(" -> %zu triangles", total);
            if (total <= bud.tris * 5 / 4 || p >= bud.maxPrune) break;
        }
        for (Mesh& m : keepMs)
            if (!m.idx.empty()) meshes.push_back(std::move(m));
        dropHidden(meshes, bud.layerGap * radius);
    }
    // the attached parts (their materials after the model's): never pruned with the model's greebles, each simplified
    // alone to its own budget (as whole, round shapes: their own size sets the error bound; thin rods go, Prune)
    std::vector<Material> mats = materialsOf(si);
    for (const Attached& a : ex.attached) {
        const size_t want = detail == "far" ? a.farTris : a.lowTris;
        if (simplified && !want) continue;
        const std::vector<Packet> arl = renderList(a.ge);
        const std::vector<u32> alods = lodsOf(a.ge, arl);
        if (alods.empty()) continue;
        std::vector<Mesh> am;
        float r = 0;
        for (auto [key, cs] : decodeLod(a.ge, arl, alods[0])) {
            for (Corner& c : cs) {
                for (int i = 0; i < 3; i++) c.p[i] += a.at[i];
                r = std::max(r, std::sqrt((c.p[0] - a.at[0]) * (c.p[0] - a.at[0]) + (c.p[1] - a.at[1]) * (c.p[1] - a.at[1]) +
                                          (c.p[2] - a.at[2]) * (c.p[2] - a.at[2])));
            }
            am.push_back(weld(key.first, key.second + int(mats.size()), cs));
        }
        size_t from = 0, to = 0;
        for (const Mesh& m : am) from += m.tris();
        if (simplified) {
            const std::vector<size_t> b = budgets(am, want, 8);
            const float weights[2] = {0.05f, 0.05f};  // (their uvs wrap round several times a dome: the shape first)
            for (size_t i = 0; i < am.size(); i++) {
                Mesh& m = am[i];
                if (!b[i]) {
                    m.idx.clear();
                    continue;
                }
                if (m.tris() <= b[i]) continue;
                std::vector<u32> out(m.idx.size());
                out.resize(meshopt_simplifyWithAttributes(out.data(), m.idx.data(), m.idx.size(), m.v.data(), m.verts(), sizeof(float) * kVtx,
                                                          m.v.data() + 3, sizeof(float) * kVtx, weights, 2, nullptr, b[i] * 3,
                                                          (detail == "far" ? 0.1f : 0.04f) * r,
                                                          meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive | meshopt_SimplifyPrune |
                                                              meshopt_SimplifyRegularizeLight));
                m.idx.swap(out);
            }
        }
        for (Mesh& m : am) to += m.tris(), meshes.push_back(std::move(m));
        const std::vector<Material> am2 = materialsOf(a.si);
        mats.insert(mats.end(), am2.begin(), am2.end());
        RLLOG(" attached %s at (%.1f, %.1f, %.1f): %zu -> %zu triangles", a.name.c_str(), a.at[0], a.at[1], a.at[2], from, to);
    }
    std::vector<Out> outs;
    size_t made = 0;
    for (Mesh& m : meshes) {
        if (m.idx.empty()) continue;
        tidy(m);
        outs.push_back(withNormals(m));
        made += m.tris();
    }
    if (outs.empty()) return why = name + ": nothing left after simplifying", false;
    std::map<int, std::vector<u8>> pngs;
    int missing = 0;
    for (const Out& o : outs) {
        if (pngs.count(o.mat) || o.mat < 0 || size_t(o.mat) >= mats.size() || !mats[size_t(o.mat)].hasTex) continue;
        const Material& m = mats[size_t(o.mat)];
        std::vector<u8> rgba, png, detail;
        u32 w = m.tex.w, h = m.tex.h;
        if (!texture || !texture(m.tex, rgba)) {
            missing++;
            continue;
        }
        if (m.hasDetail && texture(m.detail, detail) && !detail.empty()) {  // (its mean multiplied in: Material)
            double sum = 0;
            for (size_t i = 0; i < detail.size(); i += 4) sum += detail[i];
            const double mean = sum / double(detail.size() / 4) / 255.0;
            for (size_t i = 0; i < rgba.size(); i += 4)
                for (size_t c = 0; c < 3; c++) rgba[i + c] = u8(std::lround(rgba[i + c] * mean));
            RLLOG("  %s: detail map mean %.2f multiplied in", m.name.c_str(), mean);
        }
        shrink(rgba, w, h, bud.maxTex);
        if (rsimport::pngBytes(rgba, w, h, png)) pngs[o.mat] = std::move(png);
    }
    if (!glbOf("rl:" + lower(name) + "@" + detail, outs, mats, pngs, glb)) return why = name + ": no parts to write", false;
    char b[160];
    std::snprintf(b, sizeof b, "%s: %zu -> %zu triangles, %zu part(s), %zu texture(s)%s", name.c_str(), source, made, outs.size(),
                  pngs.size(), missing ? " (some not found)" : "");
    note = b;
    return true;
}

// ---- one model: the disc -> <dir>\<model>@<detail>.glb (the worker thread) ---------------------------------------

bool make(const std::string& model, const std::string& detail, const fs::path& out, std::string& why, std::string& note) {
    for (int waited = 0; !assets::indexReady(); waited++) {  // (built on a thread the first time: level_assets.cpp)
        if (!assets::indexError().empty()) return why = "the disc's asset index: " + assets::indexError(), false;
        if (waited > 1200) return why = "the disc's asset index took too long", false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const std::vector<assets::ModelRef> refs = assets::models(model);
    if (refs.empty()) return why = "no model \"" + model + "\" in the Rogue Leader level packs", false;
    const assets::ModelRef& ref = refs[0];
    const std::string base = ref.folder + "/" + ref.name;
    const std::vector<u8> geBytes = assets::partFile(ref.level, ref.part, base + "_ge"), siBytes = assets::partFile(ref.level, ref.part, base + "_si");
    if (geBytes.empty()) return why = base + "_ge could not be read", false;
    // the Star Destroyer's domes and comm deck (Attached): from its own pack when there, at its _su's nodes
    std::deque<std::vector<u8>> held;
    Extras ex;
    if (lower(ref.name) == "stardest") {
        held.push_back(assets::partFile(ref.level, ref.part, base + "_su"));
        const auto nodes = nodesOf(Be{held.back().data(), held.back().size()});
        ex = sdExtras(nodes);
        for (const AttachedPart& p : kSdParts) {
            const auto at = nodes.find(p.node);
            std::vector<assets::ModelRef> prs = assets::models(p.model, ref.level);
            if (at == nodes.end() || prs.empty()) {
                logf("rl_import", "%s: no %s (node %d) for it", ref.name.c_str(), p.model, p.node);
                continue;
            }
            const auto own = std::find_if(prs.begin(), prs.end(), [&](const assets::ModelRef& r) { return r.level == ref.level && r.part == ref.part; });
            const assets::ModelRef& pr = own != prs.end() ? *own : prs[0];
            const std::string pb = pr.folder + "/" + pr.name;
            held.push_back(assets::partFile(pr.level, pr.part, pb + "_ge"));
            const Be pge{held.back().data(), held.back().size()};
            held.push_back(assets::partFile(pr.level, pr.part, pb + "_si"));
            const Be psi{held.back().data(), held.back().size()};
            if (!pge.n) continue;
            ex.attached.push_back({p.model, pge, psi, {at->second[0], at->second[1], at->second[2]}, p.lowTris, p.farTris});
        }
    }
    std::vector<u8> glb;
    std::string n;
    if (!convert(ref.name, Be{geBytes.data(), geBytes.size()}, Be{siBytes.data(), siBytes.size()}, detail,
                 [&](const TexRef& t, std::vector<u8>& rgba) { return textureOf(t, ref, rgba); }, glb, why, n, ex))
        return false;
    if (!writeFile(out, glb, why)) return false;
    char b[32];
    std::snprintf(b, sizeof b, "from l%02d/%02d ", ref.level, ref.part);
    note = b + n;
    return true;
}

// ---- the cache folder and the worker ------------------------------------------------------------------------------

// the disc's id and revision (Red Two runs GSWE64 revision 0 only, so this changes with the converter, kVersion)
std::string stampOf() {
    u8 h[8] = {};
    discRead(0, h, sizeof h);
    char b[64];
    std::snprintf(b, sizeof b, "rl_import %d %.6s %u", kVersion, reinterpret_cast<const char*>(h), unsigned(h[7]));
    return b;
}

struct Entry {
    State state = State::Pending;
    std::string why;
    fs::path path;
    bool registered = false;
};
std::mutex s_mu;
std::map<std::string, Entry> s_entries;  // by canonical name
std::deque<std::string> s_queue;
bool s_working = false;
bool s_stampChecked = false;

// the cache made from this disc and converter (an old one: its .glb files removed first). Game thread.
void freshCache(const fs::path& dir) {
    if (s_stampChecked) return;
    s_stampChecked = true;
    const std::string stamp = stampOf();
    std::string old;
    {
        std::ifstream f(dir / "stamp.txt");
        std::getline(f, old);
    }
    if (old == stamp) return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == ".glb") fs::remove(e.path(), ec);
    std::ofstream(dir / "stamp.txt") << stamp << "\n";
}

void work() {
    for (;;) {
        std::string name;
        fs::path out;
        {
            std::lock_guard lk(s_mu);
            if (s_queue.empty()) {
                s_working = false;
                return;
            }
            name = s_queue.front();
            s_queue.pop_front();
            out = s_entries[name].path;
        }
        const size_t at = name.find('@');
        const std::string model = name.substr(3, at - 3), detail = name.substr(at + 1);
        std::string why, note;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = make(model, detail, out, why, note);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (ok) logf("rl_import", "%s: made in %.0f ms %s: %s", name.c_str(), ms, note.c_str(), utf8Of(out).c_str());
        else logf("rl_import", "%s: %s", name.c_str(), why.c_str());
        std::lock_guard lk(s_mu);
        Entry& e = s_entries[name];
        e.state = ok ? State::Ready : State::Failed, e.why = why, e.path = out;
    }
}

}  // namespace

bool isRl(const std::string& name) { return name.size() > 3 && lower(name.substr(0, 3)) == "rl:"; }

std::string canonical(const std::string& name, std::string* why) {
    std::string n = lower(isRl(name) ? name.substr(3) : name), detail = "low";
    if (const size_t at = n.find('@'); at != std::string::npos) detail = n.substr(at + 1), n = n.substr(0, at);
    const auto fail = [&](const std::string& w) {
        if (why) *why = w;
        return std::string();
    };
    if (n.empty() || n.size() > 31 || !std::all_of(n.begin(), n.end(), [](char c) { return std::isalnum(u8(c)) || c == '_'; }))
        return fail("\"" + name + "\" is not rl:<model>[@low|far|full|lod1]");
    if (std::none_of(std::begin(kDetails), std::end(kDetails), [&](const char* d) { return detail == d; }))
        return fail("\"" + name + "\": the detail after @ is low, far, full or lod1");
    return "rl:" + n + "@" + detail;
}

fs::path cacheDir() {
    const std::string user = mods::userDir();
    return user.empty() ? fs::path() : fs::path(std::u8string(user.begin(), user.end())) / "imported" / "rogue_leader";
}

int has(const std::string& model) {
    if (!assets::indexReady()) return assets::indexError().empty() ? -1 : 0;
    return assets::models(model).empty() ? 0 : 1;
}

State request(const std::string& name, std::string* why) {
    std::string w;
    const std::string n = canonical(name, &w);
    const auto fail = [&](const std::string& reason) {
        if (why) *why = reason;
        return State::Failed;
    };
    if (n.empty()) return fail(w);
    const fs::path dir = cacheDir();
    if (dir.empty()) return fail("no user folder");
    std::lock_guard lk(s_mu);
    if (const auto it = s_entries.find(n); it != s_entries.end()) {
        Entry& e = it->second;
        if (e.state == State::Ready && !e.registered) wmodels::addExternal(n, e.path), e.registered = true;
        if (e.state == State::Failed) return fail(e.why);
        return e.state;
    }
    const size_t at = n.find('@');
    const std::string model = n.substr(3, at - 3);
    freshCache(dir);
    Entry& e = s_entries[n];
    e.path = dir / (n.substr(3) + ".glb");
    std::error_code ec;
    if (fs::is_regular_file(e.path, ec)) {  // (made before, from this disc)
        e.state = State::Ready, e.registered = true;
        wmodels::addExternal(n, e.path);
        logf("rl_import", "%s: cached %s", n.c_str(), utf8Of(e.path).c_str());
    } else if (has(model) == 0) {
        e.state = State::Failed;
        e.why = assets::indexError().empty() ? "no model \"" + model + "\" in the Rogue Leader level packs" : "the disc's asset index: " + assets::indexError();
        logf("rl_import", "%s: %s", n.c_str(), e.why.c_str());
        return fail(e.why);
    } else {
        s_queue.push_back(n);
        if (!s_working) s_working = true, std::thread(work).detach();
    }
    const State st = e.state;
    if (n.compare(n.size() - 4, 4, "@low") == 0) {  // (its far sibling: the distance swap)
        const std::string far = n.substr(0, n.size() - 4) + "@far";
        if (!s_entries.count(far)) {
            Entry& f = s_entries[far];
            f.path = dir / (far.substr(3) + ".glb");
            if (fs::is_regular_file(f.path, ec)) f.state = State::Ready, f.registered = true, wmodels::addExternal(far, f.path);
            else s_queue.push_back(far);
            if (!s_queue.empty() && !s_working) s_working = true, std::thread(work).detach();
        }
    }
    return st;
}

void requestIn(const std::string& text) {
    for (size_t p = text.find("\"rl:"); p != std::string::npos; p = text.find("\"rl:", p + 1)) {
        const size_t e = text.find('"', p + 1);
        if (e == std::string::npos) break;
        request(text.substr(p + 1, e - p - 1));
    }
}

bool poll() {
    std::lock_guard lk(s_mu);
    bool any = false;
    for (auto& [n, e] : s_entries)
        if (e.state == State::Ready && !e.registered) {
            wmodels::addExternal(n, e.path);
            e.registered = true, any = true;
        }
    return any;
}

}  // namespace rt::rlimport

// ---- Lua --------------------------------------------------------------------------------------------------------------
namespace rt::lua::rlimport {
namespace rl = ::rt::rlimport;

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("rl");
    // rl.import(name) -> "rl:<model>@<detail>", "ready" / "pending"  or  nil, why: starts making a Rogue Leader model
    // ("stardest", "rl:gfxcalamaricruiser@far") from the disc into <user folder>\imported\rogue_leader\ (rl_import.h);
    // once ready the name works as a model file name. placed.add_model needs no call (it waits for a pending one).
    t["import"] = [](const std::string& name, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::string why;
        const rl::State s = rl::request(name, &why);
        if (s == rl::State::Failed) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        return {sol::make_object(ts, rl::canonical(name)), sol::make_object(ts, std::string(s == rl::State::Ready ? "ready" : "pending"))};
    };
    // rl.has(model) -> true / false: the disc has this model (no "rl:", no detail; any case); nil, why while the disc's
    // asset index is still being built (the first run: a few seconds)
    t["has"] = [](const std::string& model, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const int h = rl::has(model);
        if (h < 0) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("the disc's asset index is being built"))};
        return {sol::make_object(ts, h == 1), sol::make_object(ts, sol::lua_nil)};
    };
}
}  // namespace rt::lua::rlimport
