// Game-native models made from our own meshes: see native_model.h.
#include "native_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rt::native {
namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

constexpr size_t kHeader = 0x34;    // the _ge header (one node, one mesh: nothing after +0x34 belongs to it)
constexpr size_t kPacket = 0x2C;    // {0x0000FFFF, flags, 0, 0, pos, nrm, colours, uvs, bounds, display list, its size}
// MeshVtxFormatSetup? 7FD28640: bits 0-1 / 6-10 position type / frac, 2-3 / 11-15 normal, 4-5 / 16-20 uv
// (types 0 s8, 1 s16, 2 f32). f32 positions, s8 normals frac 6, s16 uvs frac 8 (RebelsymbolPause's word)
constexpr u32 kVtxFormat = 2u | (0u << 2) | (1u << 4) | (6u << 11) | (8u << 16);
// packet vertex flags: 16-bit position / normal / uv indices, has uvs
constexpr u32 kPos16 = 0x10000, kNrm16 = 0x20000, kUv16 = 0x80000, kHasUv = 0x80000000u;
constexpr u8 kTriangles = 0x90;     // GX_DRAW_TRIANGLES | vertex format 0
constexpr size_t kChunkTris = 21000;  // triangles a draw (its vertex count is 16 bits)

void put32(std::vector<u8>& b, size_t at, u32 v) { b[at] = u8(v >> 24), b[at + 1] = u8(v >> 16), b[at + 2] = u8(v >> 8), b[at + 3] = u8(v); }
void push16(std::vector<u8>& b, u32 v) { b.push_back(u8(v >> 8)), b.push_back(u8(v)); }
void push32(std::vector<u8>& b, u32 v) { push16(b, v >> 16), push16(b, v & 0xFFFF); }
void pushF(std::vector<u8>& b, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    push32(b, v);
}
void align(std::vector<u8>& b, size_t n = 32) { b.resize((b.size() + n - 1) / n * n, 0); }

struct Box {
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    void add(const float* v) {
        for (int i = 0; i < 3; i++) mn[i] = std::min(mn[i], v[i]), mx[i] = std::max(mx[i], v[i]);
    }
    float centre(int i) const { return (mn[i] + mx[i]) * 0.5f; }
    float half(int i) const { return (mx[i] - mn[i]) * 0.5f; }
};
float radius(const Box& b, const std::vector<const std::vector<float>*>& lists) {
    float r2 = 0;
    for (const auto* l : lists)
        for (size_t i = 0; i + 2 < l->size(); i += 3) {
            const float dx = (*l)[i] - b.centre(0), dy = (*l)[i + 1] - b.centre(1), dz = (*l)[i + 2] - b.centre(2);
            r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
        }
    return std::sqrt(r2);
}
// sphere then box (MeshCullTest?: the box's centre is moved, its axes turned)
void pushBounds(std::vector<u8>& b, const Box& box, float r) {
    for (int i = 0; i < 3; i++) pushF(b, box.centre(i));
    pushF(b, r);
    for (int i = 0; i < 3; i++) pushF(b, box.centre(i));
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 3; i++) pushF(b, i == a ? box.half(a) : 0.f);
}
}  // namespace

