// world.attach: see attach.h (API\research\attach\WORLD-ATTACH.md, 2026-12-16).
//
// The game's own pattern is AttachChildrenToNodes 7FCDD4F0 (OBJstarDestroyer::Update places its guns on its model's
// nodes each frame: child +0x84 = ModelNodeMatrix(parent model, parent +0x84, node), then ObjectSpatialUpdate).
// world.attach does that for any pair a mod names: after each object list's update (hle_ObjectListUpdate), so the
// parent has moved this frame and the child never trails. The child's own Update may move it; it is put back after.
// A world.spawn child that is pinned (held) has its pin moved along (repin), so the pin doesn't pull it back.
#include "attach.h"
#include "control.h"

#include "lua_core.h"
#include "objects.h"
#include "wingman_cmd.h"
#include "world_spawn.h"

#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace rt::attach {
namespace {
constexpr double kDeg = 3.14159265358979323846 / 180.0;
enum class Dies { Destroy, Remove, Drop };

struct Link {
    u32 child = 0, parent = 0;  // handles (+0x14)
    int node = -1;              // the parent's model node, or -1: its own matrix, -2: the nearest node (picked at setUp)
    double pos[3] = {};         // the spot in the parent's (node's) unit axes, at the parent's size when attached
    double rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // its rows (right, up, nose) in the parent's unit axes
    double childLen[3] = {1, 1, 1};  // its own rows' lengths (its world.scale) when attached
    double parentLen = 1;       // the parent's (node's) size when attached
    bool followTurn = true, scale = true;
    Dies dies = Dies::Destroy;
    // worked out on the game thread (frame): `here` takes the spot and turn it has now; turn the given angles
    bool ready = false, here = false;
    bool given = false;         // offset and rows given as they are (a saved pair: world.attached's offset / rows)
    double turn[3] = {};        // yaw, pitch, roll (degrees) when not `here`
    double offset[3] = {};
    s32 health = 0;             // the parent's at attach: when it falls from > 0 to <= 0 it died
};
std::vector<Link> s_links;
struct Gone { u32 obj = 0; Dies dies = Dies::Drop; bool spawned = false; u32 handle = 0; };

u32 objectOf(u32 h) { return h ? ::rt::lua::wingcmd::objectOfHandle(h) : 0; }
bool dying(u32 obj) { return !guestPtr(obj) || (pk32(obj) & 2u); }

// the parent's frame for a link: unit rows u, their lengths len, and its origin p (a node: the node's)
bool frameOf(Ctx& c, u32 parent, int node, double u[9], double len[3], double p[3]) {
    u32 m = parent + 0x84;
    if (node >= 0) {
        const u32 model = pk32(parent + 0xC8);
        if (!model) return false;
        m = ::rt::control::guestScratch(c);
        ::rt::control::guestCall(c, gfn::ModelNodeMatrix, m, model, parent + 0x84, u32(node));
    }
    for (u32 r = 0; r < 3; r++) {
        double l = 0;
        for (u32 k = 0; k < 3; k++) l += double(pkf(m + 12 * r + 4 * k)) * pkf(m + 12 * r + 4 * k);
        l = std::sqrt(l);
        if (!(l > 1e-6) || !std::isfinite(l)) return false;
        len[r] = l;
        for (u32 k = 0; k < 3; k++) u[3 * r + k] = pkf(m + 12 * r + 4 * k) / l;
    }
    for (u32 k = 0; k < 3; k++) p[k] = pkf(m + 0x24 + 4 * k);
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

// node = "nearest": the parent's model node nearest the child as it stands (2026-12-16: a gun on an AT-AT's back rode
// the AT-AT's origin, and the body sways over it as it walks: on the body's node it sways with it). -1: no model nodes
int nearestNode(Ctx& c, u32 parent, u32 child) {
    if (!pk32(parent + 0xC8)) return -1;
    const u32 m = ::rt::control::guestScratch(c);
    int best = -1;
    double bestD = 0;
    for (int n = 1; n <= 255; n++) {
        if (!::rt::objects::nodePose(parent, n)) continue;
        ::rt::control::guestCall(c, gfn::ModelNodeMatrix, m, pk32(parent + 0xC8), parent + 0x84, u32(n));
        double d = 0;
        for (u32 k = 0; k < 3; k++) {
            const double v = double(pkf(m + 0x24 + 4 * k)) - pkf(child + 0xA8 + 4 * k);
            d += v * v;
        }
        if (std::isfinite(d) && (best < 0 || d < bestD)) best = n, bestD = d;
    }
    return best;
}

// the link's local spot and turn, from where the child stands now (here) or from offset / turn
bool setUp(Ctx& c, Link& l, u32 child, u32 parent) {
    if (l.node == -2) l.node = nearestNode(c, parent, child);
    double u[9], len[3], p[3];
    if (!frameOf(c, parent, l.node, u, len, p)) return false;
    l.parentLen = len[0];
    double cu[9];
    for (u32 r = 0; r < 3; r++) {
        double s = 0;
        for (u32 k = 0; k < 3; k++) s += double(pkf(child + 0x84 + 12 * r + 4 * k)) * pkf(child + 0x84 + 12 * r + 4 * k);
        l.childLen[r] = std::sqrt(s) > 1e-6 ? std::sqrt(s) : 1.0;
        for (u32 k = 0; k < 3; k++) cu[3 * r + k] = pkf(child + 0x84 + 12 * r + 4 * k) / l.childLen[r];
    }
    if (l.here) {
        double rel[3];
        for (u32 k = 0; k < 3; k++) rel[k] = pkf(child + 0xA8 + 4 * k) - p[k];
        for (u32 r = 0; r < 3; r++) l.pos[r] = (rel[0] * u[3 * r] + rel[1] * u[3 * r + 1] + rel[2] * u[3 * r + 2]) / len[r];
        for (u32 i = 0; i < 3; i++)
            for (u32 r = 0; r < 3; r++)
                l.rot[3 * i + r] = cu[3 * i] * u[3 * r] + cu[3 * i + 1] * u[3 * r + 1] + cu[3 * i + 2] * u[3 * r + 2];
        return true;
    }
    for (u32 r = 0; r < 3; r++) l.pos[r] = l.offset[r];
    if (l.given) return true;  // (rot as given)
    // its turn in the parent's axes: roll (right towards up), pitch (nose towards up), then yaw (round the parent's up,
    // as world.turn: the heading atan2(nose x, nose z) grows)
    double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const double cr = std::cos(l.turn[2] * kDeg), sr = std::sin(l.turn[2] * kDeg);
    for (u32 k = 0; k < 3; k++) {
        const double a = m[k], b = m[3 + k];
        m[k] = a * cr + b * sr, m[3 + k] = b * cr - a * sr;
    }
    const double cp = std::cos(l.turn[1] * kDeg), sp = std::sin(l.turn[1] * kDeg);
    for (u32 k = 0; k < 3; k++) {
        const double up = m[3 + k], nose = m[6 + k];
        m[6 + k] = nose * cp + up * sp, m[3 + k] = up * cp - nose * sp;
    }
    const double cy = std::cos(l.turn[0] * kDeg), sy = std::sin(l.turn[0] * kDeg);
    for (u32 r = 0; r < 3; r++) {
        const double x = m[3 * r], z = m[3 * r + 2];
        m[3 * r] = x * cy + z * sy, m[3 * r + 2] = -x * sy + z * cy;
    }
    std::copy(m, m + 9, l.rot);
    return true;
}

void put(Ctx& c, const Link& l, u32 child, u32 parent) {
    double u[9], len[3], p[3];
    if (!frameOf(c, parent, l.node, u, len, p)) return;
    const double grow = l.scale ? len[0] / l.parentLen : 1.0;
    for (u32 k = 0; k < 3; k++) {
        double v = p[k];
        for (u32 r = 0; r < 3; r++) v += l.pos[r] * (l.scale ? len[r] : l.parentLen) * u[3 * r + k];
        wrf(child + 0xA8 + 4 * k, v);
    }
    if (l.followTurn)
        for (u32 i = 0; i < 3; i++)
            for (u32 k = 0; k < 3; k++)
                wrf(child + 0x84 + 12 * i + 4 * k,
                    (l.rot[3 * i] * u[k] + l.rot[3 * i + 1] * u[3 + k] + l.rot[3 * i + 2] * u[6 + k]) * l.childLen[i] * grow);
    ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, child, pk32(child + 0xF4));
    ::rt::worldspawn::repin(child);  // (its pin, if any, moves along; its draw pose follows)
}

// a child of a child is placed after its parent: links in order of depth
int depthOf(u32 parent, int guard = 0) {
    if (guard > 16) return guard;
    for (const Link& l : s_links)
        if (l.child == parent) return 1 + depthOf(l.parent, guard + 1);
    return 0;
}
void sortLinks() {
    std::stable_sort(s_links.begin(), s_links.end(), [](const Link& a, const Link& b) { return depthOf(a.parent) < depthOf(b.parent); });
}
}  // namespace

