// Destroyable missiles: see shoot_down.h (API\research\shootable-missiles\NOTES.md).
#include "shoot_down.h"
#include "control.h"
#include "effects.h"
#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace rt::shootdown {
namespace {
// A missile / torpedo (WPNHomingClusterMissile+ family, all 4 missile classes and the torpedoes) record
constexpr u32 kHandle = 0x14;  // its own handle
constexpr u32 kVt = 0x80;      // vtable (vt +0x0C Update)
constexpr u32 kPos = 0xA8;     // vec3: position (its matrix +0x84 row 3)
constexpr u32 kDamage = 0xE0;  // s32: what its hit does
constexpr u32 kHold = 0xE8;    // u8: set -> its Update only feeds the trail (no steering, moving or hit ray); WPNMissile+::SetHold? 7FC7092C
constexpr u32 kMissileUpdate = 0x7FC706F8u;  // WPNHomingClusterMissile+::Update (the hold and damage fields are its)
// A laser bolt (bolt_end.cpp's table, BOLT-END.md)
constexpr u32 kBoltDamage = 0x00;  // s16
constexpr u32 kBoltFlags = 0x02;   // u8: 0x02 hit
constexpr u32 kBoltOwner = 0x08;
constexpr u32 kBoltPos = 0x1C;
constexpr u32 kBoltLength = 0x44;  // f32: the streak's length
constexpr u32 kBoltShrink = 0x6C;  // f32: taken off the length each frame after a hit (the game's own shrink)
constexpr u8 kBoltHit = 0x02;
constexpr size_t kMax = 256;

struct Missile {
    u32 obj = 0, handle = 0, vt = 0, owner = 0;
    double hp = 1, radius = kDefaultRadius;
    std::string effect;
    bool down = false;  // shot down: explodes and goes next frame
};
std::vector<Missile> s_list;  // (game thread only: launches, bolt updates and frame all run on it)

bool alive(const Missile& m) {
    return guestPtr(m.obj) && pk32(m.obj + kHandle) == m.handle && pk32(m.obj + kVt) == m.vt && !(pk32(m.obj) & 6u);
}

// The segment a -> a + d (t 0..1) enters the sphere (c, r): the first t, or -1
double enterT(const float a[3], const float d[3], const float c[3], double r) {
    double dd = 0, ac = 0, cc = 0;
    for (int k = 0; k < 3; k++) {
        const double v = double(c[k]) - a[k];
        dd += double(d[k]) * d[k], ac += v * d[k], cc += v * v;
    }
    const double r2 = r * r;
    if (cc <= r2) return 0;  // (it starts inside)
    if (dd < 1e-12 || ac <= 0) return -1;
    const double tMid = ac / dd, miss2 = cc - ac * tMid;  // (closest approach, squared distance there)
    if (miss2 > r2) return -1;
    const double t = tMid - std::sqrt((r2 - miss2) / dd);
    return t <= 1.0 ? std::max(t, 0.0) : -1;
}
}  // namespace

void add(u32 obj, u32 owner, const Settings& s) {
    if (!s.on || !guestPtr(obj) || s_list.size() >= kMax) return;
    Missile m;
    m.obj = obj, m.handle = pk32(obj + kHandle), m.vt = pk32(obj + kVt), m.owner = owner;
    m.hp = std::max(s.health, 1e-6), m.radius = std::clamp(s.radius, 0.1, 1000.0), m.effect = s.effect;
    s_list.push_back(std::move(m));
}

bool any() { return !s_list.empty(); }

bool boltStep(u32 bolt, const float from[3]) {
    if (!bolt || s_list.empty()) return false;
    float to[3], d[3];
    for (u32 k = 0; k < 3; k++) to[k] = bflt(rd32(bolt + kBoltPos + 4 * k)), d[k] = to[k] - from[k];
    const u32 owner = rd32(bolt + kBoltOwner);
    Missile* best = nullptr;
    double bestT = 2;
    for (Missile& m : s_list) {
        if (m.down || m.owner == owner || !alive(m)) continue;
        float c[3];
        for (u32 k = 0; k < 3; k++) c[k] = pkf(m.obj + kPos + 4 * k);
        const double t = enterT(from, d, c, m.radius);
        if (t >= 0 && t < bestT) bestT = t, best = &m;
    }
    if (!best) return false;
    // the bolt ends on the sphere, as a game hit: head on the point, hit flag, and the whole streak off next frame
    for (u32 k = 0; k < 3; k++) wr32(bolt + kBoltPos + 4 * k, fbits(float(from[k] + d[k] * bestT)));
    wr8(bolt + kBoltFlags, u8(rd8(bolt + kBoltFlags) | kBoltHit));
    wr32(bolt + kBoltShrink, rd32(bolt + kBoltLength));
    best->hp -= std::max(1.0, double(s16(rd16(bolt + kBoltDamage))));
    if (best->hp > 0) return true;
    best->down = true;
    if (pk32(best->vt + 0x0C) == GA(kMissileUpdate)) {  // (held, harmless until frame removes it)
        wr32(best->obj + kDamage, 0);
        wr8(best->obj + kHold, 1);
    }
    return true;
}

void frame(Ctx& c) {
    if (s_list.empty()) return;
    const u32 scratch = (c.r[1] - 0x100u) & ~0xFu;
    for (Missile& m : s_list) {
        if (!m.down || !alive(m)) continue;
        double pos[3];
        for (u32 k = 0; k < 3; k++) pos[k] = pkf(m.obj + kPos + 4 * k);
        logf("shootdown", "missile %08X (owner %08X) shot down at %.0f %.0f %.0f", m.handle, m.owner, pos[0], pos[1], pos[2]);
        if (!m.effect.empty()) effects::play(m.effect, pos, 0.5);
        ::rt::control::guestCall(c, gfn::ObjectRemove, {m.obj}, {}, scratch);  // ObjectRemove? 7FC0CFC8
        m.obj = 0;
    }
    s_list.erase(std::remove_if(s_list.begin(), s_list.end(), [](const Missile& m) { return !m.obj || !alive(m); }), s_list.end());
}
}  // namespace rt::shootdown
