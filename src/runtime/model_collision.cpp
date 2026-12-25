// Solid placed models: see model_collision.h (API\research\collision\COLLISION.md).
#include "model_collision.h"
#include "model_damage.h"
#include "placed_models.h"
#include "runtime.h"
#include "shield_fx.h"
#include "terrain.h"
#include "trees.h"
#include "weapon_models.h"
#include "game_funcs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <numeric>
#include <vector>

namespace rt::mcoll {
namespace {
struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double len(V3 a) { return std::sqrt(dot(a, a)); }

// a bounding volume tree over one model's collision triangles (model space)
struct Node {
    float lo[3], hi[3];
    int left = -1, right = -1;  // children (-1: a leaf)
    int first = 0, count = 0;   // a leaf's triangles in Tree::order
};
struct Tree {
    std::shared_ptr<const std::vector<float>> tris;  // 9 floats per triangle
    std::vector<int> order;
    std::vector<Node> nodes;
    const float* tri(int i) const { return tris->data() + size_t(i) * 9; }
};

void boundsOf(const Tree& t, int first, int count, float lo[3], float hi[3]) {
    for (int k = 0; k < 3; k++) lo[k] = 1e30f, hi[k] = -1e30f;
    for (int i = first; i < first + count; i++) {
        const float* v = t.tri(t.order[size_t(i)]);
        for (int p = 0; p < 3; p++)
            for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], v[p * 3 + k]), hi[k] = std::max(hi[k], v[p * 3 + k]);
    }
}
int build(Tree& t, int first, int count, int depth) {
    const int ni = int(t.nodes.size());
    t.nodes.push_back({});
    float lo[3], hi[3];
    boundsOf(t, first, count, lo, hi);
    for (int k = 0; k < 3; k++) t.nodes[size_t(ni)].lo[k] = lo[k], t.nodes[size_t(ni)].hi[k] = hi[k];
    if (count <= 4 || depth > 40) {
        t.nodes[size_t(ni)].first = first, t.nodes[size_t(ni)].count = count;
        return ni;
    }
    int axis = 0;  // (the longest side, split at the middle triangle by centre)
    for (int k = 1; k < 3; k++)
        if (hi[k] - lo[k] > hi[axis] - lo[axis]) axis = k;
    const auto centre = [&](int i) { const float* v = t.tri(i); return v[axis] + v[3 + axis] + v[6 + axis]; };
    const auto b = t.order.begin() + first;
    std::nth_element(b, b + count / 2, b + count, [&](int a, int c) { return centre(a) < centre(c); });
    const int l = build(t, first, count / 2, depth + 1);
    const int r = build(t, first + count / 2, count - count / 2, depth + 1);
    t.nodes[size_t(ni)].left = l, t.nodes[size_t(ni)].right = r;
    return ni;
}
std::shared_ptr<Tree> makeTree(std::shared_ptr<const std::vector<float>> tris) {
    auto t = std::make_shared<Tree>();
    t->tris = std::move(tris);
    const int n = int(t->tris->size() / 9);
    t->order.resize(size_t(n));
    std::iota(t->order.begin(), t->order.end(), 0);
    if (n > 0) build(*t, 0, n, 0);
    return t;
}

