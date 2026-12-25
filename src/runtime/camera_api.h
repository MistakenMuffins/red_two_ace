// The camera API (camera_api.cpp): anything can take the game's view over through it - the free cam (free_cam.h),
// Lua mods (camera.*, lua_camera.cpp), the cutscene scene cameras, the tools built on top. It holds where the view
// is, gives it back, parks the player, pauses the world, knows the mouse pointer's ray and keeps the camera marks
// and scene cameras (shots) Lua uses. It reads no input: a controller moves it (free_cam.cpp registers on
// ext::camInput), and tools add their own work on the ext.h camera hooks.
//
// How it takes the picture over: through the camera rig (camera_rig.h). The rig puts a fixed view of ours into the
// game's own camera and this API hands it a pose every frame (+0x00 left (= leftSign * right), +0x0C up,
// +0x18 forward, +0x24 eye). The game draws, culls and places sounds from it; its own camera changes (cockpit,
// death, cutscenes) wait until the view is given back. No player craft is needed: it starts where the game's was.
//
// The view is an eye, a heading (yaw) and a pitch, plus how far ahead the orbit point is. The world's up is +y.
//
// The player "parked" while the view is taken (not a new craft state: the game still sees the craft's own state,
// +0x370). Frozen: hle_PlayerCraftUpdate skips the craft's update and hle_PlayerCraftDamage takes no damage, so the
// world can run around it. Hidden: its draw is skipped too (hle_CraftDraw). Freeze on / hide off by default.
//
// Threads: frame on the game thread, the controller and the tools' frame from it; any thread may call the rest
// (one mutex). Built without a controller nothing ever turns it on unless Lua or a cheat does.
#pragma once
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "ctx.h"

namespace rt::cam {

// ---- geometry (world units, y up; angles radians unless named in degrees) --------------------------------------------
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kMaxPitch = 89.5 * kDeg;
struct V3 {
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double k) { return {a.x * k, a.y * k, a.z * k}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
    const double l = len(a);
    return l > 1e-9 ? a * (1.0 / l) : V3{0, 0, 1};
}
inline double wrapAngle(double a) {
    while (a > kPi) a -= 2 * kPi;
    while (a < -kPi) a += 2 * kPi;
    return a;
}
// yaw 0 looks along +z, +90 degrees along +x; pitch up positive
inline V3 forward(double yaw, double pitch) { return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)}; }
// v turned by angle (right-handed) around the unit axis k (Rodrigues)
inline V3 turn(V3 v, V3 k, double angle) {
    const double c = std::cos(angle), s = std::sin(angle);
    return v * c + cross(k, v) * s + k * (dot(k, v) * (1.0 - c));
}
bool finiteV(V3 v);  // finite and within the world (no NaN, no 1e7 parking spots)

// a camera pose: eye, heading, pitch, orbit distance, field of view (vertical degrees, 0 = the game's)
struct Cam {
    V3 eye;
    double yaw = 0, pitch = 0;
    double dist = 50.0;
    double fov = 0.0;
};
struct Axes {
    V3 right, up, back;
};
Axes axes(const Cam& c);
inline V3 pivot(const Cam& c) { return c.eye + forward(c.yaw, c.pitch) * c.dist; }
void setFromForward(Cam& c, V3 f);

// The view on screen (render thread): projection to display pixels and the pointer's ray
struct View {
    V3 eye, right, up, fwd;
    double th = 1.0, aspect = 16.0 / 9.0;  // tan(fov / 2), width / height
    float w = 1.f, h = 1.f;                // the display's size
    double depth(V3 p) const { return dot(p - eye, fwd); }
    // false: behind the eye or far off the screen (200 px around it)
    bool project(V3 p, float& x, float& y) const;
    void screen(V3 p, float& x, float& y) const;  // no checks (a depth under 1 counts as 1)
    V3 ray(float x, float y) const;               // the unit ray from the eye through a display point
};
View viewOf(const Cam& c, float w, float h);  // fov 0: the game's
View shownView(float w, float h);             // the view as drawn now

