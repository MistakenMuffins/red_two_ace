// Skyboxes from files (skybox_files.cpp): six cube face pictures drawn in place of the game's sky.
//
// Where they are looked for (scan): <mods folder>\<mod>\assets\skyboxes\<id>\ (skies a mod brings). The game's own
// skies are not files: game_sky.h draws them from the player's disc.
// A folder is a sky if it has px nx py ny pz nz .png (OpenGL names, +Y up, forward -Z), square, all the
// same size, at most 1024 and a multiple of 4. Optional: sky.json ("label", "used_by", "layers") and
// preview.png (the panorama the SKYBOXES page shows). Each one is added to the sky list (sky.h) under its
// folder's name, so sky.set("hoth"), level.json "sky": "hoth" and the menu's SKYBOXES page all work.
//
// How one is drawn: the DrawFn (the game's thread, from the SkyDraw hook) reads the current view's
// rotation (view object [0x80095D80], world -> camera matrix +0x74, far plane +0x128) and queues a
// request; a BP write to the unused register 0x7E puts it in order in the game's GX stream, and the
// bridge (gfx/gx_bridge.cpp skyCube) draws the six faces there with the game's projection, behind
// everything, writing no depth, then puts back every register it changed. The pictures are read
// on a thread at first use: the game's own sky shows until they are in.
//
// Threads: scan and entries from any thread; draw on the game's thread.
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

namespace rt::skybox {

struct Entry {
    std::string id, label, folder;  // folder: UTF-8
    std::string preview;            // preview.png ("" none)
    std::string usedBy;             // "Battle of Hoth" ("" not given)
    std::string layers;             // "sky03, sky08hori1, ..."
};

void scan();                   // reads the folders, adds new skies (a removed folder stays listed in sky.h but fails to load)
std::vector<Entry> entries();  // what scan found
// What a script passed to sky.set: a name, or a path whose last part is one ("mods\my_mod\assets\skyboxes\dusk")
std::string nameOf(const std::string& nameOrPath);

}  // namespace rt::skybox
