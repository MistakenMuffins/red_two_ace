// Hooks upstream's online co-op (coop.cpp) has as well. coop.cpp's hle_ runs first and calls these where it would
// call the game's own function; each does the mod API's part and then calls the game's own (gfn::X_orig).
#pragma once

#include "runtime.h"

namespace rt::chain {
void statsTick(Ctx& c);             // play_mode.cpp: skipped while a custom level has no player craft
void playerCreate(Ctx& c);          // play_mode.cpp: no craft in a custom level's edit mode
void statsObjectDestroyed(Ctx& c);  // object_track.cpp: kills for the mod API's events
void hitObject(Ctx& c);             // object_track.cpp: world.set_min_health's floor
void muzzleFlash(Ctx& c);           // objects.cpp: the player craft file's muzzle flash
void craftDraw(Ctx& c);             // hle_game.cpp: the camera API's hidden player, skins, weather on the hull
void craftAtEdge(Ctx& c);           // hle_game.cpp: the no_bounds cheat (cheats.cpp)
void levelObjectSpawn(Ctx& c);      // custom_level.cpp: no hangar pilot / ships in a custom level's hangar stage, no part
                                    // whose model isn't loaded yet (world_spawn.h partWaits)
}  // namespace rt::chain
