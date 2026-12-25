// Flight groups of placed objects (2026-12-08): an empty controller (a green
// diamond in the editing tools) that any placed objects can be tagged to. Wherever a tagged object stands when it is
// tagged, it keeps that spot and turn relative to the controller, so a whole convoy can be laid out by hand (spacing,
// heights) and then moved, turned or flown as one. Nothing of the game's own OBJflock (that one needs member craft):
// the controller is ours, the members are world.spawn objects named by their placed ids (worldspawn::placedId), so
// they stay tagged through PLAY / STOP and in a saved level.
//
// Edit mode: moving or turning the controller (drag, G, R) carries the members; moving a member on its own changes its
// spot in the group. Play (TEST FLIGHT, REAL PLAY, PLAY SCENE, a played mission): the controller rides its path (if
// any; a loop goes round, an open path stops at its end) and the members follow it, held (awake and sounding, pinned
// where the group puts them, AI guns silent: worldspawn::hold): STRICT = locked to it (it moves 1, they move 1), LOOSE = each flies after its own spot (a flight group member's fighters each on its own): one
// behind the controller turns where it turned, nose along its way, banking (group_ctrl.cpp LOOSE; looseness 0..1). GROUND keeps the members on the ground below their spot, level. Stop puts the controller
// back where it was placed.
//
// Lua: `group.*` (API\LUA-API.md "Flight groups (placed objects)"); level.json "groups" (custom_level.cpp).
// Threads: frame and Lua on the game's thread, a tool's drawing on the render thread (one mutex).
#pragma once
#include "ctx.h"
#include "lua_core.h"
#include <nlohmann/json.hpp>

#include <cmath>
#include <mutex>
#include <string>
#include <vector>

namespace rt::groupctl {
// Game thread, once a frame (lua_update.cpp, after splinepath::frame): the controllers ride, the members follow
void frame(Ctx& c, bool inMission, double dt);
// Saved with the level (custom_level.cpp, level.json "groups"): [{ name, pos, rot, path, speed, mode, loose, ground,
// members: [{ id, off, rot }] }]; loadGroups (the level's start, after the placed objects) puts them in place of any
// there and returns how many.
nlohmann::json groupsJson();
int loadGroups(const nlohmann::json& list);

// The cutscene player's hold on them (cutscene.cpp, 2026-12-08: a GROUP row in the scene graph). Game thread.
// A member held as a puppet (a cutscene's MOVE or scrub has it) or let go (release) isn't moved or held by
// its group; its spot in the group stays as it was.
struct Spot {
    u32 id;          // its placed id
    double off[3];   // its spot in the group's frame
    double rot[9];   // its turn in the group's frame (rows right, up, nose)
};
std::vector<std::string> names();
// its members (those with a spot), GROUND and LOOSE; false: no such group
bool members(const std::string& name, std::vector<Spot>& out, bool* ground = nullptr, bool* loose = nullptr);
// the group the placed id is a member of ("" none)
std::string groupOf(u32 id);
// its group's VOLUME (0..2, 1 = as the game plays it; sound_limit.cpp): 1 when it is in none
double volumeOfId(u32 id);
// where its controller is (rot: rows right, up, nose)
bool pose(const std::string& name, double pos[3], double rot[9]);
// puts its controller there (GROUND: level); in play it rides no path of its own meanwhile (until a frame without)
bool place(const std::string& name, const double pos[3], const double rot[9]);
// the editor's selected group ("" none)
std::string selectedName();
// a member let go of its group (on) or back in it; releaseAll: every one back
void release(u32 id, bool on);
void releaseAll();
// a heap block [lo, hi) freed (worldspawn::blockFreed): objects in it are dropped from the held / paced lists
// (returns what it dropped, for the log)
int objectFreed(u32 lo, u32 hi);

// ---- the store (group_ctrl.cpp): the groups and the selection, for tools that draw and move them (under s_mu) -------
namespace detail {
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
inline bool finite(V3 a) { return std::isfinite(a.x + a.y + a.z); }

// a turn: rows right, up, nose (unit), as the game's +0x84
struct Rot {
    V3 r{1, 0, 0}, u{0, 1, 0}, n{0, 0, 1};
};

// LOOSE (play): one craft flying after its spot: where it is, how fast it goes, its turn and bank, its spot last frame,
// its float's phases
struct Flyer {
    bool live = false;
    V3 pos, vel;
    Rot cur;
    double bank = 0;
    V3 lastSlot;
    double ph[3] = {0, 0, 0};
};
struct Member {
    u32 id = 0;          // its placed id
    V3 off;              // its spot in the group's frame
    Rot rot;             // its turn in the group's frame
    bool have = false;   // off / rot are known
    int gone = 0;        // frames with no object (edit mode)
    bool warned = false; // told once that it rides a path of its own
    Flyer fly;           // LOOSE (play)
    // play: a flight group member's fighters (OBJflock), their spots in its frame when play started; they are put
    // from these each frame, not carried from where its invisible leader is read: something else may move that one (the
    // editor's default AI gave it a circling path: the fighters were carried by that jump every frame and flew across
    // the map, 2026-12-08 "bouncing around the entire map as solid objects really far away")
    // LOOSE: each fighter flies after its own spot (its Flyer), not carried as a block round the leader (
    // 2026-12-08 19:14: "the actual flock (all 5 ties) are like a solid block still, not each one following loosely")
    struct Crew {
        u32 obj;
        V3 off;
        Rot rot;
        Flyer fly;
    };
    std::vector<Crew> crew;
};
// LOOSE (play): the controller's way so far, a crumb every few units, so a member behind it turns where it turned
struct Crumb {
    double d;  // distance along the way
    V3 pos;
    Rot rot;
};
struct Group {
    std::string name;
    V3 pos;
    Rot rot;
    std::string path;          // rides this spline path in play ("" stays put)
    double speed = 200;        // along it
    bool loose = false;        // LOOSE (else STRICT)
    double looseness = 0.5;    // 0..1: how far behind and how much it floats
    double volume = 1.0;       // its members' 3D sounds, 0..2 (VOLUME, sound_limit.cpp)
    bool ground = false;       // members kept on the ground, level
    std::vector<Member> members;
    // play
    bool homeSet = false;
    V3 homePos;
    Rot homeRot;
    double dist = 0, clock = 0;
    int held = 0;              // frames the cutscene still drives it (place): no path ride of its own
    std::vector<Crumb> trail;  // LOOSE: its way so far (oldest first)
    double trailD = 0;         // the newest crumb's distance
    // edit: the pose last frame (moved since: the members are carried)
    bool lastSet = false;
    V3 lastPos;
    Rot lastRot;
    std::vector<V3> drawPts;   // the members' spots (frame -> edit)
};
// (under s_mu)
extern std::mutex s_mu;
extern std::vector<Group> s_groups;
extern std::string s_sel;  // the selected one ("" none)
extern int s_picked;  // clicks on a diamond (group.get_picked: the editor opens FLIGHT GROUP on it)
extern bool s_show;  // drawn (the level editor in level edit)
Group* find(const std::string& name);
Rot yawRot(double yawDeg);  // level, its nose yaw degrees round
double yawOf(const Rot& m);  // its nose's heading, degrees
}  // namespace detail
}  // namespace rt::groupctl

namespace rt::lua::groupctl {
// The table `group` (lua_core.cpp start)
void bind(sol::state& lua);
}  // namespace rt::lua::groupctl
