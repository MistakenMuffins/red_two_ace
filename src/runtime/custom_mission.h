// Custom missions on their own (custom_mission.cpp, thread "Load custom missions on a blank slate", 2026-12-09).
//
// When a custom level starts (level.load, custom_level.h), the game's LevelRun 0x7FC002C0 (main-loop state 3, one
// mission) is replaced by CustomMissionRun: the same loads (the host's packs, LevelInitSystems, PlayerCreate), no
// next parts, and during its frames (GameFrame) the game's current level 0x7FDE822C reads 99 (kCustomLevel, the
// choice), not the host's number: the game's "if level == N" checks all fall through to their default, so no
// mission's special case (training, Hoth, the Death Star...) runs in a custom mission. Functions that use the level
// number as a table index, in a range compare, or hand it on (84 of them, config/GSWE64/hooks.txt "wrap") still
// see the host's number inside them (wrapEnter / wrapLeave below): their tables have no row 99.
// Our own code asks gameLevel() where it wants the host's number (99 -> the host).
//
// Threads: the game's thread (guest code).
#pragma once
#include "ctx.h"

#include <string>

namespace rt::cmission {

inline constexpr u32 kCustomLevel = 99;  // the current level 0x7FDE822C while a custom mission's frames run

// A custom mission's frames are running now (0x7FDE822C reads kCustomLevel outside the wrapped functions)
bool running();
// A custom mission's frames are over and its end runs (the level ended, LevelRunEnd / LevelUnload: the host's fade-out
// still draws); until CustomMissionRun returns (custom_level.cpp leavingHost, emptyHost, the sky)
bool ending();
// CustomMissionRun is in its load (loadWait: the loading frames before the mission's first frame)
bool loading();
// The level number as the game's tables know it: the host level while a custom mission runs (99 -> host), else the
// current level 0x7FDE822C as it is
int gameLevel();
// hle_GameFrameDelta, first thing (lr = its caller): at the top of GameFrame (FrameTiming 0x7FC02CF0, outside every
// wrapped function) the current level is put back to 99 if a wrapped function left without its wrapLeave
void frameStart(u32 lr);
// What a custom level takes from the packs (research for a trimmed template pack, 2026-12-10): kind 'f' a pack file
// (PackFileFind?, what = its name, where = the pack's alias), 'm' a model made (ModelCreate), 't' a texture found in a
// texture pool (TexPoolFindHash, where = the pool's name). Noted while a custom level loads or runs; logged as a
// summary when it ends (log tag "packuse")
void notePackUse(char kind, const std::string& what, const std::string& where);

// MissionStart's hook (hle_game.cpp): runs a custom mission in its host level and says so; false: the game's own mission
bool missionStart(Ctx& c);
}  // namespace rt::cmission
