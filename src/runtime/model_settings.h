// Per-model settings files (thread "Make custom models collide and destructible", 2026-12-16: "a simple .json file same
// named as the model": Name, Destroyable yes/no, outputs light yes/no ...). Doc:
// API\research\custom-model-settings_working_feature\docs\MODEL-SETTINGS.md, LUA-API.md "Model settings files".
//
// objects\models\<name>.json beside <name>.glb (next to red_two.exe, a mod's objects\models\, the custom level's own
// objects\models\): a mod's file goes over the exe folder's, the level's over both, key by key (a map's own copy wins).
// A model with no file anywhere gets the defaults below. Missing files are written for the .glb files in the exe's
// objects\models\ and the custom level's (never over an edited one: a file missing a newer key gets just that key
// added), so every model has one to edit.
//   {
//     "Name": "Imperial Building",   shown in lists ("": the file name)
//     "Type": "building",            the level editor's CUSTOM MODELS window it is listed in: building, light, prop,
//                                    ship, debris, turret, vehicle (written "light" for a model with "_light" / "_glow"
//                                    markers; anything else: building)
//     "Thumbnail": "",               its picture in that list: a .png beside the .glb, made by the model's author
//                                    (".png" may be left out; any case. "": <name>.png, else <name>_thumbnail.png,
//                                    when there is one, else the editor's TAKE PICTURES picture)
//     "Collision": "auto",           auto: the model's collision parts (glTF nodes "collision..." / "..._col") when it
//                                    has any, else a box round it; box: a box round it; mesh: its own triangles (exact
//                                    shape); none: nothing collides with it. ("rl:" / "rs:" models made from the
//                                    discs default to mesh: the Ship Editor's hangar room must stay hollow)
//     "Destroyable": "no",           yes / no (true / false too)
//     "Health": 500,                 hit points (a player laser takes about 10 - 25)
//     "Team": "any",                 any: every shot hurts it; rebel: rebel shots don't; imperial: imperial shots don't
//     "DeadModel": "",               "": <name>_dead.glb when there is one, else it vanishes; "none": it vanishes; or a
//                                    model name
//     "DeathEffect": "building_explode",  an effect file (objects\effects\), "none": no effect
//     "DeathEffectScale": 0,         0: by the model's size
//     "OutputsLight": "yes",         yes / no: its "_light" and "_glow" markers shine (no: all off)
//     "LightColour": [1, 0.85, 0.6], 0 - 1 each (or 0 - 255, or "#ffd9a0")
//     "LightRadius": 400,            how far a "_light" reaches
//     "LightBrightness": 1.5,
//     "LightCone": 40,               a flat "_light"'s cone, degrees from its middle (1 - 89)
//     "GlowSize": 1                  "_glow" sprites' size x this
//   }
// Other keys (a block such as "Entity") are kept as they are: raw() hands them on, seed never drops them.
// Markers (2026-12-16): objects in the model with "_light(s)" / "_glow(s)" in their name ("lamp_light",
// "_light_lampPost", "roof_red_beacon_glow"; Blender object names, ".001" endings fine) are invisible and only mark a
// spot (weapon_models.h markers):
//   - "_light": a light of the lighting engine there (custom levels with the lighting engine on). A flat one (a
//     triangle or plane) shines the way its face points, as a cone (a pool of light where it meets the ground); any
//     other shape (a small cube) shines all round.
//   - "_glow": one of the game's glow sprites there (nav lights, beacons; every level). Words in its name pick the
//     colour (white, blue, green, red, yellow / amber / orange) and the blink (beacon: slow pulse, strobe: quick flash,
//     blink: on / off), e.g. "roof_red_beacon_glow"; else steady white.
// A destroyed model's markers go out (its dead model's own markers shine instead).
// Game thread (setFiles from objects.cpp under its lock; get from the draw, collision and damage).
#pragma once
#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <string>

namespace rt::msettings {
enum class Collision { Auto, Box, Mesh, None };
struct Settings {
    std::string name;  // "Name" ("" in the file: the model's file name)
    std::string type = "building";  // "Type": building, light, prop, ship, debris, turret, vehicle (anything else: building)
    std::string thumbnail;          // "Thumbnail": a file name beside the .glb ("" none given)
    Collision collision = Collision::Auto;
    bool destroyable = false;
    double health = 500;
    int team = 0;           // 0 any, 1 rebel, 2 imperial (shots of that team don't hurt it)
    std::string deadModel;  // "" <name>_dead when it exists, "none", or a model name
    std::string deathEffect = "building_explode";
    double deathEffectScale = 0;  // 0: by size
    bool light = true;
    float lightRgb[3] = {1.f, 0.85f, 0.6f};
    double lightRadius = 400, lightBrightness = 1.5;
    double lightCone = 40;  // degrees
    double glowSize = 1;
    bool fromFile = false;  // some file names this model
};
// objects.cpp loadLayersLocked: every <name>.json found in the models folders, merged in layer order
void setFiles(std::map<std::string, nlohmann::json>&& files);
// The settings of model `model` (its file's over the defaults). A number that changes with every setFiles: generation.
Settings get(const std::string& model);
unsigned generation();
// The file's contents as read (merged; an empty object when none), every key kept (blocks this reader doesn't use too)
nlohmann::json raw(const std::string& model);
// The default file (Name from the model's file name), as written for a model with none. light: the model has "_light" /
// "_glow" markers (Type "light"); thumbnail: "<name>.png" when that file is beside it, else ""
nlohmann::json defaults(const std::string& model, bool light = false, const std::string& thumbnail = "");
// objects.cpp: writes <name>.json beside every <name>.glb in dir that has none (dir = the exe's objects\models, and the
// running custom level's objects\models); a file there that lacks a key added since (Type, Thumbnail) gets it, its
// other keys and values kept. How many were written.
int seed(const std::filesystem::path& dir);
// The model's picture for lists (UTF-8 full path; "" none): its "Thumbnail" .png beside the .glb (".png" may be left
// out; the file's name in any case), else <name>.png or <name>_thumbnail.png there
std::string thumbnailPath(const std::string& model);
// "yes" / "no" / "on" / "off" / "true" / "false" / 1 / 0 / true / false; def when it is none of them
bool yes(const nlohmann::json& v, bool def);
}  // namespace rt::msettings
