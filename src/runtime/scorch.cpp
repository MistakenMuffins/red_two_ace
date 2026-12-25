// Scorch marks on objects: see scorch.h.
#include "scorch.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "lua_core.h"
#include "lua_player.h"
#include "runtime.h"
#include "world_spawn.h"
#include "gfx/gx_bridge.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <cmath>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::scorch {
namespace {

constexpr u32 kVtAt = 0x80, kHandleAt = 0x14, kRowsAt = 0x84, kPlaceAt = 0xA8, kModelAt = 0xC8;
// the camera's view as ModelDraw 7FC11DDC takes it: [0x7FDE9AD0 + 0x3418] + 0x74, 3 x 4 rows (world -> camera)
constexpr gaddr::GameAddr kViewPtr{0x7FDE9AD0u, 0x3418u};
constexpr u32 kViewMtx = 0x74;
constexpr double kSamePos = 2.0;     // a draw whose matrix stands this close to the object's place is its (model_look.cpp)
constexpr size_t kMaxObjects = 512;  // objects with marks at once (past it a new one's marks are refused)
constexpr float kFadeOut = 2.f;      // seconds a mark with a life takes to fade away
constexpr float kMergeReach = 0.8f;  // a new mark this close (x the bigger size) to one facing the same way joins it
constexpr float kMaxGrow = 2.2f;     // a joined mark grows to at most this x its first size

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
bool norm3(float* a) {
    const float l = std::sqrt(dot3(a, a));
    if (!(l > 1e-6f) || !std::isfinite(l)) return false;
    a[0] /= l, a[1] /= l, a[2] /= l;
    return true;
}

struct Spot {
    float l[3], n[3];  // the middle and the normal in the object's frame
    float size, base, strength, life;
    float heat;        // seconds it glows, from heatAt
    float glow[3];     // its glow's colour (0..1)
    double heatAt, born;
    u8 variant;
    float angle;
};
struct Entry {
    u32 vt = 0, handle = 0;
    std::vector<Spot> spots;
    struct Snap {
        u32 id;
        float l[3];
    };
    std::vector<Snap> snaps;  // points asked onto the hull (snapAsk), until answered or dropped
};
std::unordered_map<u32, Entry> s_objs;
std::unordered_map<u32, gfx::HullSnap> s_snapAnswers;  // (not fetched yet)
u32 s_snapNext = 0;
size_t s_maxPer = 128;
float s_rgb[3] = {0.24f, 0.2f, 0.17f};

// the object's frame: rows right, up, nose (+0x84) and its place (+0xA8); false when unreadable
bool frameOf(u32 obj, float r[9], float p[3]) {
    for (int k = 0; k < 9; k++)
        if (!std::isfinite(r[k] = pkf(obj + kRowsAt + 4 * k))) return false;
    for (int k = 0; k < 3; k++)
        if (!std::isfinite(p[k] = pkf(obj + kPlaceAt + 4 * k))) return false;
    for (int k = 0; k < 3; k++)
        if (!(dot3(r + 3 * k, r + 3 * k) > 1e-8f)) return false;
    return true;
}
bool live(u32 obj, const Entry& e) {
    return guestPtr(obj) && pk32(obj + kVtAt) == e.vt && pk32(obj + kHandleAt) == e.handle;
}
// world <-> the object's frame (rows may carry a scale: each axis divided by its length squared on the way in)
void toLocal(const float r[9], const float p[3], const float w[3], float out[3]) {
    const float d[3] = {w[0] - p[0], w[1] - p[1], w[2] - p[2]};
    for (int k = 0; k < 3; k++) out[k] = dot3(d, r + 3 * k) / dot3(r + 3 * k, r + 3 * k);
}
void toWorld(const float r[9], const float p[3], const float l[3], float out[3]) {
    for (int j = 0; j < 3; j++) out[j] = p[j] + l[0] * r[j] + l[1] * r[3 + j] + l[2] * r[6 + j];
}
void dirLocal(const float r[9], const float w[3], float out[3]) {
    for (int k = 0; k < 3; k++) out[k] = dot3(w, r + 3 * k) / std::sqrt(dot3(r + 3 * k, r + 3 * k));
}
void dirWorld(const float r[9], const float l[3], float out[3]) {
    float len[3];
    for (int k = 0; k < 3; k++) len[k] = std::sqrt(dot3(r + 3 * k, r + 3 * k));
    for (int j = 0; j < 3; j++) out[j] = l[0] * r[j] / len[0] + l[1] * r[3 + j] / len[1] + l[2] * r[6 + j] / len[2];
}
u32 hashOf(const float l[3]) {
    u32 h = 2166136261u;
    for (int k = 0; k < 3; k++) h = (h ^ u32(s32(std::lround(l[k] * 4.f)))) * 16777619u;
    h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12;
    return h;
}
// how much of a mark is left (its life's fade; 0 = gone)
float lifeLeft(const Spot& s, double t) {
    if (!(s.life > 0.f)) return 1.f;
    return std::clamp(float((double(s.life) + kFadeOut - (t - s.born)) / kFadeOut), 0.f, 1.f);
}

}  // namespace