// ---- objects (guest memory: game or render thread) ---------------------------------------------------------------
V3 objPos(u32 obj);  // +0xA8
V3 lookPos(u32 obj);  // where its body is drawn (model_nodes.h lookPoint: a B-wing's as its wings fold), else objPos
// Its rotation (+0x84, nine floats) holds its axes as rows (basis 0) or columns (1); forward is the third, its sign
// learned from the way the selected object moves (basis(), fwdSign())
int basis();
double fwdSign();
void objAxes(u32 obj, int basis, double fwdSign, V3& right, V3& up, V3& fwd);
inline void objAxes(u32 obj, V3& right, V3& up, V3& fwd) { objAxes(obj, basis(), fwdSign(), right, up, fwd); }
void objScale(u32 obj, double s[3]);  // its size along its own axes (1 = as made)
// its model's bounding sphere (world): false when not known
bool objBound(u32 obj, V3 pos, V3& center, double& radius);

// ---- taking the view ----------------------------------------------------------------------------------------------
// Game thread, once per game frame (hle_GameFrameDelta): commands, taking / keeping the rig, the controller
// (ext::camInput), the tools (ext::camToolFrame), the camera lock, smoothing, the pose to the rig. real = real seconds
// since the last frame, craft = the player's craft (0 outside a mission).
void frame(Ctx& c, double real, u32 craft);
bool enabled();         // asked for (camera.editor, the toggle key, the free_cam cheat)
void setEnabled(bool on);
void toggle();          // the next frame (the toggle key)
bool inMission();       // a mission's camera can be taken (the toggle key works)
bool active();          // the view is taken and the camera is in charge now (no menu, no pause screen)
u32 session();          // goes up each time it is turned on (a controller starts afresh)
// A level is unloaded (LevelUnload, level_assets.cpp): the camera lets go with it. Left on by a mod (trailer_shots),
// it took the next level's camera: the main menu's intro scenes (2026-12-10)
void levelUnloaded();
void forgetPose();      // a level loads: the next turn-on starts at the game's view, not the last spot
u32 playerCraft();
// the game's own camera shows the cockpit view ([0x80095DC8] +0xE04 a view on, +0xA7C == 1); any thread
bool cockpitView();

// ---- the pose ------------------------------------------------------------------------------------------------------
struct Pose {
    double pos[3] = {0, 0, 0};
    double yaw = 0, pitch = 0;  // degrees: yaw 0 looks along +z, 90 along +x; pitch up positive
    double fov = 0;             // vertical, degrees (0: the game's)
};
Pose toPose(const Cam& c);
Cam fromPose(const Pose& p, double dist);
Pose view();                  // where it is drawn now
void setView(const Pose& p);  // moves it there (before turning it on, or before it has taken the game's camera: it starts there)
Cam shown();                  // as drawn (smoothed)
Cam target();                 // where the input put it
double gameFov();             // the game camera's own field of view
// Moves the view (any thread; the next frame shows it): fn gets the pose the input moves - the active scene camera
// while looking through with lock-to-view on, else the view's own target
enum Nav : unsigned {
    kLetGoLock = 1,  // a camera lock lets go (moving the camera another way)
    kLeaveLook = 2,  // looking through a scene camera ends, the view starting from it (Blender's camera view)
};
void navigate(unsigned how, const std::function<void(Cam&)>& fn);
void home();                  // back to where the game's camera was when it was taken
void topView();               // straight down, over the ground under the pointer (next frame)
void mapCenter();             // orbiting the map's middle from a raised angle (next frame)
void frame(u32 obj);          // fit this object in view (0: the player's craft; next frame)
void frameSelected();         // the selected object, else the player's craft
double smoothing();           // seconds the shown pose eases toward the target
void setSmoothing(double s);
struct MapBounds {
    double center[3] = {0, 0, 0};
    double half = 500;  // half the larger x / z span
    double top = 0;     // the high objects' y
};
MapBounds mapBounds();  // from where the tracked objects are (game thread)

