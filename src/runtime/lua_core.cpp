// Lua mods: the shared sandboxed state, the mod loader, reloading and the log (lua_core.h).
#include "lua_core.h"
#include "ext.h"

#include "lua_constants.h"
#include "lua_menu.h"
#include "model_nodes.h"
#include "nav.h"
#include "lang.h"
#include "lua_cheats.h"
#include "player_team.h"
#include "player_ion.h"
#include "player_land.h"
#include "trees.h"
#include "lua_profile.h"
#include "lua_pause.h"
#include "liquid.h"
#include "lua_camera.h"
#include "ship_lights.h"
#include "ship_nodes.h"
#include "hangar_bay.h"
#include "hi_detail.h"
#include "model_damage.h"
#include "cutscene.h"
#include "lua_play.h"
#include "lua_update.h"
#include "lua_config.h"
#include "lua_coop.h"
#include "lua_player.h"
#include "wingman_cmd.h"
#include "wingman_tune.h"
#include "objects.h"
#include "wingmen_ext.h"
#include "turret.h"
#include "entity_skins.h"
#include "pickup.h"
#include "trigger_zones.h"
#include "group_ctrl.h"
#include "bolt_end.h"
#include "distant_fire.h"
#include "sfx_event.h"
#include "lua_atat.h"
#include "route.h"
#include "big_bolt.h"
#include "gfx/hyperspace.h"
#include "space_debris.h"
#include "placed_models.h"
#include "shield_fx.h"
#include "rl_import.h"
#include "world_spawn.h"
#include "control.h"
#include "walker.h"
#include "ai_brain.h"
#include "shuttle.h"
#include "attach.h"
#include "spline_path.h"
#include "lua_hud.h"
#include "hud_text.h"
#include "gfx/glow.h"
#include "lighting.h"
#include "lua_voice.h"
#include "menu_ship.h"
#include "model_look.h"
#include "scorch.h"
#include "coop.h"
#include "craft_variant.h"
#include "custom_level.h"
#include "environment.h"
#include "terrain.h"
#include "mods.h"
#include "mod_list.h"
#include "game_paths.h"
#include "mod_package.h"
#include "runtime.h"
#include "settings.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace rt::lua {
namespace fs = std::filesystem;

