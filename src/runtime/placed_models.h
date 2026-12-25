// Placed custom models (thread "Find licensed Rogue Squadron style assets", 2026-12-09: "getting custom models to
// load into the level editor"): .glb files from objects\models\ (next to red_two.exe, a mod's, the custom level's;
// weapon_models.cpp reads and draws them) put down in a level as scenery. Each is drawn by us every world pass at its
// own spot, turn (yaw, pitch, roll degrees: yaw 0 faces +z, the way world.spawn's yaw does) and scale. No game object
// (the radar doesn't show them, they take no damage), but a solid one is solid (model_collision.cpp): crafts crash into
// it, shots stop on it, AI can't see through it, its roofs are ground.
// Saved with a custom level as "models" in level.json (custom_level.cpp):
//   [ { "id", "model", "pos": [x, y, z], "rot": [yaw, pitch, roll] (0 0 0), "scale" (1), "solid" (true),
//       "brightness" (1: its colours as lit; 0.8 a little darker; 0 - 4) }, ... ]
// 256 at most.
// "rl:<model>[@detail]" (rl_import.h: Rogue Leader's own ships made from the disc, low poly) is decoration: not solid
// unless asked ("solid" saved when it is), kept as "rl:<model>@<detail>", accepted while it is being made (drawn once
// ready). A placed "X@low" draws its "X@far" sibling from afar (weapon_models.cpp draw).
// A tool may show, pick and move them (world.show_placed_models, the store below).
// Threads: the game thread (Lua, the draw) and a tool on the render thread share one mutex.
#pragma once
#include "ctx.h"

#include <nlohmann/json.hpp>

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace sol {
class state;
}

namespace rt::pmodels {
struct PlacedModel {
    int id = 0;  // (add: 0 = the next free one)
    std::string model;
    double pos[3] = {0, 0, 0};
    double rot[3] = {0, 0, 0};  // yaw, pitch, roll (degrees)
    double scale = 1;
    bool solid = true;  // model_collision.cpp
    double brightness = 1;  // its lit colours x this (0 - 4)
};
bool defaultSolid(const std::string& model);  // solid when none is given: false for "rl:" models
int add(const PlacedModel& p, std::string& why);  // its id, 0 (why) when not
std::string set(const PlacedModel& p);            // p.id's new settings; "" done, else why not
bool remove(int id);
void clear();
std::vector<PlacedModel> list();
nlohmann::json toJson();
int load(const nlohmann::json& a, std::string& why);  // replaces them all; how many (why: the last one skipped)
// The editor: shown (level edit), the selected one (0 none; picks counts clicks that picked one)
void show(bool on);
bool shown();
int selected(int* picks = nullptr);
void select(int id);

// weapon_models.cpp draw(): every placed model as model name + model space -> world (3 x 3, row major) + spot
struct Instance {
    int id = 0;
    std::string model;
    float m[9];
    float pos[3];
    bool solid = true;
    float brightness = 1;
};
// a number that changes whenever a placed model is added, changed or removed, or one is destroyed or repaired
// (model_collision.cpp rebuilds then); touch: model_damage.cpp's destroy / repair
unsigned generation();
void touch();
// world.place_model{at_pointer = true}: put down where the free camera's mouse pointer ray meets the ground (the
// heightmap, a solid model's roof); worked out in the camera's next frame (frame below). Until then (and with no ground
// along the ray) it stands 300 along the ray.
void dropAtPointer(int id, const double eye[3], const double dir[3]);
// Game thread, once a frame (hle_GameFrameDelta, before the camera API's frame): the drops asked for, the "rl:" models
// still loading (rl_import.cpp poll)
void frame(Ctx& c);
std::vector<Instance> instances();
// ---- the store (placed_models.cpp): the placed models and the move under way, for tools that draw and move them
// (under s_mu) ------------------------------------------------------------------------------------------------------
namespace detail {
struct Arm {
    int id = 0;
    float x = 0, y = 0;
};  // a left press on one: dragging it far enough moves it
struct Key {  // a move (G / drag), turn (R) or scale (S) under way
    bool on = false, byDrag = false;
    int id = 0, axis = 0;  // axis 0 free, 1 x, 2 Blender y (game -z), 3 Blender z (game y)
    int mode = 0;          // 0 move, 1 rotate, 2 scale
    double start[3] = {0, 0, 0}, offset[3] = {0, 0, 0}, s0 = 0;
    bool s0Set = false;
    double flatOff[3] = {0, 0, 0};
    bool flatSet = false;
    double rot0[3] = {0, 0, 0}, scale0 = 1;
    double turnSum = 0, prevAngle = 0, angle = 0, axisV[3] = {0, 0, 1};
    double d0 = 100;  // scale: the pointer's distance from it on screen at the start
    double factor = 1;
    int ground = 0;   // move: 0 not known yet (frame looks), 1 stands on the ground (keeps groundOff over it), 2 not
    double groundOff = 0;
    bool grid = false;
    double gridY = 0;
};
// a model's size (wmodels::info; game thread, frame): radius round its origin, lowest / highest y
struct Bound {
    bool ok = false;
    float radius = 0, bottom = 0, top = 0;
    int retry = 0;
};
extern std::mutex s_mu;
extern std::map<int, PlacedModel> s_placed;
extern int s_sel;  // the editor's selected one (0 none)
extern int s_picks;  // clicks that picked one (Lua: the panel opens on a pick)
extern unsigned s_gen;  // generation()
extern bool s_show;  // dots drawn and clickable (the level editor in level edit)
extern Arm s_arm;
extern Key s_key;
extern std::map<std::string, Bound> s_bounds;
double clampScale(double s, double was);  // a scale kept to 0.01 - 1000 (not finite: was)
double wrapDeg(double d);  // to 0 - 360
// its turn and scale as model space -> world (3 x 3, row major)
void matrixOf(const PlacedModel& e, float out[9]);
}  // namespace detail
}  // namespace rt::pmodels

namespace rt::lua::pmodels {
// world.place_model / set_placed_model / remove_placed_model / placed_models / placed_model_selected /
// select_placed_model / show_placed_models / model_files / model_info (lua_core.cpp)
void bind(sol::state& lua);
}  // namespace rt::lua::pmodels
