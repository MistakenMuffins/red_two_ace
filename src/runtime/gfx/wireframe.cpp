// Wireframe look for models: see wireframe.h.
#include "wireframe.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace rt::gfx::wire {
namespace {

constexpr size_t kMaxTriangles = 60000;  // (a capital ship; past it the rest is left out)
constexpr float kScreenWidth = 640.f;   // the game's picture (EFB) width: line widths are in its pixels

// A point snapped to a grid (the model's triangles come unindexed, one draw after another: the same corner in two
// triangles is the same place to within float noise)
struct Key {
    int32_t v[3];
    bool operator==(const Key& o) const { return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2]; }
    bool operator<(const Key& o) const {
        return v[0] != o.v[0] ? v[0] < o.v[0] : v[1] != o.v[1] ? v[1] < o.v[1] : v[2] < o.v[2];
    }
};
inline uint64_t mix(uint64_t h, uint64_t x) {
    h ^= x + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}
inline uint64_t hashKey(const Key& k) {
    uint64_t h = 0;
    for (int32_t c : k.v) h = mix(h, uint64_t(uint32_t(c)));
    return h;
}
struct EdgeKey {
    Key a, b;  // (a < b)
    bool operator==(const EdgeKey& o) const { return a == o.a && b == o.b; }
};
struct EdgeHash {
    size_t operator()(const EdgeKey& e) const { return size_t(mix(hashKey(e.a), hashKey(e.b))); }
};
struct Edge {
    uint32_t ref = 0;  // where it was first seen: triangle * 3 + corner
    float n[3];        // the first triangle's normal
    int count = 0;   // triangles that have it
    bool sharp = false;
};
struct TriKey {
    Key k[3];  // (sorted)
    bool operator==(const TriKey& o) const { return k[0] == o.k[0] && k[1] == o.k[1] && k[2] == o.k[2]; }
};
struct TriHash {
    size_t operator()(const TriKey& t) const { return size_t(mix(mix(hashKey(t.k[0]), hashKey(t.k[1])), hashKey(t.k[2]))); }
};

// The line's picture: across its width (t 0..1) a bright core fading to nothing at the sides; along it (s) the same.
// 4 x 16 texels, GX RGBA8 (4 x 4 blocks: 32 bytes of AR pairs, then 32 of GB), white, the glow in alpha.
struct LineTex {
    std::shared_ptr<std::vector<u8>> data;
    u32 id = 0;
};
const LineTex& lineTexture() {
    static const LineTex t = [] {
        LineTex l;
        l.data = std::make_shared<std::vector<u8>>();
        constexpr u32 w = 4, h = 16;
        for (u32 by = 0; by < h; by += 4) {
            u8 out[64];
            for (u32 k = 0; k < 16; k++) {
                const u32 y = by + (k >> 2);
                const float d = std::fabs((float(y) + 0.5f) / float(h) * 2.f - 1.f);  // 0 middle .. 1 side
                const float core = std::clamp(1.f - d * 2.2f, 0.f, 1.f);              // the line itself
                const float glow = (1.f - d) * (1.f - d) * 0.45f;                    // its soft halo
                const u8 a = u8(std::clamp((core + glow) * 255.f + 0.5f, 0.f, 255.f));
                out[2 * k] = a, out[2 * k + 1] = 255;
                out[32 + 2 * k] = 255, out[33 + 2 * k] = 255;
            }
            (void)w;
            l.data->insert(l.data->end(), out, out + 64);
        }
        l.id = newTextureId();
        return l;
    }();
    return t;
}
// A plain white texel for the faces (fill, hidden): a 4 x 4 block
const LineTex& whiteTexture() {
    static const LineTex t = [] {
        LineTex l;
        l.data = std::make_shared<std::vector<u8>>(64, u8(255));
        l.id = newTextureId();
        return l;
    }();
    return t;
}