// the object's entry (made when it has none); null: too many
static Entry* entryFor(u32 obj) {
    auto it = s_objs.find(obj);
    if (it != s_objs.end() && !live(obj, it->second)) {
        s_objs.erase(it);
        it = s_objs.end();
    }
    if (it == s_objs.end()) {
        if (s_objs.size() >= kMaxObjects) return nullptr;
        Entry e;
        e.vt = pk32(obj + kVtAt), e.handle = pk32(obj + kHandleAt);
        it = s_objs.emplace(obj, std::move(e)).first;
    }
    return &it->second;
}

u32 snapAsk(u32 obj, const float pos[3]) {
    float r[9], p[3];
    if (!guestPtr(obj) || !guestPtr(pk32(obj + kVtAt)) || !frameOf(obj, r, p)) return 0;
    Entry* e = entryFor(obj);
    if (!e || e->snaps.size() >= 64) return 0;
    if (++s_snapNext == 0) s_snapNext = 1;
    Entry::Snap s{s_snapNext, {}};
    toLocal(r, p, pos, s.l);
    e->snaps.push_back(s);
    return s.id;
}
void snapDrop(u32 id) {
    s_snapAnswers.erase(id);
    for (auto it = s_objs.begin(); it != s_objs.end(); ++it)
        if (std::erase_if(it->second.snaps, [&](const Entry::Snap& s) { return s.id == id; })) {
            if (it->second.spots.empty() && it->second.snaps.empty()) s_objs.erase(it);
            return;
        }
}
bool snapAnswer(u32 id, float local[3]) {
    for (gfx::HullSnap& a : gfx::hullSnapAnswers())
        for (const auto& [obj, e] : s_objs)  // (only what is still asked)
            if (std::any_of(e.snaps.begin(), e.snaps.end(), [&](const Entry::Snap& s) { return s.id == a.id; })) s_snapAnswers[a.id] = a;
    const auto it = s_snapAnswers.find(id);
    if (it == s_snapAnswers.end()) return false;
    toLocal(it->second.rows, it->second.o, it->second.c, local);
    snapDrop(id);
    return true;
}

