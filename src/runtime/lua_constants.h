// Named constants for Lua mods: the read-only tables crafts, objects, music, sfx and levels, so a mod
// writes music.play(music.BATTLE_OF_YAVIN_1) or game.load_level(levels.BATTLE_OF_HOTH) instead of
// raw numbers. The values come from game_constants.h, which tools/gen_constants.py generates from
// debug/names.txt and debug/sounds.txt (run it again when those change). List: API/CONSTANTS.md.
#pragma once
#include "lua_core.h"

namespace rt::lua::constants {

// Makes the global tables (the constants plus name(v) / label(v), music.group / music.cue,
// crafts.lua_name). Called before menu::bind, which adds sfx.play and music.play to them.
void build(sol::state& lua);

// Turns those tables read-only (writing a field is a Lua error), after every function is added.
// Each becomes a proxy: reading, pairs() and # work as on the table.
void freeze(sol::state& lua);

}  // namespace rt::lua::constants
