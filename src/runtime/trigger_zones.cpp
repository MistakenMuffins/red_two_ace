// Trigger zones: see trigger_zones.h. Lua: `trigger.*` (API\LUA-API.md "Trigger zones").
#include "trigger_zones.h"
#include "lua_core.h"

#include "ai_brain.h"

#include "game_addrs.h"
#include "play_mode.h"
#include "world_spawn.h"
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace rt::lua::trigzone {
// (below: events.on("trigger") handlers, then the zone's script; handle 0 = the player)
void raise(const std::string& name, const std::string& script, const char* what, u32 handle);
}

namespace rt::trigzone {
namespace detail {
std::mutex s_mu;
std::vector<Zone> s_zones;
std::string s_sel;         // the selected zone ("" none)
bool s_show = false;       // drawn (the level editor in level edit)
bool s_edit = false;       // its clicks (the TRIGGERS panel is open)
std::set<std::string> s_only;  // trigger.show_only: only these zones are drawn and picked (the level editor's wave bar)
bool s_onlyOn = false;     //   (false: every zone)
int s_picked = 0;          // clicks that picked a zone with the panel closed (trigger.get_picked: the editor opens TRIGGERS)
std::unordered_map<std::string, Style> s_styles;  // trigger.set_styles (kept through levels and Ctrl+R: the tool sets them again)

bool shown(const Zone& z) { return !s_onlyOn || s_only.count(z.name) != 0; }

Zone* find(const std::string& name) {
    for (Zone& z : s_zones)
        if (z.name == name) return &z;
    return nullptr;
}

}  // namespace detail
using namespace detail;

namespace {
constexpr size_t kMaxZones = 64;
constexpr double kDefaultSize[3] = {600.0, 300.0, 600.0};

}  // namespace

void frame(Ctx& ctx, bool inMission, double) {
    struct Fired { std::string name, script; const char* what; u32 handle; };
    std::vector<Fired> fired;
    {
        std::lock_guard lk(s_mu);
        if (!inMission) {
            s_zones.clear(), s_sel.clear();
            s_show = s_edit = s_onlyOn = false, s_only.clear();
            return;
        }
        // ground zones: the middle on the ground under it; the footprint taken again when it moved or changed size
        for (Zone& z : s_zones) {
            if (!z.ground) continue;
            double gy = 0;
            if (worldspawn::groundHeight(ctx, z.c.x, z.c.z, gy) && std::isfinite(gy)) z.c.y = gy;
            if (!s_show) continue;
            if (!z.foot.empty() && z.footC.x == z.c.x && z.footC.z == z.c.z && z.footHalf.x == z.half.x && z.footHalf.z == z.half.z) continue;
            z.foot.assign(size_t((kFootN + 1) * (kFootN + 1)), float(z.c.y));
            for (int j = 0; j <= kFootN; j++)
                for (int i = 0; i <= kFootN; i++) {
                    const double x = z.c.x - z.half.x + 2.0 * z.half.x * i / kFootN, zz = z.c.z - z.half.z + 2.0 * z.half.z * j / kFootN;
                    double h = 0;
                    if (worldspawn::groundHeight(ctx, x, zz, h) && std::isfinite(h)) z.foot[size_t(j * (kFootN + 1) + i)] = float(h);
                }
            z.footC = z.c, z.footHalf = z.half;
        }
        const u32 craft = peekGuest32(gaddr::kPlayer);
        const bool flying = guestPtr(craft) && !playmode::craftless();
        const V3 p = flying ? V3{pkf(craft + 0xA8), pkf(craft + 0xAC), pkf(craft + 0xB0)} : V3{};
        // watched objects: also in the level editor's PLAY SCENE (no craft, the placed objects run; 2026-12-06:
        // his "Play" for the shuttle test). Never in plain edit mode
        const bool scene = worldspawn::scenePlaying();
        for (Zone& z : s_zones) {
            bool in = false;
            if (flying && std::isfinite(p.x + p.y + p.z))
                in = std::abs(p.x - z.c.x) <= z.half.x && std::abs(p.y - z.c.y) <= z.half.y && std::abs(p.z - z.c.z) <= z.half.z;
            if (!flying && !scene) {  // (no craft, no PLAY SCENE: edit mode, a respawn; nobody is inside, no event. Zones
                                      //  work in play only, 2026-12-06: in edit mode "what's a bug or not" gets confusing)
                z.inside = false;
                z.in.clear();
                continue;
            }
            if (flying && (z.who == Zone::Who::Player || z.who == Zone::Who::Any)) {
                if (in != z.inside) {
                    z.inside = in;
                    fired.push_back({z.name, z.script, in ? "enter" : "leave", 0});
                    logf("trigger", "player %s %s (%s)", in ? "entered" : "left", z.name.c_str(), z.action.c_str());
                }
            } else {
                z.inside = false;
            }
            if (z.who == Zone::Who::Player) continue;
            if (z.who == Zone::Who::Handle && z.whoId) {  // (its object made again: Stop, a saved level's start)
                u32 group = 0;
                const std::vector<u32> objs = worldspawn::objectsOfId(z.whoId, &group);
                u32 h = group ? worldspawn::spawnedHandle(group) : 0;
                if (!h && !objs.empty()) h = worldspawn::spawnedHandle(objs.front());
                if (h) z.whoVal = h;
            }
            // the watched objects (world.spawn's: placed in the editor, or a script's)
            std::vector<u32> now;
            for (const auto& [obj, cls] : worldspawn::spawnedObjects()) {
                if (z.who == Zone::Who::Class && cls != z.whoVal) continue;
                const u32 h = worldspawn::spawnedHandle(obj);
                if (!h || (z.who == Zone::Who::Handle && h != z.whoVal)) continue;
                const V3 q{pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0)};
                if (std::isfinite(q.x + q.y + q.z) && std::abs(q.x - z.c.x) <= z.half.x && std::abs(q.y - z.c.y) <= z.half.y &&
                    std::abs(q.z - z.c.z) <= z.half.z)
                    now.push_back(h);
            }
            for (const u32 h : now)
                if (std::find(z.in.begin(), z.in.end(), h) == z.in.end()) {
                    fired.push_back({z.name, z.script, "enter", h});
                    logf("trigger", "%08X entered %s (%s)", h, z.name.c_str(), z.action.c_str());
                }
            for (const u32 h : z.in)  // (a gone one just drops out, no event)
                if (std::find(now.begin(), now.end(), h) == now.end() && worldspawn::spawnedObject(h)) {
                    fired.push_back({z.name, z.script, "leave", h});
                    logf("trigger", "%08X left %s (%s)", h, z.name.c_str(), z.action.c_str());
                }
            z.in = std::move(now);
        }
    }
    for (const Fired& f : fired) rt::lua::trigzone::raise(f.name, f.script, f.what, f.handle);  // (outside the lock: handlers call trigger.*)
}