bool add(u32 obj, const float pos[3], const float normal[3], const Mark& m, const char** why) {
    const auto fail = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (!guestPtr(obj) || !guestPtr(pk32(obj + kVtAt))) return fail("no such object");
    for (int k = 0; k < 3; k++)
        if (!std::isfinite(pos[k])) return fail("the place must be numbers");
    if (!(m.size > 0.f) || !std::isfinite(m.size)) return fail("size must be above 0");
    float r[9], p[3];
    if (!frameOf(obj, r, p)) return fail("the object has no place yet");
    Entry* const entry = entryFor(obj);
    if (!entry) return fail("too many objects with marks (512)");
    Entry& e = *entry;
    Spot s{};
    toLocal(r, p, pos, s.l);
    float wn[3] = {0, 0, 0};
    if (normal) wn[0] = normal[0], wn[1] = normal[1], wn[2] = normal[2];
    if (!norm3(wn)) {  // (no normal: from the object's middle out to the point)
        wn[0] = pos[0] - p[0], wn[1] = pos[1] - p[1], wn[2] = pos[2] - p[2];
        if (!norm3(wn)) wn[0] = 0, wn[1] = 1, wn[2] = 0;
    }
    dirLocal(r, wn, s.n);
    norm3(s.n);
    const double t = now();
    s.size = s.base = std::clamp(m.size, 0.2f, 500.f);
    s.strength = std::clamp(m.strength, 0.f, 1.f);
    s.life = std::clamp(m.life, 0.f, 3600.f);
    s.heat = std::clamp(m.heat, 0.f, 30.f);
    s.heatAt = s.born = t;
    for (int j = 0; j < 3; j++) s.glow[j] = std::clamp(m.glow[j], 0.f, 1.f);
    const u32 h = hashOf(s.l);
    s.variant = u8(m.variant >= 0 ? (m.variant & 3) : int(h & 3));
    s.angle = m.angle >= 0.f ? m.angle : float(double((h >> 8) & 0xFFFF) / 65536.0 * 6.283185307179586);
    // the new one joins o: o grows and darkens, glows again
    const auto join = [&](Spot& o) {
        o.size = std::min(std::max(o.size, s.size) * 1.06f, std::max(o.base, s.base) * kMaxGrow);
        o.strength = std::min(1.f, o.strength + s.strength * 0.25f);
        if (s.heat > 0.f) {
            o.heat = s.heat, o.heatAt = t;
            for (int j = 0; j < 3; j++) o.glow[j] = s.glow[j];  // (it glows in the newest hit's colour)
        }
        if (s.life <= 0.f) o.life = 0.f;  // (a lasting mark makes it last)
        else if (o.life > 0.f) o.life = std::max(o.life, float(t - o.born) + s.life);
        return true;
    };
    // close to one already there (facing the same way, still all there): that one takes it
    for (Spot& o : e.spots) {
        const float reach = kMergeReach * std::max(o.size, s.size);
        const float d[3] = {o.l[0] - s.l[0], o.l[1] - s.l[1], o.l[2] - s.l[2]};
        if (dot3(d, d) > reach * reach || dot3(o.n, s.n) < 0.5f || lifeLeft(o, t) < 1.f) continue;
        return join(o);
    }
    // full: no mark is dropped (marks going away under fire looked wrong): the nearest lasting one takes it (one facing
    // the same way first); only marks with a life that are fading are given up for room
    if (e.spots.size() >= s_maxPer) {
        e.spots.erase(std::remove_if(e.spots.begin(), e.spots.end(), [&](const Spot& o) { return lifeLeft(o, t) < 1.f; }),
                      e.spots.end());
        if (e.spots.size() >= s_maxPer) {
            Spot* best = nullptr;
            float bestD = 0.f;
            for (Spot& o : e.spots) {
                const float d[3] = {o.l[0] - s.l[0], o.l[1] - s.l[1], o.l[2] - s.l[2]};
                const float dd = dot3(d, d) * (dot3(o.n, s.n) < 0.5f ? 4.f : 1.f);  // (turned away: counts as twice as far)
                if (!best || dd < bestD) best = &o, bestD = dd;
            }
            return join(*best);
        }
    }
    e.spots.push_back(s);
    return true;
}

int clear(u32 obj) {
    int n = 0;
    if (!obj) {
        for (const auto& [o, e] : s_objs) n += int(e.spots.size());
        s_objs.clear();
        return n;
    }
    const auto it = s_objs.find(obj);
    if (it == s_objs.end()) return 0;
    n = int(it->second.spots.size());
    s_objs.erase(it);
    return n;
}

