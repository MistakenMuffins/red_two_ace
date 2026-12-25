// Lua side of the mod settings (mod_config.h): the `config` table and the config_changed event.
//   settings.get(key)          the value the player chose in the launcher (MODS > Mod settings), else the
//                            mod.json default. An unknown key is an error.
//   settings.all()             {key = value, ...} for every setting
//   settings.set(key, value)   changes it (as the window does; saved at once) -> true, or false + why
//   settings.reset()           every setting back to its default
//   settings.list()            the entries: {key, label, type, default, value, help, live, choices, min, max, step, unit}
//   events.on("config_changed", function(key, value, old) ... end)
//                            a "live" setting of THIS mod changed (in the F1 menu's MODS page, by
//                            settings.set, or its file edited by hand); not for live = false settings,
//                            which keep the value they had when the mods loaded until the next reload.
// Each mod only reaches its own settings (by the mod that is running, never by an argument).
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::config {
// Adds the config table (lua_core.cpp start, before the constants are made read-only).
void bind(sol::state& lua);
// Drops the handlers and what was told to the mods (lua_core.cpp reload, before the state goes).
void reset();
// events.on names handled here ("config_changed")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Game's thread, once per frame (lua_update.cpp frame, menus and missions): tells the mods what changed.
void frame(double real);
}  // namespace rt::lua::config
