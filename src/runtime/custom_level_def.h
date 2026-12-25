// A custom level's definition (custom_level.cpp): level.json as read, and the running level's own copy that the Lua
// setters change. For code that works on the running level's file beside custom_level.cpp.
//
// Threads: the game's thread.
#pragma once
#include "custom_level.h"
#include "spline_path.h"
#include "terrain.h"

#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace rt::level {

inline constexpr int kDefaultHost = 15;  // l15 Endurance: a space stage with its sounds (l13 crashed on pause)
inline constexpr const char* kMissionsMod = "my_missions";  // the missions pack (mods\my_missions) whose levels\ new missions are saved in

struct Start {
    double x = 0, y = 0, z = 0, yaw = 0, pitch = 0;
    bool hasPos = false, hasYaw = false;
};
struct GroundMap {
    int host;
    const char* name;
};
// level.set_terrain: the space maps a custom level can run on (WORLD: SPACE): no heightmap ground, their own sky
inline constexpr std::array<GroundMap, 3> kSpaceMaps = {{{2, "Ison Corridor"}, {9, "Endor"}, {15, "Endurance"}}};
// level.set_terrain: the ground maps a custom level can run on (hosts whose first part has a heightmap: TERRAIN.md;
// Prisons of the Maw, Bespin and l12 keep theirs in part 2, which is not loaded at the start)
inline constexpr std::array<GroundMap, 4> kGroundMaps = {{{0, "Tatooine"}, {3, "Hoth"}, {6, "Kothlis"}, {7, "Imperial Academy"}}};
struct Def {
    std::string id, mod, folder, dir;  // "custom_levels/blank", "custom_levels", "blank", its folder (UTF-8)
    bool core = false;         // a built-in tool's (leveleditor\), not a mod's
    std::string name, description, author;
    std::string thumbnail;     // thumbnail.png in its folder (UTF-8), there or not (level.thumbnail writes it)
    int host = kDefaultHost;
    int craft = -1;            // craft index, -1 = keep
    std::string craftName;     // as written
    std::string variant;       // a craft variant's id (craft_variant.h; craft is then its base), "" none
    std::vector<std::string> mods;  // "mods": the mods it uses from the player's mods folder, by folder name; the ones it
                               // ships are the folders in its own mods\ (mod_list.h mapMods)
    std::vector<int> crafts;   // "player"."crafts": the crafts the player may fly (names); empty = every craft
    std::string listed = "custom";  // "listed": "custom" (the Custom Missions room lists it), "official" (the game's mission
                                    // select grid too, gridLevels; 2026-12-11) or "hidden"
    int gridBelow = -1;        // "grid": {"below": "l02"}: on the mission select grid under that original mission (gridLevels)
    int hangar = kHangarRegular;  // "hangar": the craft select hangar when started from the grid (GridLevel.hangar)
    bool wingmen = true;       // "player"."wingmen": the player's two wingmen when the mission is played (not in the editor)
    int side = 1;              // "player"."side": "rebel" (1, default) or "imperial" (2): the player's team in the level
    std::string type = "regular";  // "type": "regular" or "challenge" (a challenge map: scripts\challenge.lua runs
                                   // it from its options in "editor_data"."challenge"; 2026-12-12)
    Start start;
    std::string sky = "default";
    nlohmann::json env;        // "env": the level's fog, sky tint and light (environment.h), null = the host's own
    nlohmann::json planet;     // "planet": the shader planet's settings (terrain::planetJson, WORLD > PLANET), null = defaults
    nlohmann::json water;      // "water": the water plane (terrain::waterJson, WORLD > WATER), null = the shape's, false = off
    bool empty = true;         // the host's own objects and scripts are off (emptyHost)
    bool debris = false;       // "debris_field": the host's own space debris field around the camera (Ison's; debrisFrame)
    bool debrisGround = false; // "debris_ground": the field under the cloud layer too (default: space only, as the space dust)
    // "bounds" (applyBounds): left out = the map's own (a ground map's edges; none in space), false = none, or
    // {"min": [x, y, z], "max": [x, y, z]} = the out-of-bounds box (the game turns the craft back at its x / z sides)
    int bounds = -1;  // -1 the map's own, 0 none, 1 the box below
    double boundsMin[3] = {}, boundsMax[3] = {};
    // "ground" (2026-12-05): "heights" = "own" (the host map's), "flat" (its textures with no height; the older
    // "flat_ground": true) or a level number (that mission map's hills copied onto ours: terrain::heightSources), "tint"
    // = [r, g, b] the textures times it (0-2), "map" = a level number whose ground textures ours wears (terrain::
    // setGroundMap: no reload; left out = the host's own)
    int heights = terrain::kHeightsOwn;
    int map = terrain::kGroundMapOwn;
    float tint[3] = {1.f, 1.f, 1.f};
    float forestTint = 0.f;    // "ground"."forest_tint": FOREST TINT (terrain::setForestTint, 0 Yavin's colours .. 1 the map's)
    bool patchesNear = false;  // "ground"."patches_near": the colour map's patches near the camera too (terrain Look::
                               // patchesNear; 2026-12-12: Yavin's forest ground)
    std::string painted;       // "ground"."painted": a file in the level's folder with its painted heights (terrain::paintedFile,
                               // the paint window); "" none
    terrain::Outer outer;      // "ground"."outer": mountains past the editable area (terrain::setOuter, HILLS > OUTER
                               // MOUNTAINS; 2026-12-16) {distance, height, rise, size, roughness}; left out = none
    bool edit = true;          // "mode": "edit" (no player craft until level.play, play_mode.h) or "play"
    std::string stage;         // "stage": "hangar" (a hangar: nav.h shows it as HANGAR), else a mission
    bool editor = true;        // "editor": false keeps edit mode's tools off in this level (the Hangar). Running: true only when
                               // opened with {editor = true} and an editor is built in (ext::editorPresent)
    double ceiling = 0;        // "ceiling": the flight ceiling height (0 = kDefaultCeiling, or the host's own when higher)
    double view = 0;           // "view_distance": the far clip, kViewMin..kViewMax (0 = kDefaultView; viewDistance)
    std::vector<::rt::splinepath::PathData> paths;  // "paths": the spline paths (path.*), loaded at the level's start
    nlohmann::json objects;    // "objects": the placed objects (worldspawn::loadPlaced), made at the level's start
    nlohmann::json triggers;   // "triggers": the trigger zones (trigzone::zonesJson), put in place at the level's start
    nlohmann::json groups;     // "groups": flight groups of placed objects (groupctl::groupsJson), after the objects
    nlohmann::json emitters;   // "emitters": the placed fire / smoke emitters (effects::placedJson)
    nlohmann::json models;     // "models": the placed custom .glb models (pmodels::toJson)
    nlohmann::json skyObjects; // "sky_objects": the level's own background objects (sky_objects.h), made at the level's start
    nlohmann::json trees;      // "trees": ground trees drawn by the game's own tree system (trees::toJson)
    nlohmann::json editorData; // "editor_data": a tool's own per-level values, key -> string (level.get_editor_data;
                               // the space sky and the ship light in space, which only lived in the PC's mod storage before)
    std::string error;         // level.json could not be used (why)
};

// paths as UTF-8 text and back
std::string utf8Of(const std::filesystem::path& p);
std::filesystem::path pathOf(const std::string& utf8);

namespace detail {
const Def* current();  // the running level (nullptr: none runs)
Def* running();        // the same, to change (what level.json gets when it is written)
// every level pack, in the loader's order: each level.json read once and kept until it changes (shared: don't copy)
std::vector<std::shared_ptr<const Def>> list();
// level.load: "" when started, else why not (editor: edit mode's tools, only when an editor is built in)
std::string load(const std::string& id, bool editor, bool fromGrid = false);
std::filesystem::file_time_type loadedAt();  // when the running level was asked for
}  // namespace detail

}  // namespace rt::level
