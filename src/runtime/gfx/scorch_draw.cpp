// Scorch marks on models, the bridge's half: see scorch_draw.h.
#include "scorch_draw.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>

namespace rt::gfx::scorch {
namespace {

constexpr u32 kAtlas = 256;          // the burn pictures: 2 x 2 cells of 128 x 128
constexpr u32 kCell = kAtlas / 2;
constexpr u32 kGlow = 64;            // the fresh burn's glow: one 64 x 64 picture
constexpr float kCellUse = 0.46f;    // a spot's square fills this much of its cell either side of the middle (a clear rim
                                     // left, so linear filtering and the smaller mip levels never take the next cell's)
constexpr float kGlowUse = 0.42f;
constexpr size_t kMaxVerts = 3 * 60000;  // per window (all spots together)
constexpr float kDepthPart = 0.75f;  // how far off the spot's plane (x size) a face still takes the mark
constexpr float kFaceMin = 0.25f;    // faces turned more than ~75 degrees from the spot's normal get none
constexpr float kFaceFull = 0.55f;   // ... and fade in up to ~57 degrees

struct Tex {
    std::shared_ptr<std::vector<u8>> data;
    u32 size = 0, levels = 1, id = 0;
};

// value noise (a hash per lattice point, smooth between), 0..1
u32 hash(int x, int y, u32 seed) {
    u32 h = u32(x) * 0x8DA6B343u ^ u32(y) * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 13, h *= 0x5BD1E995u, h ^= h >> 15;
    return h;
}
float lattice(int x, int y, u32 seed) { return float(hash(x, y, seed) & 0xFFFF) / 65535.f; }
float noise(float x, float y, u32 seed) {
    const int xi = int(std::floor(x)), yi = int(std::floor(y));
    float fx = x - float(xi), fy = y - float(yi);
    fx = fx * fx * (3.f - 2.f * fx), fy = fy * fy * (3.f - 2.f * fy);
    const float a = lattice(xi, yi, seed), b = lattice(xi + 1, yi, seed), c = lattice(xi, yi + 1, seed),
                d = lattice(xi + 1, yi + 1, seed);
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}
float fbm(float x, float y, u32 seed) {
    float v = 0.f, amp = 0.5f, f = 1.f;
    for (int o = 0; o < 5; o++, amp *= 0.5f, f *= 2.f) v += amp * noise(x * f, y * f, seed + u32(o) * 101u);
    return v;  // ~0..1
}
float smooth(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// RGBA (row by row, 4 bytes a texel) -> GX RGBA8 (4 x 4 blocks: 32 bytes of AR pairs, then 32 of GB), with its mip
// levels after it (each half the one before, down to 8 x 8), as GX keeps them
Tex gxTexture(std::vector<u8> rgba, u32 size) {
    Tex t;
    t.data = std::make_shared<std::vector<u8>>();
    t.size = size;
    u32 s = size;
    for (;;) {
        for (u32 by = 0; by < s; by += 4)
            for (u32 bx = 0; bx < s; bx += 4) {
                u8 out[64];
                for (u32 k = 0; k < 16; k++) {
                    const u8* px = &rgba[(size_t(by + (k >> 2)) * s + bx + (k & 3)) * 4];
                    out[2 * k] = px[3], out[2 * k + 1] = px[0];
                    out[32 + 2 * k] = px[1], out[33 + 2 * k] = px[2];
                }
                t.data->insert(t.data->end(), out, out + 64);
            }
        if (s <= 8) break;
        const u32 h = s / 2;
        std::vector<u8> half(size_t(h) * h * 4);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < h; x++)
                for (u32 ch = 0; ch < 4; ch++) {
                    const u32 sum = rgba[((size_t(2 * y) * s + 2 * x) * 4) + ch] + rgba[((size_t(2 * y) * s + 2 * x + 1) * 4) + ch] +
                                    rgba[((size_t(2 * y + 1) * s + 2 * x) * 4) + ch] +
                                    rgba[((size_t(2 * y + 1) * s + 2 * x + 1) * 4) + ch];
                    half[(size_t(y) * h + x) * 4 + ch] = u8((sum + 2) / 4);
                }
        rgba.swap(half);
        s = h;
        t.levels++;
    }
    t.id = newTextureId();
    return t;
}

// The 4 burn pictures: a ragged soot blotch, darkest in the middle, with flecks round its rim. rgb is how light the
// soot is (x the set's colour), alpha how much of the hull it covers.
const Tex& burnTexture() {
    static const Tex t = [] {
        std::vector<u8> px(size_t(kAtlas) * kAtlas * 4, 0);
        for (u32 cell = 0; cell < 4; cell++) {
            const u32 ox = (cell & 1) * kCell, oy = (cell >> 1) * kCell, seed = 7919u * (cell + 1);
            const float stretch = 0.75f + 0.12f * float(cell);  // (a longer or rounder blotch per picture)
            for (u32 y = 0; y < kCell; y++)
                for (u32 x = 0; x < kCell; x++) {
                    // -1..1 over the used part of the cell (the rest stays clear)
                    const float u = ((float(x) + 0.5f) / float(kCell) - 0.5f) / kCellUse;
                    const float v = ((float(y) + 0.5f) / float(kCell) - 0.5f) / kCellUse;
                    const float r = std::sqrt(u * u * stretch + v * v / stretch);
                    const float ragged = fbm(u * 3.1f + 11.f, v * 3.1f + 5.f, seed);           // the rim's shape
                    const float grain = fbm(u * 9.f + 3.f, v * 9.f + 17.f, seed + 3u);          // soot texture
                    const float edge = 0.62f + 0.38f * (ragged - 0.5f) * 2.f;                   // where it ends
                    float a = 1.f - smooth(edge - 0.32f, edge, r);
                    // flecks just past the rim
                    const float fleck = noise(u * 14.f + 1.f, v * 14.f + 9.f, seed + 9u);
                    if (r > edge - 0.1f && r < 1.f && fleck > 0.78f) a = std::max(a, (fleck - 0.78f) * 4.f * (1.f - r));
                    a *= 0.55f + 0.45f * grain;
                    if (std::fabs(u) > 1.f || std::fabs(v) > 1.f) a = 0.f;
                    const float core = 1.f - smooth(0.f, edge * 0.8f, r);                       // the burnt middle
                    const float light = std::clamp(1.f - 0.75f * core - 0.25f * (grain - 0.5f), 0.f, 1.f);
                    u8* p = &px[((size_t(oy + y) * kAtlas) + ox + x) * 4];
                    const u8 l = u8(std::clamp(light * 255.f + 0.5f, 0.f, 255.f));
                    p[0] = l, p[1] = l, p[2] = l;
                    p[3] = u8(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
                }
        }
        return gxTexture(std::move(px), kAtlas);
    }();
    return t;
}

// The fresh burn's glow: a hot core fading out, a little uneven; white (x the vertex's orange)
const Tex& glowTexture() {
    static const Tex t = [] {
        std::vector<u8> px(size_t(kGlow) * kGlow * 4, 255);
        for (u32 y = 0; y < kGlow; y++)
            for (u32 x = 0; x < kGlow; x++) {
                const float u = ((float(x) + 0.5f) / float(kGlow) - 0.5f) / kGlowUse;
                const float v = ((float(y) + 0.5f) / float(kGlow) - 0.5f) / kGlowUse;
                const float r = std::sqrt(u * u + v * v) * (0.85f + 0.3f * fbm(u * 2.5f + 4.f, v * 2.5f + 2.f, 31u));
                float a = 1.f - smooth(0.f, 1.f, r);
                a *= a;
                if (std::fabs(u) > 1.f || std::fabs(v) > 1.f) a = 0.f;
                px[(size_t(y) * kGlow + x) * 4 + 3] = u8(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
            }
        return gxTexture(std::move(px), kGlow);
    }();
    return t;
}

inline float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline void cross3(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
inline bool norm3(float* a) {
    const float l = std::sqrt(dot3(a, a));
    if (!(l > 1e-6f)) return false;
    a[0] /= l, a[1] /= l, a[2] /= l;
    return true;
}
u32 rgbaOf(float r, float g, float b, float a) {
    const auto c = [](float v) { return u32(std::clamp(v * 255.f + 0.5f, 0.f, 255.f)); };
    return (c(r) << 24) | (c(g) << 16) | (c(b) << 8) | c(a);
}

// a polygon corner while clipping: camera-space point, the spot's square coordinates (u, v -1..1), height off its plane
struct Corner {
    float p[3];
    float u, v, h;
};
// keeps the part of poly where k * (u or v) <= 1 (axis 0 = u, 1 = v; k = 1 or -1)
void clip(std::vector<Corner>& poly, int axis, float k, std::vector<Corner>& tmp) {
    tmp.clear();
    const size_t n = poly.size();
    for (size_t i = 0; i < n; i++) {
        const Corner& a = poly[i];
        const Corner& b = poly[(i + 1) % n];
        const float da = 1.f - k * (axis ? a.v : a.u), db = 1.f - k * (axis ? b.v : b.u);  // >= 0 inside
        if (da >= 0.f) tmp.push_back(a);
        if ((da >= 0.f) != (db >= 0.f)) {
            const float t = da / (da - db);
            Corner c;
            for (int j = 0; j < 3; j++) c.p[j] = a.p[j] + (b.p[j] - a.p[j]) * t;
            c.u = a.u + (b.u - a.u) * t, c.v = a.v + (b.v - a.v) * t, c.h = a.h + (b.h - a.h) * t;
            tmp.push_back(c);
        }
    }
    poly.swap(tmp);
}

// the point of triangle v (9 floats) nearest to p
void nearestOn(const float* v, const float* p, float out[3]) {
    const float *a = v, *b = v + 3, *c = v + 6;
    float ab[3], ac[3], ap[3], bp[3], cp[3];
    for (int k = 0; k < 3; k++) ab[k] = b[k] - a[k], ac[k] = c[k] - a[k], ap[k] = p[k] - a[k], bp[k] = p[k] - b[k], cp[k] = p[k] - c[k];
    const auto put = [&](float s, float t) {
        for (int k = 0; k < 3; k++) out[k] = a[k] + ab[k] * s + ac[k] * t;
    };
    const float d1 = dot3(ab, ap), d2 = dot3(ac, ap), d3 = dot3(ab, bp), d4 = dot3(ac, bp), d5 = dot3(ab, cp), d6 = dot3(ac, cp);
    if (d1 <= 0.f && d2 <= 0.f) return put(0.f, 0.f);                 // corner a
    if (d3 >= 0.f && d4 <= d3) return put(1.f, 0.f);                  // corner b
    if (d6 >= 0.f && d5 <= d6) return put(0.f, 1.f);                  // corner c
    const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
    if (vc <= 0.f && d1 >= 0.f && d3 <= 0.f) return put(d1 / (d1 - d3), 0.f);  // edge ab
    if (vb <= 0.f && d2 >= 0.f && d6 <= 0.f) return put(0.f, d2 / (d2 - d6));  // edge ac
    if (va <= 0.f && d4 >= d3 && d5 >= d6) {                                   // edge bc
        const float t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return put(1.f - t, t);
    }
    const float s = va + vb + vc;
    put(vb / s, vc / s);
}

}  // namespace

bool nearest(const std::vector<float>& tri, float p[3]) {
    float best = 1e30f, at[3] = {0, 0, 0};
    for (size_t i = 0; i + 9 <= tri.size(); i += 9) {
        const float* v = &tri[i];
        float box = 0.f;  // (its box already further than the best: skipped)
        for (int k = 0; k < 3; k++) {
            const float d = std::max({0.f, std::min({v[k], v[3 + k], v[6 + k]}) - p[k], p[k] - std::max({v[k], v[3 + k], v[6 + k]})});
            box += d * d;
        }
        if (!(box < best)) continue;
        float q[3];
        nearestOn(v, p, q);
        const float d[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
        if (const float dd = dot3(d, d); dd < best) best = dd, std::memcpy(at, q, sizeof(at));
    }
    if (best >= 1e30f) return false;
    std::memcpy(p, at, sizeof(at));
    return true;
}

void build(const ScorchSet& set, const std::vector<float>& tri, std::vector<MeshBatch>& out) {
    const size_t triCount = tri.size() / 9;
    if (set.spots.empty() || !triCount) return;
    // per spot: its square's axes (turned by its angle), and its box round the middle for a quick test
    struct Spot {
        const ScorchSpot* s;
        float t[3], b[3], lo[3], hi[3], depth;
    };
    std::vector<Spot> spots;
    spots.reserve(set.spots.size());
    float allLo[3] = {1e30f, 1e30f, 1e30f}, allHi[3] = {-1e30f, -1e30f, -1e30f};
    for (const ScorchSpot& s : set.spots) {
        if (!(s.size > 0.f) || !(s.alpha > 0.f || s.heat > 0.f)) continue;
        Spot sp{&s, {}, {}, {}, {}, s.size * kDepthPart};
        float n[3] = {s.n[0], s.n[1], s.n[2]};
        if (!norm3(n)) continue;
        const float a[3] = {std::fabs(n[0]) < 0.9f ? 1.f : 0.f, std::fabs(n[0]) < 0.9f ? 0.f : 1.f, 0.f};
        float t[3] = {a[0] - n[0] * dot3(a, n), a[1] - n[1] * dot3(a, n), a[2] - n[2] * dot3(a, n)};
        norm3(t);
        float b[3];
        cross3(n, t, b);
        const float ca = std::cos(s.angle), sa = std::sin(s.angle);
        for (int j = 0; j < 3; j++) sp.t[j] = t[j] * ca + b[j] * sa, sp.b[j] = b[j] * ca - t[j] * sa;
        const float reach = s.size * 1.45f;  // (the square's corner)
        for (int j = 0; j < 3; j++) {
            sp.lo[j] = s.c[j] - reach, sp.hi[j] = s.c[j] + reach;
            allLo[j] = std::min(allLo[j], sp.lo[j]), allHi[j] = std::max(allHi[j], sp.hi[j]);
        }
        spots.push_back(sp);
    }
    if (spots.empty()) return;

    MeshBatch burn, glow;
    std::vector<Corner> poly, tmp;
    const auto emit = [&](const Spot& sp, const std::vector<Corner>& pg, float faceFade) {
        const ScorchSpot& s = *sp.s;
        const u32 cell = s.variant & 3;
        const float cu = (float(cell & 1) + 0.5f) * 0.5f, cv = (float(cell >> 1) + 0.5f) * 0.5f;
        const auto put = [&](MeshBatch& m, const Corner& k, u32 rgba, float su, float sv) {
            // pulled a hair toward the camera (at 0) and out of the hull, so it wins the depth test over the face it lies on
            float p[3];
            for (int j = 0; j < 3; j++) p[j] = k.p[j] + s.n[j] * (0.01f * s.size);
            const float d = std::sqrt(dot3(p, p));
            const float pull = d > 1e-3f ? std::min(d * 0.5f, d * 0.0006f + 0.02f) / d : 0.f;
            for (int j = 0; j < 3; j++) m.xyz.push_back(p[j] * (1.f - pull));
            m.rgba.push_back(rgba);
            m.st.push_back(su), m.st.push_back(sv);
        };
        for (size_t i = 1; i + 1 < pg.size(); i++) {
            const Corner* c3[3] = {&pg[0], &pg[i], &pg[i + 1]};
            for (const Corner* k : c3) {
                const float depthFade = 1.f - std::clamp(std::fabs(k->h) / sp.depth, 0.f, 1.f);
                const float a = faceFade * depthFade * depthFade;
                if (s.alpha > 0.f)
                    put(burn, *k, rgbaOf(set.rgb[0], set.rgb[1], set.rgb[2], s.alpha * a), cu + k->u * kCellUse * 0.5f,
                        cv + k->v * kCellUse * 0.5f);
                if (s.heat > 0.f)
                    put(glow, *k, rgbaOf(s.glow[0], s.glow[1], s.glow[2], std::clamp(s.heat, 0.f, 1.f) * a), 0.5f + k->u * kGlowUse,
                        0.5f + k->v * kGlowUse);
            }
        }
    };
    for (size_t i = 0; i < triCount; i++) {
        if (burn.xyz.size() / 3 >= kMaxVerts) break;
        const float* v = &tri[i * 9];
        float lo[3], hi[3];
        for (int j = 0; j < 3; j++) {
            lo[j] = std::min({v[j], v[3 + j], v[6 + j]}), hi[j] = std::max({v[j], v[3 + j], v[6 + j]});
        }
        if (lo[0] > allHi[0] || hi[0] < allLo[0] || lo[1] > allHi[1] || hi[1] < allLo[1] || lo[2] > allHi[2] || hi[2] < allLo[2])
            continue;
        const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
        float fn[3];
        cross3(e1, e2, fn);
        if (!norm3(fn)) continue;
        for (const Spot& sp : spots) {
            if (lo[0] > sp.hi[0] || hi[0] < sp.lo[0] || lo[1] > sp.hi[1] || hi[1] < sp.lo[1] || lo[2] > sp.hi[2] ||
                hi[2] < sp.lo[2])
                continue;
            // (the model's winding isn't known here: a face turned either way along the normal takes it)
            const float facing = std::fabs(dot3(fn, sp.s->n));
            if (facing < kFaceMin) continue;
            poly.clear();
            bool near = false;
            for (int k = 0; k < 3; k++) {
                Corner c;
                std::memcpy(c.p, v + 3 * k, 12);
                const float d[3] = {c.p[0] - sp.s->c[0], c.p[1] - sp.s->c[1], c.p[2] - sp.s->c[2]};
                c.u = dot3(d, sp.t) / sp.s->size, c.v = dot3(d, sp.b) / sp.s->size, c.h = dot3(d, sp.s->n);
                near |= std::fabs(c.h) < sp.depth;
                poly.push_back(c);
            }
            if (!near) continue;
            clip(poly, 0, 1.f, tmp);
            if (poly.size() >= 3) clip(poly, 0, -1.f, tmp);
            if (poly.size() >= 3) clip(poly, 1, 1.f, tmp);
            if (poly.size() >= 3) clip(poly, 1, -1.f, tmp);
            if (poly.size() < 3) continue;
            emit(sp, poly, smooth(kFaceMin, kFaceFull, facing));
        }
    }
    if (!burn.xyz.empty()) {
        const Tex& t = burnTexture();
        burn.tex = t.data, burn.texW = burn.texH = t.size, burn.texLevels = t.levels, burn.texId = t.id;
        burn.fx = 1;  // alpha blended, depth tested, not written
        out.push_back(std::move(burn));
    }
    if (!glow.xyz.empty()) {
        const Tex& t = glowTexture();
        glow.tex = t.data, glow.texW = glow.texH = t.size, glow.texLevels = t.levels, glow.texId = t.id;
        glow.fx = 2;  // added on top
        out.push_back(std::move(glow));
    }
}

}  // namespace rt::gfx::scorch