namespace {

// ---- limits ----------------------------------------------------------------------------------
// All of Lua's memory together (every mod): a mod that keeps allocating gets "not enough memory".
constexpr size_t kMemoryLimit = size_t(64) << 20;
// A callback (or a mod's mod.lua) may run this many Lua instructions before it is stopped: far
// more than any menu needs in one frame, but a loop that never ends is caught in well under a
// second. Counted in steps of kHookEvery instructions.
constexpr int kHookEvery = 1000;
constexpr unsigned kMaxSteps = 20000;  // 20 million instructions
// ...and may run this long in real time (a frame held up this long is a visible hitch). Loading a
// mod's file may take longer. R2_LUA_CALL_MS changes the first (0: no time limit). (lua_update)
constexpr double kCallSeconds = 0.25;
constexpr double kLoadSeconds = 2.0;
// The built-in tools (leveleditor\: the level editor, its brushes and panels) have no time limit and 10x the
// instruction limit (2026-12-17: editing is not playing, a heavy brush stroke is expected to hitch). The
// instruction limit stays so a loop that never ends still can't hang the game.
constexpr unsigned kCoreStepsTimes = 10;
// The biggest Lua file a mod can have (a script, not data).
constexpr uintmax_t kMaxFileBytes = uintmax_t(1) << 20;

// ---- state -----------------------------------------------------------------------------------
struct Mod {
    std::string name;      // the folder's name
    fs::path dir;          // the folder (never shown to Lua)
    bool failed = false;   // turned off after an error
    sol::environment env;  // the mod's own globals (falls back to the shared ones for reading)
    sol::table loaded;     // require's cache: module name -> its result
    bool console = false;  // the developer console's own globals (a developer tool): no folder, never on the MODS pages
    bool core = false;     // a built-in tool from leveleditor\ (no time limit, kCoreStepsTimes the instructions)
    bool map = false;      // the running custom level's own copy (<level>\mods)
    // on the launcher's MODS pages (a menus\ file, a built-in tool and a level's own copy aren't)
    bool listed() const { return !console && !core && !map && name.find('/') == std::string::npos; }
};

std::unique_ptr<sol::state> s_lua;
std::vector<Mod> s_mods;
// a mod turned off by an error: the developer's alert (ext::problem)
void problem(const std::string& mod, const std::string& why) {
    if (ext::problem) ext::problem("Lua", ("mod " + mod + " turned off: " + why).c_str());
}
int s_current = -1;      // the mod running now
std::string s_mapId;     // the custom level whose own mods are loaded (startMap), "" none
std::thread::id s_luaThread;  // the thread Lua runs on (crashContext reads its stack only from there)
// the time limit and each mod's time (lua_update): the outermost call's start and limit, the calls
// running now (start, time spent in nested calls) and each mod's seconds since takeModTime
using Clock = std::chrono::steady_clock;
Clock::time_point s_callStart;
double s_callLimit = 0;
bool s_overTime = false;
bool s_loadingFile = false;
struct CallTime { Clock::time_point start; double nested = 0; };
std::vector<CallTime> s_callTimes;
std::vector<double> s_modTime;
double secondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
double callSeconds() {
    static const double s = [] {
        const char* v = std::getenv("R2_LUA_CALL_MS");
        if (!v || !*v) return kCallSeconds;
        const double ms = std::atof(v);
        return ms > 0 ? ms / 1000.0 : 0.0;
    }();
    return s;
}
int s_generation = 0;
int s_consoleMod = -1;   // the console's globals (consoleStart), -1 before Lua starts
void consoleBind();
void consoleStart();
void consoleDrop();
std::atomic<void (*)(const char*)> s_logListener{nullptr};  // the console's lua.log feed (setLogListener)
size_t s_memoryUsed = 0;
unsigned s_steps = 0;    // steps of the call running now
unsigned s_stepLimit = kMaxSteps;  // the call running now's step limit (kMaxSteps, more for the built-in tools)
FILE* s_logFile = nullptr;

// ---- paths -----------------------------------------------------------------------------------
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The source tree above the user folder (the folder holding CMakeLists.txt and src\runtime),
// or empty when the program runs from somewhere else. The same
// search as the debug overlay's debug folder.
fs::path sourceRoot() {
    static bool searched = false;
    static fs::path root;
    if (searched) return root;
    searched = true;
    std::string user = mods::userDir();
    if (user.empty()) user = "./";
    std::error_code ec;
    fs::path p = fs::absolute(pathOf(user), ec);
    for (int i = 0; i < 8 && !ec && !p.empty(); i++) {
        if (fs::exists(p / "CMakeLists.txt", ec) && fs::exists(p / "src" / "runtime", ec)) return root = p;
        if (p == p.parent_path()) break;
        p = p.parent_path();
    }
    return root;
}

// debug\lua.log: in the source tree's debug folder, else in the user folder's
fs::path logPath() {
    const fs::path root = sourceRoot();
    return (root.empty() ? pathOf(mods::userDir()) : root) / "debug" / "lua.log";
}

// A whole text file, or false (missing, too big, unreadable).
bool readFile(const fs::path& p, std::string& out, std::string& why) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(p, ec);
    if (ec) return why = lang::text("MODLIST_FILE_UNREADABLE"), false;
    if (size > kMaxFileBytes) return why = lang::text("MODLIST_FILE_TOO_BIG"), false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return why = lang::text("MODLIST_FILE_CANNOT_OPEN"), false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// ---- Lua's memory and time limits --------------------------------------------------------------
void* limitedAlloc(void*, void* ptr, size_t oldSize, size_t newSize) {
    const size_t old = ptr ? oldSize : 0;  // (with no block, oldSize is a type tag)
    if (newSize == 0) {
        s_memoryUsed -= old;
        free(ptr);
        return nullptr;
    }
    if (s_memoryUsed - old + newSize > kMemoryLimit) return nullptr;  // Lua: "not enough memory"
    void* p = realloc(ptr, newSize);
    if (p) s_memoryUsed = s_memoryUsed - old + newSize;
    return p;
}

void stepHook(lua_State* L, lua_Debug*) {
    // (stays over the limit: a script catching the error with pcall is stopped again at once)
    // (the text in a static: luaL_error does not return, so no temporary may own it)
    static std::string stopped;
    if (++s_steps > s_stepLimit) {
        stopped = lang::text("MODLIST_TOO_MANY_STEPS", {std::to_string(s_stepLimit / 1000u * kHookEvery / 1000u)});
        luaL_error(L, "%s", stopped.c_str());
    }
    // the time limit (lua_update): checked every kHookEvery instructions, stays over once hit
    if (s_callLimit > 0 && (s_overTime || secondsSince(s_callStart) > s_callLimit)) {
        s_overTime = true;
        // (lua_pushfstring has no "%.0f": that once hid this message behind "invalid option '%.'", 2026-12-17)
        stopped = lang::text("MODLIST_TOO_LONG_CALL", {std::to_string(int(s_callLimit * 1000.0 + 0.5))});
        luaL_error(L, "%s", stopped.c_str());
    }
}

// Errors outside any protected call (should not happen: every entry into Lua is protected)
std::string s_panic;  // the panic's message, for the crash report (crashContext)
int atPanic(lua_State* L) {
    const char* msg = lua_tostring(L, -1);
    s_panic = msg ? msg : "(no message)";
    log("Lua panic: %s", s_panic.c_str());
    return 0;  // (Lua then aborts the program: logged first)
}

// ---- the sandbox -------------------------------------------------------------------------------
// Only the standard libraries that cannot reach outside Lua: no io, no package (C modules),
// no debug, and of os only the clock. load reads text only (no precompiled bytecode, which can
// break out of Lua's checks).
void buildSandbox(sol::state& lua) {
    lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::utf8,
                       sol::lib::coroutine, sol::lib::os);
    sol::table g = lua.globals();
    for (const char* name : {"dofile", "loadfile", "load", "require", "collectgarbage"}) g[name] = sol::lua_nil;
    g["string"]["dump"] = sol::lua_nil;  // (turns functions into bytecode)

    // os: only the time functions
    sol::table os = g["os"];
    sol::table safeOs = lua.create_table();
    for (const char* name : {"clock", "time", "date", "difftime"}) safeOs[name] = os[name];
    g["os"] = safeOs;

    // print -> the log, with the mod's name
    g["print"] = [](sol::variadic_args va, sol::this_state ts) {
        std::string line;
        for (auto v : va) {
            if (!line.empty()) line += "\t";
            size_t n = 0;
            const char* s = luaL_tolstring(ts, v.stack_index(), &n);  // (as Lua's print: __tostring)
            line.append(s, n);
            lua_pop(ts, 1);
        }
        log("[%s] %s", modName(s_current), line.c_str());
    };
    g["log"] = g["print"];

    // collectgarbage: only asking how much memory Lua uses (in KiB), or a full collection
    g["collectgarbage"] = [](sol::optional<std::string> what, sol::this_state ts) -> double {
        const std::string w = what.value_or("collect");
        if (w == "count") return double(lua_gc(ts, LUA_GCCOUNT, 0)) + double(lua_gc(ts, LUA_GCCOUNTB, 0)) / 1024.0;
        if (w == "collect") lua_gc(ts, LUA_GCCOLLECT, 0);
        return 0.0;
    };