// the object's marks into camera space as the bridge's set for its draw (slot); false when none are left (its entry goes)
static bool queueMarks(std::unordered_map<u32, Entry>::iterator it, u32& slot) {
    const u32 obj = it->first;
    Entry& e = it->second;
    const double t = now();
    e.spots.erase(std::remove_if(e.spots.begin(), e.spots.end(), [&](const Spot& s) { return lifeLeft(s, t) <= 0.f; }),
                  e.spots.end());
    if (e.spots.empty() && e.snaps.empty()) {
        s_objs.erase(it);
        return false;
    }
    float r[9], p[3], v[12];
    if (!frameOf(obj, r, p)) return false;
    const u32 view = pk32(kViewPtr);
    if (!guestPtr(view)) return false;
    for (int k = 0; k < 12; k++)
        if (!std::isfinite(v[k] = pkf(view + kViewMtx + 4 * k))) return false;
    gfx::ScorchSet set;
    set.rgb[0] = s_rgb[0], set.rgb[1] = s_rgb[1], set.rgb[2] = s_rgb[2];
    set.spots.reserve(e.spots.size());
    const auto toCamera = [&](const float w[3], float move, float out[3]) {  // (move 1 a point, 0 a direction)
        for (int j = 0; j < 3; j++) out[j] = v[4 * j] * w[0] + v[4 * j + 1] * w[1] + v[4 * j + 2] * w[2] + v[4 * j + 3] * move;
    };
    for (const Entry::Snap& s : e.snaps) {
        gfx::HullSnap a;
        float w[3];
        toWorld(r, p, s.l, w);
        a.id = s.id;
        toCamera(w, 1.f, a.c), toCamera(p, 1.f, a.o);
        for (int k = 0; k < 3; k++) toCamera(r + 3 * k, 0.f, a.rows + 3 * k);
        set.snaps.push_back(a);
    }
    for (const Spot& s : e.spots) {
        float w[3], wn[3];
        toWorld(r, p, s.l, w);
        dirWorld(r, s.n, wn);
        gfx::ScorchSpot g;
        toCamera(w, 1.f, g.c), toCamera(wn, 0.f, g.n);
        if (!norm3(g.n)) continue;
        g.size = s.size;
        g.alpha = s.strength * lifeLeft(s, t);
        g.heat = s.heat > 0.f ? std::clamp(1.f - float(t - s.heatAt) / s.heat, 0.f, 1.f) : 0.f;
        g.angle = s.angle;
        g.variant = s.variant;
        for (int j = 0; j < 3; j++) g.glow[j] = s.glow[j];
        set.spots.push_back(g);
    }
    if (set.spots.empty() && set.snaps.empty()) return false;
    slot = gfx::scorchQueue(std::move(set));
    return true;
}

bool drawBegin(u32 instance, u32 matrix, u32& slot) {
    if (s_objs.empty()) return false;
    const bool hasMtx = guestPtr(matrix);
    for (auto it = s_objs.begin(); it != s_objs.end();) {
        const u32 obj = it->first;
        Entry& e = it->second;
        if (!live(obj, e)) {  // (gone, or the address holds another object now: its marks go)
            it = s_objs.erase(it);
            continue;
        }
        bool match = instance && instance == pk32(obj + kModelAt);
        if (!match && hasMtx) {
            const double dx = pkf(matrix + 0x0C) - pkf(obj + kPlaceAt), dy = pkf(matrix + 0x1C) - pkf(obj + kPlaceAt + 4),
                         dz = pkf(matrix + 0x2C) - pkf(obj + kPlaceAt + 8);
            match = std::isfinite(dx) && dx * dx + dy * dy + dz * dz < kSamePos * kSamePos;
        }
        if (!match) {
            ++it;
            continue;
        }
        return queueMarks(it, slot);
    }
    return false;
}

bool drawBeginObject(u32 obj, u32& slot) {
    if (s_objs.empty()) return false;
    const auto it = s_objs.find(obj);
    if (it == s_objs.end()) return false;
    if (!live(obj, it->second)) {
        s_objs.erase(it);
        return false;
    }
    return queueMarks(it, slot);
}

