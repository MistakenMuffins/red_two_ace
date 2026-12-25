// Lua mods' per-frame code and timers (lua_update.cpp):
//   events.on("update", function(dt, real_dt) ... end)   every frame, in the menus and in a mission
//   timer.after(seconds, fn [, opts]) / timer.every(seconds, fn [, opts]) / timer.cancel(id)
//   timer.time() / timer.game_time()
// and the frame-time budget: how long each mod's Lua takes a frame (all its calls, measured by
// lua_core.cpp callBegin / callEnd), with a warning in debug\lua.log and the mod turned off when it
// keeps using too much.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::update {
// Adds the timer table (lua_core.cpp start, before the constants are made read-only).
void bind(sol::state& lua);
// Drops every handler and timer (lua_core.cpp reload, before the state goes).
void reset();
// events.on names handled here ("update")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Guest thread, once per game frame (hle_GameFrameDelta, after modui::frame): `real` is the real
// seconds since the last frame, `game` the frame time the game got (after game.set_speed, the hold and
// the game_speed cheat).
void frame(Ctx& c, double real, double game);
// Every mod's Lua time since the start, in seconds (any thread: the perf line takes the difference).
double totalSeconds();
}  // namespace rt::lua::update