// an ai.target: an arrow on the ground pointing its yaw (where a landing craft's nose ends up, 2026-12-06), its

// ---- saved with the level (level.json "triggers", custom_level.cpp; 2026-12-08) ---------------------------
nlohmann::json zonesJson() {
    std::lock_guard lk(s_mu);
    const auto r1 = [](double v) { return std::round(v * 10.0) / 10.0; };
    nlohmann::json list = nlohmann::json::array();
    for (const Zone& z : s_zones) {
        nlohmann::json o = nlohmann::json::object();
        o["name"] = z.name;
        o["pos"] = {r1(z.c.x), r1(z.c.y), r1(z.c.z)};
        o["size"] = {r1(2.0 * z.half.x), r1(2.0 * z.half.y), r1(2.0 * z.half.z)};
        o["action"] = z.action;
        if (!z.target.empty()) o["target"] = z.target;
        if (!z.script.empty()) o["script"] = z.script;
        if (z.ground) o["ground"] = true;
        switch (z.who) {
        case Zone::Who::Player: break;  // (the default)
        case Zone::Who::Any: o["who"] = "any"; break;
        case Zone::Who::Class: o["who"] = {{"class", z.whoVal}}; break;
        case Zone::Who::Handle: {
            const u32 id = z.whoId ? z.whoId : worldspawn::placedId(double(z.whoVal));
            if (id) o["who"] = {{"id", id}};  // (a script's object with no placed id: watches the player again)
            break;
        }
        }
        list.push_back(o);
    }
    return list;
}
int loadZones(const nlohmann::json& list) {
    std::lock_guard lk(s_mu);
    s_zones.clear(), s_sel.clear();
    if (!list.is_array()) return 0;
    const auto v3 = [](const nlohmann::json& o, const char* k, V3& out) {
        if (!o.contains(k) || !o[k].is_array() || o[k].size() != 3) return false;
        for (int i = 0; i < 3; i++) {
            if (!o[k][i].is_number() || !std::isfinite(o[k][i].get<double>())) return false;
            at(out, i) = o[k][i].get<double>();
        }
        return true;
    };
    for (const nlohmann::json& o : list) {
        if (s_zones.size() >= kMaxZones) break;
        if (!o.is_object() || !o.contains("name") || !o["name"].is_string()) continue;
        Zone z;
        z.name = o["name"].get<std::string>();
        if (z.name.empty() || find(z.name)) continue;
        V3 size{kDefaultSize[0], kDefaultSize[1], kDefaultSize[2]};
        if (!v3(o, "pos", z.c)) continue;
        v3(o, "size", size);
        z.half = {std::max(kMinSize, size.x) * 0.5, std::max(kMinSize, size.y) * 0.5, std::max(kMinSize, size.z) * 0.5};
        if (o.contains("action") && o["action"].is_string()) z.action = o["action"].get<std::string>();
        if (o.contains("target") && o["target"].is_string()) z.target = o["target"].get<std::string>();
        if (o.contains("script") && o["script"].is_string()) z.script = o["script"].get<std::string>();
        if (o.contains("ground") && o["ground"].is_boolean()) z.ground = o["ground"].get<bool>();
        if (o.contains("who")) {
            const nlohmann::json& w = o["who"];
            if (w.is_string() && w.get<std::string>() == "any") z.who = Zone::Who::Any;
            else if (w.is_object() && w.contains("class") && w["class"].is_number_integer())
                z.who = Zone::Who::Class, z.whoVal = w["class"].get<u32>();
            else if (w.is_object() && w.contains("id") && w["id"].is_number_integer())
                z.who = Zone::Who::Handle, z.whoId = w["id"].get<u32>(), z.whoVal = 0;
        }
        s_zones.push_back(std::move(z));
    }
    return int(s_zones.size());
}
}  // namespace rt::trigzone

