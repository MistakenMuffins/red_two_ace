// Engine control of walkers and turrets (control.cpp; thread "Make walkers and turrets fully drivable", 2026-12-06).
// Groundwork for the level editor and the cutscene editor:
// the engine takes an object over completely, the game's own update still runs it, nothing else writes to it.
//
// One owner per object. An object is the game AI's, held (world_spawn.cpp: a frozen world.spawn), or controlled (here).
// While controlled:
//   - its AI never runs: the walk step (AiMoveStep on +0x10C), the head AI and the AI guns are skipped or held;
//   - one control step a frame, inside the object's own update (walker.cpp: hle AtstUpdate / AtptUpdate): inputs ->
//     body and head pose -> the game's update (ground snap, walk clip, model) -> the camera mount read right after.
//     Nothing writes its position, rows or head anywhere else, so there is no jerk;
//   - it only goes back to the AI or to held when released on purpose (control.release).
//
// Inputs: either the script's (control.input / walk_to / look_at / fire, kept until changed) or the pad's (input =
// "pad": port 1's sticks and buttons every frame, the game sees them idle). The same inputs played again give the
// same motion, so the cutscene editor can record and replay them.
//
// Camera: control.camera(h, "chase" | "mount" | "orbit") holds the camera rig ("control") on the object's head (or gun)
// node, read right after its update, so the camera never trails a frame. No player craft is involved.
//
// Threads: everything on the game thread except padBeforeMouse / filterPad (input thread).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

struct PADStatus;

