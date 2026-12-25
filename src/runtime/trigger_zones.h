// Trigger zones (2026-12-05): boxes in the world that start scripted events when
// the player flies into or out of them: out of bounds, "Death Star fire" that kills on the spot, "send these TIEs
// after you", or anything a level's script does on the Lua event "trigger". A zone is an axis-aligned box (scaled,
// never turned) with a name, an action and a target the scripts read (the engine only tells them who went in or out;
// leveleditor\scripts\triggers.lua runs the editor's actions). Lua: `trigger.*` (API\LUA-API.md "Trigger zones").
//
// A tool may draw them and move them (trigger.set_show / set_edit, the store below).
//
// Saved with the level (level.json "triggers", 2026-12-08); kept through PLAY SCENE / FLY / STOP and Ctrl+R, gone when
// the mission ends.
//
// Threads: frame and the Lua calls on the game's thread; a tool's drawing on the render thread (all under one mutex).
#pragma once
#include "ctx.h"
#include "lua_core.h"
#include <nlohmann/json.hpp>

#include <cmath>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace rt::trigzone {
// Game thread, once a frame (lua_update.cpp, after splinepath::frame): while the player flies (not in a custom level's
// edit mode) the zones it went into or out of raise the Lua event "trigger" (name, "enter" / "leave"). A zone can
// watch objects instead (`who`: "any", a handle, {class = n}; 2026-12-06): their moves raise it with the handle
// as a third value (name, "enter" / "leave", handle), and the zone's `script` (trigger.script) is called.
void frame(Ctx& c, bool inMission, double dt);
// Saved with the level (custom_level.cpp, level.json "triggers"; 2026-12-08): every zone as
// { name, pos, size, action, target, script, who } (who: "any", {class = n} or {id = a placed object's id}; the player
// left out). loadZones (the level's start, before its scripts) puts them in place of any there; returns how many.
nlohmann::json zonesJson();
int loadZones(const nlohmann::json& list);

// ---- the store (trigger_zones.cpp): the zones and their selection, for tools that draw and move them (under s_mu) ----
namespace detail {
constexpr double kMinSize = 10.0;  // a side never gets shorter (world units)
constexpr int kFootN = 10;              // a ground zone's footprint: kFootN x kFootN cells of ground heights
struct V3 {
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
    const double l = len(a);
    return l > 1e-9 ? a * (1.0 / l) : V3{0, 0, 1};
}
inline double& at(V3& v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }
inline double at(const V3& v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }
inline V3 axis(int k) { return k == 0 ? V3{1, 0, 0} : k == 1 ? V3{0, 1, 0} : V3{0, 0, 1}; }

struct Zone {
    std::string name;
    V3 c;                  // the middle
    V3 half;               // half its size on x, y, z
    std::string action = "script";
    std::string target;
    // who it watches (shuttle plan phase 2, 2026-12-06: "if (shuttle) is in trigger { fireLandScript(); }"):
    // the player (default), any world.spawn object, one object (a handle), or every object of a class
    enum class Who { Player, Any, Handle, Class } who = Who::Player;
    u32 whoVal = 0;
    u32 whoId = 0;         // Who::Handle: that object's placed id (worldspawn::placedId), so it is found again after Stop
                           // and in a saved level (its handle changes when it is made again); 0 none
    std::string script;    // a trigger.script function called on enter / leave ("" none)
    // ground = true (2026-12-13, challenge maps' ground waves): locked to the ground, its middle on the ground under
    // it (half in, half out) however it is moved or stretched, and its footprint drawn on the ground's contours
    bool ground = false;
    std::vector<float> foot;  // (kFootN + 1)^2 ground heights over its x / z box (frame, while shown); empty: none yet
    V3 footC, footHalf;       // what `foot` was taken for
    bool inside = false;   // the player is in it (frame)
    std::vector<u32> in;   // the watched objects in it (handles)
};
extern std::mutex s_mu;
extern std::vector<Zone> s_zones;
extern std::string s_sel;  // the selected zone ("" none)
extern bool s_show;  // drawn (the level editor in level edit)
extern bool s_edit;  // its clicks (the TRIGGERS panel is open)
extern std::set<std::string> s_only;  // trigger.show_only: only these zones are drawn and picked (the level editor's wave bar)
extern bool s_onlyOn;  // (false: every zone)
extern int s_picked;  // clicks that picked a zone with the panel closed (trigger.get_picked: the editor opens TRIGGERS)
// how a tool draws the zones of an action (trigger.set_styles, 2026-12-17: the level editor's five groups): its colour and
// the label over the box ("" = the action's id). Actions with none: cyan, their id
struct Style {
    int r = 60, g = 220, b = 255;
    std::string label;
};
extern std::unordered_map<std::string, Style> s_styles;
bool shown(const Zone& z);  // trigger.show_only lets it be drawn and picked
Zone* find(const std::string& name);
}  // namespace detail
}  // namespace rt::trigzone

namespace rt::lua::trigzone {
// The table `trigger` (lua_core.cpp start)
void bind(sol::state& lua);
// Ctrl+R: the "trigger" handlers go (the zones stay)
void reset();
// events.on("trigger") (lua_menu.cpp)
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
}  // namespace rt::lua::trigzone