// segment a + s (b - a), s 0..1, against a box grown by r
bool segBox(V3 a, V3 d, const float lo[3], const float hi[3], double r, double sMax) {
    double s0 = 0, s1 = sMax;
    const double av[3] = {a.x, a.y, a.z}, dv[3] = {d.x, d.y, d.z};
    for (int k = 0; k < 3; k++) {
        const double l = lo[k] - r, h = hi[k] + r;
        if (std::fabs(dv[k]) < 1e-12) {
            if (av[k] < l || av[k] > h) return false;
            continue;
        }
        double t0 = (l - av[k]) / dv[k], t1 = (h - av[k]) / dv[k];
        if (t0 > t1) std::swap(t0, t1);
        s0 = std::max(s0, t0), s1 = std::min(s1, t1);
        if (s0 > s1) return false;
    }
    return true;
}
// the closest point of triangle v0 v1 v2 to p (Ericson, Real-Time Collision Detection 5.1.5)
V3 closestOnTri(V3 p, V3 a, V3 b, V3 c) {
    const V3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const V3 bp = p - b;
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / (d1 - d3));
    const V3 cp = p - c;
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / (d2 - d6));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const double den = 1.0 / (va + vb + vc);
    return a + ab * (vb * den) + ac * (vc * den);
}
// a ray a + s d against a sphere (centre c, radius r): the first s >= 0, or -1
double raySphere(V3 a, V3 d, V3 c, double r) {
    const V3 m = a - c;
    const double A = dot(d, d), B = dot(m, d), C = dot(m, m) - r * r;
    if (C <= 0) return 0;  // (starts inside)
    if (B > 0 || A < 1e-18) return -1;
    const double disc = B * B - A * C;
    if (disc < 0) return -1;
    return (-B - std::sqrt(disc)) / A;
}
// a ray a + s d against the round side of a capsule (segment p q, radius r; the ends are raySphere's): first s, or -1
double rayCylinder(V3 a, V3 d, V3 p, V3 q, double r) {
    const V3 ax = q - p, m = a - p;
    const double axl2 = dot(ax, ax);
    if (axl2 < 1e-18) return -1;
    const double md = dot(m, ax), nd = dot(d, ax);
    const V3 mp = m - ax * (md / axl2), dp = d - ax * (nd / axl2);  // (across the axis)
    const double A = dot(dp, dp), B = dot(mp, dp), C = dot(mp, mp) - r * r;
    double s;
    if (C <= 0) s = 0;
    else {
        if (A < 1e-18 || B > 0) return -1;
        const double disc = B * B - A * C;
        if (disc < 0) return -1;
        s = (-B - std::sqrt(disc)) / A;
    }
    const double along = (md + s * nd) / axl2;  // (where on the edge)
    return along >= 0 && along <= 1 ? s : -1;
}
// segment a + s d (s 0..sMax) against one triangle (both sides), radius r (0: a ray; else a sphere swept along it:
// the face pushed out by r, its edges as capsules, its corners as spheres). The first s and the normal at the hit
bool segTri(V3 a, V3 d, const float* t, double r, double sMax, double& s, V3& n) {
    const V3 v0{t[0], t[1], t[2]}, v1{t[3], t[4], t[5]}, v2{t[6], t[7], t[8]};
    const V3 e1 = v1 - v0, e2 = v2 - v0;
    V3 nn = cross(e1, e2);
    const double nl = len(nn);
    if (nl < 1e-12) return false;
    nn = nn * (1.0 / nl);
    if (dot(nn, d) > 0) nn = nn * -1.0;  // (facing the segment)
    bool found = false;
    // the plain face (Moller-Trumbore)
    const V3 pv = cross(d, e2);
    const double det = dot(e1, pv);
    if (std::fabs(det) > 1e-12) {
        const double inv = 1.0 / det;
        const V3 tv = a - v0;
        const double u = dot(tv, pv) * inv;
        if (u >= 0 && u <= 1) {
            const V3 qv = cross(tv, e1);
            const double v = dot(d, qv) * inv;
            if (v >= 0 && u + v <= 1) {
                const double hs = dot(e2, qv) * inv;
                if (hs >= 0 && hs <= sMax) s = hs, found = true;
            }
        }
    }
    if (found) n = nn;
    if (r > 0) {
        if (len(closestOnTri(a, v0, v1, v2) - a) <= r) {  // (starts touching it)
            s = 0, n = nn;
            return true;
        }
        const double dn = dot(d, nn);
        const double h0 = dot(a - v0, nn);  // the start's height over the face
        if (dn < -1e-12 && h0 > r) {        // the face pushed out by r
            const double hs = (r - h0) / dn;
            if (hs >= 0 && hs <= sMax && (!found || hs < s)) {
                const V3 c = a + d * hs;
                if (len(closestOnTri(c, v0, v1, v2) - c) <= r * 1.001) s = hs, n = nn, found = true;
            }
        }
        const V3 vs[3] = {v0, v1, v2};
        for (int k = 0; k < 3; k++) {  // the edges and corners
            const V3 p = vs[k], q = vs[(k + 1) % 3];
            for (int e = 0; e < 2; e++) {
                const double hs = e == 0 ? rayCylinder(a, d, p, q, r) : raySphere(a, d, p, r);
                if (hs < 0 || hs > sMax || (found && hs >= s)) continue;
                const V3 c = a + d * hs, cp = closestOnTri(c, v0, v1, v2);
                const V3 away = c - cp;
                const double al = len(away);
                s = hs, n = al > 1e-9 ? away * (1.0 / al) : nn, found = true;
            }
        }
    }
    return found;
}
// the tree against segment a + s d, s up to sMax (shrinks to the nearest hit)
bool treeSweep(const Tree& t, V3 a, V3 d, double r, double& sMax, V3& n) {
    if (t.nodes.empty()) return false;
    bool hit = false;
    int stack[96], sp = 0;
    stack[sp++] = 0;
    while (sp) {
        const Node& nd = t.nodes[size_t(stack[--sp])];
        if (!segBox(a, d, nd.lo, nd.hi, r, sMax)) continue;
        if (nd.left < 0) {
            for (int i = nd.first; i < nd.first + nd.count; i++) {
                double s;
                V3 nn;
                if (segTri(a, d, t.tri(t.order[size_t(i)]), r, sMax, s, nn)) sMax = s, n = nn, hit = true;
            }
        } else if (sp + 2 <= 96) {
            stack[sp++] = nd.left, stack[sp++] = nd.right;
        }
    }
    return hit;
}