// Orbit mode (camera.orbit; the Ship Editor): the view circles a fixed point; the angles and distance ease over
// `smooth` seconds. NaN fields keep what is set; on = false lets go. Turning the view off ends it.
struct Orbit {
    bool on = true;
    double pos[3] = {0, 0, 0};
    double dist = NAN, minDist = NAN, maxDist = NAN, yaw = NAN, pitch = NAN, smooth = NAN;  // yaw / pitch degrees
};
void orbit(const Orbit& o);
bool orbiting();
void orbitMove(double dyaw, double dpitch, double distFactor);  // a controller's input in orbit mode (radians, x)

// ---- objects: selection and the camera lock -----------------------------------------------------------------------
u32 selected();          // the object picked (0 none)
void select(u32 obj);    // 0 deselects
u32 lockedObject();      // the view rides behind this object, turning with it (0 none)
void lockObject(u32 obj);
void lockMove(double dyaw, double dpitch, double ddist);  // a controller's input while locked (radians, units)
double lockDistance();
void setLockDistance(double d);
bool lockTurns();        // it turns with the object (else only follows it)
void setLockTurns(bool on);

// ---- the world and the player --------------------------------------------------------------------------------------
bool worldPaused();      // the world runs at pausedSpeed() now (hle_game.cpp scales the frame time)
double pausedSpeed();
bool pauseWorld();       // the pause switch (counts while the view is taken)
void setWorldPaused(bool on);
bool playerFrozen(u32 craft);  // game thread: this craft is the parked player now
bool playerHidden(u32 craft);
bool freezePlayer();
void setFreezePlayer(bool on);
bool hidePlayer();
void setHidePlayer(bool on);

// ---- input sharing -------------------------------------------------------------------------------------------------
// The keyboard stays the game's while the view is taken (camera.set_game_keys; the Hangar flies a pinned craft)
bool gameKeys();
void setGameKeys(bool on);
bool ownsKeyboard();     // the view's controller has the keyboard (hotkeys.cpp keeps F1-F12)
// The toggle key may turn the view on (a mod allowed it: mods\freecam, camera.set_toggle_key); it always turns it off.
// Off again when the mods reload.
bool toggleKey();
void setToggleKey(bool on);
// Who has the mouse right now: a controller or a tool sets its slot (who 0..7). busy: a mod window (input = "mouse")
// lets the mouse through to the camera; moving: the mouse steers the view or an object (mod windows tuck away).
enum Holder : int { kHoldController = 0, kHoldTool = 1 };
void holdPointer(int who, bool busy, bool moving);
bool pointerBusy();
bool moving();
bool toolMoving();       // a tool is moving something (its keys come first)
// The mouse pointer's ray (eye, unit direction; world) as the view last drew it; false while it is off
bool pointerRay(double eye[3], double dir[3]);
void setPointerRay(V3 eye, V3 dir);  // render thread (the controller's draw)
// Clicks in the world (camera.clicks): left / right counts, where the last right one was (fractions of the display)
void clicks(int& left, int& right, float& fx, float& fy);
void countClick(bool right, float fx, float fy);
// What stands under (x, y, z): the ground or the collision ray down from there, worked out in the next frame.
// 1 = found (out = its y), 0 = not yet (asked), -1 = nothing below.
int floorAt(double x, double y, double z, double& out);

// ---- the height grid (camera.set_grid): a level grid new objects and moves keep to -------------------------------
void setGrid(bool on, double y);   // y NaN: the camera's height now
bool grid(double& y);              // on? and its height
bool gridPoint(double out[3]);     // where the pointer meets it (false: off, or it doesn't)

