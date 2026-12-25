// Profiles for Lua mods: the game's own save (read only) and Red Two's own mod save.
//
//   profile.*   the game's progress block (0x7FE1C4A0, what goes to the memory card): the current
//               pilot, the Special Features / passcode unlocks, tech upgrades, medals. Read only:
//               a Lua menu uses it to show or hide rows the way the game's own screens do.
//   options.*   Red Two's own gameplay options that the engine itself reads (auto aim, ...),
//               kept in settings.ini with the launcher's settings (whitelisted names only).
//   storage.*   each mod's own saved data, checked: plain values only (no functions), size
//               limits, a mod only ever sees its own file. data.pilot.* is the same, kept per
//               game pilot (custom mission progress, a pilot's choices).
//
// Files (in the user folder, next to settings.ini):
//   modsave\mods\<mod name>.json   one per mod: { "version": 1, "data": {...},
//                                  "pilots": { "slot0": {...}, ... } }
//   Written at most once a second while something changed (from the menus' frame), at a reload
//   (Ctrl+R) and when the program exits; each write goes to a .tmp file first, then replaces the
//   old one, so a crash mid-write keeps the previous file. A file that does not parse is kept as
//   <name>.json.bad and the mod starts empty (the log says so).
//
// Threads: everything here runs on the game's thread (the Lua hooks), like lua_core.
#pragma once
#include "lua_core.h"

namespace rt::lua::profile {

// Makes the global tables profile, options and storage (called from lua_core's start, after
// menu::bind). Also writes any unsaved storage from before (a reload).
void bind(sol::state& lua);

// From the menus' per-frame flush (lua_menu.cpp): writes changed storage files, at most once a
// second.
void frame();

// Writes every changed storage file now (reload, exit).
void flushAll();

// For lua_menu.cpp's item field unlock = "name": a known unlock name, and whether the game's save
// has it now (the same names as profile.unlocked; unknown names read false).
bool isUnlockName(const std::string& name);
bool unlocked(const std::string& name);
std::string unlockNames();  // "credits, documentary, ..." (for error messages)

}  // namespace rt::lua::profile