    // load(text [, name [, env]]): compiles Lua text (never bytecode) into a function, run in
    // env (default: the calling mod's globals). Returns the function, or nil and the error.
    g["load"] = [](const std::string& code, sol::optional<std::string> name, sol::optional<sol::table> env,
                   sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        sol::load_result r = lua.load(code, "=" + name.value_or("load"), sol::load_mode::text);
        if (!r.valid()) {
            sol::error e = r;
            return {sol::make_object(lua, sol::lua_nil), sol::make_object(lua, std::string(e.what()))};
        }
        sol::protected_function f = r;
        if (env) sol::set_environment(sol::environment(lua, sol::create, *env), f);
        else if (s_current >= 0) sol::set_environment(s_mods[size_t(s_current)].env, f);
        return {sol::make_object(lua, f), sol::make_object(lua, sol::lua_nil)};
    };
}

// require("name") for mod `mod`: runs <mod folder>\name.lua once (dots are folders:
// require("ui.list") is ui\list.lua) and returns what it returned. Only names made of letters,
// digits and _ (no paths: a mod reads only its own folder).
sol::object modRequire(int mod, const std::string& name, sol::this_state ts) {
    sol::state_view lua(ts);
    Mod& m = s_mods[size_t(mod)];
    bool ok = !name.empty() && name.front() != '.' && name.back() != '.' && name.find("..") == std::string::npos;
    for (char ch : name) ok = ok && (isalnum(u8(ch)) || ch == '_' || ch == '.');
    if (!ok) throw sol::error("require(\"" + name + "\"): a module name is letters, digits, _ and dots (no paths)");
    if (sol::object cached = m.loaded[name]; cached.valid() && cached != sol::lua_nil) return cached;

    std::string file = name;
    std::replace(file.begin(), file.end(), '.', '/');
    fs::path p = m.dir / pathOf(file + ".lua");
    // require("core.<name>"): a shared library every mod may load, leveleditor\_lib\<name>.lua next to red_two.exe
    // (else in the user folder): one copy of code the built-in tools and mods both use, such as the stats panel
    // (leveleditor\_lib\stats_panel.lua: the level editor's EDIT STATS and mods\object_stats). It runs in the
    // requiring mod's own environment, like its own files ("_lib" starts with _, so it never loads as a tool itself).
    if (name.rfind("core.", 0) == 0) {
        const std::string rest = file.substr(5);
        p.clear();
        std::error_code ec;
        for (const fs::path& root : modlist::coreRoots())
            if (const fs::path q = root / "_lib" / pathOf(rest + ".lua"); fs::is_regular_file(q, ec)) {
                p = q;
                break;
            }
        if (p.empty()) throw sol::error("require(\"" + name + "\"): no leveleditor\\_lib\\" + rest + ".lua");
        file = "_lib/" + rest;
    }
    std::string code, why;
    if (!readFile(p, code, why)) throw sol::error("require(\"" + name + "\"): " + file + ".lua: " + why);
    sol::load_result r = lua.load(code, "@" + m.name + "/" + file + ".lua", sol::load_mode::text);
    if (!r.valid()) {
        sol::error e = r;
        throw sol::error(e.what());
    }
    sol::protected_function f = r;
    sol::set_environment(m.env, f);
    sol::protected_function_result result = f();  // (inside the caller's own call: same limits)
    if (!result.valid()) {
        sol::error e = result;
        throw sol::error(e.what());
    }
    sol::object value = result.get_type() == sol::type::none ? sol::make_object(lua, true) : result.get<sol::object>();
    if (value == sol::lua_nil) value = sol::make_object(lua, true);
    m.loaded[name] = value;
    return value;
}

// A mod folder's main file: mod.lua, else <folder name>.lua (the first own mod was
// debug_level\debug_level.lua, 2026-11-29); empty when it has neither.
std::string mainFile(const fs::path& dir, const std::string& name) {
    std::error_code ec;
    for (const std::string& f : {std::string("mod.lua"), name + ".lua"})
        if (fs::is_regular_file(dir / pathOf(f), ec)) return f;
    return {};
}

// Gives one mod its environment and runs its main file (`file`, in `dir`). core: a built-in tool from
// leveleditor\\ (mod.core = true; not on the MODS pages, so no status for them).
constexpr int kApiVersion = 2;  // the Lua API this Red Two has (mod.json "api_version"; LUA-API.md)

