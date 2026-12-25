// Placed custom models: see placed_models.h (LUA-API.md "Placed custom models").
#include "placed_models.h"
#include "lua_core.h"
#include "model_collision.h"
#include "model_damage.h"
#include "model_settings.h"
#include "rl_import.h"
#include "runtime.h"
#include "weapon_models.h"
#include "world_spawn.h"
#include "camera_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace rt::pmodels {
namespace detail {
constexpr size_t kMax = 256;
std::mutex s_mu;
std::map<int, PlacedModel> s_placed;
int s_next = 1;
int s_sel = 0;        // the editor's selected one (0 none)
int s_picks = 0;      // clicks that picked one (Lua: the panel opens on a pick)
unsigned s_gen = 1;   // generation()
struct Drop {
    int id;
    double eye[3], dir[3];
};
std::vector<Drop> s_drops;  // dropAtPointer, done by frame
bool s_show = false;  // dots drawn and clickable (the level editor in level edit)

constexpr double kGroundHold = 15.0;  // (the level editor's: nearer the ground than this when a move starts = on it)
Arm s_arm;
Key s_key;
std::map<std::string, Bound> s_bounds;

bool finite3(const double v[3]) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
double clampScale(double s, double was) { return std::isfinite(s) ? std::clamp(s, 0.01, 1000.0) : was; }
double wrapDeg(double d) {
    if (!std::isfinite(d)) return 0;
    d = std::fmod(d, 360.0);
    return d < 0 ? d + 360.0 : d;
}
std::string check(const PlacedModel& p) {
    if (p.model.empty()) return "no model";
    if (rlimport::isRl(p.model)) {  // (Rogue Leader's own model: fine while it is being made; drawn once it is ready)
        if (std::string why; rlimport::request(p.model, &why) == rlimport::State::Failed) return why;
    } else if (!wmodels::exists(p.model)) {
        return "no objects\\models\\" + p.model + ".glb";
    }
    if (!finite3(p.pos)) return "no position";
    return "";
}
// an "rl:" name as rl_import keeps it ("rl:StarDest" -> "rl:stardest@low"); other names as they are
std::string nameOf(const std::string& model) {
    if (!rlimport::isRl(model)) return model;
    const std::string c = rlimport::canonical(model);
    return c.empty() ? model : c;
}
}  // namespace detail
using namespace detail;

bool defaultSolid(const std::string& model) { return !rlimport::isRl(model); }

int add(const PlacedModel& p, std::string& why) {
    std::lock_guard lk(s_mu);
    if (s_placed.size() >= kMax) return why = "256 models already", 0;
    if (why = check(p); !why.empty()) return 0;
    PlacedModel e = p;
    e.model = nameOf(p.model);
    e.id = p.id > 0 && !s_placed.count(p.id) ? p.id : s_next;
    e.scale = clampScale(p.scale, 1.0);
    e.brightness = std::isfinite(p.brightness) ? std::clamp(p.brightness, 0.0, 4.0) : 1.0;
    for (double& r : e.rot) r = wrapDeg(r);
    s_next = std::max(s_next, e.id + 1);
    s_placed[e.id] = e;
    s_gen++;
    return e.id;
}

std::string set(const PlacedModel& p) {
    std::lock_guard lk(s_mu);
    const auto it = s_placed.find(p.id);
    if (it == s_placed.end()) return "no such model";
    PlacedModel n = p;
    n.model = nameOf(p.model);
    n.scale = clampScale(p.scale, it->second.scale);
    n.brightness = std::isfinite(p.brightness) ? std::clamp(p.brightness, 0.0, 4.0) : it->second.brightness;
    for (double& r : n.rot) r = wrapDeg(r);
    if (const std::string why = check(n); !why.empty()) return why;
    it->second = n;
    s_gen++;
    return "";
}

bool remove(int id) {
    std::lock_guard lk(s_mu);
    if (!s_placed.erase(id)) return false;
    s_gen++;
    if (s_sel == id) s_sel = 0;
    return true;
}

