// The `config` table: a mod's own settings from the launcher's MODS page (lua_config.h, mod_config.h).
#include "lua_config.h"
#include "lua_core.h"

#include "mod_config.h"

#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace rt::lua::config {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

struct ModState {
    int generation = -1;    // lua::generation() this belongs to
    std::string folder;     // "" = not a mod (a menus\ file)
    std::string dir;        // its folder (UTF-8)
    bool loaded = false;    // `atLoad` taken
    json atLoad;            // the values when the mod first read them (live = false settings keep these)
    json told;              // the live values the mod has been told about
};
std::map<int, ModState> s_mods;  // by mod number

struct Handler {
    Callback fn;
};
std::vector<Handler> s_handlers;
uint64_t s_seenGeneration = 0;
double s_pollClock = 0;
bool s_bound = false;

std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// the mod's folder and settings (a custom level's own copy uses the player's settings for that mod)
ModState& stateOf(int mod) {
    ModState& m = s_mods[mod];
    if (m.generation == generation()) return m;
    m = ModState{};
    m.generation = generation();
    const std::string name = mod >= 0 ? modName(mod) : "";
    if (name.empty() || name.find('/') != std::string::npos) return m;
    if (const fs::path dir = modDir(mod); !dir.empty()) m.folder = name, m.dir = utf8Of(dir);
    return m;
}

ModState& runningMod(const char* fn) {
    const int mod = currentMod();
    if (mod < 0) throw sol::error(std::string(fn) + ": only a mod's own code can read its settings");
    return stateOf(mod);
}

const modconfig::Setting* find(const modconfig::Schema& sc, const std::string& key) {
    for (const auto& s : sc.settings)
        if (s.type != modconfig::Type::Heading && s.key == key) return &s;
    return nullptr;
}

sol::object toLua(sol::state_view lua, const json& v) {
    if (v.is_boolean()) return sol::make_object(lua, v.get<bool>());
    if (v.is_number_integer()) return sol::make_object(lua, v.get<int64_t>());
    if (v.is_number()) return sol::make_object(lua, v.get<double>());
    if (v.is_string()) return sol::make_object(lua, v.get<std::string>());
    return sol::make_object(lua, sol::lua_nil);
}

json fromLua(const sol::object& o) {
    switch (o.get_type()) {
    case sol::type::boolean: return o.as<bool>();
    case sol::type::number: {
        const double d = o.as<double>();
        if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 9e15) return int64_t(d);
        return d;
    }
    case sol::type::string: return o.as<std::string>();
    default: return json();
    }
}

// the values the mod sees: live settings now, the others as they were when it first read them
json visible(ModState& m, const modconfig::Schema& sc) {
    const json now = modconfig::values(m.folder, sc);
    if (!m.loaded) {
        m.loaded = true;
        m.atLoad = now;
        m.told = now;
    }
    json out = now;
    for (const auto& s : sc.settings)
        if (s.type != modconfig::Type::Heading && !s.live && m.atLoad.contains(s.key)) out[s.key] = m.atLoad[s.key];
    return out;
}

modconfig::Schema schemaOf(ModState& m, const char* fn) {
    if (m.folder.empty()) throw sol::error(std::string(fn) + ": this file is not a mod (no settings)");
    return modconfig::schema(m.dir, m.folder);
}

}  // namespace