void loadOne(const std::string& name, const fs::path& dir, const std::string& file, bool core = false, bool map = false) {
    sol::state& lua = *s_lua;
    const int index = int(s_mods.size());
    Mod& m = s_mods.emplace_back();
    m.name = name;
    m.core = core;
    m.map = map;
    m.dir = dir;
    m.env = sol::environment(lua, sol::create, lua.globals());
    m.loaded = lua.create_table();
    sol::table modTable = lua.create_table_with("name", name);
    std::string about;  // (for the log: version and author)
    if (name.find('/') == std::string::npos) {  // a mod (not a menus\ file): its mod.json, with the defaults filled in
        const modlist::ModInfo info = modlist::read(dir, name);
        modTable["id"] = info.id.empty() ? name : info.id;
        modTable["title"] = info.name;
        modTable["version"] = info.version;
        modTable["author"] = info.author;
        modTable["game_version"] = info.gameVersion;
        modTable["api_version"] = info.apiVersion;
        modTable["packaged"] = !info.package.empty();
        modTable["package"] = info.package;
        modTable["core"] = core;
        modTable["map"] = map;
        if (map) modTable["level"] = s_mapId;
        about = " " + (info.version.empty() ? std::string("(no version)") : info.version) +
                (info.author.empty() ? std::string(" (no author)") : " by " + info.author) +
                (info.package.empty() ? std::string(", from its folder") : ", from " + info.package);
        if (!info.defaulted.empty()) {
            std::string list;
            for (const auto& k : info.defaulted) list += (list.empty() ? "" : ", ") + k;
            about += " (" + list + " from mod_defaults.json)";
        }
        if (!info.manifestError.empty()) about += " [" + info.manifestError + "]";
        log("%s %s:%s; main file %s", core ? "built-in" : map ? "this level's own mod" : "mod", name.c_str(), about.c_str(), file.c_str());
        // API 2.0 (2026-12-11): the old names are gone, so a mod made for API 1 isn't run (its calls would fail one by
        // one mid-game). mod.json "api_version" (or mod_defaults.json's) must be 2 or more.
        if (!info.apiVersion.empty() && std::atoi(info.apiVersion.c_str()) < kApiVersion) {
            m.env["mod"] = modTable;
            failMod(index, lang::text("MODLIST_OLD_API", {info.apiVersion, std::to_string(kApiVersion)}));
            return;
        }
    }
    m.env["mod"] = modTable;
    m.env["require"] = [index](const std::string& module, sol::this_state ts) { return modRequire(index, module, ts); };
    // lang.get("KEY", a, b, ...): the text in the chosen language from this folder's text\<code>.lua (menus\ files:
    // menus\text), English, else the key; %1 %2 ... = a, b ... (lang.h). code / set / list as the global lang.
    m.env["lang"] = lang::forFolder(*s_lua, dir);

    std::string code, why;
    if (!readFile(dir / pathOf(file), code, why)) {
        log("mod %s: %s: %s; turned off", name.c_str(), file.c_str(), why.c_str());
        s_mods[size_t(index)].failed = true;
        problem(name, file + ": " + why);
        if (s_mods[size_t(index)].listed()) modlist::setStatus(name, modlist::Status::Failed, file + ": " + why);
        return;
    }
    sol::load_result r = lua.load(code, "@" + name + (name.find('/') == std::string::npos ? "/" + file : ".lua"), sol::load_mode::text);
    if (!r.valid()) {
        sol::error e = r;
        log("mod %s: %s; turned off", name.c_str(), e.what());
        s_mods[size_t(index)].failed = true;
        problem(name, e.what());
        if (s_mods[size_t(index)].listed()) modlist::setStatus(name, modlist::Status::Failed, e.what());
        return;
    }
    sol::protected_function main = r;
    sol::set_environment(s_mods[size_t(index)].env, main);
    s_loadingFile = true;  // (a longer time limit for the file itself)
    call(Callback{main, index});
    s_loadingFile = false;
    if (!s_mods[size_t(index)].failed) log("mod %s loaded", name.c_str());
    if (s_mods[size_t(index)].listed() && !s_mods[size_t(index)].failed)
        modlist::setStatus(name, modlist::Status::Loaded);
}

// The game's own screens in Lua (lua_core.h): every menus\*.lua next to red_two.exe (else in the
// user folder), in name order, each a mod named "menus/<file>". Loaded before the mods.
void loadMenus() {
    std::vector<fs::path> roots;
    if (const char* base = SDL_GetBasePath(); base && *base) roots.push_back(pathOf(base) / "menus");
    if (const std::string user = mods::userDir(); !user.empty()) roots.push_back(pathOf(user) / "menus");
    for (const fs::path& root : roots) {
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        std::vector<std::string> files;
        for (const auto& e : fs::directory_iterator(root, ec)) {
            const std::string f = utf8Of(e.path().filename());
            if (!e.is_regular_file(ec) || f.size() < 5 || f.substr(f.size() - 4) != ".lua") continue;
            if (f[0] == '_' || f[0] == '.') {
                log("menus\\%s: turned off (its name starts with %c): the game's own screen", f.c_str(), f[0]);
                continue;
            }
            files.push_back(f);
        }
        std::sort(files.begin(), files.end());
        for (const std::string& f : files) loadOne("menus/" + f.substr(0, f.size() - 4), root, f);
        return;  // (the first folder that is there)
    }
    log("no menus folder next to red_two.exe: the game's own screens");
}

// The built-in tools' folders (the first leveleditor\ that has a name wins)
std::vector<std::pair<std::string, fs::path>> findCore() {
    std::vector<std::pair<std::string, fs::path>> found;
    for (const fs::path& root : modlist::coreRoots()) {
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        std::vector<std::pair<std::string, fs::path>> here;
        for (const auto& e : fs::directory_iterator(root, ec)) {
            if (!e.is_directory(ec)) continue;
            const std::string name = utf8Of(e.path().filename());
            if (name.empty() || name[0] == '_' || name[0] == '.') continue;
            if (mainFile(e.path(), name).empty()) log("folder leveleditor\\%s: no mod.lua (or %s.lua) in it, skipped", name.c_str(), name.c_str());
            else here.emplace_back(name, e.path());
        }
        std::sort(here.begin(), here.end());
        for (auto& h : here)
            if (std::any_of(found.begin(), found.end(), [&](const auto& f) { return f.first == h.first; }))
                log("mod %s in %s: a mod of that name was already loaded, skipped", h.first.c_str(), utf8Of(root).c_str());
            else found.push_back(h);
    }
    return found;
}

// The built-in tools (lua_core.h): every folder in leveleditor\, loaded like a mod but always (never
// switched off, not on the MODS pages). Loaded after the menus, before the mods. Returns them.
std::vector<std::pair<std::string, fs::path>> loadCore() {
    const std::vector<std::pair<std::string, fs::path>> found = findCore();
    if (found.empty()) log("no leveleditor folder next to red_two.exe: no level editor");
    for (auto& [name, dir] : found) loadOne(name, dir, mainFile(dir, name), true);
    return found;
}