// the solid placed models, world placement + their trees (rebuilt when the placed models change or, once a second,
// when a model file was read again)
struct Solid {
    int id = 0;
    std::shared_ptr<Tree> tree;
    double rot[9];   // model -> world rotation (row major), scale apart
    double scale = 1;
    V3 pos;
    float lo[3], hi[3];  // world box (round the model's tree box)
};
std::vector<Solid> s_solids;
int s_ignored = 0;  // (setIgnored)
unsigned s_gen = 0;
std::chrono::steady_clock::time_point s_checked{};
std::map<const std::vector<float>*, std::shared_ptr<Tree>> s_trees;
unsigned long long s_tests = 0, s_hits = 0;

void refresh() {
    const auto now = std::chrono::steady_clock::now();
    const unsigned gen = pmodels::generation();
    if (gen == s_gen && now - s_checked < std::chrono::seconds(1)) return;
    s_checked = now;
    std::vector<pmodels::Instance> list = pmodels::instances();
    std::vector<Solid> out;
    std::map<const std::vector<float>*, std::shared_ptr<Tree>> trees;
    bool changed = gen != s_gen;
    for (const pmodels::Instance& in : list) {
        if (!in.solid) continue;
        std::shared_ptr<const std::vector<float>> tris = wmodels::collision(in.model);
        if (!tris || tris->size() < 9) continue;
        std::shared_ptr<Tree>& tr = trees[tris.get()];
        if (!tr) {
            if (const auto f = s_trees.find(tris.get()); f != s_trees.end() && f->second->tris == tris) tr = f->second;
            else tr = makeTree(tris), changed = true;
        }
        Solid s;
        s.id = in.id, s.tree = tr;
        // m = rotation x scale (uniform): the scale is the length of a column
        s.scale = std::sqrt(double(in.m[0]) * in.m[0] + double(in.m[3]) * in.m[3] + double(in.m[6]) * in.m[6]);
        if (!(s.scale > 1e-6)) continue;
        for (int i = 0; i < 9; i++) s.rot[i] = in.m[i] / s.scale;
        s.pos = {in.pos[0], in.pos[1], in.pos[2]};
        const Node& root = tr->nodes.front();  // (the world box: the 8 corners of the model box)
        for (int k = 0; k < 3; k++) s.lo[k] = 1e30f, s.hi[k] = -1e30f;
        for (int c = 0; c < 8; c++) {
            const double v[3] = {c & 1 ? root.hi[0] : root.lo[0], c & 2 ? root.hi[1] : root.lo[1], c & 4 ? root.hi[2] : root.lo[2]};
            const double w[3] = {s.pos.x, s.pos.y, s.pos.z};
            for (int k = 0; k < 3; k++) {
                const double x = w[k] + s.scale * (s.rot[k * 3] * v[0] + s.rot[k * 3 + 1] * v[1] + s.rot[k * 3 + 2] * v[2]);
                s.lo[k] = std::min(s.lo[k], float(x)), s.hi[k] = std::max(s.hi[k], float(x));
            }
        }
        out.push_back(std::move(s));
    }
    if (out.size() != s_solids.size()) changed = true;
    s_trees = std::move(trees);
    s_solids = std::move(out);
    if (gen != s_gen) s_tests = s_hits = 0;
    s_gen = gen;
    if (changed) logf("models", "collision: %zu solid placed model(s), %zu mesh(es)", s_solids.size(), s_trees.size());
}