void bind(sol::state& lua) {
    sol::table config = ::rt::lua::apiTable(lua.lua_state(), "settings");  // (API 2.0: config.* is settings.*)
    ::rt::lua::apiTable(config.lua_state(), "settings")["get"] = [](const std::string& key, sol::this_state ts) -> sol::object {
        ModState& m = runningMod("settings.get");
        const modconfig::Schema sc = schemaOf(m, "settings.get");
        if (!find(sc, key)) throw sol::error("settings.get: \"" + key + "\" is not in mod.json's settings of " + m.folder);
        const json v = visible(m, sc);
        return toLua(ts, v[key]);
    };
    ::rt::lua::apiTable(config.lua_state(), "settings")["all"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        ModState& m = runningMod("settings.all");
        sol::table t = lua.create_table();
        if (m.folder.empty()) return t;
        const modconfig::Schema sc = modconfig::schema(m.dir, m.folder);
        const json v = visible(m, sc);
        for (auto it = v.begin(); it != v.end(); ++it) t[it.key()] = toLua(lua, it.value());
        return t;
    };
    ::rt::lua::apiTable(config.lua_state(), "settings")["set"] = [](const std::string& key, sol::object value) -> std::tuple<bool, sol::optional<std::string>> {
        ModState& m = runningMod("settings.set");
        const modconfig::Schema sc = schemaOf(m, "settings.set");
        const modconfig::Setting* s = find(sc, key);
        if (!s) return {false, "\"" + key + "\" is not in mod.json's settings"};
        std::string why;
        if (!modconfig::set(m.folder, *s, fromLua(value), &why)) return {false, key + " " + why};
        if (!m.loaded) visible(m, sc);
        if (s->live) m.told[key] = modconfig::value(m.folder, *s);  // (the mod knows: no event for its own change)
        else m.atLoad[key] = modconfig::value(m.folder, *s);
        return {true, sol::nullopt};
    };
    ::rt::lua::apiTable(config.lua_state(), "settings")["reset"] = []() {
        ModState& m = runningMod("settings.reset");
        const modconfig::Schema sc = schemaOf(m, "settings.reset");
        modconfig::reset(m.folder);
        if (!m.loaded) visible(m, sc);
        m.atLoad = m.told = modconfig::values(m.folder, sc);
    };
    ::rt::lua::apiTable(config.lua_state(), "settings")["list"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        ModState& m = runningMod("settings.list");
        sol::table list = lua.create_table();
        if (m.folder.empty()) return list;
        const modconfig::Schema sc = modconfig::schema(m.dir, m.folder);
        const json v = visible(m, sc);
        int i = 0;
        for (const auto& s : sc.settings) {
            sol::table e = lua.create_table();
            static const char* const kTypes[] = {"bool", "choice", "number", "text", "heading"};
            e["type"] = kTypes[int(s.type)];
            e["label"] = s.label;
            if (!s.help.empty()) e["help"] = s.help;
            if (s.type != modconfig::Type::Heading) {
                e["key"] = s.key;
                e["default"] = toLua(lua, s.def);
                e["value"] = toLua(lua, v[s.key]);
                e["live"] = s.live;
            }
            if (s.type == modconfig::Type::Choice) {
                sol::table cs = lua.create_table();
                int k = 0;
                for (const auto& c : s.choices) cs[++k] = lua.create_table_with("value", toLua(lua, c.value), "label", c.label);
                e["choices"] = cs;
            }
            if (s.type == modconfig::Type::Number) {
                e["min"] = s.min;
                e["max"] = s.max;
                e["step"] = s.step;
                if (!s.unit.empty()) e["unit"] = s.unit;
            }
            if (s.type == modconfig::Type::Text) e["max_length"] = int(s.maxLength);
            list[++i] = e;
        }
        return list;
    };
    s_bound = true;
}

void reset() {
    s_handlers.clear();
    s_mods.clear();
    s_bound = false;
}

bool isEvent(const std::string& name) { return name == "config_changed"; }
void addEvent(const std::string&, const Callback& fn) {
    s_handlers.push_back({fn});
    ModState& m = stateOf(fn.mod);  // (what it is told about from now on starts at the values of now)
    if (!m.folder.empty() && !m.loaded) visible(m, modconfig::schema(m.dir, m.folder));
}

void frame(double real) {
    if (!started() || !s_bound || s_handlers.empty()) return;
    // the files of mods that listen, once a second (a hand edit, or the launcher in another window)
    s_pollClock += real;
    if (s_pollClock >= 1.0) {
        s_pollClock = 0;
        std::vector<std::string> folders;
        for (const Handler& h : s_handlers)
            if (const ModState& m = stateOf(h.fn.mod); !m.folder.empty()) folders.push_back(m.folder);
        modconfig::poll(folders);
    }
    const uint64_t gen = modconfig::generation();
    if (gen == s_seenGeneration) return;
    s_seenGeneration = gen;
    // each listening mod: its live settings that differ from what it was told
    std::map<int, std::vector<std::pair<std::string, std::pair<json, json>>>> changes;  // mod -> key, (new, old)
    for (const Handler& h : s_handlers) {
        const int mod = h.fn.mod;
        if (changes.count(mod) || modFailed(mod)) continue;
        ModState& m = stateOf(mod);
        auto& list = changes[mod];
        if (m.folder.empty()) continue;
        const modconfig::Schema sc = modconfig::schema(m.dir, m.folder);
        if (!m.loaded) {  // (never read: what it would have read at load is the old value)
            visible(m, sc);
            continue;
        }
        const json now = modconfig::values(m.folder, sc);
        for (const auto& s : sc.settings) {
            if (s.type == modconfig::Type::Heading || !s.live) continue;
            const json old = m.told.contains(s.key) ? m.told[s.key] : s.def;
            if (now[s.key] == old) continue;
            list.push_back({s.key, {now[s.key], old}});
            m.told[s.key] = now[s.key];
        }
        for (const auto& [key, v] : list) log("mod %s: setting %s changed to %s", m.folder.c_str(), key.c_str(), v.first.dump().c_str());
    }
    sol::state_view lua = state();
    for (size_t i = 0; i < s_handlers.size(); i++) {  // (by index: a handler may add handlers)
        const Callback cb = s_handlers[i].fn;
        auto it = changes.find(cb.mod);
        if (it == changes.end()) continue;
        for (const auto& [key, v] : it->second) call(cb, key, toLua(lua, v.first), toLua(lua, v.second));
    }
}

}  // namespace rt::lua::config
