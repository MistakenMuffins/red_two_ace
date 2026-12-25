// .r2mod packages: one file that holds a whole Lua mod, installed by dropping it in a mods folder.
//
// What a .r2mod is
//   A zip file (stored or deflate, no encryption, no zip64) named <anything>.r2mod. Inside, at its
//   top (or inside one top folder, which is taken off):
//     mod.json          required: the manifest (name, id, version, author, description, ...)
//     mod.lua           required (or <id>.lua): the main script
//     thumbnail.png     optional: the picture on the launcher's MODS page
//     scripts\  levels\  assets\  text\   optional folders (require("scripts.name") reads scripts\name.lua)
//   A missions pack (mod.json "type": "missions", mod_list.h) is a package like any other: its missions show in the
//   Custom Missions menus, not on the MODS pages.
//   Only these kinds of files are allowed (the whitelist): .lua .json .png .glb .txt .md, the data files
//   a missions pack's levels hold (.s8 .r2t .movie) and .wav sounds, and
//   README / LICENSE / CHANGELOG without an extension. Anything else (an .exe, a .dll, a .bat,
//   a file whose name starts with "." ...) and the whole package is refused: mods are Lua only.
//   Paths with "..", a drive (C:), a leading slash or a part starting with "." are refused too.
//   Limits: 4096 files, 64 MiB a file, 512 MiB unpacked in all.
//
// How it is installed (installPending)
//   Every .r2mod lying directly in a mods folder (<red_two.exe's folder>\mods or <user folder>\mods)
//   is checked (every entry's size and CRC), unpacked into <that mods folder>\_r2mod_tmp\<id>, and
//   only then moved to <that mods folder>\<id>. The package itself goes to
//   <mods folder>\_packages\ (kept, so it can be installed again); a refused one goes to
//   _packages\failed\ with a <file>.txt next to it saying why.
//   - A mod folder <id> that was itself installed from a package (it has .r2mod-install.json) is
//     replaced (an older version over a newer one is allowed but logged).
//   - A mod folder <id> that was NOT installed from a package (a mod being written by hand) is
//     never overwritten: the package is refused with that reason.
//   - Whether the mod is on or off (mods_disabled.txt) and its storage stay as they were.
//   A custom level's own mods\ folder (<level>\mods, mod_list.h) works the same: a .r2mod dropped there is unpacked
//   there when the level loads.
//   Called by the MODS page's list (every 2 seconds while it shows) and by the Lua loader (every
//   start and Ctrl+R), so a dropped package shows up by itself.
//
// Logging: every step goes to the session log (tag "r2mod") and to debug\r2mod.log (the source
// tree's debug folder when the game runs from it, else the user folder).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rt::modpkg {

// The extension, without the dot
inline constexpr const char* kExtension = "r2mod";
// The file written into an installed mod's folder: where it came from (JSON)
inline constexpr const char* kMarkerFile = ".r2mod-install.json";

struct Result {
    std::string package;     // the .r2mod's file name
    std::string root;        // the mods folder it was in (UTF-8)
    bool ok = false;
    std::string id, name, version, author;  // from its mod.json (what is known)
    std::string message;     // "installed ..." or why it was refused
    std::string when;        // local time, "2026-11-30 13:05:12"
    size_t files = 0;
    uint64_t bytes = 0;      // unpacked
};

// Installs every .r2mod waiting in the mods folders (see the top). Returns how many it handled
// (installed or refused). Safe from any thread (one at a time).
int installPending();
// The same for one folder: a custom level's own mods\ (lua_core.cpp startMap), whose packages unpack beside it there.
// (installPending does the running level's too.)
int installIn(const std::string& folder);

// "1.2.10" against "1.10": <0, 0, >0
int compareVersions(const std::string& a, const std::string& b);

// The outcomes since the program started, newest last (at most 32).
std::vector<Result> results();

// Checks a package without installing it (for tools and tests): the same checks installPending
// does. `info` gets what is known.
bool check(const std::string& packagePath, Result& info);

// Exports one custom mission as a missions pack (mod.json "type": "missions") a player can share:
// <user folder>\exports\<id>-<version>.r2mod holding mod.json, a mod.lua that runs the mission's
// scripts\mission.lua, and levels\<folder>\ with the mission's files (thumbnail.png also at the top). Files the
// whitelist refuses, files in "_" / "." folders and models made from other games' files are left out (notes say
// which). The finished package is run through check() before it counts. Logged to debug\r2mod.log.
struct ExportFile {
    std::string zipPath;   // under levels\<folder>\ ("objects/models/crate.glb")
    std::string hostPath;  // where it is now (UTF-8)
};
struct ExportRequest {
    std::string levelDir;  // the mission's folder (UTF-8)
    std::string folder;    // its folder name, kept in the pack
    std::string id, name, version, author, description;  // the pack's mod.json (id: from the folder when empty)
    std::string gameVersion, apiVersion;
    std::vector<std::string> needs;  // other games it uses ("rebel_strike")
    std::vector<ExportFile> extra;   // files from outside its folder that it uses (models it places)
};
struct ExportResult {
    std::string path;                // the package (UTF-8)
    size_t files = 0;                // the mission's files in it
    uint64_t bytes = 0;
    std::vector<std::string> notes;  // what was left out, and why
};
bool exportMission(const ExportRequest& request, ExportResult& result, std::string& err);

// debug\r2mod.log's path (UTF-8)
std::string logFile();

}  // namespace rt::modpkg