void clear() {
    {
        std::lock_guard lk(s_mu);
        s_placed.clear();
        s_next = 1, s_sel = 0;
        s_gen++;
    }
    mdamage::clear();  // (their health)
}

std::vector<PlacedModel> list() {
    std::lock_guard lk(s_mu);
    std::vector<PlacedModel> out;
    for (const auto& [id, e] : s_placed) out.push_back(e);
    return out;
}

nlohmann::json toJson() {
    std::lock_guard lk(s_mu);
    nlohmann::json a = nlohmann::json::array();
    const auto r1 = [](double v) { return std::round(v * 10.0) / 10.0; };
    for (const auto& [id, e] : s_placed) {
        nlohmann::json o = {{"id", id}, {"model", e.model}, {"pos", {r1(e.pos[0]), r1(e.pos[1]), r1(e.pos[2])}}};
        if (e.rot[0] != 0 || e.rot[1] != 0 || e.rot[2] != 0) o["rot"] = {r1(e.rot[0]), r1(e.rot[1]), r1(e.rot[2])};
        if (e.scale != 1.0) o["scale"] = std::round(e.scale * 1000.0) / 1000.0;
        if (e.solid != defaultSolid(e.model)) o["solid"] = e.solid;
        if (e.brightness != 1.0) o["brightness"] = std::round(e.brightness * 1000.0) / 1000.0;
        a.push_back(std::move(o));
    }
    return a;
}

int load(const nlohmann::json& a, std::string& why) {
    clear();
    if (!a.is_array()) return 0;
    int n = 0;
    for (const auto& o : a) {
        if (!o.is_object() || !o.contains("model") || !o["model"].is_string() || !o.contains("pos") || !o["pos"].is_array() ||
            o["pos"].size() != 3) {
            why = "a model without model / pos [x, y, z] skipped";
            continue;
        }
        PlacedModel p;
        p.model = o["model"].get<std::string>();
        bool ok = true;
        for (int k = 0; k < 3; k++) ok = ok && o["pos"][k].is_number(), p.pos[k] = ok ? o["pos"][k].get<double>() : 0;
        if (!ok) { why = "a model's pos is not 3 numbers"; continue; }
        if (o.contains("rot") && o["rot"].is_array() && o["rot"].size() == 3)
            for (int k = 0; k < 3; k++) p.rot[k] = o["rot"][k].is_number() ? o["rot"][k].get<double>() : 0;
        if (o.contains("id") && o["id"].is_number_integer()) p.id = o["id"].get<int>();
        if (o.contains("scale") && o["scale"].is_number()) p.scale = o["scale"].get<double>();
        if (o.contains("brightness") && o["brightness"].is_number()) p.brightness = o["brightness"].get<double>();
        p.solid = o.contains("solid") && o["solid"].is_boolean() ? o["solid"].get<bool>() : defaultSolid(p.model);
        std::string w;
        if (add(p, w)) n++;
        else why = p.model + ": " + w;
    }
    return n;
}

int selected(int* picks) {
    std::lock_guard lk(s_mu);
    if (picks) *picks = s_picks;
    return s_sel;
}
void select(int id) {
    std::lock_guard lk(s_mu);
    s_sel = s_placed.count(id) ? id : 0;
}
void show(bool on) {
    std::lock_guard lk(s_mu);
    s_show = on;
}
bool shown() {
    std::lock_guard lk(s_mu);
    return s_show;
}

// yaw about +y (0 faces +z, 90 faces +x), then pitch about the model's x (+: nose up), then roll about its z; x scale
void detail::matrixOf(const PlacedModel& e, float out[9]) {
    const double k = 3.14159265358979 / 180.0;
    const double cy = std::cos(e.rot[0] * k), sy = std::sin(e.rot[0] * k);
    const double cp = std::cos(-e.rot[1] * k), sp = std::sin(-e.rot[1] * k);
    const double cr = std::cos(e.rot[2] * k), sr = std::sin(e.rot[2] * k);
    const double ry[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy};
    const double rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp};
    const double rz[9] = {cr, -sr, 0, sr, cr, 0, 0, 0, 1};
    double t[9], r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            t[i * 3 + j] = 0;
            for (int q = 0; q < 3; q++) t[i * 3 + j] += rx[i * 3 + q] * rz[q * 3 + j];
        }
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            r[i * 3 + j] = 0;
            for (int q = 0; q < 3; q++) r[i * 3 + j] += ry[i * 3 + q] * t[q * 3 + j];
        }
    for (int i = 0; i < 9; i++) out[i] = float(r[i] * e.scale);
}