namespace rt::control {

enum class Kind { Walker, Turret };
enum class Source { Script, Pad };
enum class Look { Input, Angles, Point, Object, Mouse };
enum class View { None, Chase, Mount, Orbit };

// Per-object tuning: control.take options; defaults come from the class (objects JSON walk speed, walker.cpp kinds).
struct Tuning {
    double maxSpeed = -1.0;     // units / s forward (< 0: the class's own, objects::walkSpeed)
    double backSpeed = 0.5;     // backwards = this x maxSpeed
    double accel = 30.0;        // units / s^2
    double turnRate = 50.0;     // deg / s at full input
    double headRate = 110.0;    // deg / s at full input (and toward a look target)
    double lookSmoothing = 0.08;  // s: the head eases after the mouse / its target (0 = snaps)
    double mouseScale = 1.0;    // x the mouse flying sensitivity (0.12 deg a pixel at 100%)
    double headYawMax = 100.0;  // deg either side
    int turnAll = -1;           // 1: the head turns all the way round (no headYawMax); -1: not given (its Entity's TurnAll)
    double pitchUp = 30.0, pitchDown = 25.0;
    double fireInterval = 0.3;  // s between shots (the guns take turns)
    bool collide = true;        // a forward collision ray stops it at buildings and steep ground
    // camera
    double eye = -4.0;          // chase: the point it orbits, this far above the head node (lower)
    double back = 45.0;         // chase: this far behind it (2026-12-06: 20 was too close)
    double smoothing = 0.6;     // s: the chase camera eases the walk's up-and-down bob (0 = locked)
    // signs confirmed with the AT-ST (2026-12-01)
    double yawSign = 1.0, pitchSign = 1.0, turnSign = -1.0;
};

// the head's yaw kept within its turn: wrapped to -180..180 when it turns all the way round, else within headYawMax
inline double headYawIn(const Tuning& t, double yaw) {
    if (t.turnAll != 1) return yaw < -t.headYawMax ? -t.headYawMax : yaw > t.headYawMax ? t.headYawMax : yaw;
    yaw = std::fmod(yaw + 180.0, 360.0);
    return (yaw < 0 ? yaw + 360.0 : yaw) - 180.0;
}

struct Inputs {
    double move = 0, turn = 0, lookYaw = 0, lookPitch = 0;  // -1..1
    bool fire = false;
    bool centre = false;  // pad Z: the head back to the front
};

struct Entry {
    u32 handle = 0, obj = 0, vt = 0;
    Kind kind = Kind::Walker;
    const void* profile = nullptr;  // walker.cpp's kind
    Source source = Source::Script;
    Tuning t;
    Inputs in;
    // goals
    bool walkTo = false;
    double walkPoint[3] = {}, walkSpeed = -1;
    Look look = Look::Input;
    double lookPoint[3] = {};
    u32 lookObj = 0, lookObjVt = 0;
    double wantYaw = 0, wantPitch = 0;   // Look::Angles (degrees, body-relative)
    int fireQueued = 0;
    // state (the profile keeps it)
    double heading = 0;                  // degrees, atan2(forward x, forward z)
    double rightSign = 1;                // the object's right row = rightSign x (cos h, 0, -sin h)
    double speed = 0;                    // units / s, signed
    double headYaw = 0, headPitch = 0;   // degrees, body-relative
    double lookVelYaw = 0, lookVelPitch = 0;  // deg / s: the sticks' head turn, eased
    double settleT = 0, lastPhase = -1;  // walker: finishing its step before it stops (walker.cpp)
    double fireTimer = 0;
    bool blocked = false;                // the collision ray stopped it this frame
    // the head (or gun) node after the last update: right, up, forward, position
    bool haveMount = false;
    double mount[12] = {};
    double camY = 0;                     // chase camera's eased head height
    bool camYSet = false;
    // who to tell
    lua::Callback onEnd;
    int gen = 0;
    bool wasHeld = false;                // release() default: back to held
    bool wasAsleep = false;              // frozen in the editor when taken: asleep again when given back in edit mode
};

// Game thread, once a frame (lua_update.cpp, before the mods' update): Lua's requests, gone objects dropped, the
// pad's inputs into the pad-driven entry.
void frame(Ctx& c, bool inMission, double dt);
// The entry controlling this object, nullptr none.
Entry* find(u32 obj);
// Its AI guns hold fire (hle AiGunFire, world_spawn.cpp): every controlled object (only weapon.fire shoots).
bool holdsFire(u32 obj);
// An entry's object has this game handle (+0x14): its shots are its driver's (world_spawn.cpp hle AiLaserBoltFire)
bool controlsHandle(u32 handle);
// An entry's object was asleep (frozen in the editor) when it was taken: PLAY SCENE's layout keeps it asleep
bool wokeFromSleep(u32 obj);
// The profile's update ran: the camera follows (mount / chase), after the object's own update.
void updated(Ctx& c, Entry& e);
// Game thread: the guest call helper every profile uses (registers put back afterwards).
u32 guestCall(Ctx& c, void (*fn)(Ctx&), u32 r3, u32 r4 = 0, u32 r5 = 0, u32 r6 = 0, double f1 = 0.0,
              u32 r7 = 0, u32 r8 = 0, u32 r9 = 0, u32 r10 = 0);
// The same with a setup that puts the arguments in itself (floats, more words, its own r1): returns r3 after the call;
// after != nullptr gets every register as the call left them (an f1 result). The one copy for every file (2026-12-13:
// 10 files kept their own; 2026-12-15: 30 more frames and hand-written calls)
template <class F>
u32 guestCall(Ctx& c, F&& setup, void (*fn)(Ctx&), Ctx* after = nullptr) {
    const Ctx saved = c;
    c.r[1] = (saved.r[1] - 0x200u) & ~0xFu;
    c.lr = 0;
    setup(c);
    fn(c);
    const u32 r = c.r[3];
    if (after) *after = c;
    c = saved;
    return r;
}
// The same with the arguments as lists: r3, r4, ... and f1, f2, ... in order. below != 0: the callee's stack starts 0x200
// below that address instead of the caller's r1 (scratch data of ours sits between it and the caller's frame)
u32 guestCall(Ctx& c, void (*fn)(Ctx&), std::initializer_list<u32> rs, std::initializer_list<double> fs = {}, u32 below = 0);
// Room of ours on the guest stack for data the callees read or fill (an iterator, a point): 0x40 bytes inside the
// 0x200 guestCall leaves below r1, above the callee's frame (a callee stores its LR at 4(r1) only)
inline u32 guestScratch(const Ctx& c) { return ((c.r[1] - 0x200u) & ~0xFu) + 0x40; }
// A scope for several calls into the game from a hook, the registers set by hand (as upstream's GuestFrame in
// hle_game.cpp): the callees get a frame of their own `frame` bytes below r1 (back chain written; a callee stores its
// LR at 4(r1)), and the registers they may change (r0, r3-r12, f0-f13, CR, CTR, XER, LR; r2 is the callee's) are put
// back when it ends.
class GuestScope {
public:
    explicit GuestScope(Ctx& c, u32 frame = 0x20);
    ~GuestScope();
    GuestScope(const GuestScope&) = delete;
    GuestScope& operator=(const GuestScope&) = delete;

private:
    Ctx& c;
    u32 sp, lr, ctr, so, ov, ca;
    u32 gpr[13];
    double fpr[14], ps[14];
    u8 cr[8];
};
// Input thread, input.cpp poll: the sticks before mouse flying adds the mouse; then (after the other filters) while an
// object is pad-driven, its controls are ours and the game sees them idle (START and the d-pad stay the game's).
void padBeforeMouse(const PADStatus& port1);
// input.cpp init: the mouse look layer. While an object is pad-driven and no menu or mod window is open, the mouse
// turns its head (left / right, up / down; captured pointer), the left button fires, the middle centres the head, and
// the free camera hands the keyboard to the game (camera.set_game_keys) so WASD walks.
void init();
void filterPad(PADStatus& port1);
// input.stick: port 1's sticks as the controller / keyboard gave them (before mouse flying), -1..1; false: none.
bool rawSticks(double& sx, double& sy, double& cx, double& cy);

}  // namespace rt::control

namespace rt::lua::control {
// control.* (lua_core.cpp start)
void bind(sol::state& lua);
// weapon.fire(h, n) on a controlled object: n bolts, one per its fire_interval. false: not controlled.
bool queueFire(double h, int n);
// Lua reload: callbacks belong to the old state; every controlled object goes back (held or AI) and the camera too
void reset();
}  // namespace rt::lua::control
