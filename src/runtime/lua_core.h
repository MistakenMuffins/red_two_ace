// Lua mods: one shared, sandboxed Lua 5.4 state (sol2 bindings) that every mod runs in.
//
// What a mod is
//   A folder holding a mod.lua (or <folder name>.lua), in either of these places (both are read, in name order):
//     <red_two.exe's folder>\mods\<name>\mod.lua   (build\windows\mods in a dev build)
//     <user folder>\mods\<name>\mod.lua            (next to settings.ini)
//   (the source tree's mods folder only holds the examples: copy one next to red_two.exe)
//   A folder whose name starts with "_" or "." is skipped (an easy way to turn a mod off).
//   The launcher's MODS page switches mods on and off: <user folder>\mods_disabled.txt lists the
//   ones that are off, and loadMods skips them (mod_list.h). mod.json (name, version, author,
//   description, ...) and thumbnail.png in a mod's folder are shown there. mod_defaults.json fills
//   the fields a mod.json leaves out (author 3DTwinkie, ...), and the mod's `mod` table gets them
//   (mod.id, mod.title, mod.version, mod.author, ...). A .r2mod package dropped in a mods folder is
//   installed (unpacked to a folder) before the mods load (mod_package.h).
//   mod.lua can load more files of its own folder with require("name") (name.lua there).
//
// Built-in tools (leveleditor\)
//   <red_two.exe's folder>\leveleditor\<name>\mod.lua (else <user folder>\leveleditor; the source tree's
//   leveleditor folder, copied there by the build when missing) are the custom levels' tools and scripts:
//   custom_levels (the CUSTOM MISSIONS room, the blank level), scripts (what placed
//   objects and trigger zones run in a played level), _lib (core.* libraries). (The missions made with
//   the Mission Creator are a missions pack in mods\my_missions: mod_list.h.) Each is loaded like a mod (same sandbox, mod.json, require, levels\; mod.core
//   is true), after the menus and before the mods, always: never switched off and not on the MODS pages. A
//   mods\ folder with the same name is skipped (an old copy never loads twice). (mod_list.h, 2026-12-03)
//
// A custom level's own mods (2026-12-22)
//   <level's folder>\mods\<name>\mod.lua, exactly like the main mods folder: loaded when the level loads, gone when it
//   ends (startMap / endMap: the whole Lua state starts again both times, only for a level that has any; the one
//   clean way to unload a mod). The player's other mods run beside them; of a mod both have, the level's copy runs.
//   Always on. mod.map is true, mod.level the level's id. Settings: the player's own for that mod (settings.get).
//   Saved data (storage): the level's copy keeps its own. Not in online co-op.
//
// The game's own screens in Lua
//   <red_two.exe's folder>\menus\*.lua (the source tree's menus folder, copied there by the build
//   when missing) are loaded before the mods, each file like a mod of its own ("menus/main"):
//   menus\main.lua builds the main menu, menus\options.lua the Options screen (menu.replace). A
//   file whose name starts with "_" is skipped: rename main.lua to _main.lua and the game's own
//   main menu is back. A file that fails is turned off the same way, and its screen is the game's.
//
// What a mod can do
//   Only what the API tables give it (menu, sfx, events, log: lua_menu.cpp). There is no io,
//   os.execute, package, debug or binary chunk loading: a mod cannot touch files, programs or
//   memory. Each mod has its own global table, so mods do not overwrite each other's variables.
//
// When something goes wrong
//   Errors (and print / log output) go to debug\lua.log and the session log. A mod whose code
//   fails or runs too long (a script stuck in a loop) is turned off; the others keep running.
//
// Reloading
//   Ctrl+R in the front end reloads every mod from disk: edits show without a rebuild.
//
// Threads: everything here runs on the game's thread (from the hooks in lua_menu.cpp).
#pragma once
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// (CMakeLists.txt defines these for every user of sol2; here for a reader)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1  // check every value Lua passes in: a wrong type is a Lua error, not a crash
#endif
#ifndef SOL_PRINT_ERRORS
#define SOL_PRINT_ERRORS 0  // (errors go to debug\lua.log, not the console)
#endif
#include <sol/sol.hpp>

