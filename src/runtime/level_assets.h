// Level assets from other levels (level_assets.cpp): lets any level (the blank custom level above all)
// show and spawn objects whose models only another level has. See API\research\spawning\ANY-LEVEL-ASSETS.md.
//
// How the game finds an object's model and textures (read from main.dol, 2026-12-01)
//   A level loads Rogue2/lvlPackNN.dat resources lNN/00 (shared: models, texture pool, terrain tiles, sky)
//   and lNN/01.. (its parts: the level records "dat", sometimes more models) with ResourceLoad 7FD5A0B4 ->
//   ResourceLoadInto 7FD59D94. A loaded resource is a "pack": a node in the list [r13-0x4AF8] (+0 next,
//   +4 directory, +0xC data, +0x10 buffer not ours, +0x11 busy, +0x14 items, +0x18 alias, items from +0x38,
//   0x24 bytes each, 64 at most). With flag 1 the loader then registers what is in it:
//     ResourceRegisterTexPools 7FD5A9D4: every "<x>_tpi" + "<x>_tpd" pair -> a texture pool (TexPoolRegister
//       7FD40D34; 32 pools at most, 0x7FE0B948). Materials find their textures by a 20-byte hash in EVERY
//       registered pool (TexPoolFindHash 7FD40E68), so a model's textures may come from any pool.
//     ResourceRegisterModels 7FD5ABD4: every "<folder>/<name>_su" -> a model package "<name>" (with _ge _si
//       _cl beside it) in the model registry (opkgRegisterStaticPackage 7FC0FE10; a name already registered is
//       skipped). An object gets its model with ModelCreate 7FC10390(name) - only names in the registry.
//   ResourceUnload 7FD5A0F0(alias) takes a pack out again: its packages and pools, then the buffer.
//
// What this file adds
//   A "donor pack": the model folders an object needs, cut out of another level's resource on the disc, with
//   only the textures their materials use, built into a small container of the game's own format and
//   registered exactly as the loader registers a resource (alias "r2a.lNN.PP.n"). The game then finds those
//   models by name like its own. Donor packs go at the next LevelUnload (hle hook), after the objects using
//   them were deleted.
//   The disc index (which resource has which model folder, and every level record's class and model name)
//   is built on a thread from the disc the first time it is needed and kept in <user>\debug\asset_index.txt.
//
// Threads: index building on its own thread; everything else on the game's thread (frame, Lua).
#pragma once
#include "ctx.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rt::assets {

// A level record found on the disc: class id, where it is (lNN/PP's "dat", its index from 1 in the record
// table +0x54) and its size; model = the name at record + [+0x4C] ("" when the record names none).
struct RecordRef {
    u32 cls = 0;
    int level = -1, part = -1;
    u32 index = 0, size = 0;
    std::string model;
};
// A model folder in a level resource (the model "tieAI" in folder "tieAI" of l15/00)
struct ModelRef {
    std::string name;  // as in the resource (the _su file without _su)
    int level = -1, part = -1;
    std::string folder;  // the folder that holds it, its path in the resource
};

// The disc index: starts building it (thread) unless it is there; true when it can be used now.
bool indexReady();
void startIndex();
std::string indexError();  // why it could not be built ("" fine / not done)
// Every record of a class on the disc, the current level's first (empty: none, or the index isn't ready).
std::vector<RecordRef> records(u32 cls);
// Every record of a level (all its parts).
std::vector<RecordRef> levelRecords(int level);
// Where a model is (case does not matter), its own level first when given, and in it the resource lNN/PP preferPart
// first (two parts of a level can each have their own copy of a name: Ison's sky02_nb).
std::vector<ModelRef> models(const std::string& name, int preferLevel = -1, int preferPart = -1);
// Every model folder of a level (all its resources lNN/PP), in index order (empty: none, or the index isn't ready).
std::vector<ModelRef> levelModels(int level);
// Every class with a record somewhere on the disc, sorted.
std::vector<u32> classes();

// The record's bytes as on the disc (not relocated). Empty when it can't be read. Any thread.
std::vector<u8> recordBytes(const RecordRef& r);

// A file of a level resource lNN/PP as on the disc ("dat": its level records and heightmap block). Empty when it
// can't be read. Any thread (a few hundred ms the first time a resource is read; the last three stay in memory).
std::vector<u8> partFile(int level, int part, const std::string& path);

// A record by where it is: level lNN, part PP, index from 1 (the number other records of that part name it by).
// false: no such record, or the index isn't ready.
bool recordAt(int level, int part, u32 index, RecordRef& out);
// A texture of lNN/PP's texture pools ("<x>_tpi" index + "<x>_tpd" data) by its 20-byte hash: its first `bytes`
// bytes as stored (GX format, mips after level 0). Empty when it isn't there. Any thread.
std::vector<u8> poolTexture(int level, int part, const u8* hash, u32 bytes);
// The same from any resource of the level packs by its name ("l09/01c01": a cutscene piece, which isn't a level part).
// Reads the resource from the disc each call (not kept). Any thread.
std::vector<u8> packPoolTexture(const std::string& resource, const u8* hash, u32 bytes);

