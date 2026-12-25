// Rogue Squadron 1 (PC, 1998: "Rogue Squadron 3D") craft models from the player's own install (thread "RS1 craft swap
// mod", 2026-12-08). Reads DATA.HDR / DATA.DAT (never writes them), converts the player crafts both games share
// into .glb files in <user folder>\imported\rs1\ and caches them there until DATA.DAT changes. Nothing of RS1 is ever
// shipped: the files only exist on the player's PC (same rule as the Rebel Strike import).
//
// The formats are the ones rerogue documents (github.com/dpethes/rerogue, GPL-3; this is a C++ port of
// tools\rerogue\py\: rs_dat_unpack.py, rs_formats.py, hob2obj.py), with the fixes found there: facegroup
// translations add up the parent chain (meshdef0 word 2 = parent), HMT image type 3 is RGB unless flag u1 & 0x80.
// Output axes are weapon_models.h's: +Y up, +Z forward (the nose), +X left, 1 unit = 1 m, sized to the Rogue Leader
// craft's length. See API\research\rs1-crafts\RS1-CRAFTS.md.
#pragma once
#include <string>
#include <vector>

namespace rt::rs1import {

struct Craft {
    const char* id;      // the crafts.list() id it replaces ("xwing", ...)
    const char* model;   // the weapon_models name it is registered under ("rs1_xwing", ...)
    const char* path;    // inside DATA.DAT, without the _HOB / _HMT suffix
    float scale;         // OBJ units (raw / 4000) -> metres: the Rogue Leader craft's length / the RS1 one's
};
const std::vector<Craft>& crafts();

struct Result {
    bool ok = false;
    std::string why;                  // when not ok (no DATA.DAT under the folder, ...)
    std::string dir;                  // where the .glb files are
    std::vector<std::string> models;  // the crafts converted (ids), each <dir>\<model>.glb
    bool cached = false;              // nothing converted: the files from an earlier run were still good
};
// Finds DATA.HDR / DATA.DAT under folder (the install folder, its ROGUE\ or ROGUE\DATA\OUT\ itself), converts the
// crafts (or keeps the cached files) and registers them with weapon_models (addExternal). Game thread.
Result ensure(const std::string& folder);

// The conversion itself, no game state (also built on its own for a test): out_dir gets <model>.glb per craft.
// log: one line per craft. Returns the ids converted; why is set when nothing could be read.
std::vector<std::string> convert(const std::string& dat_dir, const std::string& out_dir, std::string& why,
                                 std::vector<std::string>* log = nullptr);
// The folder holding DATA.HDR + DATA.DAT under folder, or "" (why says what was looked for)
std::string findData(const std::string& folder, std::string& why);

}  // namespace rt::rs1import
