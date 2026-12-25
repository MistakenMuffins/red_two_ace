// RS1 craft models from the player's own install: see rs1_import.h.
#include "rs1_import.h"

#include <nlohmann/json.hpp>
#include <png.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>

#ifndef RS1_IMPORT_STANDALONE
#include "lang.h"
#include "mods.h"
#include "runtime.h"
#include "weapon_models.h"
#endif

namespace rt::rs1import {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s16 = std::int16_t;

constexpr int kVersion = 2;  // (in the cache stamp: a new converter rebuilds the files) 2: X-wing S-foil nodes, 2026-12-08

// Sizes: the Rogue Leader craft's length (debug\models\index.json, the _wm models) over the RS1 model's length in
// OBJ units (raw / 4000, rerogue's viewer scale). Rudi's car: the body without the antenna sliver (1.57).
const std::vector<Craft> kCrafts = {
    {"xwing", "rs1_xwing", "data/pl_crafts/xwing", 12.48f / 2.41f},
    {"ywing", "rs1_ywing", "data/pl_crafts/ywing", 15.95f / 2.93f},
    {"awing", "rs1_awing", "data/pl_crafts/awing", 7.20f / 1.63f},
    {"speeder", "rs1_speeder", "data/pl_crafts/snowspeeder", 5.32f / 1.16f},
    {"falcon", "rs1_falcon", "data/pl_crafts/falcon", 26.71f / 4.92f},
    {"rudi", "rs1_rudi", "data2/koelsch", 6.00f / 1.57f},
};

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

bool readFile(const fs::path& p, std::vector<u8>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// little-endian reads that give 0 past the end (and note it)
struct Bytes {
    const u8* d = nullptr;
    size_t n = 0;
    mutable bool bad = false;
    u8 b(size_t o) const { return o < n ? d[o] : (bad = true, u8(0)); }
    u16 h(size_t o) const { return o + 2 <= n ? u16(d[o] | d[o + 1] << 8) : (bad = true, u16(0)); }
    u32 w(size_t o) const { return o + 4 <= n ? u32(d[o]) | u32(d[o + 1]) << 8 | u32(d[o + 2]) << 16 | u32(d[o + 3]) << 24 : (bad = true, 0u); }
    float f(size_t o) const {
        const u32 v = w(o);
        float r;
        std::memcpy(&r, &v, 4);
        return std::isfinite(r) ? r : 0.f;
    }
    std::string str(size_t o, size_t len) const {
        std::string s;
        for (size_t i = 0; i < len && o + i < n && d[o + i]; i++) s += char(d[o + i]);
        return s;
    }
};

// ---- DATA.HDR / DATA.DAT (rerogue rs_dat.pas) ----

struct DatFile {
    std::vector<u8> dat;
    std::map<std::string, std::pair<size_t, size_t>> files;  // lower-case path ("data/pl_crafts/xwing_hob") -> offset, size
};

bool readDat(const fs::path& dir, DatFile& out, std::string& why) {
    std::vector<u8> hdr;
    if (!readFile(dir / "DATA.HDR", hdr) || !readFile(dir / "DATA.DAT", out.dat)) return why = "DATA.HDR / DATA.DAT could not be read", false;
    const Bytes H{hdr.data(), hdr.size()}, D{out.dat.data(), out.dat.size()};
    for (size_t s = 0; s + 32 <= hdr.size(); s += 32) {
        std::string name = H.str(s, 16);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        const size_t base = H.w(s + 28);
        const size_t entOff = D.w(base), entSize = D.w(base + 4);
        struct Node {
            std::string name;
            bool dir;
            int sub;
            u32 off, size;
            std::vector<int> kids;
        };
        std::vector<Node> nodes;
        for (size_t i = 0; i < entSize / 32 && i < 100000; i++) {
            const size_t p = base + entOff + i * 32;
            std::string n = D.str(p + 16, 16);
            while (!n.empty() && n.back() == ' ') n.pop_back();
            nodes.push_back({n, (D.h(p + 12) & 0x80) != 0, int(D.h(p + 14)) / 32 - 1, D.w(p), D.w(p + 4), {}});
        }
        if (D.bad) return why = "DATA.DAT is not the Rogue Squadron archive (or it is damaged)", false;
        // the tree: a directory's entry is followed by its entries (AddNode in rs_dat.pas)
        std::function<int(int)> countSub = [&](int n) {
            int c = 1;
            if (nodes[size_t(n)].dir)
                for (int k : nodes[size_t(n)].kids) c += countSub(k);
            return c;
        };
        std::vector<int> roots;
        const int N = int(nodes.size());
        int idx = 0;
        std::function<void(int, int)> add = [&](int parent, int depth) {
            if (idx > N - 1 || depth > 64) return;
            const int node = idx;
            (parent < 0 ? roots : nodes[size_t(parent)].kids).push_back(node);
            if (nodes[size_t(node)].dir)
                while (countSub(node) < nodes[size_t(node)].sub + 1) {
                    if (++idx > N - 1) break;
                    add(node, depth + 1);
                }
        };
        while (idx < N) {
            add(-1, 0);
            idx++;
        }
        std::function<void(int, const std::string&)> walk = [&](int n, const std::string& at) {
            const Node& nd = nodes[size_t(n)];
            const std::string p = at + "/" + lower(nd.name);
            if (nd.dir) {
                for (int k : nd.kids) walk(k, p);
            } else if (base + nd.off + nd.size <= out.dat.size()) {
                out.files[p] = {base + nd.off, nd.size};
            }
        };
        for (int r : roots) walk(r, lower(name));
    }
    if (out.files.empty()) return why = "no files found in DATA.DAT", false;
    return true;
}

// ---- HMT: materials and textures (hmt_parser.pas, rs_image.pas) ----

struct Texture {
    std::string name;
    u32 w = 0, h = 0;
    bool alpha = false;    // RGBA (type 3 with flag 0x80): the glows, left out
    std::vector<u8> rgba;  // rows top to bottom
};
struct Material {
    std::string name;
    int type = 0, texIndex = 0;
};
struct Hmt {
    std::vector<Material> mats;
    std::vector<Texture> texs;
};

Hmt parseHmt(const Bytes& d) {
    Hmt h;
    const u32 matCount = d.w(0), texOff = d.w(4);
    for (u32 i = 0; i < matCount && i < 4096; i++) {
        const size_t p = 8 + size_t(i) * 36;
        h.mats.push_back({d.str(p + 20, 16), s16(d.h(p)), s16(d.h(p + 2))});
    }
    const u32 texCount = d.w(texOff);
    for (u32 i = 0; i < texCount && i < 4096; i++) {
        const size_t p = size_t(texOff) + 4 + size_t(i) * 52;
        const u32 dataOff = d.w(p), palOff = d.w(p + 32), nameOff = d.w(p + 36);
        const u32 w = d.h(p + 40), hh = d.h(p + 42);
        const u8 type = d.b(p + 46), u1 = d.b(p + 47);
        Texture t;
        t.name = d.str(nameOff, 16), t.w = w, t.h = hh;
        if (w == 0 || hh == 0 || w > 1024 || hh > 1024 || type > 5) {
            h.texs.push_back(std::move(t));
            continue;
        }
        int bits = type == 0 || type == 4 ? 4 : type == 1 || type == 5 ? 8 : type == 2 ? 16 : 32;
        if (type == 3 && !(u1 & 0x80)) bits = 24;  // (RGB: 3 bytes a pixel, found by the gaps between textures)
        t.alpha = type == 3 && bits == 32;
        const size_t n = size_t(w) * hh;
        t.rgba.assign(n * 4, 255);
        const auto pal = [&](u32 k, size_t px) {
            for (int c = 0; c < 3; c++) t.rgba[px * 4 + size_t(c)] = palOff ? d.b(size_t(palOff) + k * 3 + size_t(c)) : u8(k);
        };
        const auto grey = [&](u8 v, size_t px) { t.rgba[px * 4] = t.rgba[px * 4 + 1] = t.rgba[px * 4 + 2] = v; };
        const bool wasBad = d.bad;
        for (size_t i2 = 0; i2 < n; i2++) {
            switch (bits) {
            case 4: {
                const u8 v = d.b(dataOff + i2 / 2);
                const u8 k = (i2 & 1) ? (v & 15) : (v >> 4);
                if (type == 0) pal(k, i2);
                else grey(u8(k << 4), i2);
                break;
            }
            case 8:
                if (type == 1) pal(d.b(dataOff + i2), i2);
                else grey(d.b(dataOff + i2), i2);
                break;
            case 16: grey(d.b(dataOff + i2 * 2 + 1), i2); break;
            case 24:
                for (int c = 0; c < 3; c++) t.rgba[i2 * 4 + size_t(c)] = d.b(dataOff + i2 * 3 + size_t(c));
                break;
            default:
                for (int c = 0; c < 4; c++) t.rgba[i2 * 4 + size_t(c)] = d.b(dataOff + i2 * 4 + size_t(c));
            }
        }
        d.bad = wasBad;  // (a texture cut short at the end of the file: the rest stays black)
        h.texs.push_back(std::move(t));
    }
    return h;
}

// ---- HOB: meshes (hob_parser.pas, hob2obj.py) ----

struct Face {
    int n = 3;
    u16 mat = 0;
    u16 idx[4] = {};
    bool hasColour = false;
    u8 col[4][4] = {};
    s16 uv[4][2] = {};
};
struct Group {
    size_t offset = 0;
    u32 parent = 0;
    float t[3] = {};
    std::vector<std::array<s16, 3>> verts;
    std::vector<Face> faces;
};

Group readGroup(const Bytes& d, size_t pos) {
    Group g;
    g.offset = pos;
    g.parent = d.w(pos + 8);
    const u32 meshdef1 = d.w(pos + 16);
    for (int c = 0; c < 3; c++) g.t[c] = d.f(pos + 120 + size_t(c) * 4);
    if (meshdef1 == 0) return g;
    const size_t m = meshdef1 - 4;
    const u32 vcount = d.w(m + 24), faceOff = d.w(m + 36), vertOff = d.w(m + 40);
    for (u32 i = 0; i < vcount && i < 65536; i++)
        g.verts.push_back({s16(d.h(vertOff + i * 8)), s16(d.h(vertOff + i * 8 + 2)), s16(d.h(vertOff + i * 8 + 4))});
    const u32 count = d.w(faceOff + 12);
    size_t p = faceOff + 16;
    for (u32 i = 0; i < count && i < 65536 && !d.bad; i++) {
        const size_t start = p;
        const u32 flags = d.w(p);
        const size_t bsize = size_t(d.b(p + 7)) * 4;
        Face f;
        f.mat = d.h(p + 10);
        for (int k = 0; k < 4; k++) f.idx[k] = d.h(p + 12 + size_t(k) * 2);
        p += 20;
        f.n = (flags & 8) ? 4 : 3;
        if (flags & 64) p += 8;
        if (flags & 32) {
            f.hasColour = true;
            for (int k = 0; k < f.n; k++) {
                for (int c = 0; c < 4; c++) f.col[k][c] = d.b(p + size_t(c));
                if (flags & 16) p += 4;
            }
            if (!(flags & 16)) p += 4;
        }
        if (flags & 4)
            for (int k = 0; k < f.n; k++, p += 4) f.uv[k][0] = s16(d.h(p)), f.uv[k][1] = s16(d.h(p + 2));
        if (bsize == 0) break;
        p = start + bsize;  // (the "awing.hob" case: the rest of the block skipped)
        g.faces.push_back(f);
    }
    return g;
}

// the first object's parts with their facegroup translation summed up the parent chain
std::vector<Group> parseHob(const Bytes& d, std::string& objName) {
    std::vector<Group> parts;
    if (d.w(0) == 0) return parts;
    objName = d.str(8, 16);
    const u32 partsOff = d.w(8 + 20);
    const u32 n = d.h(partsOff);
    for (u32 k = 0; k < n && k < 256; k++) parts.push_back(readGroup(d, d.w(partsOff + 4 + k * 8 + 4)));
    std::map<size_t, Group> extra;  // (parents that are not parts: attachment nodes)
    const std::function<const Group*(size_t)> find = [&](size_t off) -> const Group* {
        for (const Group& g : parts)
            if (g.offset == off) return &g;
        auto it = extra.find(off);
        if (it == extra.end()) it = extra.emplace(off, readGroup(d, off)).first;
        return &it->second;
    };
    std::vector<std::array<float, 3>> own, world;  // (each part's own translation, before the sums below)
    for (const Group& g : parts) own.push_back({g.t[0], g.t[1], g.t[2]});
    const auto ownT = [&](const Group* g, int c) {
        for (size_t i = 0; i < parts.size(); i++)
            if (&parts[i] == g) return own[i][size_t(c)];
        return g->t[c];
    };
    for (Group& g : parts) {
        float t[3] = {ownT(&g, 0), ownT(&g, 1), ownT(&g, 2)};
        u32 par = g.parent;
        for (int depth = 0; par && par != g.offset && depth < 64; depth++) {
            const Group* pg = find(par);
            for (int c = 0; c < 3; c++) t[c] += ownT(pg, c);
            if (pg->parent == par) break;
            par = pg->parent;
        }
        world.push_back({t[0], t[1], t[2]});
    }
    for (size_t i = 0; i < parts.size(); i++)
        for (int c = 0; c < 3; c++) parts[i].t[c] = world[i][size_t(c)];
    return parts;
}

// ---- PNG + glb ----

void pngWrite(png_structp png, png_bytep data, size_t n) {
    auto* v = static_cast<std::vector<u8>*>(png_get_io_ptr(png));
    v->insert(v->end(), data, data + n);
}
void pngFlush(png_structp) {}
bool encodePng(const Texture& t, std::vector<u8>& out) {
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, nullptr);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return false;
    }
    png_set_write_fn(png, &out, pngWrite, pngFlush);
    png_set_IHDR(png, info, t.w, t.h, 8, PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (u32 y = 0; y < t.h; y++) png_write_row(png, const_cast<png_bytep>(t.rgba.data() + size_t(y) * t.w * 4));
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return true;
}

struct Prim {
    std::vector<float> pos, uv;
    int tex = -1;  // HMT texture index
    double col[3] = {0, 0, 0};
    int colN = 0;
};

// One craft: HOB + HMT bytes -> glb bytes. Triangles counted in tris.
bool buildGlb(const Craft& c, const Bytes& hob, const Bytes& hmtB, std::vector<u8>& glb, size_t& tris, std::string& why) {
    const Hmt hmt = parseHmt(hmtB);
    std::string objName;
    const std::vector<Group> parts = parseHob(hob, objName);
    if (hob.bad || parts.empty()) return why = "its HOB could not be read", false;
    // material -> texture (by name as rerogue's viewer, else its index); RGBA ones (glows) are left out
    std::vector<int> texOf(hmt.mats.size(), -1);
    std::vector<bool> skip(hmt.mats.size(), false);
    for (size_t i = 0; i < hmt.mats.size(); i++) {
        int t = -1;
        for (size_t k = 0; k < hmt.texs.size() && t < 0; k++)
            if (hmt.texs[k].name == hmt.mats[i].name && !hmt.texs[k].rgba.empty()) t = int(k);
        if (t < 0 && hmt.mats[i].type == 1 && hmt.mats[i].texIndex >= 0 && size_t(hmt.mats[i].texIndex) < hmt.texs.size() &&
            !hmt.texs[size_t(hmt.mats[i].texIndex)].rgba.empty())
            t = hmt.mats[i].texIndex;
        if (t >= 0 && hmt.texs[size_t(t)].alpha) skip[i] = true, t = -1;
        texOf[i] = t;
    }
    // nodes: 0 the craft; the X-wing's two wing pairs (parts 1, 2: "wngrot_a" / "wngrot_b", the same full-span wings,
    // both flat = closed; RS1 turns them apart round the nose axis) are nodes "foil+12" / "foil-12", which
    // weapon_models turns with the player's S-foils (Part::foil). Open: 12 degrees each way (as RL's look).
    const bool xwing = std::string(c.id) == "xwing" && parts.size() == 3;
    const auto nodeOf = [&](size_t part) { return xwing ? int(part) : 0; };
    const int nodeCount = xwing ? 3 : 1;
    std::map<std::pair<int, int>, Prim> prims;  // by (node, material) (material -1: none / out of range)
    const bool rudi = std::string(c.id) == "rudi";
    tris = 0;
    for (size_t gi = 0; gi < parts.size(); gi++) {
        const Group& g = parts[gi];
        for (const Face& f : g.faces) {
            const int mi = f.mat < hmt.mats.size() ? int(f.mat) : -1;
            if (mi >= 0 && skip[size_t(mi)]) continue;
            const int corners[2][3] = {{0, 1, 2}, {2, 3, 0}};
            for (int q = 0; q < (f.n == 4 ? 2 : 1); q++) {
                float v[3][3];
                bool ok = true;
                for (int k = 0; k < 3; k++) {
                    const u16 vi = f.idx[corners[q][k]];
                    if (vi >= g.verts.size()) {
                        ok = false;
                        break;
                    }
                    const auto& r = g.verts[vi];
                    v[k][0] = -(float(r[0]) / 4000.f + g.t[0] / 16.f);
                    v[k][1] = -(float(r[1]) / 4000.f + g.t[1] / 16.f);
                    v[k][2] = float(r[2]) / 4000.f + g.t[2] / 16.f;
                }
                if (!ok) continue;
                if (rudi && (v[0][2] < -1.f || v[1][2] < -1.f || v[2][2] < -1.f)) continue;  // (the antenna sliver)
                Prim& p = prims[{nodeOf(gi), mi}];
                p.tex = mi >= 0 ? texOf[size_t(mi)] : -1;
                for (int k = 0; k < 3; k++) {
                    const int cn = corners[q][k];
                    for (int a = 0; a < 3; a++) p.pos.push_back(v[k][a] * c.scale);
                    p.uv.push_back(float(f.uv[cn][0]) / 4096.f);
                    p.uv.push_back(float(f.uv[cn][1]) / 4096.f);
                    if (f.hasColour) {
                        for (int a = 0; a < 3; a++) p.col[a] += f.col[cn][a];
                        p.colN++;
                    }
                }
                tris++;
            }
        }
    }
    if (prims.empty()) return why = "no triangles", false;
    // glTF: one mesh, one primitive per material; positions and uvs per corner (no indices); PNGs embedded
    std::vector<u8> bin;
    json bufferViews = json::array(), accessors = json::array(), materials = json::array(), images = json::array(),
         textures = json::array();
    std::vector<json> primitives(size_t(nodeCount), json::array());
    const auto view = [&](const void* data, size_t n, int target) {
        while (bin.size() % 4) bin.push_back(0);
        json bv = {{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", n}};
        if (target) bv["target"] = target;
        bin.insert(bin.end(), static_cast<const u8*>(data), static_cast<const u8*>(data) + n);
        bufferViews.push_back(bv);
        return int(bufferViews.size()) - 1;
    };
    std::map<int, int> texDone;  // HMT texture -> glTF texture
    for (auto& [key, p] : prims) {
        const int mi = key.second;
        const size_t nv = p.pos.size() / 3;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < nv; i++)
            for (int a = 0; a < 3; a++) lo[a] = std::min(lo[a], p.pos[i * 3 + size_t(a)]), hi[a] = std::max(hi[a], p.pos[i * 3 + size_t(a)]);
        accessors.push_back({{"bufferView", view(p.pos.data(), p.pos.size() * 4, 34962)}, {"componentType", 5126}, {"count", nv},
                             {"type", "VEC3"}, {"min", {lo[0], lo[1], lo[2]}}, {"max", {hi[0], hi[1], hi[2]}}});
        const int posAcc = int(accessors.size()) - 1;
        accessors.push_back({{"bufferView", view(p.uv.data(), p.uv.size() * 4, 34962)}, {"componentType", 5126}, {"count", nv}, {"type", "VEC2"}});
        const int uvAcc = int(accessors.size()) - 1;
        json pbr = {{"metallicFactor", 0.0}, {"roughnessFactor", 1.0}};
        std::string mname = mi >= 0 ? hmt.mats[size_t(mi)].name : "default";
        if (p.tex >= 0) {
            auto it = texDone.find(p.tex);
            if (it == texDone.end()) {
                std::vector<u8> png;
                if (encodePng(hmt.texs[size_t(p.tex)], png)) {
                    images.push_back({{"bufferView", view(png.data(), png.size(), 0)}, {"mimeType", "image/png"}, {"name", hmt.texs[size_t(p.tex)].name}});
                    textures.push_back({{"source", int(images.size()) - 1}});
                    it = texDone.emplace(p.tex, int(textures.size()) - 1).first;
                }
            }
            if (it != texDone.end()) pbr["baseColorTexture"] = {{"index", it->second}};
            pbr["baseColorFactor"] = {1.0, 1.0, 1.0, 1.0};
        } else if (p.colN) {  // (no texture: the average of its faces' colours)
            pbr["baseColorFactor"] = {p.col[0] / p.colN / 255.0, p.col[1] / p.colN / 255.0, p.col[2] / p.colN / 255.0, 1.0};
        } else {
            pbr["baseColorFactor"] = {0.8, 0.8, 0.8, 1.0};
        }
        materials.push_back({{"name", mname}, {"pbrMetallicRoughness", pbr}, {"doubleSided", true}});
        primitives[size_t(key.first)].push_back({{"attributes", {{"POSITION", posAcc}, {"TEXCOORD_0", uvAcc}}}, {"material", int(materials.size()) - 1}, {"mode", 4}});
    }
    while (bin.size() % 4) bin.push_back(0);
    json nodes = json::array(), meshes = json::array(), kids = json::array();
    for (int n = 0; n < nodeCount; n++) {
        if (primitives[size_t(n)].empty()) primitives[size_t(n)] = json::array();
        const std::string nm = n == 0 ? (objName.empty() ? std::string(c.model) : objName) : (n == 1 ? "foil+12" : "foil-12");
        meshes.push_back({{"name", nm}, {"primitives", primitives[size_t(n)]}});
        nodes.push_back({{"name", nm}, {"mesh", n}});
        if (n > 0) kids.push_back(n);
    }
    if (!kids.empty()) nodes[0]["children"] = kids;
    json j = {{"asset", {{"version", "2.0"}, {"generator", "red_two rs1_import (rerogue formats)"}}},
              {"scene", 0},
              {"scenes", {{{"nodes", {0}}}}},
              {"nodes", nodes},
              {"meshes", meshes},
              {"materials", materials},
              {"accessors", accessors},
              {"bufferViews", bufferViews},
              {"buffers", {{{"byteLength", bin.size()}}}}};
    if (!images.empty()) j["images"] = images, j["textures"] = textures;
    std::string js = j.dump();
    while (js.size() % 4) js += ' ';
    const auto put32 = [&](u32 v) {
        for (int i = 0; i < 4; i++) glb.push_back(u8(v >> (8 * i)));
    };
    glb.clear();
    put32(0x46546C67u), put32(2), put32(u32(12 + 8 + js.size() + 8 + bin.size()));
    put32(u32(js.size())), put32(0x4E4F534Au);
    glb.insert(glb.end(), js.begin(), js.end());
    put32(u32(bin.size())), put32(0x004E4942u);
    glb.insert(glb.end(), bin.begin(), bin.end());
    return true;
}

}  // namespace

const std::vector<Craft>& crafts() { return kCrafts; }

std::string findData(const std::string& folder, std::string& why) {
    std::string f = folder;
    while (!f.empty() && (f.back() == ' ' || f.back() == '"')) f.pop_back();
    while (!f.empty() && (f.front() == ' ' || f.front() == '"')) f.erase(f.begin());
    if (f.empty()) return why = lang::text("PATHS_RS1_NOT_SET"), "";
    const fs::path base = pathOf(f);
    std::error_code ec;
    for (const fs::path& d : {base, base / "ROGUE" / "DATA" / "OUT", base / "DATA" / "OUT", base / "OUT"})
        if (fs::is_regular_file(d / "DATA.HDR", ec) && fs::is_regular_file(d / "DATA.DAT", ec)) return utf8Of(d);
    return why = lang::text("PATHS_RS1_NO_DATA", {f}), "";
}

std::vector<std::string> convert(const std::string& datDir, const std::string& outDir, std::string& why, std::vector<std::string>* log) {
    std::vector<std::string> done;
    DatFile dat;
    if (!readDat(pathOf(datDir), dat, why)) return done;
    std::error_code ec;
    fs::create_directories(pathOf(outDir), ec);
    for (const Craft& c : kCrafts) {
        const auto h = dat.files.find(lower(std::string(c.path) + "_hob"));
        const auto m = dat.files.find(lower(std::string(c.path) + "_hmt"));
        std::string line = std::string(c.id) + ": ";
        if (h == dat.files.end() || m == dat.files.end()) {
            if (log) log->push_back(line + std::string(c.path) + " not in DATA.DAT");
            continue;
        }
        const Bytes hob{dat.dat.data() + h->second.first, h->second.second};
        const Bytes hmt{dat.dat.data() + m->second.first, m->second.second};
        std::vector<u8> glb;
        size_t tris = 0;
        std::string w;
        if (!buildGlb(c, hob, hmt, glb, tris, w)) {
            if (log) log->push_back(line + w);
            continue;
        }
        const fs::path out = pathOf(outDir) / (std::string(c.model) + ".glb");
        const fs::path tmp = pathOf(outDir) / (std::string(c.model) + ".glb.tmp");
        {
            std::ofstream f(tmp, std::ios::binary);
            f.write(reinterpret_cast<const char*>(glb.data()), std::streamsize(glb.size()));
            if (!f) {
                if (log) log->push_back(line + "could not write " + utf8Of(tmp));
                continue;
            }
        }
        fs::rename(tmp, out, ec);
        if (ec) {
            if (log) log->push_back(line + "could not write " + utf8Of(out));
            continue;
        }
        if (log) log->push_back(line + std::to_string(tris) + " triangles, " + std::to_string(glb.size() / 1024) + " KiB -> " + utf8Of(out));
        done.push_back(c.id);
    }
    if (done.empty() && why.empty()) why = "none of the crafts could be converted";
    return done;
}

#ifndef RS1_IMPORT_STANDALONE
Result ensure(const std::string& folder) {
    Result r;
    const std::string dataDir = findData(folder, r.why);
    if (dataDir.empty()) return r;
    const std::string user = mods::userDir();
    if (user.empty()) return r.why = "no user folder", r;
    const fs::path out = pathOf(user) / "imported" / "rs1";
    r.dir = utf8Of(out);
    std::error_code ec;
    const fs::path datPath = pathOf(dataDir) / "DATA.DAT";
    const auto size = fs::file_size(datPath, ec);
    const auto time = fs::last_write_time(datPath, ec).time_since_epoch().count();
    std::ostringstream st;
    st << "rs1_import " << kVersion << " " << size << " " << time;
    const std::string stamp = st.str();
    std::string old;
    {
        std::ifstream f(out / "stamp.txt");
        std::getline(f, old);
    }
    std::vector<std::string> ids;
    if (old == stamp) {
        for (const Craft& c : kCrafts)
            if (fs::is_regular_file(out / (std::string(c.model) + ".glb"), ec)) ids.push_back(c.id);
        r.cached = !ids.empty();
    }
    if (!r.cached) {
        std::vector<std::string> log;
        ids = convert(dataDir, r.dir, r.why, &log);
        for (const std::string& l : log) logf("rs1", "%s", l.c_str());
        if (!ids.empty()) {
            std::ofstream f(out / "stamp.txt");
            f << stamp << "\n" << dataDir << "\n";
        }
    }
    for (const Craft& c : kCrafts)
        if (std::find(ids.begin(), ids.end(), c.id) != ids.end()) wmodels::addExternal(c.model, out / (std::string(c.model) + ".glb"));
    r.models = ids;
    r.ok = !ids.empty();
    logf("rs1", "%s: %zu craft model(s) %s in %s", dataDir.c_str(), ids.size(), r.cached ? "cached" : "converted", r.dir.c_str());
    return r;
}
#endif

}  // namespace rt::rs1import

#ifdef RS1_IMPORT_STANDALONE
// test: rs1_import <RS1 folder> <out folder>
#include <cstdio>
int main(int argc, char** argv) {
    if (argc < 3) return std::puts("usage: rs1_import <RS1 folder> <out folder>"), 1;
    std::string why;
    const std::string data = rt::rs1import::findData(argv[1], why);
    if (data.empty()) return std::printf("%s\n", why.c_str()), 1;
    std::vector<std::string> log;
    const auto ids = rt::rs1import::convert(data, argv[2], why, &log);
    for (const auto& l : log) std::printf("%s\n", l.c_str());
    std::printf("%zu converted %s\n", ids.size(), why.c_str());
    return ids.empty();
}
#endif
