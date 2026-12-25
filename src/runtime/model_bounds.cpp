// A model's box from its "_ge" geometry on the disc (model_bounds.h). The format, as tools\modelviewer\
// r2_export_models.py reads it (FINDINGS.md there, 2026-11-28):
//   _ge +4 / +8: two render lists (opaque, transparent), each a chain of material groups {next, u16 material, entries}
//   (the list's first group at its +4), each entry {next, packet, u16 mesh, u16 node}. A packet: +4 vertex flags,
//   +16 positions, +32 bounds (+12 radius, +16 centre), +36 display list, +40 its size. The display list is plain GX
//   (0x80 quads .. 0xB8, a u16 count, then indexed vertices: the position index first, 2 bytes with flag 0x10000,
//   else 1; then the normal (3 with flag 0x10000000; 2 bytes each with 0x20000), then the uv with 0x80000000 (2 bytes
//   with 0x80000)). Positions are floats or s16 fixed point (0..14 fraction bits): the one whose box fits the packet's
//   bounds is picked. Vertices are in model space already.
#include "model_bounds.h"
#include "level_assets.h"
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace rt::modelbounds {
namespace {

std::mutex s_mu;
struct Read {
    bool found = false;
    Box box;
    std::vector<std::array<float, 3>> points;  // (hullPoints: at most kMaxPoints)
};
constexpr size_t kMaxPoints = 1024;
std::map<std::string, Read> s_cache;  // lower-case name -> what was read

std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}
u32 be32(const std::vector<u8>& b, u32 o) { return o + 4 <= b.size() ? (u32(b[o]) << 24) | (u32(b[o + 1]) << 16) | (u32(b[o + 2]) << 8) | b[o + 3] : 0; }
u32 be16(const std::vector<u8>& b, u32 o) { return o + 2 <= b.size() ? (u32(b[o]) << 8) | b[o + 1] : 0; }
float bef(const std::vector<u8>& b, u32 o) {
    const u32 v = be32(b, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

// the packets of both render lists
std::vector<u32> packets(const std::vector<u8>& ge) {
    std::vector<u32> out;
    for (const u32 root : {be32(ge, 4), be32(ge, 8)}) {
        if (!root || root + 8 > ge.size()) continue;
        u32 g = be32(ge, root + 4);
        for (int ng = 0; g && g + 12 <= ge.size() && ng < 4096; ng++) {
            u32 e = be32(ge, g + 8);
            for (int ne = 0; e && e + 12 <= ge.size() && ne < 4096; ne++) {
                out.push_back(be32(ge, e + 4));
                e = be32(ge, e);
            }
            g = be32(ge, g);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// the highest position index a packet's display list uses (-1: none, or a list it can't read)
long maxPosIndex(const std::vector<u8>& ge, u32 pk) {
    const u32 flags = be32(ge, pk + 4), dl = be32(ge, pk + 36), dls = be32(ge, pk + 40);
    if (u64(dl) + dls > ge.size()) return -1;
    const u32 posSize = flags & 0x10000 ? 2 : 1, nrmSize = flags & 0x20000 ? 2 : 1;
    u32 stride = posSize + nrmSize * (flags & 0x10000000 ? 3 : 1);
    if (flags & 0x80000000) stride += flags & 0x80000 ? 2 : 1;
    long top = -1;
    u32 p = dl;
    const u32 end = dl + dls;
    while (p + 3 <= end) {
        const u8 op = ge[p];
        if (op == 0) {
            p++;
            continue;
        }
        const u8 prim = op & 0xF8;
        if (prim < 0x80 || prim > 0xB8 || prim == 0x88) return -1;  // (quads, tris, strips, fans, lines ...)
        const u32 n = be16(ge, p + 1);
        p += 3;
        if (u64(p) + u64(n) * stride > end) return -1;
        for (u32 i = 0; i < n; i++) {
            const u32 q = p + i * stride;
            top = std::max(top, long(posSize == 2 ? be16(ge, q) : ge[q]));
        }
        p += n * stride;
    }
    return top;
}

// a position of a packet in format kind (-1 floats, 0..14 s16 with that many fraction bits)
float posAt(const std::vector<u8>& ge, u32 pos, int kind, u32 i, int k) {
    return kind < 0 ? bef(ge, pos + i * 12 + 4 * u32(k)) : float(int16_t(be16(ge, pos + i * 6 + 2 * u32(k)))) / float(1 << kind);
}
// a packet's positions 0..n-1 in the format that fits its bounds: their box and that format (false: none fits)
bool packetBox(const std::vector<u8>& ge, u32 pk, u32 n, Box& out, int& outKind) {
    const u32 pos = be32(ge, pk + 16), bb = be32(ge, pk + 32);
    const bool hasCentre = u64(bb) + 28 <= ge.size(), hasRadius = u64(bb) + 16 <= ge.size();
    const float centre[3] = {hasCentre ? bef(ge, bb + 16) : 0.f, hasCentre ? bef(ge, bb + 20) : 0.f, hasCentre ? bef(ge, bb + 24) : 0.f};
    const float radius = hasRadius ? bef(ge, bb + 12) : 0.f;
    double bestScore = 1e30;
    Box best;
    // kind -1: floats; 0..14: s16 with that many fraction bits
    for (int kind = -1; kind <= 14; kind++) {
        const u32 size = kind < 0 ? 12 : 6;
        if (u64(pos) + u64(n) * size > ge.size()) continue;
        Box b;
        bool ok = true;
        for (u32 i = 0; i < n && ok; i++)
            for (int k = 0; k < 3; k++) {
                const float v = posAt(ge, pos, kind, i, k);
                if (!std::isfinite(v) || std::fabs(v) > 1e6f) {
                    ok = false;
                    break;
                }
                if (i == 0) b.mn[k] = b.mx[k] = v;
                else b.mn[k] = std::min(b.mn[k], v), b.mx[k] = std::max(b.mx[k], v);
            }
        if (!ok) continue;
        double ext = 0;
        for (int k = 0; k < 3; k++) ext = std::max(ext, double(b.mx[k]) - b.mn[k]);
        if (ext <= 0) ext = 1e-6;
        double score;
        if (!hasCentre) {
            score = kind < 0 ? 0 : 1;
        } else {
            score = 0;
            for (int k = 0; k < 3; k++) score += std::fabs((double(b.mn[k]) + b.mx[k]) / 2 - centre[k]);
            score /= ext;
            if (radius > 0) {
                score += std::fabs(ext / 2 - radius) / std::max(double(radius), ext) * 0.5;
                if (ext / 2 > radius * 2.2 + 0.01) score += 10;  // (bigger than its bounding sphere: the wrong format)
            }
        }
        if (score < bestScore) bestScore = score, best = b, outKind = kind;
    }
    if (bestScore > 0.35) return false;  // (no format fits: rare, mostly skinned parts)
    out = best;
    return true;
}

bool read(const std::string& model, Box& out, std::vector<std::array<float, 3>>& points, bool& retry) {
    retry = false;
    if (!assets::indexReady()) {
        assets::startIndex();
        retry = true;
        return false;
    }
    for (const assets::ModelRef& m : assets::models(model)) {
        const std::vector<u8> ge = assets::partFile(m.level, m.part, m.folder + "/" + m.name + "_ge");
        if (ge.size() < 12) continue;
        bool any = false;
        for (const u32 pk : packets(ge)) {
            if (u64(pk) + 44 > ge.size()) continue;
            const long top = maxPosIndex(ge, pk);
            Box b;
            int kind = -1;
            if (top < 0 || !packetBox(ge, pk, u32(top) + 1, b, kind)) continue;
            for (u32 i = 0; i <= u32(top); i++)
                points.push_back({posAt(ge, be32(ge, pk + 16), kind, i, 0), posAt(ge, be32(ge, pk + 16), kind, i, 1),
                                  posAt(ge, be32(ge, pk + 16), kind, i, 2)});
            for (int k = 0; k < 3; k++)
                out.mn[k] = any ? std::min(out.mn[k], b.mn[k]) : b.mn[k], out.mx[k] = any ? std::max(out.mx[k], b.mx[k]) : b.mx[k];
            any = true;
        }
        if (any) {
            if (points.size() > kMaxPoints) {  // (spread evenly over the list)
                std::vector<std::array<float, 3>> kept;
                for (size_t k = 0; k < kMaxPoints; k++) kept.push_back(points[k * points.size() / kMaxPoints]);
                points.swap(kept);
            }
            logf("bounds", "model %s (l%02d/%02d %s): box %.1f %.1f %.1f .. %.1f %.1f %.1f", model.c_str(), m.level, m.part, m.folder.c_str(),
                 out.mn[0], out.mn[1], out.mn[2], out.mx[0], out.mx[1], out.mx[2]);
            return true;
        }
    }
    logf("bounds", "model %s: no geometry found on the disc", model.c_str());
    return false;
}

}  // namespace

namespace {
// the cached read of a model (read once: a failure too, unless the disc index wasn't ready yet)
bool cached(const std::string& model, const std::function<void(const Read&)>& use) {
    if (model.empty()) return false;
    const std::string key = lower(model);
    {
        std::lock_guard lk(s_mu);
        if (const auto it = s_cache.find(key); it != s_cache.end()) {
            if (it->second.found) use(it->second);
            return it->second.found;
        }
    }
    Read r;
    bool retry = false;
    r.found = read(model, r.box, r.points, retry);
    if (r.found) use(r);
    const bool found = r.found;
    if (!retry) {
        std::lock_guard lk(s_mu);
        s_cache[key] = std::move(r);
    }
    return found;
}
}  // namespace

bool localBox(const std::string& model, Box& out) {
    return cached(model, [&](const Read& r) { out = r.box; });
}
bool hullPoints(const std::string& model, std::vector<std::array<float, 3>>& out) {
    return cached(model, [&](const Read& r) { out = r.points; });
}

}  // namespace rt::modelbounds
