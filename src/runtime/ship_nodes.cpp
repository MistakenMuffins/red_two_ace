// Ship nodes: files, the Lua table nodes and the Ship Editor's hull pick (ship_nodes.h). 2026-12-09.
#include "ship_nodes.h"
#include "game_addrs.h"

#include "camera_api.h"
#include "custom_level.h"
#include "hangar_bay.h"
#include "mod_list.h"
#include "objects.h"
#include "runtime.h"
#include "world_spawn.h"
#include "gfx/gx_bridge.h"

#include <SDL3/SDL_filesystem.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace rt::shipnodes {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;


constexpr gaddr::GameAddr kModelView{0x7FDE9AD0u, 0x3418};  // the camera ModelDraw concats (set while drawing; +0x74 its view, 3x4)
constexpr double kSamePos = 2.0;                  // a draw whose matrix stands this close to the target's origin is its

std::atomic<u32> s_target{0};  // the object whose hull is captured (0: none)
std::atomic<u32> s_logged{0};  // (the target whose first matched draw was logged)

// the camera's view (world -> camera, 3x4 rows) at the target's draws, by presented frame (gfx::frames)
struct View {
    u64 frame = ~0ull;
    double m[12] = {};
};
std::mutex s_viewMu;
std::array<View, 16> s_views;
size_t s_viewNext = 0;

void keepView() {
    const u32 cam = pk32(kModelView);
    if (!guestPtr(cam)) return;
    View v;
    v.frame = gfx::frames();
    for (int i = 0; i < 12; i++) {
        v.m[i] = pkf(cam + 0x74 + 4 * u32(i));
        if (!std::isfinite(v.m[i])) return;
    }
    std::lock_guard lk(s_viewMu);
    for (View& o : s_views)
        if (o.frame == v.frame) {
            o = v;  // (the frame's last draw)
            return;
        }
    s_views[s_viewNext++ % s_views.size()] = v;
}

// the view kept for this frame, else the latest one before it
bool viewOf(u64 frame, View& out) {
    std::lock_guard lk(s_viewMu);
    const View* best = nullptr;
    for (const View& v : s_views) {
        if (v.frame == ~0ull || v.frame > frame) continue;
        if (!best || v.frame > best->frame) best = &v;
    }
    if (!best) return false;
    out = *best;
    return true;
}

}  // namespace

bool drawIsTarget(u32 instance, u32 matrix) {
    const u32 obj = s_target.load();
    if (!obj || !guestPtr(matrix) || !guestPtr(obj)) return false;
    const double dx = pkf(matrix + 0x0C) - pkf(obj + 0xA8), dy = pkf(matrix + 0x1C) - pkf(obj + 0xAC),
                 dz = pkf(matrix + 0x2C) - pkf(obj + 0xB0);
    const bool byPos = std::isfinite(dx) && dx * dx + dy * dy + dz * dz < kSamePos * kSamePos;
    const bool byModel = instance && instance == pk32(obj + 0xC8);
    if (!byPos && !byModel) return false;
    keepView();
    if (s_logged.exchange(obj) != obj)
        logf("nodes", "hull target %08X: first draw seen (%s, instance %08X)", obj, byPos ? "matrix at its origin" : "its model", instance);
    return true;
}

}  // namespace rt::shipnodes

namespace rt::lua::shipnodes {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;
namespace sn = ::rt::shipnodes;

struct Node {
    std::string name;
    double pos[3] = {0, 0, 0}, normal[3] = {0, 1, 0};
    // the model part (model node) it was placed on, 0 none: its spot and normal in that part's own axes (it moves with
    // the part: a walker's head as it walks and looks round, a turret's gun as it aims). pos / normal: as placed.
    int part = 0;
    double ppos[3] = {0, 0, 0}, pnormal[3] = {0, 1, 0};
    std::vector<std::string> tags;
    std::string from;  // "" = the base set, else the mod's folder name
};

std::mutex s_mu;
std::map<int, std::vector<Node>> s_cache;  // class id -> its nodes (base set, then the mods')
// class id -> its "settings" ({mod key: {...}}: what mods do with this ship, e.g. Extra Guns' turrets; base file, then the
// mods' files, field by field), filled with s_cache
std::map<int, json> s_settings;
// map > user copy > engine defaults: the running custom level's own nodes\class_XX.json comes last and wins in that
// level only (a file put there by hand). s_cacheMap: the level folder s_cache was read for.
std::string s_cacheMap;

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path folder() {
    const char* base = SDL_GetBasePath();
    if (!base || !*base) return {};
    return pathOf(base) / "nodes";
}
std::string fileName(int cls) {
    char b[32];
    std::snprintf(b, sizeof b, "class_%02x.json", unsigned(cls) & 0xFFu);
    return b;
}

bool readVec(const json& j, double out[3]) {
    if (!j.is_array() || j.size() != 3) return false;
    for (int k = 0; k < 3; k++) {
        if (!j[size_t(k)].is_number()) return false;
        out[k] = j[size_t(k)].get<double>();
        if (!std::isfinite(out[k])) return false;
    }
    return true;
}

// a file's JSON (null when it isn't there or isn't JSON)
json readJson(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return json();
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    const json j = json::parse(ss.str(), nullptr, false);
    return j.is_discarded() ? json() : j;
}

// one file's nodes added to (or replacing by name) the list; its "settings" merged into `settings` (each key's fields);
// its "removed" names (a level's file: nodes that level leaves out) taken off first
void readFile(const fs::path& p, const std::string& from, std::vector<Node>& out, json& settings) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return;
    const json j = readJson(p);
    const bool hasNodes = j.is_object() && j.contains("nodes") && j["nodes"].is_array();
    const bool hasRemoved = j.is_object() && j.contains("removed") && j["removed"].is_array();
    const bool hasSettings = j.is_object() && j.contains("settings") && j["settings"].is_object();
    if (!hasNodes && !hasRemoved && !hasSettings) {
        logf("nodes", "%s: not a nodes file (needs {\"nodes\": [...]}), ignored", utf8Of(p).c_str());
        return;
    }
    if (j.contains("settings") && j["settings"].is_object())
        for (const auto& [key, v] : j["settings"].items()) {
            if (!settings.is_object()) settings = json::object();
            if (v.is_object() && settings.contains(key) && settings[key].is_object()) settings[key].update(v);
            else settings[key] = v;
        }
    if (hasRemoved)
        for (const json& r : j["removed"])
            if (r.is_string())
                out.erase(std::remove_if(out.begin(), out.end(), [&](const Node& o) { return o.name == r.get<std::string>(); }),
                          out.end());
    if (!hasNodes) return;
    for (const json& e : j["nodes"]) {
        if (!e.is_object() || !e.contains("name") || !e["name"].is_string()) continue;
        Node n;
        n.name = e["name"].get<std::string>();
        if (n.name.empty() || !e.contains("pos") || !readVec(e["pos"], n.pos)) continue;
        if (e.contains("normal")) readVec(e["normal"], n.normal);
        if (e.contains("part") && e["part"].is_number_integer() && e.contains("part_pos") && readVec(e["part_pos"], n.ppos)) {
            n.part = std::clamp(e["part"].get<int>(), 0, 255);
            if (e.contains("part_normal")) readVec(e["part_normal"], n.pnormal);
        }
        if (e.contains("tags") && e["tags"].is_array())
            for (const json& t : e["tags"])
                if (t.is_string() && !t.get<std::string>().empty()) n.tags.push_back(t.get<std::string>());
        n.from = from;
        auto it = std::find_if(out.begin(), out.end(), [&](const Node& o) { return o.name == n.name; });
        if (it != out.end()) *it = n;
        else out.push_back(n);
    }
}