// The other games a mod's mod.json "needs" that are not set (or not usable) in GAME > Game paths, in words
// ("" = none missing). An unknown name is logged and ignored.
std::string missingGames(const modlist::ModInfo& m) {
    std::string missing;
    for (const std::string& n : m.needs) {
        gamepaths::Game g;
        if (!gamepaths::fromId(n, g)) {
            log("mod %s: mod.json needs \"%s\": not a game Red Two knows (rebel_strike, rs1)", m.folder.c_str(), n.c_str());
            continue;
        }
        if (gamepaths::available(g)) continue;
        const std::string game = lang::text(g == gamepaths::Game::RebelStrike ? "MODLIST_NEEDS_RS_DISC" : "MODLIST_NEEDS_RS1_FOLDER");
        missing = missing.empty() ? game : lang::text("MODLIST_NEEDS_AND", {missing, game});
    }
    return missing;
}

// Finds the mods (lua_core.h), gives each its environment and runs its main file.
void loadMods(const std::vector<std::pair<std::string, fs::path>>& core) {
    if (const int n = modpkg::installPending(); n > 0)  // (.r2mod files dropped in a mods folder)
        log("%d .r2mod package(s) handled before loading: see debug\\r2mod.log", n);
    modlist::reloadState();  // (mods_disabled.txt as it is now: edited by hand or in the launcher)
    const std::vector<modlist::Folder> found = modlist::folders();
    if (found.empty()) {
        std::string where;
        for (const fs::path& root : modlist::roots()) where += (where.empty() ? "" : " or ") + utf8Of(root);
        log("no mods found (a mod is a folder with a mod.lua in %s)", where.c_str());
        return;
    }
    for (const modlist::Folder& f : found) {
        const std::string& name = f.name;
        const auto skip = [&](modlist::Status s, const std::string& message = {}) {
            if (!f.map) modlist::setStatus(name, s, message);
        };
        if (std::any_of(core.begin(), core.end(), [&](const auto& c) { return c.first == name; })) {
            log("mod %s in %s: the built-in one in leveleditor\\ is used, this copy is skipped (delete it)", name.c_str(),
                utf8Of(f.dir.parent_path()).c_str());
            continue;
        }
        if (f.mainFile.empty()) {
            log("folder %s: no mod.lua (or %s.lua) in it, skipped", utf8Of(f.dir).c_str(), name.c_str());
            continue;
        }
        if (f.replaced) {
            log("mod %s: %s has a copy of its own, that one runs in it", name.c_str(), s_mapId.c_str());
            skip(modlist::Status::Skipped, lang::text("MODLIST_MAP_COPY"));
            continue;
        }
        const modlist::ModInfo info = modlist::read(f.dir, name);
        // switched off in the launcher's MODS page (mods_disabled.txt); a missions pack is always on (mod_list.h)
        if (!info.missions && !f.enabled) {
            log("mod %s is switched off (launcher MODS page), not loaded", name.c_str());
            skip(modlist::Status::Off);
            continue;
        }
        if (info.developer && !ext::developer()) {  // (mod.json "developer": true)
            log("mod %s not loaded: a developer mod (developer mode is off)", name.c_str());
            skip(modlist::Status::Skipped, lang::text("MODLIST_DEVELOPER_ONLY"));
            continue;
        }
        if (const std::string missing = missingGames(info); !missing.empty()) {
            log("mod %s not loaded: it needs %s (launcher GAME > Game paths)", name.c_str(), missing.c_str());
            skip(modlist::Status::Skipped, lang::text("MODLIST_NEEDS_GAMES", {missing}));
            continue;
        }
        loadOne(name, f.dir, f.mainFile, false, f.map);
    }
}