bool buildGe(const std::vector<u8>& templateGe, const std::vector<Part>& parts, std::vector<u8>& out, std::string& why) {
    if (templateGe.size() < kHeader) return why = "the template model's geometry is too short", false;
    if (parts.empty()) return why = "no triangles", false;
    for (const Part& p : parts) {
        const size_t nv = p.pos.size() / 3;
        if (nv > 0xFFFF) return why = "more than 65535 vertices in one material", false;
        if (p.nrm.size() != p.pos.size()) return why = "a part without one normal a vertex", false;
        if (!p.uv.empty() && p.uv.size() != nv * 2) return why = "a part without one uv a vertex", false;
        for (const float t : p.uv)
            if (!(std::fabs(t) <= 127.f)) return why = "uvs outside -127..127", false;
        for (const u32 i : p.idx)
            if (i >= nv) return why = "an index past its vertices", false;
    }
    std::vector<u8> b(templateGe.begin(), templateGe.begin() + kHeader);
    align(b);
    std::vector<u32> packets;
    Box all;
    for (const Part& p : parts) {
        const size_t nv = p.pos.size() / 3;
        const bool uv = !p.uv.empty();
        Box box;
        for (size_t i = 0; i < nv; i++) box.add(&p.pos[i * 3]), all.add(&p.pos[i * 3]);
        const size_t at = b.size();
        packets.push_back(u32(at));
        b.resize(at + kPacket, 0);
        const u32 boundsAt = u32(b.size());
        pushBounds(b, box, radius(box, {&p.pos}));
        align(b);
        // display list: triangles by 16-bit indices (position, normal, uv: the same vertex)
        const u32 dlAt = u32(b.size());
        const size_t tris = p.idx.size() / 3;
        for (size_t t0 = 0; t0 < tris; t0 += kChunkTris) {
            const size_t n = std::min(kChunkTris, tris - t0);
            b.push_back(kTriangles);
            push16(b, u32(n * 3));
            for (size_t k = t0 * 3; k < (t0 + n) * 3; k++) {
                push16(b, p.idx[k]), push16(b, p.idx[k]);
                if (uv) push16(b, p.idx[k]);
            }
        }
        align(b);
        const u32 dlSize = u32(b.size()) - dlAt;
        const u32 posAt = u32(b.size());
        for (const float f : p.pos) pushF(b, f);
        align(b);
        const u32 nrmAt = u32(b.size());
        for (const float f : p.nrm) b.push_back(u8(std::int8_t(std::clamp(std::lround(f * 64.f), -64L, 64L))));
        align(b);
        u32 uvAt = 0;
        if (uv) {
            uvAt = u32(b.size());
            for (const float f : p.uv) push16(b, u16(std::int16_t(std::lround(f * 256.f))));
            align(b);
        }
        const u32 words[11] = {0x0000FFFFu, kPos16 | kNrm16 | (uv ? kUv16 | kHasUv : 0u), 0, 0, posAt, nrmAt, 0, uvAt, boundsAt, dlAt, dlSize};
        for (int w = 0; w < 11; w++) put32(b, at + size_t(w) * 4, words[w]);
    }
    // render list {next, first group, count (byte +0xB), vertex format words}; groups {next, u16 material, u16 0,
    // first entry} each with one entry {next, packet, u16 mesh, u16 node}
    const u32 listAt = u32(b.size());
    push32(b, 0), push32(b, listAt + 16), push32(b, 1), push32(b, kVtxFormat);
    for (size_t i = 0; i < parts.size(); i++) {
        const u32 g = u32(b.size());
        push32(b, i + 1 < parts.size() ? g + 24 : 0);
        push16(b, parts[i].material), push16(b, 0);
        push32(b, g + 12);
        push32(b, 0), push32(b, packets[i]), push32(b, 0);
    }
    std::vector<const std::vector<float>*> lists;
    for (const Part& p : parts) lists.push_back(&p.pos);
    const float r = radius(all, lists);
    const u32 sphereAt = u32(b.size());
    for (int i = 0; i < 3; i++) pushF(b, all.centre(i));
    pushF(b, r);
    const u32 boxAt = u32(b.size());
    for (int i = 0; i < 3; i++) pushF(b, all.centre(i));
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 3; i++) pushF(b, i == a ? all.half(a) : 0.f);
    const u32 aabbAt = u32(b.size());
    for (int i = 0; i < 3; i++) pushF(b, all.mn[i]);
    for (int i = 0; i < 3; i++) pushF(b, all.mx[i]);
    align(b);
    // header: +4 opaque list, +8 no translucent one, +0xC none, +0x10 sphere, +0x14 box, +0x18 aabb
    put32(b, 0x04, listAt), put32(b, 0x08, 0), put32(b, 0x0C, 0);
    put32(b, 0x10, sphereAt), put32(b, 0x14, boxAt), put32(b, 0x18, aabbAt);
    out = std::move(b);
    return true;
}

}  // namespace rt::native