u32 colour(const float rgb[3], float a) {
    u32 c = 0;
    for (int k = 0; k < 3; k++) c |= u32(std::clamp(rgb[k] * 255.f + 0.5f, 0.f, 255.f)) << (24 - 8 * k);
    return c | u32(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
}

void sub(const float* a, const float* b, float* o) { o[0] = a[0] - b[0], o[1] = a[1] - b[1], o[2] = a[2] - b[2]; }
void cross(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
float len(const float* a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

MeshBatch faceBatch(const std::vector<float>& tri, size_t n, u32 rgba, u8 fx) {
    const LineTex& w = whiteTexture();
    MeshBatch b;
    b.xyz.assign(tri.begin(), tri.begin() + std::ptrdiff_t(n * 9));
    b.rgba.assign(n * 3, rgba);
    b.st.assign(n * 6, 0.5f);
    b.tex = w.data, b.texW = 4, b.texH = 4, b.texId = w.id;
    b.fx = fx;
    b.anyView = true;
    return b;
}

// The edges picked for a model, by triangle and corner (a model is drawn in the same order every frame, so only the
// lines' places change as it turns: the picking, the costly part, is done again only every kCacheFrames uses or when
// the model looks different). Keyed by its triangle count, the crease and the side lengths of its first triangles
// (the same under any turn or move).
constexpr int kCacheFrames = 120;
constexpr size_t kCacheModels = 16;
struct Picked {
    uint64_t key = 0;
    int uses = 0;
    std::vector<uint32_t> edges;  // triangle * 3 + corner (the edge from that corner to the next)
};
std::vector<Picked> s_cache;
uint64_t modelKey(const std::vector<float>& tri, size_t n, float crease) {
    uint64_t h = mix(uint64_t(n), uint64_t(std::lround(crease * 100.f)));
    for (size_t t = 0; t < std::min<size_t>(n, 12); t++)
        for (int e = 0; e < 3; e++) {
            const float* a = &tri[t * 9 + e * 3];
            const float* b = &tri[t * 9 + ((e + 1) % 3) * 3];
            float d[3];
            sub(b, a, d);
            h = mix(h, uint64_t(std::lround(len(d) * 64.f)));
        }
    return h;
}

}  // namespace

void build(const WireStyle& s, const std::vector<float>& tri, bool ortho, float projX, std::vector<MeshBatch>& out) {
    const size_t n = std::min(tri.size() / 9, kMaxTriangles);
    if (!n || !(std::fabs(projX) > 1e-6f)) return;
    // the snapping grid: a ten-thousandth of the model's size
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < n * 9; i++) lo[i % 3] = std::min(lo[i % 3], tri[i]), hi[i % 3] = std::max(hi[i % 3], tri[i]);
    const float size = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-3f});
    const float grid = size * 1e-4f;
    const auto snap = [&](const float* p) {
        Key k;
        for (int c = 0; c < 3; c++) k.v[c] = int32_t(std::lround((p[c] - lo[c]) / grid));
        return k;
    };
    const float cosCrease = std::cos(std::clamp(s.crease, 0.f, 180.f) * 3.14159265f / 180.f);

    // hidden faces first (depth only: the lines behind the model fail the depth test), then the see-through fill
    if (s.hidden) out.push_back(faceBatch(tri, n, 0xFFFFFFFFu, 3));
    if (s.fill > 0.f) out.push_back(faceBatch(tri, n, colour(s.rgb, std::min(1.f, s.fill)), 1));

    // the edges: picked again only when this model isn't in the cache (or every kCacheFrames uses)
    const uint64_t key = modelKey(tri, n, s.crease);
    Picked* pk = nullptr;
    for (Picked& c : s_cache)
        if (c.key == key) pk = &c;
    if (pk && ++pk->uses > kCacheFrames) pk->edges.clear(), pk->uses = 0;
    if (!pk) {
        if (s_cache.size() >= kCacheModels) s_cache.erase(s_cache.begin());
        s_cache.push_back({key, 0, {}});
        pk = &s_cache.back();
    }
    if (pk->edges.empty()) {
        // each triangle once (a model drawn twice, both sides, ...), each edge with the triangles that share it
        static std::unordered_set<TriKey, TriHash> seenTri;
        static std::unordered_map<EdgeKey, Edge, EdgeHash> edges;
        seenTri.clear(), edges.clear();
        seenTri.reserve(n * 2);
        edges.reserve(n * 2);
        for (size_t t = 0; t < n; t++) {
            const float* q = &tri[t * 9];
            Key k[3] = {snap(q), snap(q + 3), snap(q + 6)};
            if (k[0] == k[1] || k[1] == k[2] || k[0] == k[2]) continue;  // (too small to have edges at this grid)
            TriKey tk{{k[0], k[1], k[2]}};
            std::sort(std::begin(tk.k), std::end(tk.k));
            if (!seenTri.insert(tk).second) continue;
            float e1[3], e2[3], nrm[3];
            sub(q + 3, q, e1), sub(q + 6, q, e2), cross(e1, e2, nrm);
            const float l = len(nrm);
            if (!(l > 0.f)) continue;
            for (float& c : nrm) c /= l;
            for (int e = 0; e < 3; e++) {
                const int i = e, j = (e + 1) % 3;
                EdgeKey ek = k[i] < k[j] ? EdgeKey{k[i], k[j]} : EdgeKey{k[j], k[i]};
                Edge& ed = edges[ek];
                if (ed.count++ == 0) {
                    ed.ref = uint32_t(t * 3 + size_t(e));
                    std::memcpy(ed.n, nrm, 12);
                } else if (nrm[0] * ed.n[0] + nrm[1] * ed.n[1] + nrm[2] * ed.n[2] < cosCrease) {
                    ed.sharp = true;
                }
            }
        }
        for (const auto& [ek, ed] : edges)
            if (ed.count == 1 || ed.count > 2 || ed.sharp) pk->edges.push_back(ed.ref);
        if (pk->edges.empty()) pk->edges.push_back(~0u);  // (nothing to draw: remembered too)
    }

    // the lines: a quad each, facing the camera, a little nearer the camera than the hull (so the faces it lies on
    // don't hide it), its ends stretched by half its width (the joints close up)
    const LineTex& lt = lineTexture();
    MeshBatch b;
    b.tex = lt.data, b.texW = 4, b.texH = 16, b.texId = lt.id;
    b.fx = 2;  // (added on: a glow)
    b.anyView = true;
    const u32 rgba = colour(s.rgb, std::clamp(s.alpha, 0.f, 1.f));
    const float pxWorld = 2.f / (std::fabs(projX) * kScreenWidth);  // world units of one pixel (x the depth in perspective)
    const float half = std::max(0.25f, s.width) * 0.5f;
    const auto emit = [&](const float* p, const float* side, float st0, float st1) {
        for (int c = 0; c < 3; c++) b.xyz.push_back(p[c] + side[c]);
        b.rgba.push_back(rgba);
        b.st.push_back(st0), b.st.push_back(st1);
    };
    for (const uint32_t ref : pk->edges) {
        if (ref == ~0u) continue;
        const size_t t = ref / 3, e = ref % 3;
        if (t >= n) continue;
        float a[3], c[3], d[3];
        std::memcpy(a, &tri[t * 9 + e * 3], 12), std::memcpy(c, &tri[t * 9 + ((e + 1) % 3) * 3], 12);
        if (ortho) {
            a[2] += 0.5f, c[2] += 0.5f;  // (toward the camera, which looks down -z)
        } else {
            for (int k = 0; k < 3; k++) a[k] *= 0.997f, c[k] *= 0.997f;  // (toward the camera at 0)
        }
        sub(c, a, d);
        const float dl = len(d);
        if (!(dl > 0.f)) continue;
        // across: perpendicular to the line and to the view
        float view[3] = {0.f, 0.f, -1.f};
        if (!ortho) view[0] = (a[0] + c[0]) * 0.5f, view[1] = (a[1] + c[1]) * 0.5f, view[2] = (a[2] + c[2]) * 0.5f;
        float side[3];
        cross(d, view, side);
        const float sl = len(side);
        if (!(sl > 0.f)) continue;
        for (float& v : side) v /= sl;
        // widths at each end (perspective: further is wider in the world, the same on screen)
        const float wa = half * pxWorld * (ortho ? 1.f : std::max(0.01f, -a[2]));
        const float wc = half * pxWorld * (ortho ? 1.f : std::max(0.01f, -c[2]));
        float pa[3], pc[3];
        for (int k = 0; k < 3; k++) pa[k] = a[k] - d[k] / dl * wa, pc[k] = c[k] + d[k] / dl * wc;
        const float sa[3] = {side[0] * wa, side[1] * wa, side[2] * wa}, na[3] = {-sa[0], -sa[1], -sa[2]};
        const float sc[3] = {side[0] * wc, side[1] * wc, side[2] * wc}, nc[3] = {-sc[0], -sc[1], -sc[2]};
        emit(pa, na, 0.5f, 0.f), emit(pa, sa, 0.5f, 1.f), emit(pc, sc, 0.5f, 1.f);
        emit(pa, na, 0.5f, 0.f), emit(pc, sc, 0.5f, 1.f), emit(pc, nc, 0.5f, 0.f);
    }
    if (!b.rgba.empty()) out.push_back(std::move(b));
}

}  // namespace rt::gfx::wire