// ---- Lua -----------------------------------------------------------------------------------------------------------
namespace rt::lua::trigzone {
namespace {
using namespace rt::trigzone;
std::vector<Callback> s_events;
std::vector<std::pair<std::string, Callback>> s_scripts;  // trigger.script(name, fn)

sol::table entry(sol::state_view lv, const Zone& z) {
    sol::table t = lv.create_table();
    t["name"] = z.name;
    t["x"] = z.c.x, t["y"] = z.c.y, t["z"] = z.c.z;
    t["sx"] = 2.0 * z.half.x, t["sy"] = 2.0 * z.half.y, t["sz"] = 2.0 * z.half.z;
    t["action"] = z.action;
    t["target"] = z.target;
    t["script"] = z.script;
    t["ground"] = z.ground;
    switch (z.who) {
    case Zone::Who::Player: t["who"] = "player"; break;
    case Zone::Who::Any: t["who"] = "any"; break;
    case Zone::Who::Handle: t["who"] = double(z.whoVal); break;
    case Zone::Who::Class: t["who"] = lv.create_table_with("class", double(z.whoVal)); break;
    }
    t["inside"] = z.inside;
    sol::table in = lv.create_table();
    int i = 1;
    for (const u32 h : z.in) in[i++] = double(h);
    t["objects"] = in;  // the watched objects in it now
    return t;
}
// a name scripts can use: letters, digits and _, 1-32
bool goodName(const std::string& n) {
    if (n.empty() || n.size() > 32) return false;
    for (const char ch : n)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') return false;
    return true;
}
// fields from a Lua table onto a zone (x, y, z, sx, sy, sz, action, target)
void apply(Zone& z, const sol::table& t) {
    if (const sol::optional<double> v = t["x"]; v && std::isfinite(*v)) z.c.x = *v;
    if (const sol::optional<double> v = t["y"]; v && std::isfinite(*v)) z.c.y = *v;
    if (const sol::optional<double> v = t["z"]; v && std::isfinite(*v)) z.c.z = *v;
    if (const sol::optional<double> v = t["sx"]; v && std::isfinite(*v)) z.half.x = std::max(kMinSize, *v) * 0.5;
    if (const sol::optional<double> v = t["sy"]; v && std::isfinite(*v)) z.half.y = std::max(kMinSize, *v) * 0.5;
    if (const sol::optional<double> v = t["sz"]; v && std::isfinite(*v)) z.half.z = std::max(kMinSize, *v) * 0.5;
    if (const sol::optional<std::string> v = t["action"]; v) z.action = *v;
    if (const sol::optional<std::string> v = t["target"]; v) z.target = *v;
    if (const sol::optional<std::string> v = t["script"]; v) z.script = *v;
    if (const sol::optional<bool> v = t["ground"]; v && *v != z.ground) z.ground = *v, z.foot.clear();
    // who: "player" / "any" / a handle / {class = n}
    const sol::object w = t["who"];
    Zone::Who was = z.who;
    if (w.is<std::string>()) {
        const std::string s = w.as<std::string>();
        if (s == "player") z.who = Zone::Who::Player;
        else if (s == "any") z.who = Zone::Who::Any;
    } else if (w.get_type() == sol::type::number) {
        z.who = Zone::Who::Handle, z.whoVal = u32(int64_t(w.as<double>()));
        z.whoId = ::rt::worldspawn::placedId(w.as<double>());  // (found again when it is made again: Stop, a saved level)
    } else if (w.is<sol::table>()) {
        if (const sol::optional<double> c = w.as<sol::table>()["class"]; c) z.who = Zone::Who::Class, z.whoVal = u32(*c);
    }
    if (z.who != was) z.in.clear();
}
using Res = std::tuple<sol::object, sol::object>;
Res fail(sol::this_state ts, const std::string& why) { return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)}; }
}  // namespace