// world -> model space for one solid
V3 toModel(const Solid& s, V3 w) {
    const V3 d = w - s.pos;
    return V3{s.rot[0] * d.x + s.rot[3] * d.y + s.rot[6] * d.z, s.rot[1] * d.x + s.rot[4] * d.y + s.rot[7] * d.z,
              s.rot[2] * d.x + s.rot[5] * d.y + s.rot[8] * d.z} *
           (1.0 / s.scale);
}
V3 dirToWorld(const Solid& s, V3 m) {
    return {s.rot[0] * m.x + s.rot[1] * m.y + s.rot[2] * m.z, s.rot[3] * m.x + s.rot[4] * m.y + s.rot[5] * m.z,
            s.rot[6] * m.x + s.rot[7] * m.y + s.rot[8] * m.z};
}
}  // namespace

bool sweep(const float p0[3], const float dir[3], double length, double radius, double before, Hit& out) {
    refresh();
    if (s_solids.empty() || !(length > 0) || !std::isfinite(length)) return false;
    const V3 a{p0[0], p0[1], p0[2]};
    V3 d{dir[0], dir[1], dir[2]};
    if (!std::isfinite(a.x + a.y + a.z + d.x + d.y + d.z)) return false;
    const double dl = len(d);
    if (dl < 1e-9) return false;
    d = d * (1.0 / dl);
    const double r = std::isfinite(radius) && radius > 0 ? radius : 0;
    double best = std::min(length, std::isfinite(before) ? before : length);
    const V3 seg = d * best;
    bool hit = false;
    s_tests++;
    for (const Solid& s : s_solids) {
        if (!segBox(a, seg, s.lo, s.hi, r, 1.0)) continue;
        // model space: a' + s' d', s' 0..1 over the remaining distance (best)
        const V3 ma = toModel(s, a), mb = toModel(s, a + d * best);
        double sMax = 1.0;
        V3 n;
        if (!treeSweep(*s.tree, ma, mb - ma, r / s.scale, sMax, n)) continue;
        best *= sMax;  // (s' is the same fraction in the world: one uniform scale)
        const V3 wn = dirToWorld(s, n);
        const double wl = len(wn);
        const V3 nw = wl > 1e-9 ? wn * (1.0 / wl) : V3{0, 1, 0};
        const V3 c = a + d * best - nw * r;  // (the contact point: the sweep's sphere touches the face here)
        out.dist = best, out.id = s.id;
        out.point[0] = float(c.x), out.point[1] = float(c.y), out.point[2] = float(c.z);
        out.normal[0] = float(nw.x), out.normal[1] = float(nw.y), out.normal[2] = float(nw.z);
        hit = true;
    }
    if (hit) s_hits++;
    return hit;
}

void setIgnored(int id) { s_ignored = id; }
int ignored() { return s_ignored; }

bool groundAt(double x, double z, double& y, float normal[3]) {
    refresh();
    if (s_solids.empty() || s_ignored == kIgnoreAll || !std::isfinite(x) || !std::isfinite(z)) return false;
    bool found = false;
    for (const Solid& s : s_solids) {
        if (s.id == s_ignored) continue;
        if (x < s.lo[0] || x > s.hi[0] || z < s.lo[2] || z > s.hi[2]) continue;
        // straight down through the whole model box
        const V3 top{x, double(s.hi[1]) + 1.0, z}, bottom{x, double(s.lo[1]) - 1.0, z};
        const V3 ma = toModel(s, top), mb = toModel(s, bottom);
        double sMax = 1.0;
        V3 n;
        if (!treeSweep(*s.tree, ma, mb - ma, 0, sMax, n)) continue;
        const V3 wn = dirToWorld(s, n);
        const double wl = len(wn);
        if (wl < 1e-9 || wn.y / wl < 0.3) continue;  // (a wall or an underside: not ground)
        const double hy = top.y + (bottom.y - top.y) * sMax;
        if (!found || hy > y) {
            y = hy, found = true;
            normal[0] = float(wn.x / wl), normal[1] = float(wn.y / wl), normal[2] = float(wn.z / wl);
        }
    }
    return found;
}