// (s_mu held)
const std::vector<Node>& nodesOf(int cls) {
    if (const std::string m = ::rt::level::currentDir(); m != s_cacheMap) s_cache.clear(), s_settings.clear(), s_cacheMap = m;
    auto it = s_cache.find(cls);
    if (it != s_cache.end()) return it->second;
    std::vector<Node> list;
    json settings = json::object();
    if (const fs::path root = folder(); !root.empty()) readFile(root / fileName(cls), "", list, settings);
    std::error_code ec;
    std::map<std::string, bool> seen;  // (a mod found in an earlier root wins, as the loader does)
    for (const fs::path& mroot : modlist::roots()) {
        if (!fs::is_directory(mroot, ec)) continue;
        std::vector<fs::path> dirs;
        for (const auto& e : fs::directory_iterator(mroot, ec))
            if (e.is_directory(ec)) dirs.push_back(e.path());
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path& d : dirs) {
            const std::string name = utf8Of(d.filename());
            if (name.empty() || name[0] == '_' || name[0] == '.' || seen[name]) continue;
            seen[name] = true;
            if (!modlist::enabled(name)) continue;
            readFile(d / "nodes" / fileName(cls), name, list, settings);
        }
    }
    if (!s_cacheMap.empty()) readFile(pathOf(s_cacheMap) / "nodes" / fileName(cls), "map", list, settings);
    s_settings[cls] = std::move(settings);
    return s_cache[cls] = std::move(list);
}

// JSON <-> Lua for settings: objects and arrays (1..n) become tables, numbers, strings and true / false stay
sol::object jsonToLua(sol::state_view lua, const json& j) {
    if (j.is_boolean()) return sol::make_object(lua, j.get<bool>());
    if (j.is_number()) return sol::make_object(lua, j.get<double>());
    if (j.is_string()) return sol::make_object(lua, j.get<std::string>());
    if (j.is_array() || j.is_object()) {
        sol::table t = lua.create_table();
        if (j.is_array())
            for (size_t i = 0; i < j.size(); i++) t[i + 1] = jsonToLua(lua, j[i]);
        else
            for (const auto& [k, v] : j.items()) t[k] = jsonToLua(lua, v);
        return t;
    }
    return sol::make_object(lua, sol::lua_nil);
}
json luaToJson(const sol::object& o, int depth = 0) {
    if (depth > 16) return json();
    switch (o.get_type()) {
    case sol::type::boolean: return o.as<bool>();
    case sol::type::number: {
        const double v = o.as<double>();
        return std::isfinite(v) ? json(v) : json();
    }
    case sol::type::string: return o.as<std::string>();
    case sol::type::table: {
        const sol::table t = o.as<sol::table>();
        const size_t n = t.size();
        bool list = n > 0;
        if (list) t.for_each([&](const sol::object& k, const sol::object&) { if (k.get_type() != sol::type::number) list = false; });
        if (list) {
            json a = json::array();
            for (size_t i = 1; i <= n; i++) a.push_back(luaToJson(t.get<sol::object>(i), depth + 1));
            return a;
        }
        json m = json::object();
        t.for_each([&](const sol::object& k, const sol::object& v) {
            if (k.get_type() == sol::type::string) m[k.as<std::string>()] = luaToJson(v, depth + 1);
        });
        return m;
    }
    default: return json();
    }
}

sol::table toLua(sol::state_view lua, const Node& n) {
    sol::table t = lua.create_table();
    t["name"] = n.name;
    t["x"] = n.pos[0], t["y"] = n.pos[1], t["z"] = n.pos[2];
    t["nx"] = n.normal[0], t["ny"] = n.normal[1], t["nz"] = n.normal[2];
    if (n.part) {
        t["part"] = n.part;
        t["px"] = n.ppos[0], t["py"] = n.ppos[1], t["pz"] = n.ppos[2];
        t["pnx"] = n.pnormal[0], t["pny"] = n.pnormal[1], t["pnz"] = n.pnormal[2];
    }
    sol::table tags = lua.create_table();
    for (size_t i = 0; i < n.tags.size(); i++) tags[i + 1] = n.tags[i];
    t["tags"] = tags;
    t["from"] = n.from.empty() ? std::string("base") : n.from;
    return t;
}

