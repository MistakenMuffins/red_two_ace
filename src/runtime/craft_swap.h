// Player craft swap: change the ship you are flying, mid mission, through the game's own code.
//
// How the game does it (found 2026-11-29 in main.dol, confirmed by the Hoth recording): the
// swap logo (OBJcraftSelect::Update 0x7FCFC10C) runs, for the player struct at 0x7FDEFE14
// (+0 craft, +8 craft index, +0xC8 index whose files are streamed in):
//   1. 0x7FC44664(player, index)  frees the old craft's streamed files (pl_<name>_base,
//      _craftTex, _ckpTex) and queues plCraft/<name>_base, _crft and _ckp for the new one;
//   2. 0x7FC44880(player)         polled once a frame until all three are in (12 frames on Hoth);
//   3. 0x7FC45838(player, index, 0) PlayerCraftSwitch: keeps the old craft's position and speed,
//      deletes it (with its cockpit and tow cable) and builds the new one (PlayerCraftRebuild
//      0x7FC442E8 -> one of 15 Create functions).
// A death does not rebuild the craft (PlayerDeathCheck only moves it back), so a swap stays.
//
// This file runs the same three steps on request, outside the logo: from the spawn menu's
// "Swap my craft" rows now, and from Lua (player.swapCraft) later. The wingmen can follow (request's wingmen, as the swap logo does).
//
// Craft indices (craft +0x368): 0 X-wing, 1 B-wing, 2 A-wing, 3 cloud car, 4 snowspeeder,
// 5 Y-wing, 6 Millennium Falcon, 7 Falcon gun turret, 8 TIE fighter, 9 Vader's TIE,
// 10 T-16 skyhopper, 11 Imperial shuttle, 12 Slave I, 13 Naboo starfighter, 14 Rudi's car.
#pragma once
#include "ctx.h"

#include <string>

namespace rt::craftswap {

constexpr int kCount = 15;
const char* displayName(int index);  // "Y-wing"
const char* luaName(int index);      // "ywing" (the name Lua will use)
int indexOf(const char* name);       // either name, case-insensitive, or a number; -1 unknown
// false for the Falcon gun turret (7): it is not a flyable craft, swapping to it crashed (2026-11-29)
bool swappable(int index);

// Any thread: ask for a swap at the next frames. keepHealth: the new craft gets the same share of
// its maximum health as the old one had (the logo does this too); false = full health.
// Returns false when a swap is already loading or the index is out of range or not swappable.
// wingmen: what the two wingmen fly after the swap: kWingKeep (as they are), kWingMatch (the player's
// new craft) or a craft index. Only crafts with a wingman class (X-wing, A-wing, B-wing, Y-wing,
// snowspeeder, TIE fighter) and only when the level has a record of it (wingmanCraft); else they keep.
constexpr int kWingKeep = -1, kWingMatch = -2;
bool request(int index, bool keepHealth = true, int wingmen = kWingKeep);
// Any thread: the wingmen alone change to that craft at the next frame (false: no wingman version)
bool requestWingmen(int index);
// Guest thread: this level can give the wingmen the craft (it has a wingman record of its class)
bool wingmanCraft(int index);
// Guest thread: the last wingmen change: how many changed (-1: the level has no wingman of that
// craft), its number (goes up by one each time) in *serial and the craft in *craft
int wingmenChanged(int* serial, int* craft = nullptr);
bool busy();               // a swap is loading
// "" when a swap can start now, else why not ("no craft", "paused", "loading", ...). Guest thread.
std::string whyNot();
// The last swap's outcome (serial goes up by one each time a swap ends, either way). Guest thread.
struct Result {
    int serial = 0;
    bool ok = false;
    int from = -1, to = -1;
    std::string why;  // when it failed
};
Result lastResult();
int currentIndex();        // the player's craft index now, -1 none
std::string status();      // one line for menus ("loading Y-wing (5 frames)", "swapped to ...")

// Sounds: every craft's sound groups are loaded at boot and stay loaded (sound_memory.h), so a
// swapped-in craft has its sounds right away; a swap loads no sound.

// guest thread, once per game frame (hle_GameFrameDelta)
void frame(Ctx& c);

}  // namespace rt::craftswap