void counts(unsigned long long& tests, unsigned long long& hits) { tests = s_tests, hits = s_hits; }
}  // namespace rt::mcoll

namespace rt {
// CollisionSweep 0x7FCACD0C (start r3, unit dir r4, flags r5, hit record r6 (0x60 bytes), categories r7 / r8, ignored
// objects r9 / r10, length f1, radius f2) -> r3 1 on a hit. The game's own test first; then, when it asked for the world
// shapes (flags & 0xC), the solid placed models and the sprite trees' trunks: a hit nearer than the game's (+0x40 distance) replaces the record as a
// terrain hit (COLLISION.md "Hit record"); then a custom level's water plane (surface 4). Thread: game.
void hle_CollisionSweep(Ctx& c) {
    const u32 start = c.r[3], dir = c.r[4], flags = c.r[5], out = c.r[6];
    const double length = c.f[1], radius = c.f[2];
    gfn::CollisionSweep_orig(c);
    if (!(flags & 0xC)) return;
    // (main memory, or the locked cache: laser bolts run there, LaserBoltsUpdate? copies them in, so a bolt's start,
    // direction and hit record are 0xE000xxxx addresses; 2026-12-10, they were skipped and never splashed)
    const auto ok = [](u32 p) {
        return (p >= 0x7E000000u && p < kGuestRamEnd) || (p >= kLockedCache && p + 0x60 <= kLockedCache + kLockedCacheSize);
    };
    if (!ok(start) || !ok(dir) || !ok(out)) return;
    float p0[3], d[3];
    for (u32 k = 0; k < 3; k++) p0[k] = bflt(rd32(start + 4 * k)), d[k] = bflt(rd32(dir + 4 * k));
    bool hit = (c.r[3] & 0xFF) != 0;
    double before = hit ? double(bflt(rd32(out + 0x40))) : length;
    // a world-shape hit record (kind 1, as the heightmap's own): surface 3 ground, 4 water
    // (centre: the sweep sphere's centre at the hit, +0x0C, as HeightTerrainSweep? 7FCB30BC writes it; 0 = the point)
    const auto record = [&](const float point[3], const float normal[3], double dist, u32 surface, const float* centre) {
        for (u32 k = 0; k < 3; k++) {
            const u32 p = fbits(point[k]), n = fbits(normal[k]);
            wr32(out + 0x00 + 4 * k, p), wr32(out + 0x0C + 4 * k, centre ? fbits(centre[k]) : p), wr32(out + 0x18 + 4 * k, p);
            wr32(out + 0x24 + 4 * k, n), wr32(out + 0x30 + 4 * k, n);
        }
        wr32(out + 0x3C, fbits(float(length > 0 ? dist / length : 0)));
        wr32(out + 0x40, fbits(float(dist)));
        wr32(out + 0x44, 0), wr32(out + 0x48, 0);
        wr32(out + 0x4C, surface);
        wr32(out + 0x50, 1);                  // kind: a world shape (the terrain)
        wr32(out + 0x54, 0);
        wr32(out + 0x58, rd32(GA(0x7FDF4C00u)));  // the world dummy's handle (CollisionSetWorldOwner? 0x7FCA75B4; -1: none)
        wr32(out + 0x5C, 0);
        hit = true, before = dist;
    };
    mcoll::Hit h;
    int modelId = 0;  // (the record holds this placed model's hit: model_damage.cpp, for the shot's Damage)
    if (mcoll::sweep(p0, d, length, radius, before, h)) record(h.point, h.normal, h.dist, 3, nullptr), modelId = h.id;
    // sprite trees' trunks (trees.cpp: upright cylinders; 2026-12-15 "trunk only"), as ground too
    double td;
    float tp[3], tn[3];
    if (trees::trunkSweep(p0, d, radius, before, td, tp, tn)) record(tp, tn, td, 3, nullptr), modelId = 0;
    // placeable shields (shield_fx.cpp: SOLID domes / walls), as ground too
    if (shield::sweep(p0, d, radius, before, td, tp, tn)) record(tp, tn, td, 3, nullptr), modelId = 0;
    // A custom level's water plane (W3, 2026-12-10), as the heightmap's own water test (HeightTerrainRay?
    // 7FCAFCEC / HeightTerrainSweep? 7FCB30BC, flags & 8: the plane raised by the radius): only going down and from
    // above it; surface 4, normal straight up. Shots then splash
    // (WorldHitEffect? 7FCEF914: surface 4 -> WaterSplash? 7FCEEF9C), as on the originals' water
    double wy;
    if ((flags & 8) && d[1] < -1e-6f && terrain::waterFloor(wy)) {
        const double top = wy + radius;
        if (p0[1] >= top) {
            const double dist = (double(p0[1]) - top) / -double(d[1]);
            if (dist <= before) {
                const float point[3] = {float(p0[0] + d[0] * dist), float(wy), float(p0[2] + d[2] * dist)};
                const float centre[3] = {point[0], float(top), point[2]};
                constexpr float kUp[3] = {0.f, 1.f, 0.f};
                record(point, kUp, dist, 4, centre), modelId = 0;
            }
        }
    }
    if (modelId) mdamage::noteHit(out, h.point, modelId);
    if (hit) c.r[3] = 1;
}

// GroundHeightAt 0x7FCB4280 (x f1, z f2, ground height out r3, floor out r4 (the ground, or the water inside its spans),
// ground normal out r5 (or 0), floor normal out r6 (or 0)) -> r3 1, or 0 with nothing written when the level has no
// heightmap ([0x7FDF5E60] 0). A solid placed model's roof higher than the heightmap there takes its place. A custom
// level's water plane (terrain::waterFloor, W2) is a floor like the originals' water: it raises the floor output only,
// level (normal straight up), so crafts skim it (CraftGroundHeight 7FC33714 takes the higher of the two) and walkers
// keep walking on the bed.
void hle_GroundHeightAt(Ctx& c) {
    const double x = c.f[1], z = c.f[2];
    const u32 outGround = c.r[3], outFloor = c.r[4], outNormal = c.r[5], outFloorNormal = c.r[6];
    gfn::GroundHeightAt_orig(c);
    if ((c.r[3] & 0xFF) == 0) return;
    constexpr u32 kGuestLo = 0x7E000000u;
    const auto ok = [&](u32 p) { return p >= kGuestLo && p < kGuestRamEnd; };
    const auto raise = [&](u32 out, u32 outN, double y, const float* n) {
        if (!ok(out) || !(y > double(bflt(rd32(out))))) return;
        wr32(out, fbits(float(y)));
        if (ok(outN))
            for (u32 k = 0; k < 3; k++) wr32(outN + 4 * k, fbits(n[k]));
    };
    double y;
    float n[3];
    if (mcoll::groundAt(x, z, y, n)) raise(outGround, outNormal, y, n), raise(outFloor, outFloorNormal, y, n);
    if (terrain::waterFloor(y)) {
        constexpr float kUp[3] = {0.f, 1.f, 0.f};
        raise(outFloor, outFloorNormal, y, kUp);
    }
}
}  // namespace rt