bool any() { return !s_links.empty(); }

void moved(u32 obj) {
    if (s_links.empty() || !guestPtr(obj)) return;
    const u32 h = pk32(obj + 0x14);
    for (Link& l : s_links)
        if (l.child == h && l.ready) l.ready = false, l.here = true, l.given = false;  // (frame takes where it is now)
}

void place(Ctx& c) {
    for (const Link& l : s_links) {
        if (!l.ready) continue;
        const u32 child = objectOf(l.child), parent = objectOf(l.parent);
        if (dying(child) || dying(parent)) continue;  // (frame drops it)
        put(c, l, child, parent);
    }
}

void frame(Ctx& c, bool inMission) {
    if (s_links.empty()) return;
    if (!inMission) {
        lua::log("world.attach: mission over, %zu pair(s) let go", s_links.size());
        s_links.clear();
        return;
    }
    std::vector<Gone> gone;
    for (auto it = s_links.begin(); it != s_links.end();) {
        Link& l = *it;
        const u32 child = objectOf(l.child), parent = objectOf(l.parent);
        if (dying(child)) {
            lua::log("world.attach: %08X gone: let go of %08X", l.child, l.parent);
            it = s_links.erase(it);
            continue;
        }
        const s32 hp = dying(parent) ? 0 : s32(pk32(parent + 0xE4));
        if (dying(parent) || (l.ready && l.health > 0 && hp <= 0)) {
            lua::log("world.attach: %08X's parent %08X died: %s", l.child, l.parent,
                     l.dies == Dies::Destroy ? "destroyed" : l.dies == Dies::Remove ? "removed" : "let go");
            gone.push_back({child, l.dies, ::rt::worldspawn::spawnedFrom(double(l.child)) != 0, l.child});
            it = s_links.erase(it);
            continue;
        }
        if (!l.ready) {
            if (!setUp(c, l, child, parent)) {
                lua::log("world.attach: %08X on %08X: no frame to ride (node %d: the parent has no model?), let go", l.child,
                         l.parent, l.node);
                it = s_links.erase(it);
                continue;
            }
            l.ready = true, l.health = hp;
            lua::log("world.attach: %08X rides %08X%s at %.1f %.1f %.1f", l.child, l.parent,
                     l.node >= 0 ? (" node " + std::to_string(l.node)).c_str() : "", l.pos[0], l.pos[1], l.pos[2]);
            put(c, l, child, parent);
        }
        ++it;
    }
    for (const Gone& g : gone) {
        if (g.dies == Dies::Destroy) ::rt::worldspawn::destroy(g.obj, 0);
        else if (g.dies == Dies::Remove) {
            if (g.spawned) ::rt::worldspawn::despawn(g.handle);
            else ::rt::control::guestCall(c, gfn::ObjectRemove, g.obj);
        }
    }
}
}  // namespace rt::attach

