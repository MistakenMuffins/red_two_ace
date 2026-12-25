// Rogue Leader's own models as .glb files (thread "Rogue Squadron Recomp mod", low-poly decoration ships,
// 2026-12-10: place lots of Star Destroyers, plus Home One and Mon Cal cruisers, as pure decoration: no guns, no AI,
// nothing, low poly). Plan and formats: API\research\low-poly\LOW-POLY.md.
//
// "rl:<model>[@<detail>]" works wherever a model file name does (world.place_model, a weapon file's "Model", ...).
// <model> is a model of the game's level packs, in any case ("stardest", "gfxCalamariHeadquarter", "gfxcalamaricruiser").
// <detail> is one of:
//   low    (the default) the most detailed LOD simplified to about 3,000 triangles (4,000 asked when it has more than
//          50,000: the Star Destroyer ends near 5,400, its texture seams stop it), small parts dropped; textures at most 512
//   far    the same down to about 800 triangles (the SD about 1,600); textures at most 256 (a placed "X@low" draws "X@far" from afar:
//          weapon_models.cpp draw)
//   full   the most detailed LOD as the disc has it (refused over weapon_models' 20,000 triangles: the SD has 137k)
//   lod1   the game's own second LOD as the disc has it (Home One, the Mon Cal cruiser; models with one LOD: none)
// Names are kept in lower case with their detail: "rl:StarDest" is "rl:stardest@low".
//
// Made from the disc the game runs from (level_assets.h: its asset index, the level packs' files and texture pools)
// on a thread of its own the first time a name is asked for, into <user folder>\imported\rogue_leader\
// <model>@<detail>.glb, and kept there until the converter or the disc changes. Until then the name is pending:
// placed models wait for it (drawn once it is ready). Nothing made here ever ships: pack_r2mod refuses the files
// (their glTF asset.generator says rl_import); a mod names "rl:..." instead.
// Geometry: model space as the disc has it (+Y up, +Z the bow, 1 unit = 1 game unit, weapon_models' axes), one
// primitive per material, normals worked out with a 50 degree crease (the disc's normals do not survive simplifying).
// Only the first texture of each material is drawn; a second, I4 map (the SD hull's panel pattern) is multiplied in as its
// mean (BUGS-AND-FIXES 2.37). The Star Destroyer gets its shield domes, belly dome and comm deck, which the game
// places as objects of their own on its nodes 16-19 (BUGS-AND-FIXES 2.38).
#pragma once
#include <filesystem>
#include <string>

namespace sol {
class state;
}

namespace rt::rlimport {

// "rl:<model>[@<detail>]" -> "rl:<model>@<detail>" in lower case; "" and why when it is not one
std::string canonical(const std::string& name, std::string* why = nullptr);
bool isRl(const std::string& name);  // starts with "rl:" (any case)

enum class State { Ready, Pending, Failed };
// Game thread. The name's model: Ready (registered with weapon_models: wmodels::exists is true), Pending (being made;
// poll registers it) or Failed (why; logged once). A "@low" also starts its "@far" (the distance swap).
State request(const std::string& name, std::string* why = nullptr);
// Every "rl:..." JSON string in text requested (objects.cpp, each time the object files are read)
void requestIn(const std::string& text);
// Game thread, once a frame: registers the models the thread finished; true when it did (placed_models: collision)
bool poll();
// The disc has this model (no "rl:", no detail): 1 yes, 0 no, -1 not known yet (the asset index is being built)
int has(const std::string& model);
// <user folder>\imported\rogue_leader ("" without a user folder)
std::filesystem::path cacheDir();

}  // namespace rt::rlimport

namespace rt::lua::rlimport {
// rl.import / rl.has (lua_core.cpp)
void bind(sol::state& lua);
}  // namespace rt::lua::rlimport