void start() {
    s_memoryUsed = 0;
    s_lua = std::make_unique<sol::state>(atPanic, limitedAlloc, nullptr);
    s_luaThread = std::this_thread::get_id();
    lua_sethook(s_lua->lua_state(), stepHook, LUA_MASKCOUNT, kHookEvery);
    buildSandbox(*s_lua);
    constants::build(*s_lua);   // crafts, objects, music, sfx, levels (lua_constants.cpp)
    menu::bind(*s_lua);  // the API (lua_menu.cpp)
    ::rt::nav::bind(*s_lua);
    ::rt::lang::bind(*s_lua);  // lang.code / set / list / get (lang.cpp); each mod's own lang is set in loadOne  // nav.current / nav.debug: where the player is (nav.cpp)
    cheats::bind(*s_lua);  // cheats.set / get / run (lua_cheats.cpp)
    profile::bind(*s_lua);  // profile, options, storage (lua_profile.cpp)
    play::bind(*s_lua);  // the mission's API: player, ui, input, game.set_hold (lua_play.cpp)
    pause::bind(*s_lua);  // rows and pages in the game's pause menu (lua_pause.cpp)
    camera::bind(*s_lua);  // the free camera and its scene cameras (lua_camera.cpp)
    cutscene::bind(*s_lua);  // cutscene.*: a level's scenes and the player (cutscene.cpp)
    update::bind(*s_lua);  // events.on("update"), timer (lua_update.cpp)
    config::bind(*s_lua);  // settings.get / all / set / reset / list, events.on("config_changed") (lua_config.cpp)
    coopapi::bind(*s_lua);  // multiplayer.*: online co-op for the game's own menus (lua_coop.cpp)
    level::bind(*s_lua);  // custom levels, sky, player.position (custom_level.cpp; after play::bind)
    env::bind(*s_lua);  // env.fog / set_fog / reset / match_sky: a custom level's fog (environment.cpp)
    terrain::bind(*s_lua);  // terrain.get_mode / set_mode / info / look / set_look: our own ground (terrain.cpp)
    liquid::bind(*s_lua);  // terrain.get_liquid / set_liquid: the lava / water plane (liquid.cpp; after terrain makes the table)
    player::bind(*s_lua);  // player.health / lives / ..., mission.stats, gameplay events (lua_player.cpp)
    playerteam::bind(*s_lua);  // player.set_team / get_team: fly for the Empire (player_team.cpp; after player::bind)
    playerion::bind(*s_lua);  // player.set_ion_stun & co.: ion shots stun your craft (player_ion.cpp; after player::bind)
    playerland::bind(*s_lua);  // player.land / take_off: the craft's own landing and launch (player_land.cpp; after player::bind)
    ::rt::trees::bind(*s_lua);  // trees.*: ground trees in custom levels, the game's own way (trees.cpp)
    wingcmd::bind(*s_lua);  // world.pick / info, wingmen.attack / form_up / target (wingman_cmd.cpp; after player::bind)
    wtune::bind(*s_lua);  // wingmen.set_tuning / tuning (wingman_tune.cpp; after player::bind)
    objects::bind(*s_lua);  // stats.list / get / original / default / folder: the object stat files (objects.cpp)
    wingext::bind(*s_lua);  // wingmen.add / remove / extras / count / slot / offset (wingmen_ext.cpp)
    worldspawn::bind(*s_lua);  // world.spawn / despawn / spawned / spawnable / spawn_classes / asset_packs (world_spawn.cpp)
    turret::bind(*s_lua);  // world.turret / turrets / turret_fire (turret.cpp; after worldspawn::bind)
    skins::bind(*s_lua);   // world.set_skin / get_skin / set_skin_part / ... (entity_skins.cpp; after worldspawn::bind)
    pickup::bind(*s_lua);  // world.pickup / pickups (pickup.cpp; after worldspawn::bind)
    trigzone::bind(*s_lua);  // trigger.*: trigger zones (trigger_zones.cpp)
    boltend::bind(*s_lua);  // fx.effect (bolt_end.cpp; after worldspawn::bind)
    atat::bind(*s_lua);     // world.atat_fall, world.atat_explode, world.get_atat_state (lua_atat.cpp)
    route::bind(*s_lua);    // world.get_route, world.set_route_speed, world.set_route_distance (route.cpp)
    modelnodes::bind(*s_lua);  // world.get_node_position, world.set_node_hidden (model_nodes.cpp)
    splinepath::bind(*s_lua);  // path.*: spline paths and their riders (spline_path.cpp)
    groupctl::bind(*s_lua);  // group.*: flight groups of placed objects (group_ctrl.cpp)
    control::bind(*s_lua);  // control.*: engine control of walkers / turrets, input.stick (control.cpp)
    aibrain::bind(*s_lua);  // ai.control / release / steer_to / speed / state / controlled: Lua AI brains (ai_brain.cpp)
    attach::bind(*s_lua);  // world.attach / detach / attached / children: objects riding objects (attach.cpp)
    shuttle::bind(*s_lua);  // lander.*, ai.wings / park / land_wings: shuttles, landers, the cargo drop (shuttle.cpp; after aibrain::bind)
    voice::bind(*s_lua);  // events.on("voice_start" / "voice_end"), voice.playing / play: subtitles (lua_voice.cpp)
    hudui::bind(*s_lua);  // hud.panel / close_panel / panel_open: mods' panels on the flight HUD (lua_hud.cpp)
    hudtext::bind(*s_lua);  // hud.announce / counter: the game's own centre and counter mission texts (hud_text.cpp)
    glow::bind(*s_lua);  // glow.set / get / reset / list: textures' glow masks (gfx/glow.cpp)
    light::bind(*s_lua);  // light.add / set / remove / clear / get / list: mods' lights in custom levels (lighting.cpp)
    shiplights::bind(*s_lua);  // light.add's ship lights (glow, blink, beam, spot, ground), light.set_on / game lights, fx.set_object_fx (ship_lights.cpp)
    shipnodes::bind(*s_lua);  // nodes.*: named points on ships' hulls, the Ship Editor's hull pick (ship_nodes.cpp)
    hangarbay::bind(*s_lua);  // hangarbay.*: the copied hangar bays, their camera and clicks (hangar_bay.cpp)
    pmodels::bind(*s_lua);  // placed.add_model / placed_models / model_files ...: placed custom models (placed_models.cpp)
    shield::bind(*s_lua);  // world.add_shield / set_shield / remove_shield / shield_hit / get_shield / shields (shield_fx.cpp)
    rlimport::bind(*s_lua);  // rl.import / rl.has: Rogue Leader's own models as .glb files (rl_import.cpp)
    sfxevent::bind(*s_lua);  // sfx.get_name / set_name, events.on("sfx"): sound effects (sfx_event.cpp; after the sfx table)
    distantfire::bind(*s_lua);  // fx.get_ / set_ / reset_distant_fire, fx.distant_shot: background battles (distant_fire.cpp)
    hyper::bind(*s_lua);  // fx.hyperspace_exit / hyperspace_stop / get_hyperspace_state: the hyperspace exit (gfx/hyperspace.cpp)
    bigbolt::bind(*s_lua);  // fx.bolt / bolt_stop / blast, env.cloud_flash: big laser bolts, area blasts (big_bolt.cpp; after env::bind)
    spacedebris::bind(*s_lua);  // debris.set / get / count / clear: TIE wreckage stays in space battles (space_debris.cpp)
    menuship::bind(*s_lua);  // menu.ship / ship_foils / ship_info: a live 3D ship in the menus (menu_ship.cpp; after menu::bind)
    looks::bind(*s_lua);  // world.set_look / get_look: models drawn as wireframe holograms (model_look.cpp; after worldspawn::bind)
    scorch::bind(*s_lua);  // fx.scorch / scorch_clear / scorches / scorch_settings: burn marks on objects (scorch.cpp)
    mdamage::bind(*s_lua);  // placed.get_model_settings / get_model_health / damage_model / repair_model (model_damage.cpp)
    ::rt::hidetail::bind(*s_lua);  // cutscene.set_hi_detail / ...: hangar models in cutscenes (hi_detail.cpp; after cutscene::bind)
    consoleBind();  // console.set (the developer console)
    ext::luaBind(s_lua->lua_state());  // the tools' own functions (ext.h), after the engine's
    constants::freeze(*s_lua);  // (those tables read-only, after every function is added)
    s_generation++;
    modlist::beginLoad();
    loadMenus();
    loadMods(loadCore());
    consoleStart();  // (last: the console sees every mod)
    log("%zu mod(s), Lua using %.0f KiB", s_mods.size() - 1, double(s_memoryUsed) / 1024.0);
}

}  // namespace