void setMax(size_t n) { s_maxPer = std::clamp<size_t>(n, 1, 256); }
size_t maxPer() { return s_maxPer; }
void setColour(const float rgb[3]) {
    for (int k = 0; k < 3; k++) s_rgb[k] = std::clamp(rgb[k] / 255.f, 0.f, 1.f);
}
void colour(float out[3]) {
    for (int k = 0; k < 3; k++) out[k] = s_rgb[k];
}
void forEach(u32 obj, const std::function<void(const float*, const float*, float, float)>& fn) {
    const auto it = s_objs.find(obj);
    float r[9], p[3];
    if (it == s_objs.end() || !live(obj, it->second) || !frameOf(obj, r, p)) return;
    const double t = now();
    for (const Spot& s : it->second.spots) {
        float w[3], n[3];
        toWorld(r, p, s.l, w);
        dirWorld(r, s.n, n);
        norm3(n);
        fn(w, n, s.size, s.strength * lifeLeft(s, t));
    }
}

}  // namespace rt::scorch

namespace rt {
// HitSound? (0x7FD50AFC; hooks.txt; hit r3): a shot struck something with a collision record and its sound plays.
// Called from ~25 classes' Damage / OnHit (AI fighters, capital ships, Star Destroyers, walkers, landers, debris,
// the world's WorldHitEffect?). The "object_shot" event is taken from it (lua_player.cpp noteShot), then the game's own.
void hle_HitSound(Ctx& c) {
    ::rt::lua::player::noteShot(c.r[3]);
    gfn::HitSound_orig(c);
}
}  // namespace rt