namespace rt::lua {

// --- the state ------------------------------------------------------------------------------
// Starts Lua and loads every mod, the first time it is called (later calls do nothing).
void ensureStarted();
// Throws the state away and starts again, reading every mod from disk (Ctrl+R). why: for the log.
void reload(const char* why = "Ctrl+R");
// A custom level is about to load (levelDir its folder, id "<mod>/<folder>") / has ended (custom_mission.cpp): its own
// mods join, or go. Nothing happens for a level that ships none. Never from inside a Lua call.
void startMap(const std::filesystem::path& levelDir, const std::string& id);
void endMap();
bool mapActive();  // between the two, for a level with mods
// The running level's folder was renamed (the level editor's SAVE): its mods are there now
void mapMoved(const std::filesystem::path& levelDir);
// requestReload was called since the last call (the in-game MODS page's RELOAD MODS row; a developer tool's Ctrl+R:
// ext.h request "reload_mods").
bool reloadKeyPressed();
// Asks for a reload the next time a front-end screen checks reloadKeyPressed (any thread).
void requestReload();
// The game's own main menu and Options instead of the Lua ones, asked for since the last call (lua_menu.cpp; a
// developer tool's Ctrl+O: ext.h request "original_menus").
bool originalKeyPressed();
// The shared state (only valid after ensureStarted).
sol::state& state();
// How many times the state has been (re)started: anything that keeps Lua objects between
// frames compares this to know they belong to an older state.
int generation();

// --- mods -----------------------------------------------------------------------------------
// The mod whose code is running now (loading its mod.lua or one of its callbacks), -1 none.
int currentMod();
// A mod's name (its folder's), for messages.
const char* modName(int mod);
// The name its saved data is kept under: its folder's, or "<level id>/<name>" for a custom level's own copy.
std::string storageName(int mod);
// A mod's own folder (never shown to Lua; empty: none, or the console), and the same folder in the source tree
// (<source tree>\mods\<name> while the game runs from build\windows\mods: mods live in two copies), empty
// when there is no other copy. lua_profile.cpp modfile.
std::filesystem::path modDir(int mod);
std::filesystem::path modSourceDir(int mod);
// The mod has failed (an error or a script running too long) and was turned off.
bool modFailed(int mod);
// A built-in tool from leveleditor\ (the level editor): no Lua time limit or frame budget (2026-12-17).
bool modCore(int mod);
// Lua has started (ensureStarted ran). (lua_update)
bool started();
// How many mods (menus files included) the state has: mod numbers are 0 .. modCount() - 1.
int modCount();
// Turns a mod off as an error does: logged, and the launcher's MODS page says why.
void failMod(int mod, const std::string& why);
// Real seconds the mod's Lua has run since the last call: every call into it, measured by
// callBegin / callEnd (a nested call counts to the mod it runs). lua_update.cpp's frame budget.
double takeModTime(int mod);

// A Lua function a mod gave the API (on_select, events.on, ...), with the mod it belongs to.
struct Callback {
    sol::protected_function fn;
    int mod = -1;
    explicit operator bool() const { return fn.valid() && mod >= 0; }
};
// The callback with the mod that is running now as its owner.
Callback makeCallback(sol::protected_function fn);

// Runs a callback (skipped when its mod is turned off) with a time limit. An error is logged
// and turns that mod off. Returns the function's first result (nil on error or when skipped).
bool callBegin(const Callback& cb);                                       // (call's halves)
sol::object callEnd(const Callback& cb, sol::protected_function_result& result);
template <class... A>
sol::object call(const Callback& cb, A&&... args) {
    if (!callBegin(cb)) return sol::make_object(state(), sol::lua_nil);
    sol::protected_function_result result = cb.fn(std::forward<A>(args)...);
    return callEnd(cb, result);
}

// --- logging --------------------------------------------------------------------------------
// One line in debug\lua.log (and the session log, tag "lua"). printf-style.
void log(const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
// The folder lua.log is in (the source tree's debug folder, else the user folder's), UTF-8.
std::string debugDir();
// Every lua.log line also goes to `listener` (any thread; nullptr: none).
void setLogListener(void (*listener)(const char* line));
// Crash reports (crash_report.cpp): the mod running now and the script line it is on, a Lua
// panic's message ("" when no mod is running).
std::string crashContext();

// --- API 2.0 helpers (registration) ---------------------------------------------------------
// The global table `name` (weapon, fx, placed, editor, settings, data, ...), made the first time a file adds a
// function to it, so any file can register into any namespace.
inline sol::table apiTable(lua_State* L, const char* name) {
    sol::state_view lua(L);
    const sol::object o = lua[name];
    return o.is<sol::table>() ? o.as<sol::table>() : lua.create_named_table(name);
}
// A property that reads with no value and writes with one, registered as get_<name> and set_<name> (API 2.0: every
// property is read with get_ and changed with set_). The same function under both names.
template <class F>
void getSet(sol::table t, const std::string& name, F&& f) {
    t["set_" + name] = std::forward<F>(f);
    t["get_" + name] = t.get<sol::object>("set_" + name);
}

}  // namespace rt::lua
