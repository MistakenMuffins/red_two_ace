// An extra flight ceiling for the player's craft (2026-12-17, the level editor's FLIGHT CEILING zone): a height the
// craft can't climb past, held the way the game holds it under a level's own ceiling. Lua: player.set_ceiling(height
// or nil) / player.get_ceiling() (API\LUA-API.md "Player").
//
// The game's own ceiling (debug\functionNames.txt "Object JSON plan + ceiling/hover"):
//   CraftAltitudeLimit 7FC4167C (craft r3), every frame: max = the craft's MaxAltitude (vt +0x1AC); from max - the
//     level's fade band [0x7FDEFF3C] up it pulls the climb (+0x41C) down, harder the higher it is; also a floor
//     (box min y [0x7FDEFF10] + [0x7FDEFF40]). It only runs while the level's bounds flag (byte 0x7FDEFF08) is set,
//     and never on the space missions (level [0x7FDE822C] 2, 5, 9, 12; 4 and 8 part 0; 10 part 1).
//   CraftMaxAltitude 7FC40344: the level's ceiling float [0x7FDEFF1C] (box max y): every craft but the snowspeeder.
//   SnowspeederMaxAltitude 7FC5FC04: ground under it + 120 (+ boost); its ClimbFactor 7FC5FC28 fades its climb near it.
// With a ceiling set, both MaxAltitudes return at most it for the player's craft, and CraftAltitudeLimit runs for the
// player's craft even where the level has none (bounds flag off: its floor is left out; a space mission: run as a
// ground level for that call). The level's own ceiling still holds when it is lower.
//
// Game thread only (the hooks and the Lua calls).
#pragma once
#include "ctx.h"

#include <optional>

namespace rt::flightceil {
void set(std::optional<double> height);
std::optional<double> get();
// hle hooks (hle_game.cpp)
void altitudeLimit(Ctx& c);      // CraftAltitudeLimit
void clampMax(Ctx& c, u32 craft);  // after a MaxAltitude: f1 = min(f1, the ceiling) for the player's craft
}  // namespace rt::flightceil
