// Spline paths (spline_path.cpp; 2026-12-03).
// The first piece of the shared spline / rail system of the cutscene editor plan (API\research\cutscene-editor\
// CUTSCENE-EDITOR.md, phase 2): named paths of points, a smooth curve through them (centripetal Catmull-Rom, so it
// never loops or overshoots between close points), and followers that ride the curve at a steady speed (arc length):
// any object world.spawn made (ships, rocks for asteroid streams, walkers, ...) or the camera.
//
// The game's own paths (type-3 records the walkers and movers walk with AiMoveStep? 7FCE54F8) are not used: they are
// tied to the mission's record table, and ours must work in any level. Reading them into a path is a later step.
//
// Threads: Lua calls and frame on the game's thread; draw on the render thread (copies under a mutex).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace rt::splinepath {
// Game thread, once a frame after worldspawn::frame (lua_update.cpp): click-drop points (the ground under the
// pointer), then moves the followers. Outside a mission every path and follower goes (and the camera is given back).
void frame(Ctx& c, bool inMission, double dt);
// Saving with the level (custom_level.cpp: level.json "paths"): every path's points, and loading them back at the
// level's start (before level_start, so mission scripts can path.follow(handle, "name") right away).
struct PathData {
    std::string name;
    std::vector<std::array<double, 3>> pts;
    bool closed = false;
    std::string group = "level";  // the editor mode it was made in (path.group)
    struct Act { int node = 0; std::string type; double value = 0; };  // node actions (path.set_action; node from 1)
    std::vector<Act> acts;
    std::string next;  // NEXT PATH (path.next): where a rider goes on at this open path's end, "" none
};
std::vector<PathData> allPaths();
void loadPaths(const std::vector<PathData>& paths);
// A new path from points (cutscene REC FLIGHT's record-to-path, 2026-12-20): named base_1, base_2, ... (the first
// free one), in that editor group. Its name, or "" if it could not be made (too many paths, fewer than 2 points).
// Points past kMaxPoints are left out. Game thread.
std::string addPath(const std::string& base, const std::vector<std::array<double, 3>>& pts, const std::string& group);

// Sampling a path by name (cutscene MOVE events, any thread): its length along the curve (-1: no such path), closed
// or not, and the place and unit direction d along it (wrapped on a closed path, else clamped to its ends).
double pathLength(const std::string& name, bool* closed = nullptr);
bool pointAt(const std::string& name, double d, double pos[3], double dir[3]);
// a rebel capital ship riding a path: it rides awake (guns, turrets, think) and its own move is left out (hle
// AiMoveStep returns at once for it: ai_brain.cpp). Game thread.
bool drives(u32 obj);
// an object follows a path now, whichever way it rides it. Game thread.
bool rides(u32 obj);
// a ground unit riding a path: we set its cutscene flag (0x20) so its AI doesn't walk it off the curve. Game thread.
bool walks(u32 obj);
// ends obj's ride now, as path.stop does (its AI has it again; no "done" callback): an AT-AT that falls. Game thread.
void stopRide(u32 obj);