double round3(double v) { return std::round(v * 1000.0) / 1000.0; }

// ---- the hull pick ----
struct Hit {
    double p[3], n[3], t;
    size_t tri = 0;  // (the triangle hit, in gfx::pickHull)
};
// a node's part, as a model part (model node) and its spot / normal in that part's own axes
struct Part {
    int node = 0;
    double p[3] = {0, 0, 0}, n[3] = {0, 1, 0};
};

// the object's pose: rows (right, up, forward; world.scale'd: scaled) and position
bool objPose(u32 obj, double rows[3][3], double pos[3]) {
    if (!guestPtr(obj)) return false;
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) rows[r][k] = pkf(obj + 0x84 + 0xC * r + 4 * k);
    for (u32 k = 0; k < 3; k++) pos[k] = pkf(obj + 0xA8 + 4 * k);
    for (u32 k = 0; k < 3; k++)
        if (!std::isfinite(pos[k]) || !std::isfinite(rows[0][k]) || !std::isfinite(rows[1][k]) || !std::isfinite(rows[2][k])) return false;
    return true;
}
// a model node's posed matrix in its model's space (the object's own axes, real size): o = R p + t
// (objects::nodePose, as ModelNodeMatrix 7FC1171C reads it; the last drawn pose)
bool partPose(u32 obj, int node, double R[3][3], double t[3]) {
    const u32 m = ::rt::objects::nodePose(obj, node);
    if (!m) return false;
    for (u32 r = 0; r < 3; r++) {
        for (u32 k = 0; k < 3; k++) R[r][k] = pkf(m + 16 * r + 4 * k);
        t[r] = pkf(m + 12 + 16 * r);
    }
    return true;
}
bool invert3(const double M[3][3], double I[3][3]) {
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                       M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    if (!(std::abs(det) > 1e-12)) return false;
    I[0][0] = (M[1][1] * M[2][2] - M[1][2] * M[2][1]) / det;
    I[0][1] = (M[0][2] * M[2][1] - M[0][1] * M[2][2]) / det;
    I[0][2] = (M[0][1] * M[1][2] - M[0][2] * M[1][1]) / det;
    I[1][0] = (M[1][2] * M[2][0] - M[1][0] * M[2][2]) / det;
    I[1][1] = (M[0][0] * M[2][2] - M[0][2] * M[2][0]) / det;
    I[1][2] = (M[0][2] * M[1][0] - M[0][0] * M[1][2]) / det;
    I[2][0] = (M[1][0] * M[2][1] - M[1][1] * M[2][0]) / det;
    I[2][1] = (M[0][1] * M[2][0] - M[0][0] * M[2][1]) / det;
    I[2][2] = (M[0][0] * M[1][1] - M[0][1] * M[1][0]) / det;
    return true;
}
void unit(double v[3]) {
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-12)
        for (int k = 0; k < 3; k++) v[k] /= l;
}