void raise(const std::string& name, const std::string& script, const char* what, u32 handle) {
    for (size_t i = 0; i < s_events.size(); i++) {  // (by index: a handler may add handlers)
        const Callback cb = s_events[i];
        if (handle) call(cb, name, std::string(what), double(handle));
        else call(cb, name, std::string(what));  // (the player: as before, no third value)
    }
    if (script.empty()) return;
    for (size_t i = 0; i < s_scripts.size(); i++)
        if (s_scripts[i].first == script) {
            const Callback cb = s_scripts[i].second;
            if (handle) call(cb, name, double(handle), std::string(what));
            else call(cb, name, std::string("player"), std::string(what));
            return;
        }
    log("trigger %s: no trigger.script called %s", name.c_str(), script.c_str());
}

bool isEvent(const std::string& name) { return name == "trigger"; }
void addEvent(const std::string&, const Callback& fn) { s_events.push_back(fn); }
void reset() { s_events.clear(), s_scripts.clear(); }

void bind(sol::state& lua) {
    sol::table trig = lua.create_named_table("trigger");
    // trigger.add{name, x, y, z, sx, sy, sz, action, target} -> name, or nil and why
    trig["add"] = [](sol::table t, sol::this_state ts) -> Res {
        std::lock_guard lk(s_mu);
        if (s_zones.size() >= kMaxZones) return fail(ts, "too many trigger zones (64)");
        std::string name = t.get_or("name", std::string());
        if (name.empty()) {
            int n = 1;
            while (find("trigger_" + std::to_string(n))) n++;
            name = "trigger_" + std::to_string(n);
        }
        if (!goodName(name)) return fail(ts, "a name is letters, digits and _ (1-32)");
        if (find(name)) return fail(ts, "there is a trigger zone called " + name + " already");
        Zone z;
        z.name = name;
        z.half = {kDefaultSize[0] * 0.5, kDefaultSize[1] * 0.5, kDefaultSize[2] * 0.5};
        apply(z, t);
        s_zones.push_back(std::move(z));
        return {sol::make_object(ts, name), sol::make_object(ts, sol::lua_nil)};
    };
    // trigger.set(name, {x, y, z, sx, sy, sz, action, target}) -> true, or false and why
    trig["set"] = [](const std::string& name, sol::table t) -> std::tuple<bool, sol::optional<std::string>> {
        std::lock_guard lk(s_mu);
        Zone* z = find(name);
        if (!z) return {false, std::string("no trigger zone called ") + name};
        apply(*z, t);
        return {true, sol::nullopt};
    };
    trig["get"] = [](const std::string& name, sol::this_state ts) -> sol::object {
        std::lock_guard lk(s_mu);
        const Zone* z = find(name);
        return z ? sol::make_object(ts, entry(sol::state_view(ts), *z)) : sol::make_object(ts, sol::lua_nil);
    };
    trig["list"] = [](sol::this_state ts) {
        std::lock_guard lk(s_mu);
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        for (const Zone& z : s_zones) out[i++] = entry(lv, z);
        return out;
    };
    trig["remove"] = [](const std::string& name) {
        std::lock_guard lk(s_mu);
        const auto it = std::find_if(s_zones.begin(), s_zones.end(), [&](const Zone& z) { return z.name == name; });
        if (it == s_zones.end()) return false;
        s_zones.erase(it);
        if (s_sel == name) s_sel.clear();
        return true;
    };
    trig["rename"] = [](const std::string& from, const std::string& to) -> std::tuple<bool, sol::optional<std::string>> {
        std::lock_guard lk(s_mu);
        Zone* z = find(from);
        if (!z) return {false, std::string("no trigger zone called ") + from};
        if (from == to) return {true, sol::nullopt};
        if (!goodName(to)) return {false, std::string("a name is letters, digits and _ (1-32)")};
        if (find(to)) return {false, "there is a trigger zone called " + to + " already"};
        z->name = to;
        if (s_sel == from) s_sel = to;
        return {true, sol::nullopt};
    };
    // trigger.show([on]): drawn (the level editor in level edit); trigger.set_edit([on]): the boxes take the clicks
    trig["show"] = sol::overload([] { std::lock_guard lk(s_mu); return s_show; },
                                 [](bool on) { std::lock_guard lk(s_mu); s_show = on; });
    // trigger.show_only(names or nil): only the zones named in the list are drawn and take clicks (nil: all of them
    // again; the level editor's wave bar, 2026-12-13); trigger.show_only() -> the list, or nil
    trig["show_only"] = sol::overload(
        [](sol::this_state ts) -> sol::object {
            std::lock_guard lk(s_mu);
            if (!s_onlyOn) return sol::make_object(ts, sol::lua_nil);
            sol::state_view lv(ts);
            sol::table t = lv.create_table();
            int i = 1;
            for (const std::string& n : s_only) t[i++] = n;
            return t;
        },
        [](sol::optional<sol::table> names) {
            std::lock_guard lk(s_mu);
            s_only.clear();
            s_onlyOn = bool(names);
            if (names)
                for (const auto& kv : *names)
                    if (kv.second.is<std::string>()) s_only.insert(kv.second.as<std::string>());
        });
    ::rt::lua::getSet(trig, "edit", sol::overload([] { std::lock_guard lk(s_mu); return s_edit; },
                                 [](bool on) { std::lock_guard lk(s_mu); s_edit = on; if (!on) s_sel.clear(); }));
    // trigger.script(name, fn): a function zones name in their `script` (fn(zone, who, "enter" / "leave"); who: a handle
    // or "player"); trigger.script(name, nil) removes it. trigger.scripts() -> names
    trig["script"] = [](const std::string& name, sol::optional<sol::protected_function> fn) {
        std::erase_if(s_scripts, [&](const auto& e) { return e.first == name; });
        if (fn && fn->valid()) s_scripts.emplace_back(name, makeCallback(*fn));
        return true;
    };
    trig["scripts"] = [](sol::this_state ts) {
        sol::table out = sol::state_view(ts).create_table();
        int i = 1;
        for (const auto& e : s_scripts) out[i++] = e.first;
        return out;
    };
    // trigger.get_picked() -> a count that grows each time a click picks a zone with editing off (the level editor opens
    // TRIGGERS on trigger.get_selected() when it changes)
    trig["get_picked"] = [] {
        std::lock_guard lk(s_mu);
        return s_picked;
    };
    // trigger.set_styles{ [action] = { r, g, b [, label] }, ... }: how a tool draws the zones of each action (colour 0-255,
    // the label over the box; the level editor's groups). Replaces every style; nil clears them (cyan, the action's id).
    // trigger.get_styles() -> that table
    trig["set_styles"] = [](sol::optional<sol::table> t) {
        std::lock_guard lk(s_mu);
        s_styles.clear();
        if (!t) return true;
        for (const auto& [k, v] : *t) {
            if (!k.is<std::string>() || !v.is<sol::table>()) continue;
            const sol::table s = v.as<sol::table>();
            const auto ch = [&](int i, int def) { return std::clamp(int(s.get_or(i, double(def))), 0, 255); };
            Style st;
            st.r = ch(1, st.r), st.g = ch(2, st.g), st.b = ch(3, st.b);
            st.label = s.get_or("label", std::string());
            s_styles[k.as<std::string>()] = std::move(st);
        }
        return true;
    };
    trig["get_styles"] = [](sol::this_state ts) {
        std::lock_guard lk(s_mu);
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        for (const auto& [action, st] : s_styles) {
            sol::table s = lv.create_table_with(1, st.r, 2, st.g, 3, st.b);
            if (!st.label.empty()) s["label"] = st.label;
            out[action] = s;
        }
        return out;
    };
    trig["get_selected"] = [](sol::this_state ts) -> sol::object {
        std::lock_guard lk(s_mu);
        return s_sel.empty() || !find(s_sel) ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, s_sel);
    };
    trig["set_selected"] = [](sol::optional<std::string> name) {
        std::lock_guard lk(s_mu);
        s_sel = name && find(*name) ? *name : std::string();
    };
}

}  // namespace rt::lua::trigzone