// ---- Lua's marks in the world (camera.marks): dots and lines drawn under the GUIs while the view is taken --------
struct Mark {
    double a[3] = {0, 0, 0}, b[3] = {0, 0, 0};
    bool line = false;
    u32 color = 0xFFFFFFFFu;  // ImGui's packing (IM_COL32: a b g r from the top byte)
    float size = 1.f;         // dot radius / line width x the GUI scale
    std::string text;         // drawn beside a
    std::string card;         // (2026-12-19) a dot's objective card picture instead of the dot (card_icons.h: destroy,
    std::string caption;      // count, protect, must, reach, survive, inside, timelimit), standing on a; caption on its foot
    double ring = 0;          // (2026-12-19) > 0: a flat circle this wide (world units, radius) around a instead of the dot
    // (2026-12-19, cards side by side over one unit) a card's place in its row: slot 0..slots-1, the row centred on a
    int slot = 0, slots = 1;
    std::string key;          // (2026-12-19) a card with a key lights up under the pointer and a left click on it is Lua's
    // (2026-12-24) a card's own picture (a .png's path) in its colour instead of a symbol; moved on the screen from its
    // place (GUI pixels, + right / down: small cards in front of a big one); no stem down to the point; dots along its foot
    std::string image;
    float dx = 0, dy = 0;
    bool stem = true;
    int dots = 0;
    std::string hint;         // shown over the card while the pointer is on it
    bool dotted = false;      // (a line) dots along it
    bool pulse = false;       // (a dot) a small ball, rings go out from it every few seconds
    bool wheel = false;       // the mouse wheel over it is Lua's (camera.mark_wheel), the camera doesn't zoom
};
void setMarks(std::vector<Mark> marks);  // replaces them (empty clears)
std::vector<Mark> marks();
// the keyed card under the pointer (free_cam.cpp each drawn frame; "" none) and a left click on one (taken once)
void setMarkHover(const std::string& key, bool wheel = false);  // (wheel: it takes the mouse wheel)
std::string markHover();
void setMarkClick(const std::string& key, bool right = false);  // (right: a right click, 2026-12-20)
std::string takeMarkClick(bool* right = nullptr);
void setMarkHeld(const std::string& key);  // (2026-12-23) the card the left button went down on, while it stays down ("" none)
std::string markHeld();
// (2026-12-24) the mouse wheel over a card that takes it: false when the pointer is on none (the camera's then); the
// whole notches since the last take (+ up) and the card they were for
bool wheelOnMark(double notches);
int takeMarkWheel(std::string& key);
// (2026-12-20: objective cards only over the unit under the pointer / selected; a carried card shows the box of
// what it would go on) the placed object the level editor's pointer is over (edit_tools.cpp each drawn frame, 0 none),
// and the objects Lua wants a hover box on (camera.set_hover_boxes: drawn like the pointer's hover box)
void setHoverObj(u32 obj);
u32 hoverObj();
void setHoverBoxes(std::vector<u32> objs);
std::vector<u32> hoverBoxes();

// ---- what is under a point of the screen (camera.pick_at, 2026-12-19: an objective card dropped on the world) -----
// Asks for the object the level editor's click would pick at (fx, fy) (fractions of the screen); the free camera's
// next drawn frame works it out (edit_tools.cpp). pickResult: 0 waiting, 1 done (obj: the object, 0 nothing there),
// -1 never asked.
void requestPick(float fx, float fy);
bool takePickRequest(float& fx, float& fy);  // (edit_tools.cpp: a request waiting? then answer it with setPickResult)
void setPickResult(u32 obj);
int pickResult(u32& obj);

// ---- scene cameras (shots: camera.shots; the cutscene editor and played missions fill them) -----------------------
std::vector<Pose> shots();
int addShot(const Pose& p);        // its number (1-based)
bool setShot(int n, const Pose& p);
bool removeShot(int n);
int activeShot();                  // 0 none
bool setActiveShot(int n);
bool lookingThrough();
void lookThrough(bool on);
// The scrub while looking through (cutscene.cpp): the view shows this pose instead of the active shot until looking
// through ends, another shot is picked or the shot is moved; nullptr: the shot again
void setLookPose(const Pose* p);
bool lockToView();                 // moving the view moves the active shot while looking through
void setLockToView(bool on);

}  // namespace rt::cam
