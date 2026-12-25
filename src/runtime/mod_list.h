// The installed Lua mods as the launcher's MODS page shows them, and which are switched on.
//
// The list (scan) is read from disk without running any Lua: each mod folder's mod.json (the
// manifest of the .r2mod plan: name, id, version, author, description, game_version,
// dependencies) and thumbnail.png. A mod without mod.json shows its folder's name, and the
// "-- " comment lines at the top of its mod.lua as its description.
//
// On / off: <user folder>\mods_disabled.txt, one mod folder name per line (# comments). A mod not
// listed there is on, so a newly installed mod starts on. The Lua loader (lua_core.cpp loadMods)
// skips the ones listed; a change applies at the next launch or Ctrl+R in the menus (the in-game
// MODS page also has a RELOAD MODS row, which asks the front end to reload).
// (The older way still works: a folder whose name starts with "_" or "." is never loaded.)
//
// Missions packs: a mods\ folder whose mod.json has "type": "missions" holds custom missions (levels\<name>\, id
// "<folder>/<name>"), such as mods\my_missions where the Mission Creator saves and a downloaded .r2mod of missions.
// They are loaded like any mod (their mod.lua runs the missions' scripts) but always, and not on the MODS pages: their
// missions show only in the game's Custom Missions menus.
//
// Built-in tools: <red_two.exe's folder>\leveleditor (else <user folder>\leveleditor) holds the level
// editor and its scripts (level_editor, custom_levels, scripts, ...; 2026-12-03). Each folder there is
// loaded like a mod (same sandbox, mod.json, require, levels\), but always: before the mods, never switched
// off, and not on the MODS pages (scan() leaves them out; scanAll() has them, core = true). A mods\ folder
// with the same name as one of them is skipped, so an old copy never loads twice.
//
// A custom level's own mods (2026-12-22): <level's folder>\mods\ works like the main mods\ folder, for that level only.
// setMap names it while the level loads and runs (lua_core.cpp startMap / endMap); folders() then has its mods last
// and hides the player's copy of the same name (the level's copy wins). They are always on, never on the MODS pages.
//
// Defaults: mod_defaults.json in a mods folder (the mod's own mods folder first, then the other)
// fills every field a mod's mod.json leaves out: author ("3DTwinkie" for the project's own mods), version,
// game_version, api_version, and any other field it has. Keys starting with "_" are comments;
// name, id, description and dependencies are never taken from it. Only for mods NOT installed
// from a .r2mod package (those carry their own complete mod.json: tools\pack_r2mod.py writes
// the defaults into it). Which fields came from it is in ModInfo::defaulted and the session log.
//
// .r2mod packages (mod_package.h): scan() first installs any .r2mod dropped in a mods folder.
//
// Threads: scan, thumbnail and setEnabled on the menu's thread; enabled and the status calls on
// the game's thread (Lua). Everything shared is behind one mutex.
#pragma once
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace rt::modlist {

// The folders mods are read from, in order: <red_two.exe's folder>\mods, then <user folder>\mods.
std::vector<std::filesystem::path> roots();
// The built-in tools' folders, in order: <red_two.exe's folder>\leveleditor, then <user folder>\leveleditor.
std::vector<std::filesystem::path> coreRoots();

// Every mod folder that counts now, in the loader's order (what lua_core.cpp loads, objects.cpp and skybox_files.cpp
// read files from): the mods\ folders (first root first, by name; a name found twice: the first), then the running
// custom level's own. "_" and "." folders are left out.
struct Folder {
    std::string name;
    std::filesystem::path dir;
    std::string mainFile;   // mod.lua or <name>.lua, "" when it has neither (its objects\ files still count)
    bool map = false;       // the custom level's own copy
    bool replaced = false;  // the player's copy of a mod the custom level ships: not used while the level runs
    bool enabled = true;    // mods_disabled.txt (a level's own: always)
};
std::vector<Folder> folders();
// The custom level loading or running that ships mods: its folder ("" none). setMap: false when its mods\ holds none
// (nothing is set then).
bool setMap(const std::filesystem::path& levelDir);
void clearMap();
std::filesystem::path mapRoot();  // <level>\mods (empty: none)
// The mods a custom level uses, for its info panel and the level editor: the ones in its mods\ folder, then the ones
// level.json "mods" names (`named`) and it doesn't ship.
struct MapMod {
    std::string folder, name, version;
    enum Source { Map, Player, Off, Missing } source = Map;  // shipped / the player's copy / switched off / not installed
    std::string playerVersion;  // Map: the version in the player's mods folder ("" not there)
    bool playerHas = false;     // it is in the player's mods folder
    std::filesystem::path dir;  // the folder it comes from (empty: Missing)
};
std::vector<MapMod> mapMods(const std::filesystem::path& levelDir, const std::vector<std::string>& named);
// A mod folder's name as level.json "mods" may write it (no path, not starting with "_" or ".")
bool validName(const std::string& name);
// A mod's mod.json text with what it leaves out filled in (id, name, version, author, game_version, api_version): what
// a copy that leaves this PC needs. `folder`: its folder's name. "" : its mod.json can't be read.
std::string completeManifest(const std::filesystem::path& dir, const std::string& folder);

struct ModInfo {
    std::string folder;       // the folder's name: the mod's name for the loader and mods_disabled.txt
    std::string name;         // mod.json "name", else the folder's name
    std::string id, version, author, description, gameVersion, apiVersion;
    std::vector<std::pair<std::string, std::string>> extra;  // other string fields (website, license, ...)
    std::vector<std::string> defaulted;  // the fields filled in from mod_defaults.json
    std::string defaultsFile;            // that file (UTF-8), when one was used
    std::string package, packageInstalled;  // installed from this .r2mod, at this time ("" = by hand)
    std::vector<std::string> dependencies;
    // other games whose files it uses (mod.json "needs": ["rebel_strike"] / "rs1"; game_paths.h): not loaded
    // until the player sets them in the launcher (GAME > Game paths)
    std::vector<std::string> needs;
    // mod.json "developer": true: a test / debug helper, loaded only in developer mode (F1 > GAMEPLAY > DEVELOPER)
    bool developer = false;
    // mod.json "type": "missions": a missions pack (levels\ only, like mods\my_missions, the Mission Creator's): its
    // levels show in the Custom Missions menus; never on the MODS pages and never switched off
    bool missions = false;
    std::string dir;          // the folder (UTF-8)
    std::string mainFile;     // mod.lua or <folder>.lua
    std::string thumbnail;    // thumbnail.png's path (UTF-8), empty when there is none
    bool inUserFolder = false;  // from <user folder>\mods (else next to red_two.exe)
    bool hasManifest = false;
    std::string manifestError;  // mod.json there but not readable / not JSON
    bool enabled = true;
    bool core = false;          // a built-in tool from leveleditor\ (always on, not on the MODS pages)
};
// Every mod the loader would load, in its order (first root first, by name; a name already found
// in an earlier root is left out, as the loader does). Only the mods\ folders, without the missions packs: what the
// MODS pages list.
std::vector<ModInfo> scan();
// The built-in tools (leveleditor\, core = true) and then scan()'s mods, without a mod named like a
// built-in one, missions packs included (always on): everything the loader loads (custom levels, the level save target, mod folders).
std::vector<ModInfo> scanAll();
// One mod folder as scan() reads it (for the Lua loader: the `mod` table). `folder`: its name.
ModInfo read(const std::filesystem::path& dir, const std::string& folder, bool inUserFolder = false);

// mods_disabled.txt (read again from disk by reloadState: the loader calls it at every (re)start)
bool enabled(const std::string& folder);
void setEnabled(const std::string& folder, bool on);  // writes the file at once
void reloadState();

// What the loader did with each mod this run (lua_core.cpp), for the page's status line.
enum class Status { NotStarted, Loaded, Failed, Off, Skipped };
void beginLoad();  // Lua (re)starts: every status back to NotStarted
void setStatus(const std::string& folder, Status s, const std::string& message = {});
Status status(const std::string& folder, std::string* message = nullptr);
bool luaStarted();  // the loader has run at least once this session

// thumbnail.png as an ImGui texture (decoded once, again when the file changes); null: none /
// not a PNG. w, h: its size.
void* thumbnail(const std::string& path, int* w = nullptr, int* h = nullptr);

}  // namespace rt::modlist