// ---- the store (spline_path.cpp): the paths and their selection, for tools that draw and edit them (under s_mu) ------
namespace detail {
constexpr int kSteps = 24;          // straight pieces per segment
constexpr size_t kMaxPoints = 256;  // per path

struct V3 {
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a, V3 fallback = {0, 0, 1}) {
    const double l = len(a);
    return l > 1e-9 ? a * (1.0 / l) : fallback;
}
inline bool finite(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

// a node's action (2026-12-07): what a rider does from this node to the next one. "roll": `value` full barrel
// rolls round its nose over that stretch; "speed": from here on it rides `value` times its speed (eased in; 1 = back to
// normal; 50+ = a hyperspace-style jump); "hyperspace" (2026-12-07): reaching this node it leaves the path and
// flies straight on the way it faces ("continue on until out of view", no node dragged off the map), slowing
// for 0.7 s (the jump charging), then stretches along its nose and shoots off at `value` times its speed, the effect
// file objects\effects\hyperspace.json plays, and once far away it is gone (hidden; the ride ends). Ground units (walkers) ignore them.
// "wait" (2026-12-23, Hoth replica G5: the AT-ATs' stop, stand and fire, walk on): reaching this node a rider stops
// there for `value` seconds, then rides on. Every rider, walkers too: a walker keeps its path mode at no speed, so it
// stands and its guns go on firing (BUGS 2.85); a flyer holds its place, facing along the path.
struct NodeAct {
    std::string type;  // "" none, "roll", "speed", "hyperspace", "wait"
    double value = 0;
};
struct Path {
    std::vector<V3> pts;
    std::vector<NodeAct> acts;  // one per point (build keeps the sizes equal)
    bool closed = false;
    bool show = true;
    std::string group = "level";  // the editor mode it belongs to ("level", "cutscene"): path.set_view shows one group
    // NEXT PATH (2026-12-11: "once the blockade runner reaches the end of 1 path, it hooks on to another, thats
    // the looping path"): a rider reaching the end of this open path goes on along that path, from the point on it
    // nearest to where it is (a LOOP path: round and round). "" none
    std::string next;
    // built from pts (build): the curve's pieces and the distance to each piece's start
    std::vector<V3> samples;
    std::vector<double> cum;
};
struct Drop {
    std::string path;
    V3 eye, dir;               // the pointer's ray when clicked
};
struct Grab {
    bool on = false, byDrag = false;
    std::string path;
    int point = -1;
    V3 orig, offset;           // where it was / point - the pointer's spot on the view plane at the start
    int axis = 0;              // 0 free, 1 x, 2 Blender y (game -z), 3 Blender z (game y)
    bool axisSet = false;
    double axisS0 = 0;
    bool whole = false;        // the whole path moves: orig = its points' middle, origPts = where they were
    std::vector<V3> origPts;
    int extrudedFrom = -1;     // Ctrl+E made this point from that one (its index before and after): put back removes it again
};
struct Arm {                   // a left press on a point (or on a whole selected path's curve): dragging it far enough moves it
    std::string path;
    int point = -1;            // -2: the whole path
    float x = 0, y = 0;
};
struct AttachReq {
    u32 obj;
    std::string path;                // "" lets go (dropped elsewhere)
};
// (under s_mu)
extern std::mutex s_mu;
extern std::map<std::string, Path> s_paths;
extern bool s_rigTaken;
extern bool s_inMission;
extern std::string s_viewGroup;  // path.set_view: only this group's paths are drawn and picked
extern bool s_editing;
extern std::string s_dropPath;  // click drop mode: each click adds a point to this path ("" off)
extern double s_dropHeight;  // a dropped point sits this high over the ground
extern std::vector<Drop> s_drops;  // edit -> frame (the ground's height is read on the game thread)
extern std::string s_selPath;  // the selection: a point or a segment of this path ("" none)
extern int s_selPoint, s_selSeg;
extern bool s_selWhole;  // the whole path is selected (the PATHS list, path.set_selected(name)): drag its curve or G moves it all
extern bool s_pendingWhole;  // path.grab: the selected whole path starts moving from the pointer's next spot
extern Grab s_grab;
extern std::atomic<bool> s_pointSel;  // edit -> pointSelected (the free camera's event thread)
extern int s_picked;  // clicks that picked a path with editing off (path.get_picked: the editor opens PATHS on it)
// the shown path under the pointer now (edit, every frame; "" none): path.get_hovered (the editor's right-click menu)
struct Hover {
    std::string path;
    int point = -1, seg = -1;
};
extern Hover s_hover;
extern Arm s_arm;
extern u32 s_dragObj;  // the object the free camera moves now (edit)
extern std::string s_attachHover;  // its pointer is on this path's start node: letting go attaches it (edit)
extern std::vector<AttachReq> s_attachReqs;  // objectDropped -> frame (world_spawn is the game thread's)
extern std::map<std::string, int> s_attachedCount;  // frame -> edit: objects on each path
void build(Path& p);  // the curve from its points
double length(const Path& p);
bool isClosed(const Path& p);
int segments(const Path& p);
void checkSel();  // (s_mu held) the selection still names a point / segment (Lua may have removed some)
bool sample(const Path& p, double d, V3& pos, V3& dir);  // the place and unit direction d along it
}  // namespace detail
}  // namespace rt::splinepath

namespace rt::lua::splinepath {
// The table `path` (lua_core.cpp start, after worldspawn::bind)
void bind(sol::state& lua);
// Ctrl+R: paths and followers go (their callbacks belong to the old state), the camera is given back.
void reset();
}  // namespace rt::lua::splinepath
