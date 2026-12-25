// Profiles for Lua mods (lua_profile.h): profile (the game's save, read only), options (Red Two's
// own gameplay options) and storage (each mod's own saved data).
//
// The game's progress block (decoded in hle_game.cpp's unlocks section and symbols.txt):
//   0x7FE1C4A0      +0 = 1 asks the front end to save it, +2 the current pilot (byte)
//   + pilot * 288   the pilot's record, addressed from the block's start: +12 + mission the
//                   medal byte (AllMissionsMedal 0x7FCB9458), +0x4B + n upgrade byte n (two
//                   upgrades a byte, bits 1 and 2; UpgradeLevel 0x7FD57FF0)
//   +0x654          cheats (SetCheatFlag 0x7FD58914), +0x658 unlocks (SetUnlockFlag 0x7FD588C0)
// Medals: static read only (the byte's offset from AllMissionsMedal's description; what each value
// means is not checked yet). Everything else here was seen in game (the unlock menu rows, the
// debug overlay's upgrade panel).
#include "lua_profile.h"
#include "lua_core.h"

#include "mods.h"
#include "runtime.h"
#include "game_addrs.h"
#include "settings.h"

#include <nlohmann/json.hpp>

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace rt::lua::profile {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;
std::string pathText(const fs::path& p) {  // (for messages)
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// ---- the game's save ---------------------------------------------------------------------------
constexpr gaddr::GameAddr kProgress = gaddr::kProgress;
constexpr u32 kPilotOff = 2, kPilotSize = 288, kMedalOff = 12, kUpgradeOff = 0x4B;
constexpr gaddr::GameAddr kCheats = kProgress + 0x654, kUnlocks = kProgress + 0x658;
constexpr u32 kMaxPilots = 8;   // (the debug overlay's bound; the save select shows fewer)
constexpr int kMissions = 17;   // l00-l16
// tech_upgrades.* (the pickup type 0-10, script action 0x1F) -> the pilot's upgrade byte (UpgradeLevel's
// n, +0x4B + n) and its bit (UpgradeFlagSet 7FC38B64's table; game_constants.h tech_upgrades)
struct UpgradeBit {
    u8 byte, bit;
};
constexpr UpgradeBit kUpgradeBits[] = {{4, 1}, {5, 1}, {2, 1}, {2, 2}, {0, 1}, {0, 2}, {1, 1}, {1, 2}, {3, 1}, {3, 2}, {6, 1}};
constexpr int kUpgrades = int(std::size(kUpgradeBits));

struct Flag {
    const char* name;
    bool unlockWord;  // +0x658 (else the cheats, +0x654)
    u32 mask;         // all of these bits set = unlocked
};
constexpr Flag kFlags[] = {
    // Options > Special Features (0x7FD70188 shows a row for each bit that is set)
    {"credits", true, 0x1},
    {"documentary", true, 0x2},
    {"commentary", true, 0x8},
    {"art_gallery", true, 0x10},
    {"music_hall", true, 0x20},
    {"ace_mode", true, 0x40},
    {"commentary_on", true, 0x100},  // switched on in Special Features
    {"ace_mode_on", true, 0x200},
    // passcode cheats
    {"all_missions", false, 0x001F0001},  // the main ten and the five bonus missions
    {"main_missions", false, 0x1},
    {"bonus_mission_1", false, 0x10000},
    {"bonus_mission_2", false, 0x20000},
    {"bonus_mission_3", false, 0x40000},
    {"bonus_mission_4", false, 0x80000},
    {"bonus_mission_5", false, 0x100000},
    {"all_upgrades", false, 0x2},
    {"infinite_lives", false, 0x8},
    {"black_and_white", false, 0x8000},
};

const Flag* findFlag(const std::string& name) {
    for (const Flag& f : kFlags)
        if (name == f.name) return &f;
    return nullptr;
}
std::string flagNames() {
    std::string s;
    for (const Flag& f : kFlags) s += (s.empty() ? "" : ", ") + std::string(f.name);
    return s;
}
bool flagOn(const Flag& f) { return (rd32(f.unlockWord ? kUnlocks : kCheats) & f.mask) == f.mask; }

// The current pilot, or -1 when the byte holds no pilot number. (At boot, before a save is picked,
// it reads 0: the block is zeroed bss.)
int currentPilot() {
    const u32 p = rd8(kProgress + kPilotOff);
    return p < kMaxPilots ? int(p) : -1;
}
u32 pilotRecord(int pilot) { return kProgress + u32(pilot) * kPilotSize; }

// ---- options (settings.ini) --------------------------------------------------------------------
struct Option {
    const char* name;
    bool settings::Settings::*field;
    bool writable;  // a mod may change it (the others only read)
};
const Option kOptions[] = {
    {"auto_aim", &settings::Settings::autoAim, true},
    {"fix_missile_targets", &settings::Settings::fixMissileTargets, true},
    {"fix_lava_splashes", &settings::Settings::fixLavaSplashes, true},
    {"fix_shadow_stripes", &settings::Settings::fixShadowStripes, true},
    {"fix_bolt_cutoff", &settings::Settings::fixBoltCutoff, true},
    {"fix_sound_menu", &settings::Settings::fixSoundMenu, true},
    {"invert_y", &settings::Settings::invertY, false},
    {"friendly_fire", &settings::Settings::friendlyFire, false},
    {"invincible", &settings::Settings::invincible, false},
    {"infinite_lives", &settings::Settings::infiniteLives, false},
    {"infinite_ammo", &settings::Settings::infiniteAmmo, false},
    {"all_craft", &settings::Settings::allCraft, false},
    {"skip_cutscenes", &settings::Settings::skipCutscenes, false},
    {"complete_skip", &settings::Settings::completeSkip, true},
};
const Option& findOption(const std::string& name, const char* what) {
    for (const Option& o : kOptions)
        if (name == o.name) return o;
    std::string list;
    for (const Option& o : kOptions) list += (list.empty() ? "" : ", ") + std::string(o.name);
    throw sol::error(std::string(what) + ": no option \"" + name + "\" (options: " + list + ")");
}

// ---- storage -----------------------------------------------------------------------------------
constexpr size_t kMaxKey = 64;
constexpr size_t kMaxString = 4096;
constexpr size_t kMaxEntries = 256;     // per table (and keys per section)
constexpr int kMaxDepth = 8;
constexpr size_t kMaxFile = 256 * 1024;  // a mod's whole file, as JSON
constexpr u64 kWriteEveryMs = 1000;

struct Store {
    fs::path file;
    json doc;
    bool dirty = false;
};
std::map<std::string, Store> s_stores;  // by mod name; kept across reloads (the files are the truth)
u64 s_lastWrite = 0;

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

fs::path saveDir() {
    const std::string user = mods::userDir();
    return (user.empty() ? fs::path(".") : pathOf(user)) / "modsave" / "mods";
}

// A mod's name as a file name: letters, digits, - _ . kept, anything else (the "/" of
// "menus/main", spaces) becomes "_"
std::string fileName(const std::string& mod) {
    std::string s;
    for (char ch : mod) s += (std::isalnum(u8(ch)) || ch == '-' || ch == '_' || ch == '.') ? ch : '_';
    if (s.empty() || s[0] == '.') s = "_" + s;
    return s + ".json";
}

json emptyDoc() { return json{{"version", 1}, {"data", json::object()}, {"pilots", json::object()}}; }

void loadStore(Store& st, const std::string& mod) {
    st.doc = emptyDoc();
    std::error_code ec;
    if (!fs::exists(st.file, ec)) return;
    std::ifstream in(st.file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    json d = json::parse(ss.str(), nullptr, false);
    if (d.is_discarded() || !d.is_object()) {
        fs::path bad = st.file;
        bad += ".bad";
        fs::rename(st.file, bad, ec);
        log("storage: %s: its file did not parse; kept as %s, starting empty", mod.c_str(),
            bad.filename().string().c_str());
        return;
    }
    if (d.contains("data") && d["data"].is_object()) st.doc["data"] = d["data"];
    if (d.contains("pilots") && d["pilots"].is_object()) st.doc["pilots"] = d["pilots"];
}

bool writeStore(Store& st, const std::string& mod) {
    std::error_code ec;
    fs::create_directories(st.file.parent_path(), ec);
    fs::path tmp = st.file;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << st.doc.dump(1, '\t');
        if (!out.good()) {
            log("storage: %s: could not write %s", mod.c_str(), tmp.string().c_str());
            return false;
        }
    }
    fs::rename(tmp, st.file, ec);  // (replaces the old file)
    if (ec) {
        log("storage: %s: could not replace %s: %s", mod.c_str(), st.file.string().c_str(), ec.message().c_str());
        return false;
    }
    st.dirty = false;
    return true;
}

// The running mod's store (storage is never given a mod's name by Lua: a mod only reaches its own)
std::pair<Store*, std::string> currentStore(const char* what) {
    const int mod = currentMod();
    if (mod < 0) throw sol::error(std::string(what) + ": only from a mod's own code");
    const std::string name = storageName(mod);
    auto [it, made] = s_stores.try_emplace(name);
    if (made) {
        it->second.file = saveDir() / fileName(name);
        loadStore(it->second, name);
    }
    return {&it->second, name};
}

// The section a call works on: "data", or this pilot's in "pilots"
json& section(Store& st, bool pilot, const char* what) {
    if (!pilot) return st.doc["data"];
    const int p = currentPilot();
    if (p < 0) throw sol::error(std::string(what) + ": no pilot chosen (the game's save holds none)");
    json& slot = st.doc["pilots"]["slot" + std::to_string(p)];
    if (!slot.is_object()) slot = json::object();
    return slot;
}

bool keyOk(const std::string& k) {
    if (k.empty() || k.size() > kMaxKey) return false;
    for (char ch : k)
        if (!(std::isalnum(u8(ch)) || ch == '_' || ch == '-' || ch == '.')) return false;
    return true;
}
std::string checkKey(sol::object k, const std::string& what) {
    if (k.get_type() != sol::type::string) throw sol::error(what + ": keys are strings (or a table is a list 1..n)");
    std::string s = k.as<std::string>();
    if (!keyOk(s)) throw sol::error(what + ": key \"" + s.substr(0, 80) + "\": 1-64 letters, digits, _ - .");
    return s;
}

// A Lua value as JSON, checked: booleans, finite numbers, strings up to 4 KiB, and tables of
// those (a list 1..n, or string keys) up to 8 deep and 256 entries each. Anything else (functions,
// userdata, coroutines, keys of other kinds) is an error.
json toJson(const sol::object& v, int depth, const std::string& what) {
    switch (v.get_type()) {
        case sol::type::boolean: return v.as<bool>();
        case sol::type::number: {
            lua_State* L = v.lua_state();
            v.push(L);
            const bool isInt = lua_isinteger(L, -1);
            lua_pop(L, 1);
            if (isInt) return v.as<long long>();
            const double d = v.as<double>();
            if (!std::isfinite(d)) throw sol::error(what + ": numbers must be finite (no nan or inf)");
            return d;
        }
        case sol::type::string: {
            std::string s = v.as<std::string>();
            if (s.size() > kMaxString) throw sol::error(what + ": a string is at most 4096 bytes");
            return s;
        }
        case sol::type::table: {
            if (depth >= kMaxDepth) throw sol::error(what + ": tables nest at most 8 deep");
            sol::table t = v.as<sol::table>();
            size_t n = 0, ints = 0;
            long long maxInt = 0;
            for (const auto& kv : t) {
                const sol::object& k = kv.first;
                if (++n > kMaxEntries) throw sol::error(what + ": a table holds at most 256 entries");
                if (k.get_type() == sol::type::number) {
                    const double d = k.as<double>();
                    if (d >= 1 && d == std::floor(d)) {
                        ints++;
                        maxInt = std::max(maxInt, (long long)d);
                    }
                }
            }
            if (n > 0 && ints == n && maxInt == (long long)n) {  // a list
                json a = json::array();
                for (size_t i = 1; i <= n; i++) a.push_back(toJson(t.get<sol::object>(i), depth + 1, what));
                return a;
            }
            json o = json::object();
            for (const auto& kv : t) o[checkKey(kv.first, what)] = toJson(kv.second, depth + 1, what);
            return o;
        }
        default: throw sol::error(what + ": only booleans, numbers, strings and tables of them can be saved");
    }
}

sol::object toLua(const json& j, sol::state_view lua) {
    switch (j.type()) {
        case json::value_t::boolean: return sol::make_object(lua, j.get<bool>());
        case json::value_t::number_integer:
        case json::value_t::number_unsigned: return sol::make_object(lua, j.get<long long>());
        case json::value_t::number_float: return sol::make_object(lua, j.get<double>());
        case json::value_t::string: return sol::make_object(lua, j.get<std::string>());
        case json::value_t::array: {
            sol::table t = lua.create_table(int(j.size()), 0);
            for (size_t i = 0; i < j.size(); i++) t[i + 1] = toLua(j[i], lua);
            return t;
        }
        case json::value_t::object: {
            sol::table t = lua.create_table(0, int(j.size()));
            for (auto& [k, val] : j.items()) t[k] = toLua(val, lua);
            return t;
        }
        default: return sol::make_object(lua, sol::lua_nil);
    }
}

// get / set / remove / keys / clear on one section (storage.* or data.pilot.*)
void addStoreFunctions(sol::table t, bool pilot) {
    const std::string base = pilot ? "data.pilot." : "data.";
    t["get"] = [base, pilot](sol::object key, sol::object fallback, sol::this_state ts) -> sol::object {
        const std::string what = base + "get";
        const std::string k = checkKey(key, what);
        auto [st, _] = currentStore(what.c_str());
        json& sec = section(*st, pilot, what.c_str());
        if (!sec.contains(k)) return fallback;
        return toLua(sec[k], sol::state_view(ts));
    };
    t["set"] = [base, pilot](sol::object key, sol::object value) {
        const std::string what = base + "set";
        const std::string k = checkKey(key, what);
        auto [st, _] = currentStore(what.c_str());
        json& sec = section(*st, pilot, what.c_str());
        if (value.get_type() == sol::type::lua_nil || value.get_type() == sol::type::none) {
            if (sec.erase(k)) st->dirty = true;
            return;
        }
        json j = toJson(value, 0, what + "(\"" + k + "\")");
        if (!sec.contains(k) && sec.size() >= kMaxEntries) throw sol::error(what + ": at most 256 keys");
        json old = sec.contains(k) ? sec[k] : json();
        const bool had = sec.contains(k);
        sec[k] = std::move(j);
        if (st->doc.dump().size() > kMaxFile) {  // (put back: the file stays as it was)
            if (had) sec[k] = std::move(old);
            else sec.erase(k);
            throw sol::error(what + ": the mod's saved data would pass 256 KiB");
        }
        st->dirty = true;
    };
    t["remove"] = [base, pilot](sol::object key) {
        const std::string what = base + "remove";
        const std::string k = checkKey(key, what);
        auto [st, _] = currentStore(what.c_str());
        if (section(*st, pilot, what.c_str()).erase(k)) st->dirty = true;
    };
    t["keys"] = [base, pilot](sol::this_state ts) {
        const std::string what = base + "keys";
        auto [st, _] = currentStore(what.c_str());
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (auto& [k, _v] : section(*st, pilot, what.c_str()).items()) out[i++] = k;  // (sorted: json keeps keys in order)
        return out;
    };
    t["clear"] = [base, pilot]() {
        const std::string what = base + "clear";
        auto [st, _] = currentStore(what.c_str());
        json& sec = section(*st, pilot, what.c_str());
        if (!sec.empty()) {
            sec = json::object();
            st->dirty = true;
        }
    };
    t["save"] = [base]() {  // now, not within the second (before something that may not come back)
        auto [st, name] = currentStore((base + "save").c_str());
        if (st->dirty) writeStore(*st, name);
    };
}

}  // namespace

bool isUnlockName(const std::string& name) { return findFlag(name) != nullptr; }
bool unlocked(const std::string& name) {
    const Flag* f = findFlag(name);
    return f && flagOn(*f);
}
std::string unlockNames() { return flagNames(); }

void flushAll() {
    for (auto& [name, st] : s_stores)
        if (st.dirty) writeStore(st, name);
    s_lastWrite = SDL_GetTicks();
}

void frame() {
    const u64 now = SDL_GetTicks();
    if (now - s_lastWrite < kWriteEveryMs) return;
    bool any = false;
    for (auto& [name, st] : s_stores) any |= st.dirty;
    if (any) flushAll();
}

void bind(sol::state& lua) {
    static bool exitHook = false;
    if (!exitHook) {
        exitHook = true;
        std::atexit(flushAll);
    }
    flushAll();  // (a reload: what the old state set is written first)

    // ---- profile: the game's save, read only ----
    sol::table profile = lua.create_named_table("profile");
    profile["pilot"] = [](sol::this_state ts) -> sol::object {
        const int p = currentPilot();
        return p < 0 ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, p);
    };
    profile["unlocked"] = [](const std::string& name) {
        const Flag* f = findFlag(name);
        if (!f) throw sol::error("profile.unlocked: no unlock \"" + name + "\" (names: " + flagNames() + ")");
        return flagOn(*f);
    };
    profile["unlocks"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table t = l.create_table();
        for (const Flag& f : kFlags) t[f.name] = flagOn(f);
        return t;
    };
    profile["craft_codes"] = []() { return rd32(kUnlocks) & (0x0007FC00u | 0x00200000u); };
    profile["upgrade"] = [](int type) {
        if (type < 0 || type >= kUpgrades) throw sol::error("profile.upgrade: an upgrade is 0-10 (tech_upgrades.*)");
        if (rd32(kCheats) & 0x2) return true;  // the "all tech upgrades" passcode
        const int p = currentPilot();
        if (p < 0) return false;
        const UpgradeBit& u = kUpgradeBits[type];
        return (rd8(pilotRecord(p) + kUpgradeOff + u.byte) & u.bit) != 0;
    };
    profile["medal"] = [](int mission) {
        if (mission < 0 || mission >= kMissions) throw sol::error("profile.medal: a mission is 0-16");
        const int p = currentPilot();
        if (p < 0) return 0;
        return int(rd8(pilotRecord(p) + kMedalOff + u32(mission)));
    };
    profile["flags"] = [](sol::this_state ts) {  // the raw words (for finding what a bit is)
        sol::state_view l(ts);
        return l.create_table_with("unlocks", rd32(kUnlocks), "cheats", rd32(kCheats));
    };

    // ---- options: Red Two's own (settings.ini) ----
    sol::table options = ::rt::lua::apiTable(lua.lua_state(), "settings");  // (API 2.0: options.* is settings.*_engine)
    ::rt::lua::apiTable(options.lua_state(), "settings")["get_engine"] = [](const std::string& name) {
        const Option& o = findOption(name, "settings.get_engine");
        return settings::get().*o.field;
    };
    ::rt::lua::apiTable(options.lua_state(), "settings")["set_engine"] = [](const std::string& name, bool on) {
        const Option& o = findOption(name, "settings.set_engine");
        if (!o.writable) throw sol::error("settings.set_engine: \"" + name + "\" is the player's to change (the F1 menu), a mod only reads it");
        bool& v = settings::get().*o.field;
        if (v == on) return;
        v = on;
        settings::save();
        log("options: %s %s (by %s)", o.name, on ? "on" : "off", modName(currentMod()));
    };
    ::rt::lua::apiTable(options.lua_state(), "settings")["list_engine"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table t = l.create_table();
        int i = 1;
        for (const Option& o : kOptions) t[i++] = l.create_table_with("name", o.name, "writable", o.writable);
        return t;
    };

    // ---- storage: the mod's own saved data ----
    sol::table storage = ::rt::lua::apiTable(lua.lua_state(), "data");  // (API 2.0: storage.* is data.*)
    addStoreFunctions(storage, false);
    sol::table pilot = lua.create_table();
    addStoreFunctions(pilot, true);
    storage["pilot"] = pilot;

    // ---- modfile: a JSON file in the mod's own folder (2026-12-11: the Ship Editor's ships.json) ----
    // Only the running mod's folder, only "<name>.json" with name 1-32 letters, digits, _ or - (not "mod": mod.json is
    // the loader's), the same values and limits as storage. write also updates the source tree's copy of the mod when
    // there is one (mods live in two copies), each through a .tmp file swapped in.
    sol::table modfile = ::rt::lua::apiTable(lua.lua_state(), "data");  // (API 2.0: modfile.read / write are data.read_file / write_file)
    static const auto fileOf = [](const std::string& name, const char* what) {
        bool ok = !name.empty() && name.size() <= 32 && name != "mod";
        for (const char ch : name) ok = ok && (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-');
        if (!ok) throw sol::error(std::string(what) + ": a file name is 1-32 letters, digits, _ or - (no .json, not \"mod\")");
        const int mod = currentMod();
        if (mod < 0 || modDir(mod).empty()) throw sol::error(std::string(what) + ": only from a mod's own code");
        return std::make_pair(mod, name + ".json");
    };
    // data.read_file(name) -> the table in <mod folder>\<name>.json, or nil, why (none, too big, not JSON)
    ::rt::lua::apiTable(modfile.lua_state(), "data")["read_file"] = [](sol::this_state ts, const std::string& name) -> std::tuple<sol::object, sol::object> {
        const auto [mod, file] = fileOf(name, "data.read_file");
        const fs::path p = modDir(mod) / file;
        std::error_code ec;
        const uintmax_t size = fs::file_size(p, ec);
        if (ec) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, "no " + file)};
        if (size > kMaxFile) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, file + " is over 256 KiB")};
        std::ifstream in(p, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const json j = json::parse(ss.str(), nullptr, false);
        if (j.is_discarded()) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, file + " is not JSON")};
        return {toLua(j, sol::state_view(ts)), sol::make_object(ts, sol::lua_nil)};
    };
    // data.write_file(name, table) -> true, or false, why: <mod folder>\<name>.json (2-space indents), and the source tree's copy
    ::rt::lua::apiTable(modfile.lua_state(), "data")["write_file"] = [](const std::string& name, const sol::object& value) -> std::tuple<bool, std::string> {
        const auto [mod, file] = fileOf(name, "data.write_file");
        if (value.get_type() != sol::type::table) throw sol::error("data.write_file: the value is a table");
        const std::string text = toJson(value, 0, "data.write_file").dump(2) + "\n";
        if (text.size() > kMaxFile) return {false, file + " would be over 256 KiB"};
        std::vector<fs::path> dirs{modDir(mod)};
        if (const fs::path src = modSourceDir(mod); !src.empty()) dirs.push_back(src);
        for (const fs::path& d : dirs) {
            const fs::path p = d / file;
            fs::path tmp = p;
            tmp += ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                out << text;
                if (!out.good()) return {false, "could not write " + pathText(tmp)};
            }
            std::error_code ec;
            fs::rename(tmp, p, ec);
            if (ec) return {false, "could not replace " + pathText(p) + ": " + ec.message()};
            log("modfile: %s wrote %s", modName(mod), pathText(p).c_str());
        }
        return {true, ""};
    };
}

}  // namespace rt::lua::profile