namespace rt {
// HeightTerrainRayWalk? 7FCAF724 (one heightmap r3, ray r4: start +0, length vector +0xC; hit record r5): steps the
// ray from cell to cell while its distance is short of the end. A ray with a NaN or infinite number never gets there
// (2026-12-18, 4.j3: an AI object's NaN speed hung the game in its move sweep): such a ray hits nothing.
void hle_HeightTerrainRayWalk(Ctx& c) {
    const u32 ray = c.r[4];
    bool finite = guestPtr(ray);
    for (u32 k = 0; finite && k < 6; k++) finite = std::isfinite(pkf(ray + 4 * k));
    if (finite) {
        gfn::HeightTerrainRayWalk_orig(c);
        return;
    }
    static int s_told = 0;
    if (s_told < 8)
        s_told++, logf("collide", "a terrain ray with a NaN / infinite number (start %g %g %g, vector %g %g %g; lr %08X): no hit",
                       ray ? pkf(ray) : 0.f, ray ? pkf(ray + 4) : 0.f, ray ? pkf(ray + 8) : 0.f, ray ? pkf(ray + 12) : 0.f,
                       ray ? pkf(ray + 16) : 0.f, ray ? pkf(ray + 20) : 0.f, c.lr);
    c.r[3] = 0;
}
}  // namespace rt
