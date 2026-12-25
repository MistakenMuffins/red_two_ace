// More than two wingmen (wingmen_ext.cpp): "extra" wingmen beside the game's two slots, made by
// wingmen.add (Lua: mods and custom level scripts). See API\research\wingmen\WINGMAN-MANAGER.md and
// API\research\wingmen\EXTRA-WINGMEN.md.
//
// The game's wingman manager (0x7FDF80B0) keeps its 2 slots and count exactly as the game left them.
// An extra is an object of a wingman class (0x77-0x7C, so the game gave it an AiWingmanMove) that has
// the wingman tag 0x20 but is in neither slot. The list is rebuilt from the game's own tag list every
// frame, so a savestate brings its extras back with it. Up to 7 extras (the player's ignore list keeps
// 9 tagged wingmen: 2 slots + 7).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <vector>

namespace rt::wingext {
constexpr int kMaxExtras = 7;

// The handles of the extras now (slot 3, 4, ... in that order). Any thread.
std::vector<u32> extras();
// True when the handle is one of the extras. Any thread, lock free (damage / gun hooks).
bool isExtra(u32 handle);
// Every wingman's handle: the game's slot 1 and 2 (when filled), then the extras. Any thread.
std::vector<u32> all();
// The wingman's slot: 0 / 1 the game's two, 2.. the extras, -1 not a wingman. Any thread.
int slotOf(u32 handle);
// The handle in that slot (0 / 1 the game's, 2 .. 8 the extras), -1 (0xFFFFFFFF) when empty. Any thread.
u32 handleAt(int slot);

// Guest thread: the game's two wingman slots, where empty, are filled once the player flies, by world.spawn from the
// disc (never the host level's records): the wingman class of the player's craft, else X-wings. Custom levels played
// from the menus (custom_level.cpp, level.json player.wingmen): their emptied host makes none.
void giveGameSlots();

// Guest thread, once a frame (lua_update.cpp, before the mods' update): rebuilds the list from the
// tag, runs the queued wingmen.add / remove. Outside a mission it drops everything.
void frame(Ctx& c, bool inMission, double dt);
}  // namespace rt::wingext

namespace rt::lua::wingext {
// wingmen.add / remove / extras / count / offset / set_offset, and wingmen.list with the extras
// (lua_core.cpp start, after player::bind made wingmen.list)
void bind(sol::state& lua);
// The queued adds go (their callbacks belong to the old state): lua_core.cpp reload
void reset();
}  // namespace rt::lua::wingext