// ---- lua_core.h ------------------------------------------------------------------------------
void ensureStarted() {
    if (s_lua) return;
    log("--- Red Two Lua mods (%s) ---", LUA_RELEASE);
    start();
}

void reload(const char* why) {
    log("--- reloading the mods (%s) ---", why);
    menu::reset();  // (drops its Lua objects before their state goes)
    play::reset();
    pause::reset();
    level::reset();
    update::reset();
    config::reset();
    player::reset();
    playerion::reset();
    playerland::reset();
    wingcmd::reset();
    wtune::reset();
    wingext::reset();
    worldspawn::reset();
    turret::reset();
    pickup::reset();
    trigzone::reset();
    boltend::reset();
    atat::reset();
    route::reset();
    ::rt::modelnodes::reset();
    control::reset();
    aibrain::reset();
    shuttle::reset();
    splinepath::reset();
    camera::reset();
    cutscene::reset();
    hudui::reset();
    hudtext::reset();
    glow::reset();
    light::reset();
    menuship::reset();
    looks::reset();
    scorch::reset();
    ::rt::hidetail::reset();
    shipnodes::reset();
    bigbolt::reset();
    hyper::reset();
    distantfire::reset();
    sfxevent::reset();
    spacedebris::reset();
    voice::reset();
    shield::reset();
    s_modTime.clear();
    s_mods.clear();
    s_current = -1;
    s_consoleMod = -1;
    consoleDrop();  // (its helper functions belong to the old state: let go before it is closed)
    s_lua.reset();
    start();
}

// ---- a custom level's own mods (lua_core.h) ----
void startMap(const fs::path& levelDir, const std::string& id) {
    if (s_current >= 0) return log("%s: its own mods can't start from inside a script", id.c_str());
    std::error_code ec;
    if (!fs::is_directory(levelDir / "mods", ec)) return endMap();
    if (coop::session()) {
        log("%s: its own mods are off in online co-op", id.c_str());
        return endMap();
    }
    modpkg::installIn(utf8Of(levelDir / "mods"));  // (.r2mod files dropped there)
    if (!modlist::setMap(levelDir)) return endMap();
    s_mapId = id;
    variants::dropAdded();  // (the mods add theirs again)
    if (s_lua) reload(("for the mods of " + id).c_str());
    else ensureStarted();
}
void endMap() {
    if (s_mapId.empty()) return;
    const std::string id = std::exchange(s_mapId, {});
    modlist::clearMap();
    variants::dropAdded();
    reload(("the mods of " + id + " go with it").c_str());
}
bool mapActive() { return !s_mapId.empty(); }
void mapMoved(const fs::path& levelDir) {
    if (s_mapId.empty()) return;
    for (Mod& m : s_mods)
        if (m.map) m.dir = levelDir / "mods" / m.dir.filename();
    modlist::setMap(levelDir);
}

// (ext.h requests: a developer tool's hotkeys, Ctrl+R / Ctrl+O)
void requestReload() { ext::request("reload_mods"); }
bool reloadKeyPressed() { return ext::takeRequest("reload_mods"); }
bool originalKeyPressed() { return ext::takeRequest("original_menus"); }

sol::state& state() { return *s_lua; }
int generation() { return s_generation; }
int currentMod() { return s_current; }
const char* modName(int mod) { return mod >= 0 && size_t(mod) < s_mods.size() ? s_mods[size_t(mod)].name.c_str() : "lua"; }
std::string storageName(int mod) {
    const std::string name = modName(mod);
    return mod >= 0 && size_t(mod) < s_mods.size() && s_mods[size_t(mod)].map ? s_mapId + "/" + name : name;
}
fs::path modDir(int mod) { return mod >= 0 && size_t(mod) < s_mods.size() ? s_mods[size_t(mod)].dir : fs::path(); }
fs::path modSourceDir(int mod) {
    const fs::path dir = modDir(mod), root = sourceRoot();
    if (dir.empty() || root.empty() || s_mods[size_t(mod)].map) return {};  // (a level's own copy has no other)
    // <...>\<mods or leveleditor>\<name> -> <source root>\<mods or leveleditor>\<name>, when that is another folder
    const fs::path mirror = root / dir.parent_path().filename() / dir.filename();
    std::error_code ec;
    if (!fs::is_directory(mirror, ec) || fs::equivalent(mirror, dir, ec)) return {};
    return mirror;
}
bool modFailed(int mod) { return mod < 0 || size_t(mod) >= s_mods.size() || s_mods[size_t(mod)].failed; }
bool started() { return s_lua != nullptr; }
int modCount() { return int(s_mods.size()); }
bool modCore(int mod) { return mod >= 0 && size_t(mod) < s_mods.size() && s_mods[size_t(mod)].core; }
void failMod(int mod, const std::string& why) {
    if (mod < 0 || size_t(mod) >= s_mods.size() || s_mods[size_t(mod)].failed) return;
    s_mods[size_t(mod)].failed = true;
    log("mod %s: %s", modName(mod), why.c_str());
    if (!s_mods[size_t(mod)].console) problem(modName(mod), why);
    if (s_mods[size_t(mod)].listed()) modlist::setStatus(modName(mod), modlist::Status::Failed, why.c_str());
    log("mod %s turned off (fix it and press Ctrl+R in the menus to load it again)", modName(mod));
}
double takeModTime(int mod) {
    if (mod < 0 || size_t(mod) >= s_modTime.size()) return 0;
    const double t = s_modTime[size_t(mod)];
    s_modTime[size_t(mod)] = 0;
    return t;
}