void dropAtPointer(int id, const double eye[3], const double dir[3]) {
    std::lock_guard lk(s_mu);
    Drop d{id, {eye[0], eye[1], eye[2]}, {dir[0], dir[1], dir[2]}};
    s_drops.push_back(d);
}

void frame(Ctx& c) {
    const bool madeRl = rlimport::poll();  // (rl: models finished on their thread: registered; collision rebuilt for them)
    std::vector<Drop> drops;
    std::vector<std::string> need;  // models whose size isn't known yet (the editor's boxes)
    struct Moving {
        int id = 0, ground = 0;
        double start[3] = {0, 0, 0}, x = 0, z = 0;
        std::string model;
    } mv;
    {
        std::lock_guard lk(s_mu);
        if (madeRl) s_gen++;
        drops.swap(s_drops);
        if (s_show)
            for (const auto& [id, e] : s_placed) {
                Bound& b = s_bounds[e.model];
                if (!b.ok && --b.retry <= 0) b.retry = 120, need.push_back(e.model);  // (an rl: model still being made: later)
            }
        if (s_key.on && s_key.mode == 0 && !s_key.grid && s_key.axis != 3 && s_key.ground != 2)
            if (const auto it = s_placed.find(s_key.id); it != s_placed.end()) {
                mv.id = s_key.id, mv.ground = s_key.ground, mv.x = it->second.pos[0], mv.z = it->second.pos[2], mv.model = it->second.model;
                std::memcpy(mv.start, s_key.start, sizeof mv.start);
            }
    }
    std::sort(need.begin(), need.end());
    need.erase(std::unique(need.begin(), need.end()), need.end());
    for (const std::string& name : need) {
        wmodels::Info i;
        std::string why;
        if (!wmodels::info(name, i, why) || !(i.radius > 0)) continue;
        std::lock_guard lk(s_mu);
        Bound& b = s_bounds[name];
        b.ok = true, b.radius = i.radius, b.bottom = i.bottom, b.top = i.top;
    }
    // moving one: it slides over the ground, keeping its height over it (as the free camera's ground objects); a ship
    // model only when it stood on the ground as the move started. The ground it stands on is never its own roof (a
    // solid model's roof counts as ground: model_collision.cpp), nor, as the move starts, a roof over its base (a
    // pasted copy inside its original)
    mcoll::setIgnored(mv.id);
    if (mv.id) {
        double gy;
        if (mv.ground == 0) {
            const bool ship = mv.model.rfind("rl:", 0) == 0 || msettings::get(mv.model).type == "ship";  // (rl: Rogue Leader's ships)
            const bool on = worldspawn::groundBelow(c, mv.start[0], mv.start[1], mv.start[2], kGroundHold, gy) &&
                            (!ship || std::abs(mv.start[1] - gy) <= kGroundHold);
            std::lock_guard lk(s_mu);
            if (s_key.on && s_key.id == mv.id) s_key.ground = on ? 1 : 2, s_key.groundOff = on ? mv.start[1] - gy : 0;
        } else if (worldspawn::groundHeight(c, mv.x, mv.z, gy)) {
            std::lock_guard lk(s_mu);
            if (s_key.on && s_key.id == mv.id && s_key.ground == 1 && s_key.axis != 3)
                if (const auto it = s_placed.find(mv.id); it != s_placed.end()) it->second.pos[1] = gy + s_key.groundOff;
        }
    }
    for (const Drop& d : drops) {
        mcoll::setIgnored(d.id);  // (not onto its own roof)
        // along the ray until it is under the ground (as world.spawn at_pointer), then halved down to half a unit
        const auto under = [&](double t) {
            double y;
            return worldspawn::groundHeight(c, d.eye[0] + d.dir[0] * t, d.eye[2] + d.dir[2] * t, y) && d.eye[1] + d.dir[1] * t <= y;
        };
        double hit = -1;
        for (double t = 10.0, prev = 0.0; t <= 20000.0; prev = t, t += std::max(10.0, t * 0.02))
            if (under(t)) {
                double lo = prev, hi = t;
                for (int i = 0; i < 16 && hi - lo > 0.5; i++) (under((lo + hi) * 0.5) ? hi : lo) = (lo + hi) * 0.5;
                hit = hi;
                break;
            }
        if (hit < 0) {
            logf("models", "placed model %d: no ground under the pointer, left 300 along it", d.id);
            continue;
        }
        double at[3];
        for (int k = 0; k < 3; k++) at[k] = d.eye[k] + d.dir[k] * hit;
        if (double y; worldspawn::groundHeight(c, at[0], at[2], y)) at[1] = y;
        std::lock_guard lk(s_mu);
        if (const auto it = s_placed.find(d.id); it != s_placed.end()) {
            for (int k = 0; k < 3; k++) it->second.pos[k] = at[k];
            s_gen++;
        }
    }
    mcoll::setIgnored(0);
}