// A point on the hull target as drawn (world, its normal out of the hull) and the triangle it lies on -> the model
// part that triangle was drawn with and the point in that part's own axes. The triangle's position matrix (camera space,
// gx_bridge pickHull) is matched against every model node's view * object * node pose; the closest is its part.
// false: no node's matrix matches (the point then stays in the object's own axes).
bool partOf(const gfx::Hull& h, size_t tri, const sn::View& v, const double pw[3], const double nw[3], Part& out) {
    const u32 obj = sn::s_target.load();
    double W[3][3], pos[3];
    if (!objPose(obj, W, pos) || h.mtx.size() < (tri + 1) * 12) return false;
    const float* G = &h.mtx[tri * 12];
    const double* m = v.m;
    const double M[3][3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    // view * object: camera = MW o + c (o in the object's own axes; W's rows are its axes, so column k of W is rows[k])
    double MW[3][3], c[3];
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) MW[r][k] = M[r][0] * W[k][0] + M[r][1] * W[k][1] + M[r][2] * W[k][2];
        c[r] = M[r][0] * pos[0] + M[r][1] * pos[1] + M[r][2] * pos[2] + m[4 * r + 3];
    }
    int best = 0;
    double bestErr = 1e30;
    for (int n = 1; n <= 255; n++) {
        double R[3][3], t[3];
        if (!partPose(obj, n, R, t)) continue;
        double err = 0;
        for (int r = 0; r < 3; r++) {
            double et = c[r];
            for (int k = 0; k < 3; k++) {
                const double e = MW[r][0] * R[0][k] + MW[r][1] * R[1][k] + MW[r][2] * R[2][k];
                err += 100.0 * (e - G[4 * r + k]) * (e - G[4 * r + k]);
                et += MW[r][k] * t[k];
            }
            err += (et - G[4 * r + 3]) * (et - G[4 * r + 3]);
        }
        if (err < bestErr - 1e-9) bestErr = err, best = n;  // (equal matrices: the lowest node)
    }
    if (!best || bestErr > 0.01) {
        logf("nodes", "hull point: no model part drawn with its matrix (closest node 0x%02X, off %.4f): kept on the body",
             best, bestErr);
        return false;
    }
    // world -> the object's own axes (real size: a world.scale'd object's rows are scaled) -> the part's
    double o[3], no[3];
    const double d[3] = {pw[0] - pos[0], pw[1] - pos[1], pw[2] - pos[2]};
    for (int r = 0; r < 3; r++) {
        const double n2 = W[r][0] * W[r][0] + W[r][1] * W[r][1] + W[r][2] * W[r][2];
        if (!(n2 > 1e-12)) return false;
        o[r] = (d[0] * W[r][0] + d[1] * W[r][1] + d[2] * W[r][2]) / n2;
        no[r] = nw[0] * W[r][0] + nw[1] * W[r][1] + nw[2] * W[r][2];
    }
    unit(no);
    double R[3][3], t[3], Ri[3][3];
    if (!partPose(obj, best, R, t) || !invert3(R, Ri)) return false;
    const double q[3] = {o[0] - t[0], o[1] - t[1], o[2] - t[2]};
    for (int r = 0; r < 3; r++) {
        out.p[r] = Ri[r][0] * q[0] + Ri[r][1] * q[1] + Ri[r][2] * q[2];
        out.n[r] = R[0][r] * no[0] + R[1][r] * no[1] + R[2][r] * no[2];  // (normals by R's transpose)
    }
    unit(out.n);
    out.node = best;
    return true;
}
// a node's spot and normal in its object's own axes now: on its part as posed now, else as placed
void placeNow(u32 obj, const Node& n, double o[3], double no[3]) {
    double R[3][3], t[3];
    if (n.part && partPose(obj, n.part, R, t)) {
        for (int r = 0; r < 3; r++) {
            o[r] = t[r] + R[r][0] * n.ppos[0] + R[r][1] * n.ppos[1] + R[r][2] * n.ppos[2];
            no[r] = R[r][0] * n.pnormal[0] + R[r][1] * n.pnormal[1] + R[r][2] * n.pnormal[2];
        }
        unit(no);
        return;
    }
    for (int k = 0; k < 3; k++) o[k] = n.pos[k], no[k] = n.normal[k];
}
// a node table (as nodes.list gives it) -> Node
Node fromLua(const sol::table& e) {
    Node n;
    n.name = e.get_or("name", std::string());
    n.pos[0] = e.get_or("x", 0.0), n.pos[1] = e.get_or("y", 0.0), n.pos[2] = e.get_or("z", 0.0);
    n.normal[0] = e.get_or("nx", 0.0), n.normal[1] = e.get_or("ny", 1.0), n.normal[2] = e.get_or("nz", 0.0);
    n.part = std::clamp(int(e.get_or("part", 0.0)), 0, 255);
    if (n.part) {
        n.ppos[0] = e.get_or("px", 0.0), n.ppos[1] = e.get_or("py", 0.0), n.ppos[2] = e.get_or("pz", 0.0);
        n.pnormal[0] = e.get_or("pnx", 0.0), n.pnormal[1] = e.get_or("pny", 1.0), n.pnormal[2] = e.get_or("pnz", 0.0);
        for (int k = 0; k < 3; k++)
            if (!std::isfinite(n.ppos[k]) || !std::isfinite(n.pnormal[k])) n.part = 0;
    }
    if (const sol::optional<sol::table> tags = e.get<sol::optional<sol::table>>("tags"))
        for (size_t k = 1; k <= tags->size(); k++)
            if (const sol::optional<std::string> s = (*tags)[k].get<sol::optional<std::string>>(); s && !s->empty())
                n.tags.push_back(*s);
    return n;
}
sol::table partToLua(sol::state_view lua, sol::table r, const Part& p) {
    r["part"] = p.node;
    r["px"] = p.p[0], r["py"] = p.p[1], r["pz"] = p.p[2];
    r["pnx"] = p.n[0], r["pny"] = p.n[1], r["pnz"] = p.n[2];
    return r;
}
// the pointer's ray against the target's last drawn triangles (camera space -> world through the view kept)
bool pick(Hit& hit, std::string& why, Part* part = nullptr) {
    if (!sn::s_target.load()) return why = "no hull target (nodes.hull_target)", false;
    double eye[3], dir[3];
    // (a hangar bay's own camera first, else the free camera's: hangar_bay.h)
    if (!::rt::hangarbay::pointerRay(eye, dir) && !cam::pointerRay(eye, dir))
        return why = "no hangar bay or free camera, or the pointer isn't known yet", false;
    const gfx::Hull& h = gfx::pickHull();
    const u64 frame = gfx::pickHullFrame();
    if (h.tri.empty()) return why = "the ship hasn't been drawn yet", false;
    if (gfx::frames() > frame + 30) return why = "the ship isn't being drawn (off screen?)", false;
    sn::View v;
    if (!sn::viewOf(frame, v)) return why = "no camera view kept for the ship's draw", false;
    // world -> camera: c = M w + t (M the 3x3 rows, t the last column); camera -> world: w = Minv (c - t)
    const double* m = v.m;
    const double M[3][3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    const double T[3] = {m[3], m[7], m[11]};
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                       M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    if (!(std::abs(det) > 1e-12)) return why = "the camera's view can't be inverted", false;
    double I[3][3];
    I[0][0] = (M[1][1] * M[2][2] - M[1][2] * M[2][1]) / det;
    I[0][1] = (M[0][2] * M[2][1] - M[0][1] * M[2][2]) / det;
    I[0][2] = (M[0][1] * M[1][2] - M[0][2] * M[1][1]) / det;
    I[1][0] = (M[1][2] * M[2][0] - M[1][0] * M[2][2]) / det;
    I[1][1] = (M[0][0] * M[2][2] - M[0][2] * M[2][0]) / det;
    I[1][2] = (M[0][2] * M[1][0] - M[0][0] * M[1][2]) / det;
    I[2][0] = (M[1][0] * M[2][1] - M[1][1] * M[2][0]) / det;
    I[2][1] = (M[0][1] * M[2][0] - M[0][0] * M[2][1]) / det;
    I[2][2] = (M[0][0] * M[1][1] - M[0][1] * M[1][0]) / det;
    double o[3], d[3];
    for (int r = 0; r < 3; r++) {
        o[r] = M[r][0] * eye[0] + M[r][1] * eye[1] + M[r][2] * eye[2] + T[r];
        d[r] = M[r][0] * dir[0] + M[r][1] * dir[1] + M[r][2] * dir[2];
    }
    double best = 1e30, bn[3] = {0, 0, 0};
    const size_t tris = h.tri.size() / 9;
    for (size_t i = 0; i < tris; i++) {  // (Moller-Trumbore, both faces)
        const float* a = &h.tri[i * 9];
        const double e1[3] = {a[3] - a[0], a[4] - a[1], a[5] - a[2]}, e2[3] = {a[6] - a[0], a[7] - a[1], a[8] - a[2]};
        const double pv[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
        const double dt = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
        if (std::abs(dt) < 1e-12) continue;
        const double inv = 1.0 / dt;
        const double tv[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
        const double u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
        if (u < 0 || u > 1) continue;
        const double q[3] = {tv[1] * e1[2] - tv[2] * e1[1], tv[2] * e1[0] - tv[0] * e1[2], tv[0] * e1[1] - tv[1] * e1[0]};
        const double w = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
        if (w < 0 || u + w > 1) continue;
        const double t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
        if (t <= 1e-4 || t >= best) continue;
        best = t;
        hit.tri = i;
        bn[0] = e1[1] * e2[2] - e1[2] * e2[1], bn[1] = e1[2] * e2[0] - e1[0] * e2[2], bn[2] = e1[0] * e2[1] - e1[1] * e2[0];
    }
    if (best >= 1e30) return why = "the pointer isn't on the ship", false;
    const double pc[3] = {o[0] + d[0] * best - T[0], o[1] + d[1] * best - T[1], o[2] + d[2] * best - T[2]};
    for (int r = 0; r < 3; r++) hit.p[r] = I[r][0] * pc[0] + I[r][1] * pc[1] + I[r][2] * pc[2];
    // the normal to world: through the inverse transpose of M = M itself transposed when M is a rotation (det 1)
    double nw[3];
    for (int r = 0; r < 3; r++) nw[r] = M[0][r] * bn[0] + M[1][r] * bn[1] + M[2][r] * bn[2];
    const double len = std::sqrt(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
    if (len > 1e-12)
        for (double& c : nw) c /= len;
    if (nw[0] * dir[0] + nw[1] * dir[1] + nw[2] * dir[2] > 0)  // (facing the camera: out of the hull)
        for (double& c : nw) c = -c;
    for (int r = 0; r < 3; r++) hit.n[r] = nw[r];
    hit.t = best;
    if (part && !partOf(h, hit.tri, v, hit.p, hit.n, *part)) part->node = 0;
    return true;
}

// a point on the hull target as last drawn (world, and its normal) -> its model part: the drawn triangle nearest it
bool partAt(const double pw[3], const double nw[3], Part& out, std::string& why) {
    if (!sn::s_target.load()) return why = "no hull target (nodes.hull_target)", false;
    const gfx::Hull& h = gfx::pickHull();
    const u64 frame = gfx::pickHullFrame();
    if (h.tri.empty()) return why = "the ship hasn't been drawn yet", false;
    if (gfx::frames() > frame + 30) return why = "the ship isn't being drawn (off screen?)", false;
    sn::View v;
    if (!sn::viewOf(frame, v)) return why = "no camera view kept for the ship's draw", false;
    const double* m = v.m;
    double q[3];
    for (int r = 0; r < 3; r++) q[r] = m[4 * r] * pw[0] + m[4 * r + 1] * pw[1] + m[4 * r + 2] * pw[2] + m[4 * r + 3];
    // (the closest point on each triangle: Ericson, Real-Time Collision Detection 5.1.5)
    auto dist2 = [&](const float* t) {
        const double a[3] = {t[0], t[1], t[2]}, b[3] = {t[3], t[4], t[5]}, c[3] = {t[6], t[7], t[8]};
        auto sub = [](const double* x, const double* y, double* o) { for (int k = 0; k < 3; k++) o[k] = x[k] - y[k]; };
        auto dot = [](const double* x, const double* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
        double ab[3], ac[3], ap[3], bp[3], cp[3], r[3];
        sub(b, a, ab), sub(c, a, ac), sub(q, a, ap);
        auto at = [&](double u, double w) { for (int k = 0; k < 3; k++) r[k] = a[k] + ab[k] * u + ac[k] * w; };
        const double d1 = dot(ab, ap), d2 = dot(ac, ap);
        sub(q, b, bp), sub(q, c, cp);
        const double d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
        const double vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
        if (d1 <= 0 && d2 <= 0) at(0, 0);
        else if (d3 >= 0 && d4 <= d3) at(1, 0);
        else if (d6 >= 0 && d5 <= d6) at(0, 1);
        else if (vc <= 0 && d1 >= 0 && d3 <= 0) at(d1 / (d1 - d3), 0);
        else if (vb <= 0 && d2 >= 0 && d6 <= 0) at(0, d2 / (d2 - d6));
        else if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
            const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
            at(1 - w, w);
        } else {
            const double den = 1.0 / (va + vb + vc);
            at(vb * den, vc * den);
        }
        double d[3];
        sub(q, r, d);
        return dot(d, d);
    };
    const size_t tris = h.tri.size() / 9;
    size_t bestTri = tris;
    double best = 1e30;
    for (size_t i = 0; i < tris; i++)
        if (const double d = dist2(&h.tri[i * 9]); d < best) best = d, bestTri = i;
    if (bestTri == tris) return why = "no usable triangles", false;
    if (best > 2.25) return why = "the point isn't on the ship as drawn (" + std::to_string(std::sqrt(best)) + " from it)", false;
    if (!partOf(h, bestTri, v, pw, nw, out)) return why = "no model part drawn there", false;
    return true;
}

// the box round the target's last drawn triangles, in world space (its bottom: the Ship Editor stands a ship on the floor)
bool hullBox(double mn[3], double mx[3], std::string& why) {
    if (!sn::s_target.load()) return why = "no hull target (nodes.hull_target)", false;
    const gfx::Hull& h = gfx::pickHull();
    const u64 frame = gfx::pickHullFrame();
    if (h.tri.empty()) return why = "the ship hasn't been drawn yet", false;
    if (gfx::frames() > frame + 30) return why = "the ship isn't being drawn (off screen?)", false;
    sn::View v;
    if (!sn::viewOf(frame, v)) return why = "no camera view kept for the ship's draw", false;
    const double* m = v.m;
    const double M[3][3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    const double T[3] = {m[3], m[7], m[11]};
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                       M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    if (!(std::abs(det) > 1e-12)) return why = "the camera's view can't be inverted", false;
    double I[3][3];
    I[0][0] = (M[1][1] * M[2][2] - M[1][2] * M[2][1]) / det;
    I[0][1] = (M[0][2] * M[2][1] - M[0][1] * M[2][2]) / det;
    I[0][2] = (M[0][1] * M[1][2] - M[0][2] * M[1][1]) / det;
    I[1][0] = (M[1][2] * M[2][0] - M[1][0] * M[2][2]) / det;
    I[1][1] = (M[0][0] * M[2][2] - M[0][2] * M[2][0]) / det;
    I[1][2] = (M[0][2] * M[1][0] - M[0][0] * M[1][2]) / det;
    I[2][0] = (M[1][0] * M[2][1] - M[1][1] * M[2][0]) / det;
    I[2][1] = (M[0][1] * M[2][0] - M[0][0] * M[2][1]) / det;
    I[2][2] = (M[0][0] * M[1][1] - M[0][1] * M[1][0]) / det;
    for (int k = 0; k < 3; k++) mn[k] = 1e30, mx[k] = -1e30;
    const size_t verts = h.tri.size() / 3;
    for (size_t i = 0; i < verts; i++) {
        const float* a = &h.tri[i * 3];
        const double pc[3] = {a[0] - T[0], a[1] - T[1], a[2] - T[2]};
        for (int r = 0; r < 3; r++) {
            const double w = I[r][0] * pc[0] + I[r][1] * pc[1] + I[r][2] * pc[2];
            if (!std::isfinite(w)) continue;
            mn[r] = std::min(mn[r], w), mx[r] = std::max(mx[r], w);
        }
    }
    if (!(mn[0] <= mx[0] && mn[1] <= mx[1] && mn[2] <= mx[2])) return why = "no usable triangles", false;
    return true;
}

}  // namespace

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("nodes");

    // nodes.list(class) -> { {name, x, y, z, nx, ny, nz, tags = {...}, from}, ... }: the ship class's nodes (its own
    // axes: right, up, forward from its origin, at its real size), the base set then the mods'
    t["list"] = [](sol::this_state ts, int cls) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        std::lock_guard lk(s_mu);
        int i = 1;
        for (const Node& n : nodesOf(cls)) out[i++] = toLua(lua, n);
        return out;
    };
    // nodes.find(class, tag) -> the nodes with this tag (as nodes.list)
    t["find"] = [](sol::this_state ts, int cls, const std::string& tag) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        std::lock_guard lk(s_mu);
        int i = 1;
        for (const Node& n : nodesOf(cls))
            if (std::find(n.tags.begin(), n.tags.end(), tag) != n.tags.end()) out[i++] = toLua(lua, n);
        return out;
    };
    // nodes.save(class, list [, ship name]) -> true, path | false, why: writes the base set <exe>\nodes\class_XX.json
    // (the Ship Editor). list as nodes.list gives it (name, x, y, z, nx, ny, nz, part, px .. pnz, tags).
    t["save"] = [](int cls, sol::table list, sol::optional<std::string> shipName) -> std::tuple<bool, std::string> {
        const fs::path root = folder();
        if (root.empty()) return {false, "the program's folder is unknown"};
        json arr = json::array();
        for (size_t i = 1; i <= list.size(); i++) {
            const sol::object o = list[i];
            if (o.get_type() != sol::type::table) continue;
            const sol::table e = o.as<sol::table>();
            const std::string name = e.get_or("name", std::string());
            const double p[3] = {e.get_or("x", 0.0), e.get_or("y", 0.0), e.get_or("z", 0.0)};
            const double n[3] = {e.get_or("nx", 0.0), e.get_or("ny", 1.0), e.get_or("nz", 0.0)};
            if (name.empty() || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            json j = json::object();
            j["name"] = name;
            j["pos"] = {round3(p[0]), round3(p[1]), round3(p[2])};
            j["normal"] = {round3(n[0]), round3(n[1]), round3(n[2])};
            if (const Node pn = fromLua(e); pn.part) {
                j["part"] = pn.part;
                j["part_pos"] = {round3(pn.ppos[0]), round3(pn.ppos[1]), round3(pn.ppos[2])};
                j["part_normal"] = {round3(pn.pnormal[0]), round3(pn.pnormal[1]), round3(pn.pnormal[2])};
            }
            json tags = json::array();
            if (const sol::optional<sol::table> tt = e.get<sol::optional<sol::table>>("tags"))
                for (size_t k = 1; k <= tt->size(); k++)
                    if (const sol::optional<std::string> s = (*tt)[k].get<sol::optional<std::string>>(); s && !s->empty()) tags.push_back(*s);
            j["tags"] = tags;
            arr.push_back(j);
        }
        char cid[16];
        std::snprintf(cid, sizeof cid, "0x%02X", unsigned(cls) & 0xFFu);
        json doc = json::object();
        doc["_about"] = "Ship nodes (mods\\ship_editor, EXTRAS > SHIP EDITOR): points on this ship's hull for mods (nodes.list / "
                        "nodes.find / nodes.world). pos: the ship's own axes (right, up, forward from its origin) at its real size, as "
                        "placed; normal: out of the hull. part: the model part (model node) it was placed on, part_pos / part_normal "
                        "the same spot in that part's own axes (it moves with the part). A mod's own nodes\\" + fileName(cls) +
                        " adds nodes or replaces ones of the same name.";
        doc["class"] = cid;
        if (shipName && !shipName->empty()) doc["ship"] = *shipName;
        doc["nodes"] = arr;
        if (const json old = readJson(root / fileName(cls)); old.is_object() && old.contains("settings"))
            doc["settings"] = old["settings"];  // (the ship's settings stay: nodes.set_settings)
        std::error_code ec;
        fs::create_directories(root, ec);
        const fs::path p = root / fileName(cls);
        fs::path tmp = p;
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return {false, "cannot write " + utf8Of(tmp)};
            f << doc.dump(2) << "\n";
        }
        fs::rename(tmp, p, ec);
        if (ec) return {false, "cannot write " + utf8Of(p) + ": " + ec.message()};
        {
            std::lock_guard lk(s_mu);
            s_cache.erase(cls), s_settings.erase(cls);
        }
        logf("nodes", "saved %zu node(s) of class 0x%02X to %s", arr.size(), unsigned(cls) & 0xFFu, utf8Of(p).c_str());
        return {true, utf8Of(p)};
    };
    // nodes.settings(class [, key]) -> the ship's settings table (key: one mod's part of it, e.g. "extra_guns"), or nil:
    // the "settings" of its base file and the mods' nodes files (later ones change single fields)
    t["settings"] = [](sol::this_state ts, int cls, sol::optional<std::string> key) -> sol::object {
        sol::state_view lua(ts);
        std::lock_guard lk(s_mu);
        nodesOf(cls);
        const json& s = s_settings[cls];
        if (!key) return s.is_object() && !s.empty() ? jsonToLua(lua, s) : sol::make_object(lua, sol::lua_nil);
        return s.is_object() && s.contains(*key) ? jsonToLua(lua, s[*key]) : sol::make_object(lua, sol::lua_nil);
    };
    // nodes.set_settings(class, key, table | nil) -> true, path | false, why: writes that key's settings into the base
    // file <exe>\nodes\class_XX.json (nil removes it), keeping its nodes (the Ship Editor's ship panels)
    t["set_settings"] = [](int cls, const std::string& key, sol::object value) -> std::tuple<bool, std::string> {
        const fs::path root = folder();
        if (root.empty()) return {false, "the program's folder is unknown"};
        if (key.empty()) return {false, "no key"};
        const fs::path p = root / fileName(cls);
        json doc = readJson(p);
        if (!doc.is_object()) {
            char cid[16];
            std::snprintf(cid, sizeof cid, "0x%02X", unsigned(cls) & 0xFFu);
            doc = json::object();
            doc["class"] = cid;
            doc["nodes"] = json::array();
        }
        if (!doc.contains("settings") || !doc["settings"].is_object()) doc["settings"] = json::object();
        if (value.get_type() == sol::type::lua_nil) doc["settings"].erase(key);
        else doc["settings"][key] = luaToJson(value);
        if (doc["settings"].empty()) doc.erase("settings");
        std::error_code ec;
        fs::create_directories(root, ec);
        fs::path tmp = p;
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return {false, "cannot write " + utf8Of(tmp)};
            f << doc.dump(2) << "\n";
        }
        fs::rename(tmp, p, ec);
        if (ec) return {false, "cannot write " + utf8Of(p) + ": " + ec.message()};
        {
            std::lock_guard lk(s_mu);
            s_cache.erase(cls), s_settings.erase(cls);
        }
        logf("nodes", "class 0x%02X settings \"%s\" saved to %s", unsigned(cls) & 0xFFu, key.c_str(), utf8Of(p).c_str());
        return {true, utf8Of(p)};
    };
    // nodes.reload(): the files read again on next use (after editing one by hand)
    t["reload"] = []() {
        std::lock_guard lk(s_mu);
        s_cache.clear(), s_settings.clear();
    };
    // nodes.folder() -> the base set's folder (<exe>\nodes)
    t["folder"] = []() { return utf8Of(folder()); };
    // nodes.hull_target(address | nil): the object whose hull nodes.pick() casts against (its address, as
    // camera.get_selected / stats.object give it). The Ship Editor sets its ship.
    t["hull_target"] = [](sol::optional<double> addr) {
        const u32 a = addr ? u32(int64_t(*addr)) : 0;
        sn::s_target.store(a);
        if (!a) sn::s_logged.store(0);
    };
    // nodes.hull_box() -> {x1, y1, z1, x2, y2, z2}: the hull target's box as last drawn (world space, at its drawn scale),
    // or nil, why
    t["hull_box"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        double mn[3], mx[3];
        std::string why;
        if (!hullBox(mn, mx, why)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        sol::table b = lua.create_table();
        b["x1"] = mn[0], b["y1"] = mn[1], b["z1"] = mn[2], b["x2"] = mx[0], b["y2"] = mx[1], b["z2"] = mx[2];
        return {sol::make_object(ts, b), sol::make_object(ts, sol::lua_nil)};
    };
    // nodes.pick() -> {x, y, z, nx, ny, nz, distance} where the mouse pointer's ray (hangar bay or free camera) meets the hull
    // target as it was last drawn (world; the normal out of the hull), or nil, why
    t["pick"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        Hit h{};
        Part part;
        std::string why;
        if (!pick(h, why, &part)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        sol::table r = lua.create_table();
        r["x"] = h.p[0], r["y"] = h.p[1], r["z"] = h.p[2];
        r["nx"] = h.n[0], r["ny"] = h.n[1], r["nz"] = h.n[2];
        r["distance"] = h.t;
        if (part.node) partToLua(lua, r, part);
        return {sol::make_object(ts, r), sol::make_object(ts, sol::lua_nil)};
    };
    // nodes.get_part(x, y, z [, nx, ny, nz]) -> {part, px, py, pz, pnx, pny, pnz} for a world point on the hull target as
    // last drawn (its normal, default up): the model part drawn nearest it and the point in that part's own axes, or nil,
    // why (the Ship Editor files a node placed before parts were kept onto its part)
    t["get_part"] = [](sol::this_state ts, double x, double y, double z, sol::optional<double> nx, sol::optional<double> ny,
                       sol::optional<double> nz) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        const double pw[3] = {x, y, z};
        double nw[3] = {nx.value_or(0.0), ny.value_or(1.0), nz.value_or(0.0)};
        unit(nw);
        Part part;
        std::string why;
        if (!partAt(pw, nw, part, why)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        return {sol::make_object(ts, partToLua(lua, lua.create_table(), part)), sol::make_object(ts, sol::lua_nil)};
    };
    // nodes.to_part(handle, part, x, y, z [, nx, ny, nz]) -> {part, px, py, pz, pnx, pny, pnz}: a spot (and normal) in the
    // object's own axes (real size) put into that model part's own axes as the model is posed now, or nil, why (the
    // Ship Editor keeps a node on its part when it is nudged, turned or mirrored)
    t["to_part"] = [](sol::this_state ts, double hd, int node, double x, double y, double z, sol::optional<double> nx,
                      sol::optional<double> ny, sol::optional<double> nz) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        const auto fail = [&](const char* why) { return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)}; };
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return fail("no such object");
        double R[3][3], tr[3], Ri[3][3];
        if (!partPose(obj, node, R, tr) || !invert3(R, Ri)) return fail("no such part posed in its model");
        double no[3] = {nx.value_or(0.0), ny.value_or(1.0), nz.value_or(0.0)};
        const double q[3] = {x - tr[0], y - tr[1], z - tr[2]};
        Part p;
        p.node = node;
        for (int r = 0; r < 3; r++) {
            p.p[r] = Ri[r][0] * q[0] + Ri[r][1] * q[1] + Ri[r][2] * q[2];
            p.n[r] = R[0][r] * no[0] + R[1][r] * no[1] + R[2][r] * no[2];
        }
        unit(p.n);
        return {sol::make_object(ts, partToLua(lua, lua.create_table(), p)), sol::make_object(ts, sol::lua_nil)};
    };
    // nodes.to_world(handle, node) -> x, y, z, nx, ny, nz: a node table (as nodes.list gives it) on that object in the world
    // now: on its part as the model is posed now (a walker's head, a turret's gun), else in the object's own axes; at its
    // drawn size (world.scale). nil when the object is gone
    t["to_world"] = [](sol::this_state ts, double hd, sol::table e) -> std::tuple<sol::object, sol::object, sol::object,
                                                                               sol::object, sol::object, sol::object> {
        const auto nil = sol::make_object(ts, sol::lua_nil);
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        double W[3][3], pos[3];
        if (!obj || !objPose(obj, W, pos)) return {nil, nil, nil, nil, nil, nil};
        double o[3], no[3], w[3], nw[3];
        placeNow(obj, fromLua(e), o, no);
        for (int k = 0; k < 3; k++) {
            w[k] = pos[k] + o[0] * W[0][k] + o[1] * W[1][k] + o[2] * W[2][k];
            nw[k] = no[0] * W[0][k] + no[1] * W[1][k] + no[2] * W[2][k];
        }
        unit(nw);
        auto f = [&](double v) { return sol::make_object(ts, v); };
        return {f(w[0]), f(w[1]), f(w[2]), f(nw[0]), f(nw[1]), f(nw[2])};
    };
    // nodes.world(handle, name | index) -> x, y, z, nx, ny, nz: one of that object's nodes in the world now (nil when
    // the object or the node is gone; nodes.to_world: on its part as posed now). Follows world.scale'd objects.
    lua.script(R"lua(
local nodes, world = nodes, world
function nodes.world(h, which)
    local info = world.info(h)
    if not info or not info.class then return nil end
    local list, n = nodes.list(info.class), nil
    if type(which) == "number" then n = list[which]
    else for _, e in ipairs(list) do if e.name == which then n = e break end end end
    if not n then return nil end
    return nodes.to_world(h, n)
end
)lua");
}

void reset() {
    sn::s_target.store(0);
    sn::s_logged.store(0);
    std::lock_guard lk(s_mu);
    s_cache.clear(), s_settings.clear();
}

}  // namespace rt::lua::shipnodes

std::vector<std::array<double, 3>> rt::shipnodes::nodePoints(int cls, const std::string& nameOrTag) {
    namespace ln = ::rt::lua::shipnodes;
    std::lock_guard lk(ln::s_mu);
    std::vector<std::array<double, 3>> out;
    const auto& list = ln::nodesOf(cls);
    for (const auto& n : list)
        if (n.name == nameOrTag) return {{n.pos[0], n.pos[1], n.pos[2]}};
    for (const auto& n : list)
        if (std::find(n.tags.begin(), n.tags.end(), nameOrTag) != n.tags.end()) out.push_back({n.pos[0], n.pos[1], n.pos[2]});
    return out;
}
