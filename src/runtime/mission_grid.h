// The endless mission select grid (2026-12-11, option C): the game's own 3D grid stays, but it shows a window
// of 13 columns onto a longer list of columns.
//
// How it works
//   The game's grid 0x7FDE6990 holds 2 rows x 13 columns (8-byte cells, row stride 0x68: +0 state 0 hidden /
//   1 locked / 2 buy / 3 playable, +4 level, +5 cost, +6 picture). Our list holds every column: the custom ones
//   first (left of l00 Training), then the game's 13. The grid shows list columns [first, first + 13).
//   The game moves the cursor itself (MissionSelectUpdate 7FD806C0: only onto cells of state 2 or 3, columns 0-12).
//   When the cursor lands on column 0 and the list goes on to the left, the window slides one column left: every
//   column moves one to the right, the cursor goes to column 1 and the panel scroll (0x7FE1EB34 +0, 39 a column) and
//   the panels' last-column tracker move with it, so nothing on screen jumps. The same mirrored at column 12. Away
//   from the ends nothing is touched: the game's own movement, sounds, easing, A and buying stay as they are.
//
// Save safety
//   The game's unlock masks are by grid position (MissionGridToMasks 7FD7F870: row 0 column N = bit N, row 1 = bit
//   N + 16). Around that call (after buying a mission) and when the mission select closes, the grid gets the game's
//   13 columns back in their own places, so the save only ever sees the original layout.
//
// Custom levels (step 3, 2026-12-11): every custom level with level.json "listed": "official" (custom_level.h
// gridLevels) gets a cell left of l00 Training, the first one next to it. One with level.json "grid": {"below": "l02"}
// sits under that original mission instead (row 1, once the mission is playable), if that spot is free. A custom cell
// is level 13 (unused by the game) with its own picture (preview.movie or thumbnail.png: mission_previews.h) or its
// host's; its name comes from TextLookup (our key for level 13). A on
// it arms the custom level (level::loadFromGrid) and puts the host in the cell, and mission_select.cpp lets the game's
// own launch go: the game's craft select, then the host mission's own hangar (level.json "hangar": "regular"), a hangar
// by name ("yavin" / "hoth" / "mon_cal" / "vader": hle MissionNextPart swaps it in) or none (L+R held), then the host
// loads and runs the custom level. B out of the craft select or the hangar lets the level go. Its QUIT comes back here,
// the cursor on it again.
// Test: engine_scripts\mission_grid.json "test_copies" N puts N copies of the Training column left of it (0 = off).
//
// Threads: the game's thread (the mission select hooks in mission_select.cpp).
#pragma once

namespace rt {
struct Ctx;
}

namespace rt::missiongrid {
// After the game's MissionSelectInit built the grid (from the save) and put the cursor
void afterInit();
// After each MissionSelectUpdate: slides the window when the cursor reached an end
void afterUpdate();
// Before MissionSelectExit: the game's 13 columns back in their places
void beforeExit();
// A pressed on the grid (mission_select.cpp, before MissionSelectUpdate): on a custom cell the level is armed and the
// cell holds its host (Launch: let the game launch it with L+R held), or it could not start (Refused: the A is dropped)
enum class Pick { None, Launch, LaunchStraight, Refused };  // (LaunchStraight: with L+R held, no hangar)
Pick pick();
}  // namespace rt::missiongrid