// A file of a Rogue2/data.dat resource as on the disc ("pauseMenu", "RebelsymbolPause/RebelsymbolPause_si"). Empty when
// it isn't there or can't be read. Any thread (the first call reads data.dat's directory: a few hundred ms).
std::vector<u8> dataFile(const std::string& resource, const std::string& path);

// A pack of our own files ("<folder>/<name>_su" + "_ge" + "_si": a model package "<name>"; "<x>_tpi" + "<x>_tpd": a texture
// pool), laid out as the game's containers and registered now the way the loader registers a resource. It stays until
// dropPack or the level's end (LevelUnload). Returns its alias ("" + why: nothing registered). Game thread.
std::string registerFiles(Ctx& c, const std::vector<std::pair<std::string, std::vector<u8>>>& files, std::string& why);
// Unloads a pack registerFiles made (ResourceUnload: its models and pools); nothing when it is gone already. Game thread.
void dropPack(Ctx& c, const std::string& alias);

// Model registry: the name is registered now (ModelResourceExists 7FC0FD98, read directly). Game thread.
bool modelLoaded(const std::string& name);

// A file of a level resource lNN/PP for a donor pack, taken as it is under the same path ("extra/sun": a sky's
// sprite textures, which the game finds by name with ResourceFind? 7FD5A93C, not through a model).
struct PartFile {
    int level = -1, part = -1;
    std::string path;
};
// A donor pack for these model names (each from the level that has it, preferLevel first: models()), plus these
// files (one the resource doesn't have is left out); no names: a pack of the files alone (liquid.cpp). Built on the calling thread (a few hundred ms for a resource read the first
// time), registered on the game thread by frame(). Returns a ticket: ready(ticket) once registered or failed.
int requestModels(const std::vector<std::string>& names, int preferLevel, const std::vector<PartFile>& files = {},
                  int preferPart = -1);
enum class Ticket { Pending, Ready, Failed, Unknown };
Ticket ticket(int t, std::string* why = nullptr);

// A whole resource of Rogue2/data.dat ("plCraft/xwing_ha": a hangar ship) as a pack, every folder, file and
// texture pool renamed with prefix in front (its model "XWing_hangar" is then "<prefix>XWing_hangar", its animation
// "<prefix>XWing_hangar_an"), so it never takes the place of the game's own copy. Read on a thread, registered by
// frame() like a donor pack (and unloaded with them at the next LevelUnload). ticketModels: its model names, known
// once it is built (before it is registered).
int requestDataPack(const std::string& resource, const std::string& prefix);
std::vector<std::string> ticketModels(int ticket);

// The donor packs holding any of these models stay until the level ends, as a pack something was made from does
// (for an object made outside world.spawn: game_sky.cpp's other level's sky). Game thread.
void keepModels(const std::vector<std::string>& names);

// Donor packs in memory now: {alias, models, bytes}
struct PackInfo {
    std::string alias;
    std::vector<std::string> models;
    u32 bytes = 0, guest = 0;
};
std::vector<PackInfo> packs();

// A level resource lNN/PP loaded the way the game's ResourceLoad 7FD5A0B4 does with flags 1 (its texture pools and
// models registered, under the game's own alias "lNN.PP": the game's LevelUnload takes it out with ResourceUnload),
// but read from the disc here at once and without the model folders drop(folder, the models in it) says so; every
// other file (texture pools, terrain tiles, the level file, extras) as on the disc. false + why: nothing was loaded
// (the caller lets the game load it). summary: what was left out, for the log. Game thread.
using DropFolder = std::function<bool(const std::string& folder, const std::vector<std::string>& models)>;
bool loadTrimmed(Ctx& c, int level, int part, const std::string& alias, const DropFolder& drop, std::string& why, std::string& summary);

// A donor pack for these model names built and registered now, on the calling (game) thread, for a level that is
// loading (custom_mission.cpp: the debris field's piece models before the game sets the field up). It stays until the
// level's end (LevelUnload), like a pack something was made from. false + why: nothing registered. Needs the index.
bool loadModelsNow(Ctx& c, const std::vector<std::string>& names, int preferLevel, std::string& why);

// Game thread, once a frame (lua_update.cpp): registers donor packs that finished building.
void frame(Ctx& c);
// Drops every donor pack now (ResourceUnload); only safe when no object uses their models.
void unloadAll(Ctx& c);
// Drops the donor packs holding any of these models now (game_sky.cpp: another level's sky that was taken down, whose
// model names the next sky's pack has too); only safe when no object uses their models. How many went.
int unloadModels(Ctx& c, const std::vector<std::string>& names);
// Who still uses a model (world_spawn.cpp: its spawned objects and pending despawns). With it, a full set of donor
// packs makes room: a pack none of whose models was used for kPackIdle seconds is unloaded (the Hangar shows one
// ship at a time from many levels: 2026-12-02, nothing loaded after the Imperial ships).
using ModelInUse = bool (*)(const std::string& model);
void setModelInUse(ModelInUse fn);

}  // namespace rt::assets