// ---- Lua ----------------------------------------------------------------------------------------
namespace rt::lua::attach {
namespace at = rt::attach;
namespace {
// a world.spawn handle, a game handle (world.pick / world.info / world.objects) or an object's address -> its handle
u32 handleOf(double v) {
    if (const u32 o = rt::worldspawn::spawnedFrom(v)) return pk32(o + 0x14);
    const u32 x = u32(int64_t(v));
    if (guestPtr(x) && guestPtr(pk32(x + 0x80))) return pk32(x + 0x14);
    return rt::lua::wingcmd::objectOfHandle(x) ? x : 0;
}
bool rides(u32 child, u32 parent) {  // does parent (up its chain) ride child?
    for (int guard = 0; guard < 32; guard++) {
        if (parent == child) return true;
        const auto it = std::find_if(at::s_links.begin(), at::s_links.end(), [&](const at::Link& l) { return l.child == parent; });
        if (it == at::s_links.end()) return false;
        parent = it->parent;
    }
    return true;
}
void vec3(const sol::table& o, const char* key, double out[3]) {
    const sol::optional<sol::table> t = o[key];
    if (!t) return;
    for (int i = 0; i < 3; i++) {
        const sol::optional<double> v = (*t)[i + 1];
        const char* const names[3][3] = {{"x", "y", "z"}, {"yaw", "pitch", "roll"}, {"x", "y", "z"}};
        const sol::optional<double> n = (*t)[names[std::string(key) == "turn" ? 1 : 0][i]];
        out[i] = v ? *v : n ? *n : 0.0;
    }
}
}  // namespace

void bind(sol::state& lua) {
    sol::table world = ::rt::lua::apiTable(lua, "world");
    // world.attach(child, parent [, opts]) -> true, or false and why: child rides parent from the next frame
    world["attach"] = [](double ch, double pa, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        if (!rt::worldspawn::inMission()) return {false, "not in a mission"};
        const u32 child = handleOf(ch), parent = handleOf(pa);
        if (!child) return {false, "no such child"};
        if (!parent) return {false, "no such parent"};
        if (child == parent) return {false, "the same object"};
        if (rides(child, parent)) return {false, "a loop: the parent rides the child"};
        at::Link l;
        l.child = child, l.parent = parent;
        if (opts) {
            const sol::table& o = *opts;
            vec3(o, "offset", l.offset);
            vec3(o, "turn", l.turn);
            l.here = o.get_or("here", false);
            if (const sol::optional<sol::table> rows = o["rows"]) {  // (a saved pair: offset and rows as world.attached gives them)
                int n = 0;
                for (int i = 0; i < 9; i++)
                    if (const sol::optional<double> v = (*rows)[i + 1]; v && std::isfinite(*v)) l.rot[i] = *v, n++;
                if (n != 9) return {false, "rows: 9 numbers"};
                l.given = true, l.here = false;
            }
            if (const sol::object nd = o["node"]; nd.is<std::string>()) {
                if (nd.as<std::string>() != "nearest") return {false, "node: a number or \"nearest\""};
                l.node = -2;
            } else {
                l.node = o.get_or("node", -1);
            }
            l.followTurn = o.get_or("follow_turn", true);
            l.scale = o.get_or("scale", true);
            const std::string d = o.get_or<std::string>("dies_with", "destroy");
            if (d == "remove") l.dies = at::Dies::Remove;
            else if (d == "drop") l.dies = at::Dies::Drop;
            else if (d != "destroy") return {false, "dies_with: \"destroy\", \"remove\" or \"drop\""};
        }
        at::s_links.erase(std::remove_if(at::s_links.begin(), at::s_links.end(), [&](const at::Link& x) { return x.child == child; }),
                          at::s_links.end());
        at::s_links.push_back(l);
        at::sortLinks();
        return {true, ""};
    };
    // world.detach(child) -> true, or false and why: it stays where it is now
    world["detach"] = [](double ch) -> std::tuple<bool, std::string> {
        const u32 child = handleOf(ch);
        const auto it = std::find_if(at::s_links.begin(), at::s_links.end(), [&](const at::Link& l) { return l.child == child; });
        if (!child || it == at::s_links.end()) return {false, "not attached"};
        at::s_links.erase(it);
        return {true, ""};
    };
    // world.attached(child) -> {parent, offset = {x, y, z}, node, follow_turn, scale, dies_with}, or nil
    world["attached"] = [](sol::this_state ts, double ch) -> sol::object {
        const u32 child = handleOf(ch);
        const auto it = std::find_if(at::s_links.begin(), at::s_links.end(), [&](const at::Link& l) { return l.child == child; });
        if (!child || it == at::s_links.end()) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        t["parent"] = double(it->parent);
        const double* p = it->ready ? it->pos : it->offset;
        t["offset"] = lua.create_table_with(1, p[0], 2, p[1], 3, p[2], "x", p[0], "y", p[1], "z", p[2]);
        if (it->ready) {
            sol::table rows = lua.create_table();
            for (int i = 0; i < 9; i++) rows[i + 1] = it->rot[i];
            t["rows"] = rows;
        }
        if (it->node >= 0) t["node"] = it->node;
        t["follow_turn"] = it->followTurn;
        t["scale"] = it->scale;
        t["dies_with"] = it->dies == at::Dies::Remove ? "remove" : it->dies == at::Dies::Drop ? "drop" : "destroy";
        return t;
    };
    // world.children(parent) -> { child handles } (those riding it directly)
    world["children"] = [](sol::this_state ts, double pa) -> sol::table {
        const u32 parent = handleOf(pa);
        sol::table t = sol::state_view(ts).create_table();
        int n = 0;
        for (const at::Link& l : at::s_links)
            if (parent && l.parent == parent) t[++n] = double(l.child);
        return t;
    };
}
}  // namespace rt::lua::attach