namespace rt::lua::scorch {
namespace sc = ::rt::scorch;
namespace {
// a number field of t (missing: def); false when it's there but not a finite number
bool numField(const sol::table& t, const char* k, float& v, float def) {
    const sol::object o = t[k];
    if (!o.valid() || o == sol::lua_nil) return v = def, true;
    if (!o.is<double>() || !std::isfinite(o.as<double>())) return false;
    v = float(o.as<double>());
    return true;
}
bool vec3(const sol::object& o, float out[3]) {
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    for (int k = 0; k < 3; k++) {
        const sol::optional<double> v = t[k + 1];
        if (!v || !std::isfinite(*v)) return false;
        out[k] = float(*v);
    }
    return true;
}
}  // namespace

void bind(sol::state& lua) {
    sol::table fx = ::rt::lua::apiTable(lua.lua_state(), "fx");
    // fx.scorch(h, { x, y, z | pos = {x, y, z}, normal = {x, y, z} | nx, ny, nz, size = 4, strength = 1, heat = 0,
    //   life = 0, variant = 0-3, angle = degrees, glow_colour = {r, g, b} | "#rrggbb" }) -> true, or false and why: a burn mark on the object at that world
    // point (the object_shot event's x y z and nx ny nz fit as they are). See scorch.h.
    fx["scorch"] = [](double hd, sol::table t) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object (gone?)"};
        float pos[3];
        const sol::object po = t["pos"];
        if (po.valid() && po != sol::lua_nil) {
            if (!vec3(po, pos)) return {false, "pos: {x, y, z}"};
        } else {
            for (int k = 0; k < 3; k++) {
                const sol::optional<double> v = t[k == 0 ? "x" : k == 1 ? "y" : "z"];
                if (!v || !std::isfinite(*v)) return {false, "the place: x, y, z (or pos = {x, y, z})"};
                pos[k] = float(*v);
            }
        }
        float n[3] = {0, 0, 0};
        const sol::object no = t["normal"];
        if (no.valid() && no != sol::lua_nil) {
            if (!vec3(no, n)) return {false, "normal: {x, y, z}"};
        } else if (!numField(t, "nx", n[0], 0) || !numField(t, "ny", n[1], 0) || !numField(t, "nz", n[2], 0)) {
            return {false, "nx, ny, nz: numbers"};
        }
        sc::Mark m;
        float variant = -1, angle = -1;
        if (!numField(t, "size", m.size, 4) || !numField(t, "strength", m.strength, 1) || !numField(t, "heat", m.heat, 0) ||
            !numField(t, "life", m.life, 0) || !numField(t, "variant", variant, -1) || !numField(t, "angle", angle, -1))
            return {false, "size, strength, heat, life, variant, angle: numbers"};
        m.variant = variant >= 0 ? int(variant) & 3 : -1;
        // glow_colour = {r, g, b} 0-255 or "#rrggbb" (2026-12-20, the B-wing focus cannon's red trail)
        if (const sol::object gc = t["glow_colour"]; gc.valid() && gc != sol::lua_nil) {
            float c[3];
            if (gc.is<std::string>()) {
                const std::string hx = gc.as<std::string>();
                unsigned v = 0;
                if (hx.size() != 7 || hx[0] != '#' || std::sscanf(hx.c_str() + 1, "%6x", &v) != 1) return {false, "glow_colour: {r, g, b} or \"#rrggbb\""};
                c[0] = float((v >> 16) & 0xFF), c[1] = float((v >> 8) & 0xFF), c[2] = float(v & 0xFF);
            } else if (!vec3(gc, c)) {
                return {false, "glow_colour: {r, g, b} or \"#rrggbb\""};
            }
            for (int j = 0; j < 3; j++) m.glow[j] = std::clamp(c[j] / 255.f, 0.f, 1.f);
        }
        m.angle = angle >= 0 ? float(std::fmod(double(angle), 360.0) * 3.141592653589793 / 180.0) : -1.f;
        const char* why = nullptr;
        if (!sc::add(obj, pos, n, m, &why)) return {false, why ? why : "refused"};
        return {true, ""};
    };
    // fx.scorch_clear([h]) -> how many marks went (no h: every object's)
    fx["scorch_clear"] = [](sol::optional<double> hd) -> int {
        if (!hd) return sc::clear(0);
        const u32 obj = ::rt::worldspawn::anyObject(*hd);
        return obj ? sc::clear(obj) : 0;
    };
    // fx.scorch_settings{ max_per_object = 128 (1-256), colour = {r, g, b} 0-255 (the soot at a burn's rim) } -> the
    // settings now; fx.scorch_settings() only reads them
    fx["scorch_settings"] = [](sol::this_state ts, sol::optional<sol::table> t) -> sol::table {
        if (t) {
            const sol::optional<double> mx = (*t)["max_per_object"];
            if (mx && std::isfinite(*mx)) sc::setMax(size_t(std::clamp(*mx, 1.0, 256.0)));
            float c[3];
            sol::object co = (*t)["colour"];
            if (!co.valid() || co == sol::lua_nil) co = (*t)["color"];
            if (vec3(co, c)) sc::setColour(c);
        }
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        out["max_per_object"] = double(sc::maxPer());
        float c[3];
        sc::colour(c);
        out["colour"] = lv.create_table_with(1, std::lround(c[0] * 255.f), 2, std::lround(c[1] * 255.f), 3, std::lround(c[2] * 255.f));
        return out;
    };
    // fx.scorches(h) -> { {x, y, z, nx, ny, nz, size, strength}, ... } (world, where they are now), {} when none
    fx["scorches"] = [](sol::this_state ts, double hd) -> sol::table {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return out;
        int i = 1;
        sc::forEach(obj, [&](const float w[3], const float n[3], float size, float strength) {
            sol::table s = lv.create_table();
            s["x"] = w[0], s["y"] = w[1], s["z"] = w[2], s["nx"] = n[0], s["ny"] = n[1], s["nz"] = n[2];
            s["size"] = size, s["strength"] = strength;
            out[i++] = s;
        });
        return out;
    };
}

void reset() {
    sc::setMax(128);
    const float c[3] = {0.24f * 255.f, 0.2f * 255.f, 0.17f * 255.f};
    sc::setColour(c);
}

}  // namespace rt::lua::scorch