Callback makeCallback(sol::protected_function fn) { return Callback{std::move(fn), s_current}; }

// call's two halves (lua_core.h): calls can nest (a callback whose API call runs another mod's
// callback), so the mod running before is put back afterwards.
namespace {
std::vector<int> s_callStack;  // the mod running before each call
}
bool callBegin(const Callback& cb) {
    if (!cb || modFailed(cb.mod)) return false;
    if (s_callStack.empty()) {  // (a nested call shares the outer call's limits)
        const bool core = modCore(cb.mod);
        s_steps = 0;
        s_stepLimit = core ? kMaxSteps * kCoreStepsTimes : kMaxSteps;
        s_callStart = Clock::now();
        s_callLimit = s_loadingFile ? kLoadSeconds : core ? 0.0 : callSeconds();  // (0: no time limit)
        s_overTime = false;
    }
    s_callTimes.push_back({Clock::now(), 0.0});
    s_callStack.push_back(s_current);
    s_current = cb.mod;
    return true;
}

sol::object callEnd(const Callback& cb, sol::protected_function_result& result) {
    s_current = s_callStack.back();
    s_callStack.pop_back();
    if (!s_callTimes.empty()) {  // (the mod's own time: the nested calls count to their mods)
        const CallTime ct = s_callTimes.back();
        s_callTimes.pop_back();
        const double all = secondsSince(ct.start);
        if (cb.mod >= 0) {
            if (size_t(cb.mod) >= s_modTime.size()) s_modTime.resize(size_t(cb.mod) + 1, 0.0);
            s_modTime[size_t(cb.mod)] += std::max(all - ct.nested, 0.0);
        }
        if (!s_callTimes.empty()) s_callTimes.back().nested += all;
    }
    if (!result.valid()) {
        sol::error e = result;
        if (size_t(cb.mod) < s_mods.size() && !s_mods[size_t(cb.mod)].failed) {
            s_mods[size_t(cb.mod)].failed = true;
            log("mod %s: %s", modName(cb.mod), e.what());
            if (!s_mods[size_t(cb.mod)].console) problem(modName(cb.mod), e.what());
            if (s_mods[size_t(cb.mod)].listed()) modlist::setStatus(modName(cb.mod), modlist::Status::Failed, e.what());
            log("mod %s turned off (fix it and press Ctrl+R in the menus to load it again)", modName(cb.mod));
        }
        return sol::make_object(*s_lua, sol::lua_nil);
    }
    if (result.return_count() == 0) return sol::make_object(*s_lua, sol::lua_nil);
    return result.get<sol::object>();
}

std::string debugDir() { return utf8Of(logPath().parent_path()); }

void log(const char* fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    logf("lua", "%s", line);
    if (auto* listen = s_logListener.load()) listen(line);  // (the console's copy of lua.log)
    static bool opened = false;
    if (!opened) {
        opened = true;
        std::error_code ec;
        const fs::path p = logPath();
        fs::create_directories(p.parent_path(), ec);
#ifdef _WIN32
        s_logFile = _wfopen(p.wstring().c_str(), L"w");  // (a new log each session)
#else
        s_logFile = fopen(p.c_str(), "w");
#endif
        if (!s_logFile) logf("lua", "cannot write %s", utf8Of(p).c_str());
    }
    if (s_logFile) {
        const time_t now = time(nullptr);
        char stamp[16];
        strftime(stamp, sizeof stamp, "%H:%M:%S", localtime(&now));
        fprintf(s_logFile, "%s  %s\n", stamp, line);
        fflush(s_logFile);
    }
}

// ---- the developer console (lua_core.h; a developer tool) ----------------------------------------------
namespace {
// console.set: always false (no console, a developer tool)
void consoleBind() {
    sol::table con = ::rt::lua::apiTable(s_lua->lua_state(), "console");
    con["set"] = [](const std::string&, sol::object) { return false; };
}
void consoleStart() {}
void consoleDrop() {}
}  // namespace

void setLogListener(void (*listener)(const char* line)) { s_logListener = listener; }

// The crash report's "Lua:" line (crash_report.cpp): only reads, allocates nothing in Lua.
std::string crashContext() {
    if (!s_lua) return {};
    std::string out;
    if (!s_panic.empty()) out = "Lua panic: " + s_panic + "; ";
    if (s_current < 0 && s_callStack.empty()) return out.empty() ? std::string() : out + "no mod running";
    out += "mod " + std::string(modName(s_current));
    if (s_loadingFile) out += " (loading its files)";
    else if (s_callStack.size() > 1) out += " (nested call, " + std::to_string(s_callStack.size()) + " deep)";
    if (std::this_thread::get_id() == s_luaThread) {  // the script line it was on
        lua_State* L = s_lua->lua_state();
        lua_Debug ar;
        for (int lvl = 0; lvl < 32 && lua_getstack(L, lvl, &ar); lvl++) {
            if (!lua_getinfo(L, "Sln", &ar) || ar.currentline < 0) continue;
            out += ", " + std::string(ar.short_src) + ":" + std::to_string(ar.currentline);
            if (ar.name) out += " in " + std::string(ar.name);
            break;
        }
    }
    return out;
}

}  // namespace rt::lua