unsigned generation() {
    std::lock_guard lk(s_mu);
    return s_gen;
}
void touch() {
    std::lock_guard lk(s_mu);
    s_gen++;
}

std::vector<Instance> instances() {
    std::lock_guard lk(s_mu);
    std::vector<Instance> out;
    out.reserve(s_placed.size());
    for (const auto& [id, e] : s_placed) {
        Instance i;
        i.id = id;
        i.model = e.model;
        // destroyed (model_damage.cpp): its dead model, or nothing
        if (std::string dead; const int as = mdamage::drawAs(id, e.model, dead)) {
            if (as == 2) continue;
            i.model = std::move(dead);
        }
        i.solid = e.solid;
        i.brightness = float(e.brightness);
        matrixOf(e, i.m);
        for (int k = 0; k < 3; k++) i.pos[k] = float(e.pos[k]);
        out.push_back(std::move(i));
    }
    return out;
}

}  // namespace rt::pmodels

// ---- Lua ------------------------------------------------------------------------------------------------------------
namespace rt::lua::pmodels {
namespace pm = ::rt::pmodels;

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    // read { model =, x =, y =, z =, yaw =, pitch =, roll =, scale =, solid =, brightness = } over p
    const auto read = [](sol::table t, pm::PlacedModel& p) {
        if (const sol::optional<std::string> m = t["model"]; m) p.model = *m;
        const char* keys[3] = {"x", "y", "z"};
        for (int k = 0; k < 3; k++)
            if (const sol::optional<double> v = t[keys[k]]; v && std::isfinite(*v)) p.pos[k] = *v;
        const char* rots[3] = {"yaw", "pitch", "roll"};
        for (int k = 0; k < 3; k++)
            if (const sol::optional<double> v = t[rots[k]]; v && std::isfinite(*v)) p.rot[k] = *v;
        if (const sol::optional<double> v = t["scale"]; v && std::isfinite(*v)) p.scale = *v;
        if (const sol::optional<bool> v = t["solid"]; v) p.solid = *v;
        if (const sol::optional<double> v = t["brightness"]; v && std::isfinite(*v)) p.brightness = *v;
    };
    const auto row = [](sol::state_view& L, const pm::PlacedModel& e) {
        sol::table r = L.create_table();
        r["id"] = e.id, r["model"] = e.model, r["x"] = e.pos[0], r["y"] = e.pos[1], r["z"] = e.pos[2];
        r["yaw"] = e.rot[0], r["pitch"] = e.rot[1], r["roll"] = e.rot[2], r["scale"] = e.scale;
        r["solid"] = e.solid, r["brightness"] = e.brightness;
        return r;
    };
    // placed.add_model{model, x, y, z (or at_pointer = true) [, yaw, pitch, roll, scale, solid, brightness]} -> id, or nil
    // and why (brightness: its lit colours x this, 1; 0.8 a little darker)
    // (at_pointer = true in place of x, y, z: where the free camera's mouse pointer meets the ground, the next frame)
    ::rt::lua::apiTable(world.lua_state(), "placed")["add_model"] = [read](sol::table t, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const bool atPointer = t.get_or("at_pointer", false);
        double eye[3], dir[3];
        if (atPointer && !::rt::cam::pointerRay(eye, dir))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("no mouse pointer (free camera off)"))};
        if (!atPointer && !(t["x"].valid() && t["y"].valid() && t["z"].valid()))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("give x, y, z"))};
        pm::PlacedModel p;
        read(t, p);
        if (!t["solid"].valid()) p.solid = pm::defaultSolid(p.model);  // (rl: models are decoration: not solid unless asked)
        if (atPointer)
            for (int k = 0; k < 3; k++) p.pos[k] = eye[k] + dir[k] * 300.0;
        p.id = 0;
        std::string why;
        const int id = pm::add(p, why);
        if (!id) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        if (atPointer) pm::dropAtPointer(id, eye, dir);
        return {sol::make_object(ts, id), sol::make_object(ts, sol::lua_nil)};
    };
    // placed.set_model(id, {any of model, x, y, z, yaw, pitch, roll, scale, solid, brightness}) -> true, or false and why
    ::rt::lua::apiTable(world.lua_state(), "placed")["set_model"] = [read](int id, sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        for (const pm::PlacedModel& e : pm::list()) {
            if (e.id != id) continue;
            pm::PlacedModel p = e;
            read(t, p);
            p.id = id;
            const std::string why = pm::set(p);
            if (!why.empty()) return {false, sol::make_object(ts, why)};
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        return {false, sol::make_object(ts, std::string("no such model"))};
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["remove_model"] = [](int id) { return pm::remove(id); };
    ::rt::lua::apiTable(world.lua_state(), "placed")["list_models"] = [row](sol::this_state ts) {
        sol::state_view L(ts);
        sol::table out = L.create_table();
        for (const pm::PlacedModel& e : pm::list()) out.add(row(L, e));
        return out;
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["get_selected_model"] = [](sol::this_state ts) -> std::tuple<sol::object, int> {
        int picks = 0;
        const int id = pm::selected(&picks);
        return {id ? sol::make_object(ts, id) : sol::make_object(ts, sol::lua_nil), picks};
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["set_selected_model"] = [](sol::optional<int> id) { pm::select(id.value_or(0)); };
    ::rt::lua::apiTable(world.lua_state(), "placed")["show_models"] = [](sol::optional<bool> on) {
        if (on) pm::show(*on);
        return pm::shown();
    };
    // placed.model_files() -> the .glb names found (objects\models\ next to the exe, mods', the level's; sorted). Not the
    // sprite trees (sprite_*: leveleditor\models\, planted with TERRAIN > TREES, trees.cpp)
    ::rt::lua::apiTable(world.lua_state(), "placed")["model_files"] = [](sol::this_state ts) {
        sol::state_view L(ts);
        sol::table out = L.create_table();
        for (const std::string& n : ::rt::wmodels::names())
            if (n.rfind("sprite_", 0) != 0) out.add(n);
        return out;
    };
    // placed.model_info(name) -> { triangles, parts, textures, radius, height, bottom } (reads the file), or nil and why
    ::rt::lua::apiTable(world.lua_state(), "placed")["model_info"] = [](const std::string& name, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        ::rt::wmodels::Info i;
        std::string why;
        if (!::rt::wmodels::info(name, i, why)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        sol::state_view L(ts);
        sol::table r = L.create_table();
        r["triangles"] = i.triangles, r["parts"] = i.parts, r["textures"] = i.textures;
        r["radius"] = i.radius, r["height"] = i.top - i.bottom, r["bottom"] = i.bottom;
        return {sol::make_object(ts, r), sol::make_object(ts, sol::lua_nil)};
    };
}
}  // namespace rt::lua::pmodels
