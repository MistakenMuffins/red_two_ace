// Wingman commands from mods. See wingman_cmd.h and API\research\ai\WINGMAN-ATTACK-DEFEND.md.
//
// Attack (the game's own "attack my target", WingmanTagPlayerTargets? 7FCD1968, with our object):
//   every object tagged 0x2D loses the tag (ObjectIterFirst / HandleToObject / ObjectTagRemove /
//   ObjectIterNext), the target gets it (ObjectTagAdd), then WingmenAttackTag(0x7FDF80B0, 0x2D) gives
//   both wingmen order 3 with tag 0x2D in their target filters (obj+0x128). The mission's command script
//   is not run (2026-12-01: mouse commands stay out of the mission's reactions).
// Form up: WingmenOrderAll(0x7FDF80B0) (order 1), as d-pad up on the command menu's page 0.
// Defend (step 3, wingmen.defend): the wingmen stay on order 1 (form up), so missions still see formed-up wingmen,
//   and the hook on AiWingmanMove::FollowPlayer? 7FCE7444 (hle_AiWingmanFollowPlayer, hooks.txt) flies a defending
//   wingman round the anchor instead of to its slot beside the player: a point on a circle (radius, height) around
//   the anchor's centre, `lead` units ahead of the wingman's own angle, handed to the game's AiSteerToPoint? 7FCE0F50
//   with FollowPlayer's own arguments (f1 = [r2-0x524C], f2 = [r2-0x51F4]); then FollowPlayer's tail: speed +0xC0
//   eased by move+0x18 toward the orbit speed, velocity +0xB4 = forward row x speed, the wingman's vt+0x1C and
//   vt+0x78(speed change), MtxOrthonormalize?(+0x84). Orbit speed: Engage's speed constant 0x80099850 (120, x the
//   wingman tuning mod's speed), plus the anchor's own speed, x1.3 while far off the circle. The anchor never goes to
//   game code, so it can be any object. Released by: an attack / form up from a mod, a d-pad press (the game's own
//   wingman menu: its order follows), the anchor destroyed (they form up), the mission's end.
// Voice ({ voice = true }): WingmanOrderVoice? 7FCD1B2C(hud 0x7FDF6310, page 0, line) as WingmanCommandUpdate? 7FCD0214
//   does: it queues the player's order line (hud + page*0x24 + 0x5F8 + line*4) and the wingman's reply (+0x608 +
//   line*4), voice category 5, from the level's own lines. Line 3 = after the tag-0x2D attack (the d-pad attack), 0 =
//   form up. The HUD object 0x7FDF6310 is what the game loop passes to HudUpdate? 7FCCB1FC (r18 at 7FC00A30).
// Target lost: while a mod's attack is on, the target is checked ten times a second; once it is gone
//   (destroyed, removed) and a wingman still has order 3, the wingmen form up again.
// A wingman's order: byte +0x78 of its mover [[wingman+0x114]+4] (AiGenericMove::SetOrder? 7FCE263C).
//
// Lock icon and prompt (step 2, hud.*): a mod locks an object (hud.lock: the icon closes in on it for
// `time` seconds of game time, then it is locked) and opens a prompt of d-pad rows beside it
// (hud.prompt). The icon is the screenshot of the proton torpedo lock: a red ring with four arrowheads
// pointing in at it (top, bottom, left, right), semi-transparent. While the prompt is open the d-pad is
// its, not the game's (filterPad from input.cpp), so the game's own wingman menu doesn't open under it.
// A press on a row runs on_select(dir); a direction without a row (or the lock lost) runs on_cancel.
// Shared between the guest thread (Lua, frame) and the render thread (draw) under s_hudMu; the pad
// presses come from the input poll through an atomic.
//
// Centre: an object's bound sphere, as the game keeps it (WObject+::GetBoundSphere 7FC0E194 -> ModelBoundSphere?
//   7FC12848 -> ModelInstBoundSphere? 7FC12734): its model instance is the handle at obj+0xC8 (table 0x7FDE9AD0: +0x3428
//   u32 generation per slot, +0x3424 pointers; slot = h & 0xFFF, generation h >> 12), the world-space centre is cached
//   at instance +0x1B8 and the radius at +0x1C4 (+0x211: computed this frame). The lock icon sits on the centre (not
//   the object's origin +0xA8, the feet of an AT-ST: 2026-12-01) and picking counts the sphere's edge.
// Picking: the tracked objects (track::trackedObjects, as the free camera's click select) seen from
// the mouse aim's camera along the aim (mouse_mode=aim), else from the craft along its nose
// (+0x9C row of its +0x84 matrix); the one nearest the ray in angle within the cone wins, enemies
// counted at half their angle. Position +0xA8, team +0x08 (1 rebel, 2 imperial).
//
// Handles (HandleToObject 7FC0CCD8 -> ObjectFromHandle? 7FC0DC60, object table at 0x7FDE9840): a handle is
// generation << 16 | slot. +0x284 u16 generation per slot, +0x280 8-byte slots (+4: object index | its
// generation << 14), +0x274 object pointers, +0x27C u16 generation per object. An object keeps its own
// handle at +0x14 (WingmanRegister 7FCE83E8 copies obj+0x14 into the manager's slot; +0x0C is something
// else that only sometimes matches: the test 2026-12-01).
// Engage? (order 3) chases the wingman's current target, the target filter's +8 handle (+0xC: part, -1 the
// whole object) = wingman +0x130 / +0x134: set it as well, so they turn on our target at once.
#include "wingman_cmd.h"
#include "control.h"
#include "lua_core.h"
#include "wingman_hud.h"
#include "wingmen_ext.h"
#include "hud_panels.h"
#include "lua_atat.h"

#include "ext.h"
#include "object_track.h"
#include "game_addrs.h"
#include "game_constants.h"
#include "game_funcs.h"
#include "mouse_flight.h"
#include "runtime.h"
#include "lang.h"

#include <dolphin/pad.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <mutex>
#include <string>
#include <tuple>
#include <initializer_list>
#include <map>
#include <vector>

namespace rt {
namespace gfx {
void toast(const std::string& text);
}

// --- the HUD state, shared by the guest thread (Lua) and the render thread (draw) ------------------------
namespace wingcmd::detail {
enum Dir : u32 { kLeft = 0x0001, kRight = 0x0002, kDown = 0x0004, kUp = 0x0008, kDpad = 0x000F };  // PAD_BUTTON_*
struct Row {
    u32 dir = 0;
    std::string text;
    bool disabled = false;
};
struct Hud {
    bool lock = false;
    bool green = false;  // a friendly lock (defend): green instead of the torpedo red
    u32 handle = 0xFFFFFFFFu;
    float pos[3] = {};
    bool posValid = false;
    float progress = 0;  // 0 .. 1 (1 = locked)
    double lockedAt = -1;  // real seconds (the lock's pulse)
    bool prompt = false;
    std::vector<Row> rows;
    u32 chosen = 0;        // the row just picked (drawn lit for a moment)
    double chosenAt = -1;
};
std::mutex s_mu;
Hud s_hud;
std::atomic<u32> s_presses{0};    // d-pad presses taken from the game since the last guest frame
std::atomic<bool> s_capture{false};  // a prompt is open: filterPad takes the d-pad
std::atomic<u32> s_padHeld{0};       // port 1's buttons at the last poll, before filterPad (input.pad_held)

double realNow() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return duration<double>(steady_clock::now() - t0).count();
}
const char* dirName(u32 d) { return d == kUp ? "up" : d == kDown ? "down" : d == kLeft ? "left" : d == kRight ? "right" : "?"; }
u32 dirOf(const std::string& n) { return n == "up" ? kUp : n == "down" ? kDown : n == "left" ? kLeft : n == "right" ? kRight : 0; }
}  // namespace wingcmd::detail

namespace lua::wingcmd {
namespace {
namespace hd = rt::wingcmd::detail;

constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;
constexpr gaddr::GameAddr kWingmen = gaddr::kWingmen;
constexpr u32 kAttackTag = 0x2D;
constexpr gaddr::GameAddr kObjTable{0x7FDE9840u};  // the object / handle tables (HandleToObject's)
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr int kOrderAttack = 3;
constexpr double kDefaultRange = 2500.0;  // (the torpedo lock reaches 2000)
constexpr double kDefaultCone = 5.0;      // degrees
constexpr double kCheckEvery = 0.1;       // seconds between target checks
constexpr float kRad = 57.2957795f;
constexpr float kPickRadiusMax = 40.f;   // world units of an object's bound sphere picking counts


u32 craftNow() {
    const u32 c = pk32(kPlayer);
    return guestPtr(c) ? c : 0;
}

bool readVec(u32 a, float out[3]) {
    for (int i = 0; i < 3; i++) out[i] = pkf(a + u32(i) * 4);
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// the object's bound sphere: its centre (world) and radius; else its origin and 0 (see the top)
constexpr gaddr::GameAddr kModelInstTable{0x7FDE9AD0u};
float centreOf(u32 obj, float out[3]) {
    float pos[3];
    if (!readVec(obj + 0xA8, pos)) pos[0] = pos[1] = pos[2] = 0.f;
    std::copy(pos, pos + 3, out);
    const u32 h = pk32(obj + 0xC8);
    if (!h || h == kNone) return 0.f;
    const u32 gens = pk32(kModelInstTable + 0x3428), ptrs = pk32(kModelInstTable + 0x3424);
    if (!guestPtr(gens) || !guestPtr(ptrs)) return 0.f;
    const u32 slot = (h & 0xFFF) * 4;
    if (pk32(gens + slot) != (h >> 12)) return 0.f;
    const u32 inst = pk32(ptrs + slot);
    if (!guestPtr(inst)) return 0.f;
    float c[3];
    const float r = pkf(inst + 0x1C4);
    if (!readVec(inst + 0x1B8, c) || !(r > 0.05f && r < 5000.f)) return 0.f;
    // (a cache from long ago, or from another object: far from the origin)
    const float d = std::sqrt((c[0] - pos[0]) * (c[0] - pos[0]) + (c[1] - pos[1]) * (c[1] - pos[1]) + (c[2] - pos[2]) * (c[2] - pos[2]));
    if (d > r * 2.f + 50.f) return 0.f;
    std::copy(c, c + 3, out);
    return r;
}

float health(u32 obj) {
    if (track::isCraft(obj)) {
        const float hp = pkf(obj + 0x6F4);
        return std::isfinite(hp) ? hp : 0.f;
    }
    return float(s32(pk32(obj + 0xE4)));
}

bool isEnemy(u32 obj, u32 craft) {
    const u32 team = pk32(obj + 8), mine = pk32(craft + 8);
    return (team == 1 || team == 2) && (mine == 1 || mine == 2) && team != mine;
}

// handle -> object, read the way the game's ObjectFromHandle? 7FC0DC60 does (0: gone). No registers needed.
u32 resolveHandle(u32 h) {
    const u32 slot = h & 0xFFFF;
    if (h == kNone || slot == 0xFFFF) return 0;
    const u32 gens = pk32(kObjTable + 0x284), slots = pk32(kObjTable + 0x280);
    const u32 objs = pk32(kObjTable + 0x274), objGens = pk32(kObjTable + 0x27C);
    if (!guestPtr(gens) || !guestPtr(slots) || !guestPtr(objs) || !guestPtr(objGens)) return 0;
    if ((h >> 16) != pk16(gens + slot * 2)) return 0;
    const u32 w = pk32(slots + slot * 8 + 4);
    const u32 index = w & 0x3FFF;
    const u32 obj = pk32(objs + index * 4);
    if (!guestPtr(obj) || (w >> 14) != pk16(objGens + index * 2)) return 0;
    return obj;
}

// object -> its handle (kNone when it has none). When the tables can't be read (resolveHandle 0), the
// handle is taken as it is: frame() checks it with the game's own HandleToObject before any order.
u32 handleOf(u32 obj) {
    const u32 h = pk32(obj + 0x14);
    if (h == kNone || h == 0) return kNone;
    const u32 o = resolveHandle(h);
    return o == obj || o == 0 ? h : kNone;
}

bool isWingman(u32 handle) {  // the game's two or an extra (wingmen_ext.cpp)
    return handle != kNone &&
           (handle == pk32(kWingmen + 0x18) || handle == pk32(kWingmen + 0x1C) || ::rt::wingext::isExtra(handle));
}

// the object with this handle (0: gone), and its names.txt name when it is tracked
u32 objectOf(u32 handle, std::string* name = nullptr) {
    if (handle == kNone || handle == 0) return 0;
    // (a look-up: Lua calls this many times a frame, e.g. world.to_world for every effect emitter)
    u32 obj = resolveHandle(handle);
    track::ObjectInfo o;
    if (obj ? track::trackedObject(obj, o) : track::trackedObject(0, o, handle)) {
        obj = o.ptr;
        if (name) *name = o.name;
    }
    return obj;
}

// requests from Lua, run in frame() (the game's registers are needed for its functions)
struct Request {
    enum Kind { Attack, FormUp, Defend, SendAway } kind;
    u32 handle = kNone;
    std::string name, mod;
    bool voice = false;  // the level's own order and reply lines (WingmanOrderVoice?)
    float radius = 0, height = 0, speed = 0;  // (defend)
    float engage = 0, leash = 0;
    bool chase = true;
    // multiple orders (2026-12-01): 0 = every wingman (the classic order); -1 = the next formation (the first
    // one free, else the next in turn); n > 0 = formation n. A formation is `size` wingmen in slot order.
    int formation = 0, size = 2;
};
std::mutex s_mu;
std::vector<Request> s_requests;

// the mod attack being watched
u32 s_target = kNone;
std::string s_targetName;

// the defend order (guest thread only: frame and the FollowPlayer hook)
struct Defend {
    bool on = false;
    u32 anchor = kNone;
    std::string name;
    float radius = 250, height = 40, speed = 0, lead = 150;
    float last[3] = {}, anchorSpeed = 0;  // the anchor's centre a frame ago and its speed
    bool haveLast = false;
    // step 4, engage / leash: an enemy inside `engage` of the anchor is chased (both wingmen, the attack above);
    // the chase ends when it is gone or it (or a wingman) is past `leash` from the anchor, then back to the circle
    bool chase = true;
    float engage = 0, leash = 0;
    u32 engaging = kNone;
    std::string engagingName;
    double checkIn = 0, cooldown = 0;
};
Defend s_def;

// multiple orders: formations with orders of their own (guest thread only). A formation is a run of `size` wingmen
// in slot order (the game's two, then the extras): formation 1 = slots 1-2, 2 = slots 3-4, ... Each has its own
// attack target or defend anchor; the classic orders (formation 0) end them all, and theirs end the classic one.
struct Squad {
    int number = 0;            // 1, 2, ...
    std::vector<u32> wing;     // its wingmen's handles
    bool defend = false;
    u32 target = kNone;        // attack: the target; defend: the anchor (d.anchor)
    std::string name;
    bool voice = false;
    Defend d;                  // (defend)
    double checkIn = 0;
};
std::vector<Squad> s_squads;
int s_nextSquad = 0;
// a movie cutscene (and a moment after it): the game takes the wingmen out of their slots and gives them its own
// orders meanwhile (the l03 test 2026-12-01: the extras left the list for the cutscene and came back), so the
// orders are not watched then, and afterwards a formation's order is given again
double s_afterScene = 0;
constexpr double kAfterScene = 3.0;  // the formation after the last one given an order (0-based, wraps)
std::vector<u32> s_voices;  // (s_mu) voice.play_order: voice lines for the next frame (script ids)
bool s_targetVoice = false;  // the attack was given with voice: the form up when it is gone has voice too
double s_checkIn = 0;

sol::object nilOf(sol::this_state ts) { return sol::make_object(ts, sol::lua_nil); }

std::string upper(std::string s) {
    for (char& ch : s) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return s;
}

// slot 0 / 1 the game's two, 2 .. kSlots - 1 the extra wingmen (wingmen_ext.cpp)
constexpr int kSlots = 2 + ::rt::wingext::kMaxExtras;
u32 wingmanObject(Ctx& c, int slot) {
    const u32 h = ::rt::wingext::handleAt(slot);
    if (h == kNone || h == 0) return 0;
    const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, h);
    return guestPtr(o) ? o : 0;
}

int wingmanOrder(u32 wingman) {
    const u32 ai = pk32(wingman + 0x114);
    if (!guestPtr(ai)) return -1;
    const u32 move = pk32(ai + 4);
    return guestPtr(move) ? int(pk8(move + 0x78)) : -1;
}

bool anyWingman(Ctx& c) {
    for (int i = 0; i < kSlots; i++)
        if (wingmanObject(c, i)) return true;
    return false;
}
u32 firstWingman(Ctx& c) {
    for (int i = 0; i < kSlots; i++)
        if (const u32 w = wingmanObject(c, i)) return w;
    return 0;
}

constexpr gaddr::GameAddr kHud{0x7FDF6310u};  // the HUD object (WingmanCommandUpdate?'s r3)
// the order's lines: the first of `lines` the level has a line for (its player line +0x5F8 or the wingman's reply
// +0x608; -1 none). The d-pad's two attacks use lines 3 and 1, and levels fill different ones (Hoth has 3, l02 not).
void orderVoice(Ctx& c, std::initializer_list<u32> lines) {
    if (!guestPtr(pk32(kPlayer))) return;
    for (const u32 line : lines) {
        const s32 order = s32(pk32(kHud + 0x5F8 + line * 4)), reply = s32(pk32(kHud + 0x608 + line * 4));
        if (order < 0 && reply < 0) continue;
        lua::log("wingmen: voice line %u (order %d, reply %d)", line, order, reply);
        ::rt::control::guestCall(c, gfn::WingmanOrderVoice, kHud, 0, line);
        return;
    }
    lua::log("wingmen: this level has no voice for that order");
}

// sounds a mod asked for (sfx.play), played at the next frame with the game's SfxPlay
struct Sound {
    u32 id, volume;
    std::string group;  // sfx.play's third argument: sfx.stop(group) stops what it started ("" none)
};
std::vector<Sound> s_sounds;  // (s_mu)
std::vector<std::string> s_soundStops;  // sfx.stop queue (s_mu)
std::atomic<bool> s_inMission{false};  // frame()'s inMission: sfx.play picks the mission or the menus' queue
// the MusyX handles SfxPlay returned for each group (game thread), newest last; a long or looping sound keeps playing
// after the trigger zone that started it is left (2026-12-07) unless it is stopped with SfxLoopStop?
std::map<std::string, std::vector<u32>> s_groupSounds;
constexpr size_t kGroupSoundsMax = 24;
constexpr auto& SfxLoopStop = gfn::SfxLoopStop;  // (handle) stops a sound SfxPlay returned (MusyX: a finished one is ignored)

void releaseDefend(const char* why);
void releaseSquads(Ctx* c, const char* why);

// ---- the d-pad menu's RIGHT / LEFT pages (wingmen.set_page) ---------------------------------------------------------
// The menu (HUD 0x7FDF6310, menu 0 at +0x478): label slots +0 up, +4 right, +8 down, +0xC left (an index into the HUD's
// pictures, 13 = empty), enable bits +0x10 (0x4 up, 0x2 right, 0x8 down, 0x1 left), +0x11 = the level's pages are
// filled. An official level fills RIGHT (its TIEs) and LEFT (its guns) from its own records on the first
// WingmanCommandUpdate? (WingmanPagesFromRecords? 7FCD1198 -> WingmanPageAdd? 7FCD12F8), and picking one tags those
// records' objects (WingmanTagTargetGroups? 7FCD170C, hooked below). Spawned objects are no level records, so a custom
// mission's menu had only FORM / FLEE. A page set here tags the living objects of its classes instead.
struct Page {
    bool on = false;
    u32 label = 2;              // 8 TIEs, 9 guns, 10 AT-STs, 11 AT-PTs, 2 attack (WingmanPageAdd?'s picks)
    std::vector<u32> classes;   // (empty with `enemies`: any class)
    std::vector<u32> notClasses;
    bool enemies = false;       // only objects on the other side from the player (team at +8, 1 rebel / 2 imperial)
};
Page s_pages[2];                // 0 RIGHT, 1 LEFT (WingmanTagTargetGroups?'s `which`)
bool s_pagesSet = false;        // a page was set this mission: the two slots are ours
constexpr u32 kMenu0 = 0x478;   // (kHud +)

// every frame of a mission while a page was set (the level's own set-up and its scripts' resets write these too)
void applyPages() {
    if (!s_pagesSet || !guestPtr(pk32(kPlayer))) return;
    const u32 m = kHud + kMenu0;
    u32 bits = pk8(m + 0x10);
    for (int i = 0; i < 2; i++) {
        const u32 slot = i == 0 ? 4 : 0xC, bit = i == 0 ? 0x2 : 0x1;
        if (s_pages[i].on) wr32(m + slot, s_pages[i].label), bits |= bit;
        else bits &= ~bit;
    }
    wr8(m + 0x10, bits);
    wr8(m + 0x11, 1);  // (the level's own pages are not looked for)
}
// ---- the d-pad orders' voice lines (wingmen.set_order_voices) ------------------------------------------------------
// The HUD's voice table (+0x5F4, 0x24 a menu page; menu 0 = the wingman menu): +0x5F4 the question when the menu opens,
// +0x5F8..+0x604 the player's order for lines 0-3, +0x608..+0x614 the wingman's reply (entries = voice id - 1, -1 none).
// Lines: 0 form up (UP), 1 RIGHT page, 2 leave (DOWN), 3 LEFT page. Only the levels' script action A27
// (ScriptAction27? 7FC95F54 -> WingmanPageVoicesSet? 7FCD1A94) fills it; HudInit? 7FCCA824 clears it, so a custom
// mission had none. A set here is written every frame of the mission (the level's own A27 is overwritten).
struct OrderVoices {
    bool on = false;
    s32 ask = -1, order[4] = {-1, -1, -1, -1}, reply[4] = {-1, -1, -1, -1};  // voice ids (-1 none)
};
OrderVoices s_orderVoices;
constexpr u32 kVoiceTable = 0x5F4;  // (kHud +)
void applyOrderVoices() {
    if (!s_orderVoices.on || !guestPtr(pk32(kPlayer))) return;
    const auto entry = [](s32 id) { return u32(id > 0 ? id - 1 : -1); };
    const u32 t = kHud + kVoiceTable;
    wr32(t, entry(s_orderVoices.ask));
    for (u32 i = 0; i < 4; i++) {
        wr32(t + 4 + i * 4, entry(s_orderVoices.order[i]));
        wr32(t + 0x14 + i * 4, entry(s_orderVoices.reply[i]));
    }
}

// The game's own "what are your orders?" prompt: WingmanCommandUpdate? counts hud +0x460 down by dt and at 0 opens the
// menu by itself (WingmanOrderSet?(hud, 0) -> WingmanMenuOpen?, which plays the ask line +0x5F4). It waits only for
// the game's own scenes (0x7FDE8000 +0x21B, craft +0x370, vt +0x174), not for a custom level's cutscenes or edit mode,
// so with an ask line set (wingmen.set_order_voices) the wingman asked during them (2026-12-18). While the player's
// HUD is hidden the countdown is held at kPromptHold seconds: the prompt comes that long after the scene ends.
constexpr u32 kPromptTimer = 0x460;  // (kHud +, f32 seconds)
constexpr float kPromptHold = 3.f;
void holdPrompt() {
    if (!guestPtr(pk32(kPlayer)) || hudui::shown()) return;
    const float t = pkf(kHud + kPromptTimer);
    if (!(t >= kPromptHold)) wrf(kHud + kPromptTimer, kPromptHold);
}

// a page picked: the 0x2D tags go to its classes' living objects; how many got it
int tagPage(Ctx& c, const Page& pg) {
    const u32 iter = ::rt::control::guestScratch(c);
    int n = 0;
    for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, kAttackTag, iter); h != kNone && n < 1024; n++) {
        const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, h);
        if (guestPtr(o)) ::rt::control::guestCall(c, gfn::ObjectTagRemove, o, kAttackTag);
        h = ::rt::control::guestCall(c, gfn::ObjectIterNext, iter);
    }
    int tagged = 0;
    const u32 craft = guestPtr(pk32(kPlayer)) ? pk32(kPlayer) : 0;
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        if (!guestPtr(o.ptr) || health(o.ptr) <= 0.f) continue;
        const u32 cls = o.cls ? o.cls : track::objectClass(o.ptr);
        if (!pg.classes.empty() && std::find(pg.classes.begin(), pg.classes.end(), cls) == pg.classes.end()) continue;
        if (std::find(pg.notClasses.begin(), pg.notClasses.end(), cls) != pg.notClasses.end()) continue;
        if (pg.enemies && (!craft || !isEnemy(o.ptr, craft))) continue;
        ::rt::control::guestCall(c, gfn::ObjectTagAdd, o.ptr, kAttackTag);
        if (++tagged >= 256) break;
    }
    return tagged;
}
// the game's "attack my target" with our object: the old 0x2D tags go, the target gets it, both wingmen get order 3
// on tag 0x2D and its handle as their current target. Returns how many old targets were untagged.
int attackCore(Ctx& c, u32 obj, u32 handle) {
    // the old attack targets lose the tag (as WingmanTagPlayerTargets?)
    const u32 iter = ::rt::control::guestScratch(c);
    int n = 0;
    for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, kAttackTag, iter); h != kNone && n < 1024; n++) {
        const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, h);
        if (guestPtr(o)) ::rt::control::guestCall(c, gfn::ObjectTagRemove, o, kAttackTag);
        h = ::rt::control::guestCall(c, gfn::ObjectIterNext, iter);
    }
    ::rt::control::guestCall(c, gfn::ObjectTagAdd, obj, kAttackTag);
    ::rt::control::guestCall(c, gfn::WingmenAttackTag, kWingmen, kAttackTag);
    // and straight onto it (else they keep their last target until their own search picks this one)
    for (int i = 0; i < kSlots; i++)
        if (const u32 w = wingmanObject(c, i)) {
            wr32(w + 0x128 + 8, handle);
            wr32(w + 0x128 + 0xC, kNone);
        }
    return n;
}

void doAttack(Ctx& c, const Request& r) {
    releaseDefend("an attack order");
    releaseSquads(nullptr, "an order to every wingman");  // (the tags go below; the order replaces theirs)
    const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, r.handle);
    if (!guestPtr(obj) || health(obj) <= 0.f) {
        lua::log("wingmen.attack (%s): the target is gone (handle %08X -> %08X)", r.mod.c_str(), r.handle, obj);
        return;
    }
    if (!anyWingman(c)) {
        lua::log("wingmen.attack (%s): no wingmen", r.mod.c_str());
        return;
    }
    const int n = attackCore(c, obj, r.handle);
    s_target = r.handle;
    s_targetName = r.name;
    s_targetVoice = r.voice;
    s_checkIn = kCheckEvery;
    lua::log("wingmen.attack (%s): %s (handle %08X, object %08X, table read %08X; %d old target(s) untagged)",
             r.mod.c_str(), r.name.empty() ? "?" : r.name.c_str(), r.handle, obj, resolveHandle(r.handle), n);
    if (r.voice) orderVoice(c, {3, 1});  // (page 0 line 2 is the "leave" order's voice: WingmanCommandUpdate 7FCD0B08)
    gfx::toast(lang::text("WING_ATTACK", {r.name.empty() ? lang::text("WING_TARGET") : upper(r.name)}));
}

void releaseDefend(const char* why) {
    if (!s_def.on) return;
    lua::log("wingmen: defend %s ends (%s)", s_def.name.empty() ? "?" : s_def.name.c_str(), why);
    s_def = Defend{};
}

void doFormUp(Ctx& c, const char* why, bool voice = false) {
    releaseDefend(why);
    releaseSquads(&c, why);
    if (!anyWingman(c)) return;
    ::rt::control::guestCall(c, gfn::WingmenOrderAll, kWingmen);
    if (voice) orderVoice(c, {0});
    s_target = kNone;
    s_targetName.clear();
    lua::log("wingmen form up (%s)", why);
}

// wingmen.send_away: the game's d-pad "leave" order (WingmenSendAway? 7FCE8750): both fly off for good and
// the command menu stays closed (manager +0x11). The Hangar sends them away so only the shown ship is there.
void doSendAway(Ctx& c, const char* why) {
    releaseDefend(why);
    releaseSquads(&c, why);
    if (!anyWingman(c)) return;
    ::rt::control::guestCall(c, gfn::WingmenSendAway, kWingmen);
    s_target = kNone;
    s_targetName.clear();
    lua::log("wingmen sent away (%s)", why);
}

void doDefend(Ctx& c, const Request& r) {
    {
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, r.handle);
        if (!guestPtr(obj) || health(obj) <= 0.f) {
            lua::log("wingmen.defend (%s): the object is gone (handle %08X)", r.mod.c_str(), r.handle);
            return;
        }
        if (!anyWingman(c)) return;
    }
    doFormUp(c, "a defend order");  // (order 1: the hook below flies them round the anchor instead)
    s_def = Defend{};
    s_def.on = true;
    s_def.anchor = r.handle;
    s_def.name = r.name;
    s_def.radius = r.radius, s_def.height = r.height, s_def.speed = r.speed;
    float sc[3];
    const float sr = centreOf(resolveHandle(r.handle), sc);
    if (s_def.radius <= 0) s_def.radius = std::clamp(sr * 1.6f + 120.f, 200.f, 1500.f);  // (round its body)
    s_def.lead = std::clamp(s_def.radius * 0.6f, 80.f, 400.f);
    s_def.chase = r.chase;
    s_def.engage = r.engage > 0 ? r.engage : std::max(800.f, s_def.radius * 3.f);
    s_def.leash = r.leash > 0 ? std::max(r.leash, s_def.engage) : s_def.engage * 1.6f;
    lua::log("wingmen.defend (%s): %s (handle %08X), radius %.0f, height %.0f, sphere %.0f", r.mod.c_str(),
             r.name.empty() ? "?" : r.name.c_str(), r.handle, s_def.radius, s_def.height, sr);
    gfx::toast(lang::text("WING_DEFEND", {r.name.empty() ? lang::text("WING_TARGET") : upper(r.name)}));
}

// guest thread, from the FollowPlayer hook: fly this wingman round the anchor; false = not defending (the game's own)
float fr(u32 a) { return float(s2d(rd32(a))); }
// the defend a wingman flies: its formation's (multiple orders), else the classic one; nullptr none
Defend* defendOf(u32 h) {
    for (Squad& q : s_squads)
        if (std::find(q.wing.begin(), q.wing.end(), h) != q.wing.end()) return q.defend ? &q.d : nullptr;
    return s_def.on ? &s_def : nullptr;
}
bool defendFollow(Ctx& c) {
    if (!s_def.on && s_squads.empty()) return false;
    const u32 move = c.r[3];
    const u32 wing = pk32(move + 0x54);
    if (!guestPtr(wing) || !craftNow()) return false;
    const u32 h = pk32(wing + 0x14);
    if (!isWingman(h)) return false;
    Defend* dp = defendOf(h);
    if (!dp) return false;
    Defend& D = *dp;
    const u32 anchor = resolveHandle(D.anchor);
    if (!guestPtr(anchor) || health(anchor) <= 0.f) return false;  // (frame() releases it)
    const int slot = std::max(0, ::rt::wingext::slotOf(h));  // (0 / 1 the game's, 2.. the extras)
    float C[3], W[3];
    centreOf(anchor, C);
    if (!readVec(wing + 0xA8, W)) return false;
    const float dx = W[0] - C[0], dz = W[2] - C[2];
    const float dist = std::sqrt(dx * dx + dz * dz);
    const float R = D.radius;
    // the point: on the circle, `lead` ahead of the wingman's own angle (counter-clockwise seen from above); slot 1
    // flies a little higher, so the two don't meet
    const float a = std::atan2(dz, dx) + (dist > R * 2.f ? 0.f : D.lead / R);
    const u32 pt = ::rt::control::guestScratch(c), out = ::rt::control::guestScratch(c) + 0x10, arrived = ::rt::control::guestScratch(c) + 0x20, mode = ::rt::control::guestScratch(c) + 0x24;
    wrf(pt, C[0] + R * std::cos(a));
    wrf(pt + 4, C[1] + D.height + float(slot % 3) * 25.f);
    wrf(pt + 8, C[2] + R * std::sin(a));
    wr32(arrived, 0), wr32(mode, 0);
    wr32(move + 0x4C, rd32(GA(0x800997F8u) /* r2-0x5228 */));  // (as FollowPlayer's first store)
    ::rt::control::guestCall(c, gfn::AiMovePreSteer, wing + 0x84);
    // AiSteerToPoint?(move, own matrix, &point, &out, &arrived, 0, &mode; f1, f2): FollowPlayer's arguments
    ::rt::control::guestCall(c, gfn::AiSteerToPoint, {move, wing + 0x84, pt, out, arrived, 0, mode},
                             {s2d(rd32(GA(0x800997D4u) /* r2-0x524C */)), s2d(rd32(GA(0x8009982Cu) /* r2-0x51F4 */))});
    // speed: Engage's (the tuning mod's x speed applies), plus the anchor's, x1.3 while off the circle
    float target = D.speed > 0 ? D.speed : fr(GA(0x80099850u));
    if (!std::isfinite(target) || target < 30.f || target > 2000.f) target = 120.f;
    target += D.anchorSpeed;
    if (std::fabs(dist - R) > R * 0.5f) target *= 1.3f;
    const float old = fr(wing + 0xC0), step = std::max(fr(move + 0x18), 0.1f);
    float sp = old;
    if (std::isfinite(sp)) sp = sp > target ? std::max(target, sp - step) : std::min(target, sp + step);
    else sp = target;
    wrf(wing + 0xC0, sp);
    for (int i = 0; i < 3; i++) wrf(wing + 0xB4 + u32(i) * 4, fr(wing + 0x9C + u32(i) * 4) * sp);
    // the wingman's vt+0x1C and vt+0x78(speed change), MtxOrthonormalize?(+0x84), as FollowPlayer's tail
    const u32 vt = pk32(wing + 0x80);
    if (guestPtr(vt)) {
        if (GuestFn f = lookupFn(pk32(vt + 0x1C))) ::rt::control::guestCall(c, f, wing);
        if (GuestFn f = lookupFn(pk32(vt + 0x78))) ::rt::control::guestCall(c, f, {wing}, {rsingle(double(target - old))});
    }
    ::rt::control::guestCall(c, gfn::MtxOrthonormalize, wing + 0x84);
    return true;
}

// once a frame: the anchor's speed, and the reasons a defend ends
void watchDefend(Ctx& c, double dt) {
    if (!s_def.on || hudui::cutscene()) return;
    const u32 anchor = resolveHandle(s_def.anchor);
    if (!guestPtr(anchor) || health(anchor) <= 0.f) {
        lua::log("wingmen: defended %s is gone", s_def.name.empty() ? "?" : s_def.name.c_str());
        doFormUp(c, "the defended object is gone");
        gfx::toast(lang::text("WING_FORM_UP"));
        return;
    }
    float C[3];
    centreOf(anchor, C);
    if (s_def.haveLast && dt > 0) {
        const float d = std::sqrt((C[0] - s_def.last[0]) * (C[0] - s_def.last[0]) + (C[1] - s_def.last[1]) * (C[1] - s_def.last[1]) +
                                  (C[2] - s_def.last[2]) * (C[2] - s_def.last[2]));
        const float v = float(d / dt);
        if (std::isfinite(v) && v < 3000.f) s_def.anchorSpeed += (v - s_def.anchorSpeed) * 0.1f;
    }
    std::copy(C, C + 3, s_def.last);
    s_def.haveLast = true;
    // the d-pad outside a prompt: the game's own wingman menu is giving an order
    if (!hd::s_capture.load() && (hd::s_padHeld.load() & hd::kDpad)) {
        releaseDefend("a d-pad order");
        return;
    }
    // engage / leash, ten times a second
    if (!s_def.chase) return;
    s_def.cooldown -= dt;
    s_def.checkIn -= dt;
    if (s_def.checkIn > 0) return;
    s_def.checkIn = kCheckEvery;
    auto dist = [&](const float* p) {
        return std::sqrt((p[0] - C[0]) * (p[0] - C[0]) + (p[1] - C[1]) * (p[1] - C[1]) + (p[2] - C[2]) * (p[2] - C[2]));
    };
    if (s_def.engaging != kNone) {
        const u32 t = resolveHandle(s_def.engaging);
        float tp[3];
        const char* why = nullptr;
        if (!guestPtr(t) || health(t) <= 0.f) why = "the enemy is gone";
        else if (centreOf(t, tp), dist(tp) > s_def.leash) why = "the enemy left";
        for (int i = 0; i < kSlots && !why; i++)
            if (const u32 w = wingmanObject(c, i); w && readVec(w + 0xA8, tp) && dist(tp) > s_def.leash * 1.25f)
                why = "too far from the defended object";
        // (an order from elsewhere: no wingman on order 3 any more)
        if (!why && wingmanOrder(firstWingman(c)) != kOrderAttack)
            why = "the attack order ended";
        if (!why) return;
        lua::log("wingmen: back to defending %s (%s)", s_def.name.empty() ? "?" : s_def.name.c_str(), why);
        s_def.engaging = kNone;
        s_def.engagingName.clear();
        s_def.cooldown = 1.0;
        ::rt::control::guestCall(c, gfn::WingmenOrderAll, kWingmen);  // (order 1: the hook flies them round the anchor again)
        return;
    }
    if (s_def.cooldown > 0) return;
    // the nearest enemy inside `engage` of the anchor
    const u32 craft = craftNow();
    u32 best = 0, bestH = kNone;
    float bestD = s_def.engage;
    std::string bestName;
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        if (!guestPtr(o.ptr) || o.ptr == craft || o.ptr == anchor || !isEnemy(o.ptr, craft) || health(o.ptr) <= 0.f) continue;
        float p[3];
        if (centreOf(o.ptr, p) <= 0.f) continue;  // (no body: an invisible object such as a "Flight group")
        const float d = dist(p);
        if (d >= bestD) continue;
        const u32 h = handleOf(o.ptr);
        if (h == kNone) continue;
        best = o.ptr, bestH = h, bestD = d, bestName = o.name;
    }
    if (!best) return;
    const int n = attackCore(c, best, bestH);
    s_def.engaging = bestH;
    s_def.engagingName = bestName;
    lua::log("wingmen: defending %s, chasing %s (%.0f from it; %d old tag(s))", s_def.name.empty() ? "?" : s_def.name.c_str(),
             bestName.empty() ? "?" : bestName.c_str(), bestD, n);
}

// ten times a second while a mod's attack is on: the target gone and a wingman still attacking -> form up
void watchTarget(Ctx& c, double dt) {
    if (s_target == kNone || hudui::cutscene()) return;
    s_checkIn -= dt;
    if (s_checkIn > 0) return;
    s_checkIn = kCheckEvery;
    bool attacking = false;
    bool gone = false;
    {
        for (int i = 0; i < kSlots; i++)
            if (const u32 w = wingmanObject(c, i)) attacking |= wingmanOrder(w) == kOrderAttack;
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, s_target);
        gone = !guestPtr(obj) || health(obj) <= 0.f;
    }
    if (!attacking) {  // (another order came: the player's, the mission's, or no wingmen left)
        s_target = kNone;
        s_targetName.clear();
        return;
    }
    if (gone) {
        lua::log("wingmen: target %s gone", s_targetName.empty() ? "?" : s_targetName.c_str());
        doFormUp(c, "the target is gone", s_targetVoice);  // (the form-up line tells the player it's done)
        gfx::toast(lang::text("WING_FORM_UP"));
    }
}

// --- multiple orders: formations ---------------------------------------------------------------------------
// A formation's own orders go to each of its wingmen's mover [[w+0x114]+4] through its vtable [move+0x74], as the
// game's WingmenApplyOrder? / WingmenAttackTag? do for the slots: vt+0x14 SetOrder(move, order) (form up = 1), and
// vt+0x18 QueueOrder(move, 3, 0, 0, 0; f1 delay), then once move+0x79 is 3 its target filter (obj+0x128) gets
// AiTargetsClear? 7FCDE350 + AiTargetsAddTag? 7FCDD99C(tag 0x2D). Every formation's target carries tag 0x2D; each
// wingman's current target (+0x130 = filter +8) is pinned to its own formation's ten times a second, so they don't
// swap over to another formation's.
std::string ordinal(int n) {
    return lang::text(n >= 1 && n <= 5 ? "WING_ORDINAL_" + std::to_string(n) : std::string("WING_ORDINAL_NEXT"));
}
u32 moverOf(u32 w) {
    const u32 ai = pk32(w + 0x114);
    if (!guestPtr(ai)) return 0;
    const u32 m = pk32(ai + 4);
    return guestPtr(m) ? m : 0;
}
// the live wingmen in slot order, in formations of `size`
std::vector<std::vector<u32>> formations(Ctx& c, int size) {
    std::vector<std::vector<u32>> out;
    std::vector<u32> cur;
    for (int i = 0; i < kSlots; i++) {
        const u32 w = wingmanObject(c, i);
        if (!w || health(w) <= 0.f) continue;
        cur.push_back(pk32(w + 0x14));
        if (int(cur.size()) >= size) out.push_back(std::move(cur)), cur.clear();
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}
void squadOrder(Ctx& c, u32 w, u32 order) {  // SetOrder (vt+0x14)
    const u32 m = moverOf(w);
    if (!m) return;
    if (GuestFn f = lookupFn(pk32(pk32(m + 0x74) + 0x14))) ::rt::control::guestCall(c, f, m, order);
}
void squadAttackOne(Ctx& c, u32 w, u32 handle, int i) {  // order 3 on tag 0x2D, current target = handle
    const u32 m = moverOf(w);
    if (!m) return;
    if (GuestFn f = lookupFn(pk32(pk32(m + 0x74) + 0x18))) ::rt::control::guestCall(c, f, {m, 3, 0, 0, 0}, {rsingle(0.1 * i)});
    if (pk8(m + 0x79) == 3 || pk8(m + 0x78) == 3) {
        ::rt::control::guestCall(c, gfn::AiTargetsClear, w + 0x128);              // AiTargetsClear?
        ::rt::control::guestCall(c, gfn::AiTargetsAddTag, w + 0x128, kAttackTag);  // AiTargetsAddTag?
    }
    wr32(w + 0x128 + 8, handle);
    wr32(w + 0x128 + 0xC, kNone);
}
// tag 0x2D off an object no formation (attack or chase) is on any more
void untagIfFree(Ctx& c, u32 handle) {
    if (handle == kNone) return;
    for (const Squad& q : s_squads)
        if ((!q.defend && q.target == handle) || (q.defend && q.d.engaging == handle)) return;
    const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, handle);
    if (guestPtr(o)) ::rt::control::guestCall(c, gfn::ObjectTagRemove, o, kAttackTag);
}
void squadFormUp(Ctx& c, Squad& q) {
    for (const u32 h : q.wing)
        if (const u32 w = resolveHandle(h); guestPtr(w) && health(w) > 0.f) squadOrder(c, w, 1);
}
// ends every formation's order (classic orders, d-pad, mission end). c given: put the wingmen back in formation and untag
// their targets too (nullptr: the order that follows does)
void releaseSquads(Ctx* c, const char* why) {
    if (s_squads.empty()) return;
    lua::log("wingmen: %zu formation order(s) end (%s)", s_squads.size(), why);
    std::vector<Squad> old;
    old.swap(s_squads);
    if (!c) return;
    for (Squad& q : old) {
        squadFormUp(*c, q);
        untagIfFree(*c, q.defend ? q.d.engaging : q.target);
    }
}
void endSquad(Ctx& c, size_t idx, const char* why, bool formUp) {
    Squad q = std::move(s_squads[idx]);
    s_squads.erase(s_squads.begin() + std::ptrdiff_t(idx));
    lua::log("wingmen: formation %d (%s %s) ends (%s)", q.number, q.defend ? "defending" : "attacking",
             q.name.empty() ? "?" : q.name.c_str(), why);
    if (formUp) squadFormUp(c, q);
    untagIfFree(c, q.defend ? q.d.engaging : q.target);
}
void fillDefend(Defend& d, const Request& r) {
    d = Defend{};
    d.on = true;
    d.anchor = r.handle;
    d.name = r.name;
    d.radius = r.radius, d.height = r.height, d.speed = r.speed;
    float sc[3];
    const float sr = centreOf(resolveHandle(r.handle), sc);
    if (d.radius <= 0) d.radius = std::clamp(sr * 1.6f + 120.f, 200.f, 1500.f);
    d.lead = std::clamp(d.radius * 0.6f, 80.f, 400.f);
    d.chase = r.chase;
    d.engage = r.engage > 0 ? r.engage : std::max(800.f, d.radius * 3.f);
    d.leash = r.leash > 0 ? std::max(r.leash, d.engage) : d.engage * 1.6f;
}

void doSquad(Ctx& c, const Request& r) {
    const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, r.handle);
    if (!guestPtr(obj) || health(obj) <= 0.f) {
        lua::log("wingmen (%s): formation order, the object is gone (handle %08X)", r.mod.c_str(), r.handle);
        return;
    }
    // a classic order on: every wingman forms up first (formations take over from it)
    if (s_def.on || s_target != kNone) {
        releaseDefend("a formation order");
        ::rt::control::guestCall(c, gfn::WingmenOrderAll, kWingmen);
        if (s_target != kNone) {
            const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, s_target);
            if (guestPtr(o)) ::rt::control::guestCall(c, gfn::ObjectTagRemove, o, kAttackTag);
        }
        s_target = kNone;
        s_targetName.clear();
    }
    const auto forms = formations(c, std::clamp(r.size, 1, kSlots));
    if (forms.empty()) {
        lua::log("wingmen (%s): formation order, no wingmen", r.mod.c_str());
        return;
    }
    const int n = int(forms.size());
    int idx = -1;
    if (r.formation > 0) idx = std::min(r.formation, n) - 1;
    for (int k = 0; k < n && idx < 0; k++) {
        const bool busy = std::any_of(s_squads.begin(), s_squads.end(), [&](const Squad& q) { return q.number == k + 1; });
        if (!busy) idx = k;
    }
    if (idx < 0) idx = s_nextSquad % n;  // (all busy: the next in turn takes the new order)
    s_nextSquad = (idx + 1) % n;
    // that formation's old order ends, and its wingmen leave any other formation (slots move when wingmen die)
    for (size_t i = s_squads.size(); i-- > 0;)
        if (s_squads[i].number == idx + 1) endSquad(c, i, "a new order", false);
    const std::vector<u32>& wing = forms[size_t(idx)];
    for (size_t i = s_squads.size(); i-- > 0;) {
        auto& w = s_squads[i].wing;
        w.erase(std::remove_if(w.begin(), w.end(), [&](u32 h) { return std::find(wing.begin(), wing.end(), h) != wing.end(); }), w.end());
        if (w.empty()) endSquad(c, i, "its wingmen took another order", false);
    }
    Squad q;
    q.number = idx + 1;
    q.wing = wing;
    q.name = r.name;
    q.voice = r.voice;
    q.checkIn = kCheckEvery;
    const std::string what = r.name.empty() ? lang::text("WING_TARGET") : upper(r.name);
    if (r.kind == Request::Defend) {
        q.defend = true;
        fillDefend(q.d, r);
        q.target = r.handle;
        for (const u32 h : wing)
            if (const u32 w = resolveHandle(h)) squadOrder(c, w, 1);  // (order 1: the hook flies them round the anchor)
        gfx::toast(lang::text("WING_SEND_DEFEND", {ordinal(q.number), what}));
    } else {
        q.target = r.handle;
        ::rt::control::guestCall(c, gfn::ObjectTagAdd, obj, kAttackTag);
        int i = 0;
        for (const u32 h : wing)
            if (const u32 w = resolveHandle(h)) squadAttackOne(c, w, r.handle, i++);
        if (r.voice) orderVoice(c, {3, 1});
        gfx::toast(lang::text("WING_SEND_ATTACK", {ordinal(q.number), what}));
    }
    lua::log("wingmen (%s): formation %d of %d (%zu wingmen) %s %s (handle %08X)", r.mod.c_str(), q.number, n, wing.size(),
             q.defend ? "defends" : "attacks", r.name.empty() ? "?" : r.name.c_str(), r.handle);
    s_squads.push_back(std::move(q));
}

// the wingman_orders debug logger (BUG-PLANS C: after a cutscene one wingman of a defending formation follows the
// player again): each formation wingman's own order last frame, a change logged (engine_scripts\log.json)
std::map<u32, int> s_lastOrder;  // wingman handle -> wingmanOrder

void logWingman(const Squad& q, u32 h, int order, const char* why) {
    if (!ext::logFlag("wingman_orders")) return;
    const auto it = s_lastOrder.find(h);
    if (why) {
        lua::log("wingmen: formation %d (%s) wingman %08X %s", q.number, q.defend ? "defend" : "attack", h, why);
        if (it != s_lastOrder.end()) s_lastOrder.erase(it);
        return;
    }
    if (it == s_lastOrder.end()) {
        s_lastOrder[h] = order;
        return;
    }
    if (it->second == order) return;
    lua::log("wingmen: formation %d (%s) wingman %08X order %d -> %d (1 follow / defend, 3 attack, 4 leave)", q.number,
             q.defend ? "defend" : "attack", h, it->second, order);
    it->second = order;
}

// once a frame: each formation's order (as watchTarget / watchDefend do for the classic ones)
void watchSquads(Ctx& c, double dt) {
    if (s_squads.empty()) {
        s_lastOrder.clear();
        return;
    }
    if (hudui::cutscene()) return;  // (watched again, and the orders given again, after it: s_afterScene)
    const bool afterScene = s_afterScene > 0;
    if (!hd::s_capture.load() && (hd::s_padHeld.load() & hd::kDpad)) {  // (the game's own wingman menu: its order follows)
        releaseSquads(nullptr, "a d-pad order");
        return;
    }
    for (size_t i = s_squads.size(); i-- > 0;) {
        Squad& q = s_squads[i];
        // its dead wingmen leave it (gone or no health; not "out of the slots": a cutscene does that for a while)
        q.wing.erase(std::remove_if(q.wing.begin(), q.wing.end(), [&](u32 h) {
                         const u32 w = resolveHandle(h);
                         const bool gone = !guestPtr(w) || health(w) <= 0.f;
                         if (gone) logWingman(q, h, -1, guestPtr(w) ? "leaves (no health)" : "leaves (gone)");
                         return gone;
                     }), q.wing.end());
        if (q.wing.empty()) {
            endSquad(c, i, "its wingmen are gone", false);
            continue;
        }
        for (const u32 h : q.wing) logWingman(q, h, wingmanOrder(resolveHandle(h)), nullptr);  // (before ours again below)
        if (afterScene) {  // (the game's own orders from the cutscene: ours again)
            int k = 0;
            for (const u32 h : q.wing) {
                const u32 w = resolveHandle(h);
                if (q.defend && q.d.engaging == kNone) {
                    if (wingmanOrder(w) != 1) squadOrder(c, w, 1);
                } else {
                    const u32 t = q.defend ? q.d.engaging : q.target;
                    if (wingmanOrder(w) != kOrderAttack) squadAttackOne(c, w, t, k);
                }
                k++;
            }
            q.checkIn = std::max(q.checkIn, 0.5);
            q.d.checkIn = std::max(q.d.checkIn, 0.5);
        }
        if (q.defend) {
            Defend& d = q.d;
            const u32 anchor = resolveHandle(d.anchor);
            if (!guestPtr(anchor) || health(anchor) <= 0.f) {
                if (q.voice) orderVoice(c, {0});
                gfx::toast(lang::text("WING_FORMATION_FORM_UP", {ordinal(q.number)}));
                endSquad(c, i, "the defended object is gone", true);
                continue;
            }
            float C[3];
            centreOf(anchor, C);
            if (d.haveLast && dt > 0) {
                const float dd = std::sqrt((C[0] - d.last[0]) * (C[0] - d.last[0]) + (C[1] - d.last[1]) * (C[1] - d.last[1]) +
                                           (C[2] - d.last[2]) * (C[2] - d.last[2]));
                const float v = float(dd / dt);
                if (std::isfinite(v) && v < 3000.f) d.anchorSpeed += (v - d.anchorSpeed) * 0.1f;
            }
            std::copy(C, C + 3, d.last);
            d.haveLast = true;
            if (!d.chase) continue;
            d.cooldown -= dt;
            d.checkIn -= dt;
            if (d.checkIn > 0) continue;
            d.checkIn = kCheckEvery;
            auto dist = [&](const float* p) {
                return std::sqrt((p[0] - C[0]) * (p[0] - C[0]) + (p[1] - C[1]) * (p[1] - C[1]) + (p[2] - C[2]) * (p[2] - C[2]));
            };
            if (d.engaging != kNone) {
                const u32 t = resolveHandle(d.engaging);
                float tp[3];
                const char* why = nullptr;
                if (!guestPtr(t) || health(t) <= 0.f) why = "the enemy is gone";
                else if (centreOf(t, tp), dist(tp) > d.leash) why = "the enemy left";
                bool attacking = false;
                for (const u32 h : q.wing) {
                    const u32 w = resolveHandle(h);
                    if (!why && readVec(w + 0xA8, tp) && dist(tp) > d.leash * 1.25f) why = "too far from the defended object";
                    attacking |= wingmanOrder(w) == kOrderAttack;
                }
                if (!why && !attacking) why = "the attack order ended";
                if (!why) {
                    for (const u32 h : q.wing)  // (pinned on its own enemy)
                        if (const u32 w = resolveHandle(h); wingmanOrder(w) == kOrderAttack) wr32(w + 0x128 + 8, d.engaging);
                    continue;
                }
                lua::log("wingmen: formation %d back to defending %s (%s)", q.number, d.name.empty() ? "?" : d.name.c_str(), why);
                const u32 was = d.engaging;
                d.engaging = kNone;
                d.engagingName.clear();
                d.cooldown = 1.0;
                untagIfFree(c, was);
                squadFormUp(c, q);  // (order 1: the hook flies them round the anchor again)
                continue;
            }
            if (d.cooldown > 0) continue;
            const u32 craft = craftNow();
            u32 best = 0, bestH = kNone;
            float bestD = d.engage;
            std::string bestName;
            for (const track::ObjectInfo& o : track::trackedObjects()) {
                if (!guestPtr(o.ptr) || o.ptr == craft || o.ptr == anchor || !isEnemy(o.ptr, craft) || health(o.ptr) <= 0.f) continue;
                float p[3];
                if (centreOf(o.ptr, p) <= 0.f) continue;  // (no body: an invisible object such as a "Flight group")
                const float dd = dist(p);
                if (dd >= bestD) continue;
                const u32 h = handleOf(o.ptr);
                if (h == kNone) continue;
                best = o.ptr, bestH = h, bestD = dd, bestName = o.name;
            }
            if (!best) continue;
            ::rt::control::guestCall(c, gfn::ObjectTagAdd, best, kAttackTag);
            int k = 0;
            for (const u32 h : q.wing)
                if (const u32 w = resolveHandle(h)) squadAttackOne(c, w, bestH, k++);
            d.engaging = bestH;
            d.engagingName = bestName;
            lua::log("wingmen: formation %d defending %s, chasing %s (%.0f from it)", q.number, d.name.empty() ? "?" : d.name.c_str(),
                     bestName.empty() ? "?" : bestName.c_str(), bestD);
            continue;
        }
        // attack: ten times a second
        q.checkIn -= dt;
        if (q.checkIn > 0) continue;
        q.checkIn = kCheckEvery;
        const u32 t = resolveHandle(q.target);
        bool attacking = false;
        for (const u32 h : q.wing) attacking |= wingmanOrder(resolveHandle(h)) == kOrderAttack;
        if (!attacking) {  // (another order came: the player's or the mission's)
            endSquad(c, i, "another order", false);
            continue;
        }
        if (!guestPtr(t) || health(t) <= 0.f) {
            if (q.voice) orderVoice(c, {0});
            gfx::toast(lang::text("WING_FORMATION_FORM_UP", {ordinal(q.number)}));
            endSquad(c, i, "the target is gone", true);
            continue;
        }
        for (const u32 h : q.wing)  // (pinned on its own target, not another formation's)
            if (const u32 w = resolveHandle(h); wingmanOrder(w) == kOrderAttack) wr32(w + 0x128 + 8, q.target);
    }
}

// --- picking -----------------------------------------------------------------------------------------
struct Pick {
    u32 obj = 0, handle = kNone;
    double score = 1e9;
};

// the ray: mouse aim's (camera eye, aim) or the craft's nose
bool ray(u32 craft, float eye[3], float dir[3]) {
    if (mouse::aimRay(eye, dir)) return true;
    float fwd[3];
    if (!readVec(craft + 0xA8, eye) || !readVec(craft + 0x9C, fwd)) return false;
    const float l = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
    if (!(l > 1e-4f)) return false;
    for (int i = 0; i < 3; i++) dir[i] = fwd[i] / l;
    return true;
}

struct Filter {
    bool enemiesFirst = true, enemiesOnly = false, craftsOnly = false;
    std::vector<u32> only, skip;  // object classes (objects ids): only these / never these
};

Pick pick(double range, double coneDeg, const Filter& f) {
    Pick best;
    const u32 craft = craftNow();
    if (!craft) return best;
    float eye[3], dir[3];
    if (!ray(craft, eye, dir)) return best;
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        if (!guestPtr(o.ptr) || o.ptr == craft) continue;
        const u32 h = handleOf(o.ptr);
        if (h == kNone || isWingman(h)) continue;
        if (health(o.ptr) <= 0.f) continue;
        const bool enemy = isEnemy(o.ptr, craft);
        if (f.enemiesOnly && !enemy) continue;
        if (f.craftsOnly && !o.craft) continue;
        if (!f.only.empty() || !f.skip.empty()) {
            const u32 cls = o.cls ? o.cls : track::objectClass(o.ptr);
            if (!f.only.empty() && std::find(f.only.begin(), f.only.end(), cls) == f.only.end()) continue;
            if (std::find(f.skip.begin(), f.skip.end(), cls) != f.skip.end()) continue;
        }
        float p[3];
        const float radius = centreOf(o.ptr, p);
        const float d[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
        const float dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!(dist > 1.f) || dist > range) continue;
        const float cosA = (d[0] * dir[0] + d[1] * dir[1] + d[2] * dir[2]) / dist;
        // the angle to the sphere's edge (the aim anywhere on the body counts; the sphere counts up to
        // kPickRadiusMax, so a capital ship doesn't swallow every pick)
        const double toCentre = std::acos(std::clamp(cosA, -1.f, 1.f)) * kRad;
        const double edge = std::atan(std::min(radius * 0.8f, kPickRadiusMax) / dist) * kRad;
        const double angle = std::max(0.0, toCentre - edge);
        if (angle > coneDeg) continue;
        const double score = angle * (enemy && f.enemiesFirst ? 0.5 : 1.0) + dist / range * 0.5;
        if (score < best.score) best.obj = o.ptr, best.handle = h, best.score = score;
    }
    return best;
}

// { formation = true (the next formation) / n, size = 2 }: multiple orders
void formationOpts(const sol::table& o, Request& r) {
    const sol::object f = o["formation"];
    if (f.is<bool>()) r.formation = f.as<bool>() ? -1 : 0;
    else if (f.is<double>()) r.formation = std::clamp(int(f.as<double>()), 0, 9);
    r.size = std::clamp(int(o.get_or("size", 2.0)), 1, 9);
}
void queue(Request r) {
    std::lock_guard lk(s_mu);
    if (s_requests.size() < 16) s_requests.push_back(std::move(r));
}

const char* modNow() {
    const int m = currentMod();
    return m >= 0 ? modName(m) : "?";
}

// --- hud.lock / hud.prompt -----------------------------------------------------------------------------
double s_lockTime = 0.6;
Callback s_onSelect, s_onCancel;
int s_promptMod = -1;

void closePrompt(bool cancelled) {
    {
        std::lock_guard lk(hd::s_mu);
        if (!hd::s_hud.prompt) return;
        hd::s_hud.prompt = false;
        hd::s_hud.rows.clear();
    }
    hd::s_capture = false;
    const Callback can = s_onCancel;
    s_onSelect = {}, s_onCancel = {};
    if (cancelled && can) call(can);
}

void unlock() {
    closePrompt(true);
    std::lock_guard lk(hd::s_mu);
    hd::s_hud.lock = false;
    hd::s_hud.handle = kNone;
    hd::s_hud.progress = 0;
}

// once a frame: the locked object's position and the lock's progress, then the prompt's presses
// --- wingmen.status (HUD widgets): each wingman's state, made once a frame here (it needs a Ctx) ---------------
// doing: "attack" (order 3, Engage?: a mod's attack, the d-pad attack or a defender's chase), "defend" (order 1
// while wingmen.defend holds them round an anchor), "follow" (order 1, forming up on the player), "leave"
// (order 4, AiWingmanMove_Leave?: the d-pad order that sends them away, WingmenSendAway? 7FCE8750), "other"
struct WingStatus {
    int slot = 0;
    u32 handle = kNone, cls = 0;
    bool alive = false;
    float health = 0;
    int order = -1;
    int formation = 0;  // its formation's number while that has an order of its own (multiple orders), else 0
    const char* doing = "other";
};
std::vector<WingStatus> s_status;
// the total: the wingmen places (slot 1, 2, extras 3-9) that had a living wingman this mission. By place, not
// handle: a ship swap makes the game's two again with new handles, which must not count as two more (
// 2026-12-02: "4/6" after a swap)
bool s_seen[kSlots] = {};
bool s_dismissed = false;    // manager +0x11: the d-pad "leave" order was given (the menu stays closed)
constexpr int kOrderFollow = 1, kOrderLeave = 4;

void statusFrame(Ctx& c, bool inMission) {
    s_status.clear();
    if (!inMission || !craftNow()) {
        std::fill(std::begin(s_seen), std::end(s_seen), false);
        s_dismissed = false;
        return;
    }
    s_dismissed = pk8(kWingmen + 0x11) != 0;
    for (int i = 0; i < kSlots; i++) {
        const u32 h = ::rt::wingext::handleAt(i);
        const u32 w = wingmanObject(c, i);
        if (!w) continue;
        WingStatus st;
        st.slot = i + 1, st.handle = h, st.cls = track::objectClass(w);
        st.health = health(w), st.alive = st.health > 0;
        st.order = wingmanOrder(w);
        const Defend* dp = nullptr;
        for (const Squad& q : s_squads)
            if (std::find(q.wing.begin(), q.wing.end(), h) != q.wing.end()) {
                st.formation = q.number;
                if (q.defend) dp = &q.d;
            }
        if (!st.formation && s_def.on) dp = &s_def;
        st.doing = st.order == kOrderAttack ? "attack"
                   : st.order == kOrderFollow ? (dp ? "defend" : "follow")
                   : st.order == kOrderLeave  ? "leave"
                                              : "other";
        if (st.alive) s_seen[i] = true;
        s_status.push_back(st);
    }
}

void hudFrame(Ctx& c, bool inMission, double dt) {
    const u32 presses = hd::s_presses.exchange(0);
    bool lock;
    u32 handle;
    {
        std::lock_guard lk(hd::s_mu);
        lock = hd::s_hud.lock;
        handle = hd::s_hud.handle;
    }
    if (!inMission || !craftNow()) {
        if (lock) unlock();
        return;
    }
    if (lock) {
        u32 obj;
        {
            obj = ::rt::control::guestCall(c, gfn::HandleToObject, handle);
        }
        if (!guestPtr(obj) || health(obj) <= 0.f) {
            unlock();  // (gone: the prompt is cancelled)
        } else {
            float p[3];
            centreOf(obj, p);
            const bool ok = std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
            std::lock_guard lk(hd::s_mu);
            if (ok) std::copy(p, p + 3, hd::s_hud.pos);
            hd::s_hud.posValid = ok;
            if (hd::s_hud.progress < 1.f) {
                hd::s_hud.progress = float(std::min(1.0, hd::s_hud.progress + (s_lockTime > 0 ? dt / s_lockTime : 1.0)));
                if (hd::s_hud.progress >= 1.f) hd::s_hud.lockedAt = hd::realNow();
            }
        }
    }
    if (!presses) return;
    u32 dir = 0;
    bool open = false, disabled = false, hasRow = false;
    {
        std::lock_guard lk(hd::s_mu);
        open = hd::s_hud.prompt;
        for (const u32 d : {hd::kUp, hd::kDown, hd::kLeft, hd::kRight}) {
            if (!(presses & d)) continue;
            dir = d;
            break;
        }
        for (const hd::Row& r : hd::s_hud.rows)
            if (r.dir == dir) hasRow = true, disabled = r.disabled;
        if (open && hasRow && !disabled) hd::s_hud.chosen = dir, hd::s_hud.chosenAt = hd::realNow();
    }
    if (!open || !dir) return;
    if (!hasRow) return closePrompt(true);
    if (disabled) return;
    Callback sel = s_onSelect;
    closePrompt(false);
    if (sel) call(sel, std::string(hd::dirName(dir)));
}

}  // namespace

bool followPlayer(Ctx& c) { return defendFollow(c); }

void reset() {
    s_onSelect = {}, s_onCancel = {};
    {
        std::lock_guard lk(hd::s_mu);
        hd::s_hud = hd::Hud{};
    }
    hd::s_capture = false;
}

void bind(sol::state& lua) {
    sol::table world = ::rt::lua::apiTable(lua.lua_state(), "world");  // (lua_player.cpp adds world.damage before)

    // world.pick([{ range = 2500, cone = 5, enemies_first = true, enemies_only = false, crafts_only = false,
    //               only_classes = { ... }, skip_classes = { ... } }]) -> handle or nil
    world["pick"] = [](sol::this_state ts, sol::optional<sol::table> opts) -> sol::object {
        double range = kDefaultRange, cone = kDefaultCone;
        Filter f;
        if (opts) {
            range = std::clamp(opts->get_or("range", range), 10.0, 100000.0);
            cone = std::clamp(opts->get_or("cone", cone), 0.5, 45.0);
            f.enemiesFirst = opts->get_or("enemies_first", f.enemiesFirst);
            f.enemiesOnly = opts->get_or("enemies_only", f.enemiesOnly);
            f.craftsOnly = opts->get_or("crafts_only", f.craftsOnly);
            auto classes = [&](const char* key, std::vector<u32>& out) {
                sol::object v = (*opts)[key];
                if (!v.is<sol::table>()) return;
                for (auto& kv : v.as<sol::table>())
                    if (kv.second.is<double>() && out.size() < 256) out.push_back(u32(kv.second.as<double>()));
            };
            classes("only_classes", f.only);
            classes("skip_classes", f.skip);
        }
        const Pick p = pick(range, cone, f);
        if (!p.obj) return nilOf(ts);
        return sol::make_object(ts, double(p.handle));
    };

    // world.objects([{ x, y, z, range, only_classes, skip_classes, max = 64, crafts = true }]) -> { handle, ... }: the
    // living objects (health above 0) whose bound sphere comes within range of the point (default: your craft; with
    // neither, everywhere), nearest first. Not your craft. damage_fx mod (2026-12-09)
    world["objects"] = [](sol::this_state ts, sol::optional<sol::table> opts) -> sol::object {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        const u32 craft = craftNow();
        double at[3] = {0, 0, 0}, range = -1;
        bool haveAt = false, crafts = true;
        size_t maxN = 64;
        Filter f;
        float me[3];
        if (craft && readVec(craft + 0xA8, me)) at[0] = me[0], at[1] = me[1], at[2] = me[2], haveAt = true;
        if (opts) {
            const sol::optional<double> x = (*opts)["x"], y = (*opts)["y"], z = (*opts)["z"];
            if (x && y && z) at[0] = *x, at[1] = *y, at[2] = *z, haveAt = true;
            range = opts->get_or("range", range);
            maxN = size_t(std::clamp(opts->get_or("max", 64.0), 1.0, 512.0));
            crafts = opts->get_or("crafts", true);
            auto classes = [&](const char* key, std::vector<u32>& v) {
                sol::object o = (*opts)[key];
                if (!o.is<sol::table>()) return;
                for (auto& kv : o.as<sol::table>())
                    if (kv.second.is<double>() && v.size() < 256) v.push_back(u32(kv.second.as<double>()));
            };
            classes("only_classes", f.only);
            classes("skip_classes", f.skip);
        }
        std::vector<std::pair<double, u32>> found;
        for (const track::ObjectInfo& o : track::trackedObjects()) {
            if (!guestPtr(o.ptr) || o.ptr == craft || health(o.ptr) <= 0.f) continue;
            if (!crafts && o.craft) continue;
            const u32 h = handleOf(o.ptr);
            if (h == kNone) continue;
            if (!f.only.empty() || !f.skip.empty()) {
                const u32 cls = o.cls ? o.cls : track::objectClass(o.ptr);
                if (!f.only.empty() && std::find(f.only.begin(), f.only.end(), cls) == f.only.end()) continue;
                if (std::find(f.skip.begin(), f.skip.end(), cls) != f.skip.end()) continue;
            }
            double d = 0;
            if (haveAt) {
                float c[3];
                const float r = centreOf(o.ptr, c);
                const double v[3] = {c[0] - at[0], c[1] - at[1], c[2] - at[2]};
                d = std::max(0.0, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) - r);
                if (!std::isfinite(d) || (range >= 0 && d > range)) continue;
            }
            found.emplace_back(d, h);
        }
        std::sort(found.begin(), found.end());
        for (size_t i = 0; i < found.size() && i < maxN; i++) out[i + 1] = double(found[i].second);
        return out;
    };

    // world.to_world(handle, ox, oy, oz) -> x, y, z: a point given in the object's own axes (right, up, forward from its
    // origin, as fx.emitter's offset) in the world now; world.to_local(handle, x, y, z) -> ox, oy, oz: the other way.
    // nil when it is gone. damage_fx mod (2026-12-09)
    auto pose = [](double hd, double rows[3][3], double pos[3]) {
        const u32 obj = objectOf(u32(int64_t(hd)));
        if (!obj) return false;
        for (u32 r = 0; r < 3; r++)
            for (u32 k = 0; k < 3; k++) rows[r][k] = pkf(obj + 0x84 + 0xC * r + 4 * k);
        for (u32 k = 0; k < 3; k++) pos[k] = pkf(obj + 0xA8 + 4 * k);
        for (u32 k = 0; k < 3; k++)
            if (!std::isfinite(pos[k]) || !std::isfinite(rows[0][k]) || !std::isfinite(rows[1][k]) || !std::isfinite(rows[2][k])) return false;
        return true;
    };
    world["to_world"] = [pose](sol::this_state ts, double hd, double ox, double oy, double oz) -> std::tuple<sol::object, sol::object, sol::object> {
        double rows[3][3], pos[3];
        if (!pose(hd, rows, pos)) return {nilOf(ts), nilOf(ts), nilOf(ts)};
        double w[3];
        for (int k = 0; k < 3; k++) w[k] = pos[k] + ox * rows[0][k] + oy * rows[1][k] + oz * rows[2][k];
        return {sol::make_object(ts, w[0]), sol::make_object(ts, w[1]), sol::make_object(ts, w[2])};
    };
    world["to_local"] = [pose](sol::this_state ts, double hd, double x, double y, double z) -> std::tuple<sol::object, sol::object, sol::object> {
        double rows[3][3], pos[3];
        if (!pose(hd, rows, pos)) return {nilOf(ts), nilOf(ts), nilOf(ts)};
        const double d[3] = {x - pos[0], y - pos[1], z - pos[2]};
        double o[3];
        for (int r = 0; r < 3; r++) {
            const double n2 = rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2];
            o[r] = n2 > 1e-9 ? (d[0] * rows[r][0] + d[1] * rows[r][1] + d[2] * rows[r][2]) / n2 : 0.0;
        }
        return {sol::make_object(ts, o[0]), sol::make_object(ts, o[1]), sol::make_object(ts, o[2])};
    };

    // world.info(handle) -> { handle, name, class, team, enemy, craft, health, down, x, y, z, distance, cx, cy, cz, radius, hidden }
    // or nil (cx..radius: its bound sphere, radius 0 when unknown)
    world["info"] = [](sol::this_state ts, double hd) -> sol::object {
        // (no craft needed: a custom level in edit mode has none, and the Hangar frames its spawned ships with this;
        // only `enemy` and `distance` need your craft. 2026-12-02: walkers and capital ships showed nothing)
        const u32 craft = craftNow();
        std::string name;
        const u32 obj = objectOf(u32(int64_t(hd)), &name);
        if (!obj) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        t["handle"] = hd;
        t["name"] = name;
        t["class"] = int(track::objectClass(obj));
        t["team"] = int(pk32(obj + 8));
        t["enemy"] = craft ? isEnemy(obj, craft) : false;
        t["craft"] = track::isCraft(obj);
        t["health"] = double(health(obj));
        // (out of the fight: destroyed, or an AT-AT that has fallen, which keeps its fallen health until its head is shot)
        t["down"] = health(obj) <= 0 || ::rt::atat::fallen(obj);
        t["hidden"] = (pk32(obj + 0x78) & 0xFFFFu) != 0;  // (API 2.5: +0x7A, a mission script disabled / hid it)
        float c[3];
        const float r = centreOf(obj, c);
        t["radius"] = double(r);
        t["cx"] = double(c[0]), t["cy"] = double(c[1]), t["cz"] = double(c[2]);
        float p[3], me[3];
        if (readVec(obj + 0xA8, p)) {
            t["x"] = double(p[0]), t["y"] = double(p[1]), t["z"] = double(p[2]);
            if (craft && readVec(craft + 0xA8, me)) {
                const float d[3] = {p[0] - me[0], p[1] - me[1], p[2] - me[2]};
                t["distance"] = double(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            }
        }
        return t;
    };

    sol::object wo = lua["wingmen"];
    sol::table wingmen = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("wingmen");

    // wingmen.attack(handle [, { any = false }]) -> true, or false and why. The order is given at the next frame.
    wingmen["attack"] = [](double hd, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "not in a mission"};
        if (::rt::wingext::all().empty()) return {false, "no wingmen"};
        std::string name;
        const u32 h = u32(int64_t(hd));
        const u32 obj = objectOf(h, &name);
        if (!obj || health(obj) <= 0.f) return {false, "no such target"};
        if (isWingman(h) || obj == craft) return {false, "that is one of yours"};
        const bool any = opts && opts->get_or("any", false);
        if (!any && !isEnemy(obj, craft)) return {false, "not an enemy"};
        Request r{Request::Attack, h, name, modNow(), opts && opts->get_or("voice", false)};
        if (opts) formationOpts(*opts, r);
        queue(std::move(r));
        return {true, ""};
    };
    // wingmen.form_up() -> true, or false and why
    // wingmen.set_page("right" | "left", { label = "ties" | "guns" | "atst" | "atpt" | "attack", classes = {...},
    //   not_classes = {...}, enemies = true }) / wingmen.set_page(side, nil): a d-pad page of the wingman menu that sends
    // the wingmen after every living object of those classes (none given with enemies = true: any class), minus
    // not_classes; enemies = true keeps only the player's enemies (team +8). Replaces the level's own page on that
    // side; nil turns the side off. For this mission.
    wingmen["set_page"] = [](const std::string& side, sol::optional<sol::table> t) -> std::tuple<bool, std::string> {
        const int i = side == "right" ? 0 : side == "left" ? 1 : -1;
        if (i < 0) return {false, "side is \"right\" or \"left\""};
        if (!s_inMission) return {false, "not in a mission"};
        Page pg;
        if (t) {
            static const std::pair<const char*, u32> kLabels[] = {{"ties", 8}, {"guns", 9}, {"atst", 10}, {"atpt", 11}, {"attack", 2}};
            const std::string label = t->get_or<std::string>("label", "attack");
            bool known = false;
            for (const auto& [name, id] : kLabels)
                if (label == name) pg.label = id, known = true;
            if (!known) return {false, "label is \"ties\", \"guns\", \"atst\", \"atpt\" or \"attack\""};
            if (const sol::optional<sol::table> cl = (*t)["classes"]; cl)
                for (auto& kv : *cl)
                    if (kv.second.is<double>() && pg.classes.size() < 64) pg.classes.push_back(u32(kv.second.as<double>()));
            if (const sol::optional<sol::table> cl = (*t)["not_classes"]; cl)
                for (auto& kv : *cl)
                    if (kv.second.is<double>() && pg.notClasses.size() < 64) pg.notClasses.push_back(u32(kv.second.as<double>()));
            pg.enemies = t->get_or("enemies", false);
            if (pg.classes.empty() && !pg.enemies) return {false, "classes = { class, ... } or enemies = true is needed"};
            pg.on = true;
        }
        s_pages[i] = std::move(pg);
        s_pagesSet = true;
        return {true, ""};
    };
    // wingmen.get_page("right" | "left") -> { label, classes, not_classes, enemies } set by set_page this mission, or nil
    wingmen["get_page"] = [](const std::string& side, sol::this_state ts) -> sol::object {
        const int i = side == "right" ? 0 : side == "left" ? 1 : -1;
        if (i < 0 || !s_pagesSet || !s_pages[i].on) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        const Page& pg = s_pages[i];
        static const std::pair<const char*, u32> kLabels[] = {{"ties", 8}, {"guns", 9}, {"atst", 10}, {"atpt", 11}, {"attack", 2}};
        sol::table t = lua.create_table();
        for (const auto& [name, id] : kLabels)
            if (pg.label == id) t["label"] = name;
        sol::table cl = lua.create_table(), ncl = lua.create_table();
        for (size_t k = 0; k < pg.classes.size(); k++) cl[k + 1] = pg.classes[k];
        for (size_t k = 0; k < pg.notClasses.size(); k++) ncl[k + 1] = pg.notClasses[k];
        t["classes"] = cl;
        t["not_classes"] = ncl;
        t["enemies"] = pg.enemies;
        return t;
    };
    // wingmen.set_order_voices({ ask = id, form_up = {order, reply}, right = {...}, leave = {...}, left = {...} }) /
    // wingmen.set_order_voices(nil): the voice ids (as voice.play) the d-pad menu plays: `ask` when it opens, then the
    // player's order and the wingman's reply for each pick (0 or missing: none). Replaces the level's own set; nil gives
    // the level's back (from the next mission). For this mission.
    wingmen["set_order_voices"] = [](sol::optional<sol::table> t) -> std::tuple<bool, std::string> {
        if (!s_inMission) return {false, "not in a mission"};
        OrderVoices v;
        if (t) {
            const auto id = [](const sol::object& o) { return o.is<double>() && o.as<double>() >= 1 ? s32(o.as<double>()) : -1; };
            v.ask = id((*t)["ask"].get<sol::object>());
            static const char* kLines[] = {"form_up", "right", "leave", "left"};
            for (int i = 0; i < 4; i++)
                if (const sol::optional<sol::table> l = (*t)[kLines[i]]; l) v.order[i] = id((*l)[1].get<sol::object>()), v.reply[i] = id((*l)[2].get<sol::object>());
            v.on = true;
        }
        s_orderVoices = v;
        return {true, ""};
    };
    // wingmen.get_order_voices() -> the table set_order_voices was given (ids, 0 none) this mission, or nil
    wingmen["get_order_voices"] = [](sol::this_state ts) -> sol::object {
        if (!s_orderVoices.on) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        const auto id = [](s32 v) { return v > 0 ? v : 0; };
        sol::table t = lua.create_table();
        t["ask"] = id(s_orderVoices.ask);
        static const char* kLines[] = {"form_up", "right", "leave", "left"};
        for (int i = 0; i < 4; i++) t[kLines[i]] = lua.create_table_with(1, id(s_orderVoices.order[i]), 2, id(s_orderVoices.reply[i]));
        return t;
    };
    wingmen["form_up"] = [](sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        if (!craftNow()) return {false, "not in a mission"};
        if (::rt::wingext::all().empty()) return {false, "no wingmen"};
        queue({Request::FormUp, kNone, "", modNow(), opts && opts->get_or("voice", false)});
        return {true, ""};
    };
    // wingmen.send_away() -> true, or false and why: the d-pad "leave" order (they fly away for good)
    wingmen["send_away"] = []() -> std::tuple<bool, std::string> {
        if (!craftNow()) return {false, "not in a mission"};
        if (::rt::wingext::all().empty()) return {false, "no wingmen"};
        queue({Request::SendAway, kNone, "", modNow()});
        return {true, ""};
    };
    // wingmen.defend(handle [, { radius, height = 40, speed, chase = true, engage, leash, any = false }]) -> true, or
    // false and why: both wingmen circle that object (radius default: from its size, 200-1500), and chase enemies that
    // come within `engage` of it (default max(800, 3 x radius)) until they are past `leash` (default 1.6 x engage).
    // Not on enemies unless any = true.
    wingmen["defend"] = [](double hd, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "not in a mission"};
        if (::rt::wingext::all().empty()) return {false, "no wingmen"};
        std::string name;
        const u32 h = u32(int64_t(hd));
        const u32 obj = objectOf(h, &name);
        if (!obj || health(obj) <= 0.f) return {false, "no such object"};
        if (isWingman(h)) return {false, "that is one of your wingmen"};
        const bool any = opts && opts->get_or("any", false);
        if (!any && isEnemy(obj, craft)) return {false, "that is an enemy"};
        Request r{Request::Defend, h, name, modNow()};
        if (opts) {
            r.radius = float(std::clamp(opts->get_or("radius", 0.0), 0.0, 5000.0));
            r.height = float(std::clamp(opts->get_or("height", 40.0), -500.0, 2000.0));
            r.speed = float(std::clamp(opts->get_or("speed", 0.0), 0.0, 2000.0));
            r.chase = opts->get_or("chase", true);
            r.engage = float(std::clamp(opts->get_or("engage", 0.0), 0.0, 20000.0));
            r.leash = float(std::clamp(opts->get_or("leash", 0.0), 0.0, 30000.0));
            formationOpts(*opts, r);
        } else {
            r.height = 40.f;
        }
        queue(std::move(r));
        return {true, ""};
    };
    // wingmen.defending() -> the handle they defend, or nil
    wingmen["defending"] = [](sol::this_state ts) -> sol::object {
        if (!s_def.on) return nilOf(ts);
        return sol::make_object(ts, double(s_def.anchor));  // (wingmen.target() while they chase an enemy near it: no)
    };
    // wingmen.target() -> the handle a mod's attack is on, or nil
    wingmen["target"] = [](sol::this_state ts) -> sol::object {
        if (s_target == kNone) return nilOf(ts);
        return sol::make_object(ts, double(s_target));
    };
    // wingmen.status() -> { alive = 2, total = 2, dismissed = false, wingmen = { {slot, handle, class, alive, health,
    // order, doing = "attack" / "defend" / "follow" / "leave" / "other"}, ... } }, nil outside a mission.
    // total: the wingmen this mission has had (a dead one still counts); dismissed: the d-pad "leave" order was given.
    wingmen["status"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table(), list = lv.create_table();
        int alive = 0, n = 0;
        for (const WingStatus& st : s_status) {
            sol::table e = lv.create_table();
            e["slot"] = st.slot;
            e["handle"] = double(st.handle);
            e["class"] = int(st.cls);
            e["alive"] = st.alive;
            e["health"] = double(st.health);
            e["order"] = st.order;
            e["formation"] = st.formation;
            e["doing"] = st.doing;
            list[++n] = e;
            alive += st.alive;
        }
        t["alive"] = alive;
        t["total"] = std::max(int(std::count(std::begin(s_seen), std::end(s_seen), true)), alive);
        t["dismissed"] = s_dismissed;
        t["wingmen"] = list;
        return t;
    };

    // input.mouse_held("middle") -> true while that mouse button is held and the mouse flies the craft (left and
    // right are pad buttons, A and B by default: not given)
    {
        sol::object io = lua["input"];
        sol::table input = io.is<sol::table>() ? io.as<sol::table>() : lua.create_named_table("input");
        input["mouse_held"] = [](const std::string& b) {
            if (b != "middle") throw sol::error("input.mouse_held: only \"middle\"");
            return mouse::middleHeld();
        };
    }

    // input.pad_held(button) -> true while the game's controller (port 1) has that button down, from any source
    // (controller, keyboard, mouse buttons). Buttons: a b x y z l r start up down left right
    {
        sol::object io = lua["input"];
        sol::table input = io.is<sol::table>() ? io.as<sol::table>() : lua.create_named_table("input");
        input["pad_held"] = [](const std::string& b) {
            static const std::pair<const char*, u32> kButtons[] = {
                {"a", 0x0100}, {"b", 0x0200}, {"x", 0x0400}, {"y", 0x0800}, {"start", 0x1000}, {"z", 0x0010}, {"r", 0x0020},
                {"l", 0x0040}, {"up", 0x0008}, {"down", 0x0004}, {"left", 0x0001}, {"right", 0x0002}};
            for (const auto& [name, bit] : kButtons)
                if (b == name) return (hd::s_padHeld.load() & bit) != 0;
            throw sol::error("input.pad_held: a button is a b x y z l r start up down left right (not \"" + b + "\")");
        };
    }

    // (the hud table is shared with lua_hud.cpp hud.panel: made by whichever binds first)
    sol::table hud = lua["hud"].get_type() == sol::type::table ? lua["hud"].get<sol::table>() : lua.create_named_table("hud");
    // hud.lock(handle [, { time = 0.6 }]) -> true, or false and why: the lock icon closes in on the object
    hud["lock"] = [](double h, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        if (!craftNow()) return {false, "not in a mission"};
        const u32 handle = u32(int64_t(h));
        if (!objectOf(handle)) return {false, "no such object"};
        double t = 0.6;
        if (opts) t = std::clamp(opts->get_or("time", t), 0.0, 10.0);
        bool same;
        {
            std::lock_guard lk(hd::s_mu);
            same = hd::s_hud.lock && hd::s_hud.handle == handle;
        }
        if (same) {
            std::lock_guard lk(hd::s_mu);
            hd::s_hud.green = opts && opts->get_or<std::string>("color", "red") == "green";
            return {true, ""};
        }
        closePrompt(true);
        s_lockTime = t;
        std::lock_guard lk(hd::s_mu);
        hd::s_hud.lock = true, hd::s_hud.handle = handle, hd::s_hud.posValid = false;
        hd::s_hud.green = opts && opts->get_or<std::string>("color", "red") == "green";
        hd::s_hud.progress = t > 0 ? 0.f : 1.f;
        hd::s_hud.lockedAt = t > 0 ? -1 : hd::realNow();
        return {true, ""};
    };
    // sfx.play(id [, volume 0-127 [, group]]) (API 2.0: hud.sound and the menus' sfx.play are one): a game sound.
    // In a mission it goes through the mission's queue (8 a frame, at the next frame, the game's SfxPlay; only sounds
    // the level has loaded: the ones the game itself plays in missions, others can crash; no player craft needed,
    // 2026-12-07). A group (a name) lets sfx.stop(group) stop it. Out of a mission it is the menus' queue
    // (lua_menu.cpp; the group is not used there).
    {
        sol::table sfx = lua["sfx"];
        sol::function menuPlay = sfx["play"];
        sfx["play"] = [menuPlay](int id, sol::optional<int> volume, sol::optional<std::string> group) {
            if (!s_inMission.load()) {
                if (volume) menuPlay(id, *volume);
                else menuPlay(id);
                return;
            }
            if (id <= 0 || id >= r2const::kSoundCount)
                throw sol::error("sfx.play: a sound in a mission is 1-" + std::to_string(r2const::kSoundCount - 1) + " (0 is empty)");
            std::lock_guard lk(s_mu);
            if (s_sounds.size() < 8) s_sounds.push_back({u32(id), u32(std::clamp(volume.value_or(0x40), 0, 0x7F)), group.value_or("")});
        };
        // sfx.stop(group): stops the sounds sfx.play started with that group (at the next frame)
        sfx["stop"] = [](const std::string& group) {
            std::lock_guard lk(s_mu);
            if (!group.empty() && s_soundStops.size() < 32) s_soundStops.push_back(group);
        };
    }
    // voice.play_order(id): a voice line by its script id (voice-all.txt / VOICE-LINES.md), queued as a wingman order line
    // (category 5) at the next frame. The voice bank holds every level's lines.
    ::rt::lua::apiTable(hud.lua_state(), "voice")["play_order"] = [](int id) {
        if (id <= 0 || id > 11841) throw sol::error("voice.play_order: a voice line is 1-11841");
        if (!craftNow()) return;
        std::lock_guard lk(s_mu);
        if (s_voices.size() < 4) s_voices.push_back(u32(id));
    };
    // hud.unlock(): the icon goes (and an open prompt is cancelled)
    hud["unlock"] = []() { unlock(); };
    // hud.lock_state() -> "locking" | "locked", handle; nil when nothing is locked
    hud["lock_state"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::lock_guard lk(hd::s_mu);
        if (!hd::s_hud.lock) return {nilOf(ts), nilOf(ts)};
        return {sol::make_object(ts, hd::s_hud.progress >= 1.f ? "locked" : "locking"),
                sol::make_object(ts, double(hd::s_hud.handle))};
    };
    // hud.prompt({ rows = { { dpad = "up", text = "ATTACK" [, disabled = true] }, ... },
    //              on_select = function(dir) end, on_cancel = function() end }) -> true, or false and why
    hud["prompt"] = [](sol::table def) -> std::tuple<bool, std::string> {
        if (!craftNow()) return {false, "not in a mission"};
        std::vector<hd::Row> rows;
        sol::object ro = def["rows"];
        if (!ro.is<sol::table>()) throw sol::error("hud.prompt: rows must be a list");
        for (auto& kv : ro.as<sol::table>()) {
            if (!kv.second.is<sol::table>()) continue;
            sol::table r = kv.second.as<sol::table>();
            hd::Row row;
            row.dir = hd::dirOf(r.get_or<std::string>("dpad", ""));
            if (!row.dir) throw sol::error("hud.prompt: a row's dpad must be up, down, left or right");
            row.text = upper(r.get_or<std::string>("text", ""));
            if (row.text.size() > 24) row.text.resize(24);
            row.disabled = r.get_or("disabled", false);
            for (const hd::Row& o : rows)
                if (o.dir == row.dir) throw sol::error("hud.prompt: two rows on one direction");
            rows.push_back(std::move(row));
        }
        if (rows.empty()) throw sol::error("hud.prompt: no rows");
        closePrompt(true);
        sol::object sel = def["on_select"], can = def["on_cancel"];
        s_onSelect = sel.is<sol::protected_function>() ? makeCallback(sel.as<sol::protected_function>()) : Callback{};
        s_onCancel = can.is<sol::protected_function>() ? makeCallback(can.as<sol::protected_function>()) : Callback{};
        s_promptMod = currentMod();
        {
            std::lock_guard lk(hd::s_mu);
            hd::s_hud.prompt = true;
            hd::s_hud.rows = std::move(rows);
            hd::s_hud.chosen = 0;
        }
        hd::s_presses = 0;
        hd::s_capture = true;
        return {true, ""};
    };
    // hud.close_prompt(): closes it without running on_cancel
    hud["close_prompt"] = []() {
        s_onCancel = {};
        closePrompt(false);
    };
    hud["is_prompt_open"] = []() {
        std::lock_guard lk(hd::s_mu);
        return hd::s_hud.prompt;
    };
}

void frame(Ctx& c, bool inMission, double dt) {
    s_inMission = inMission;
    std::vector<Request> reqs;
    std::vector<Sound> sounds;
    std::vector<std::string> stops;
    {
        std::lock_guard lk(s_mu);
        reqs.swap(s_requests);
        sounds.swap(s_sounds);
        stops.swap(s_soundStops);
    }
    if (!inMission) s_groupSounds.clear();
    else {
        for (const std::string& grp : stops) {
            const auto it = s_groupSounds.find(grp);
            if (it == s_groupSounds.end()) continue;
            for (const u32 h : it->second) ::rt::control::guestCall(c, SfxLoopStop, h);
            s_groupSounds.erase(it);
        }
        for (const Sound& s : sounds) {
            const u32 h = ::rt::control::guestCall(c, gfn::SfxPlay, s.id, s.volume);
            if (s.group.empty() || h == 0xFFFFFFFFu) continue;
            std::vector<u32>& hs = s_groupSounds[s.group];
            hs.push_back(h);
            if (hs.size() > kGroupSoundsMax) hs.erase(hs.begin());
        }
    }
    if (s_promptMod >= 0 && modFailed(s_promptMod)) {  // (its mod failed: no callbacks into it)
        s_onSelect = {}, s_onCancel = {}, s_promptMod = -1;
        closePrompt(false);
    }
    if (!inMission) {
        for (Page& pg : s_pages) pg = Page{};
        s_pagesSet = false;
        s_orderVoices = OrderVoices{};
    } else applyPages(), applyOrderVoices(), holdPrompt();
    hudFrame(c, inMission, dt);
    statusFrame(c, inMission);
    if (!inMission || !craftNow()) {
        s_target = kNone;
        s_targetName.clear();
        if (s_def.on) releaseDefend("the mission ended");
        if (!s_squads.empty()) releaseSquads(nullptr, "the mission ended");
        s_nextSquad = 0;
        return;
    }
    for (const Request& r : reqs) {
        if (r.formation != 0 && r.kind != Request::FormUp) doSquad(c, r);
        else if (r.kind == Request::Attack) doAttack(c, r);
        else if (r.kind == Request::Defend) doDefend(c, r);
        else if (r.kind == Request::SendAway) doSendAway(c, r.mod.c_str());
        else doFormUp(c, r.mod.c_str(), r.voice);
    }
    if (hudui::cutscene()) s_afterScene = kAfterScene;
    watchTarget(c, dt);
    watchDefend(c, dt);
    watchSquads(c, dt);
    if (!hudui::cutscene() && s_afterScene > 0) s_afterScene -= std::max(dt, 1.0 / 60.0);
    std::vector<u32> voices;
    {
        std::lock_guard lk(s_mu);
        voices.swap(s_voices);
    }
    for (const u32 id : voices) {  // (VoiceEnqueue(entry = id - 1, 0x40, category 5: wingman orders), as WingmanOrderVoice?)
        ::rt::control::guestCall(c, gfn::VoiceEnqueue, id - 1, 0x40, 5);
    }
}

// WingmanTagTargetGroups? 7FCD170C (hud r3, attack r4, which r5) for a page of ours: our tags, r3 = any tagged
bool tagTargetGroups(Ctx& c) {
    const u32 attack = c.r[4], which = c.r[5];
    if (attack != 1 || which > 1 || !s_pages[which].on) return false;
    int n = 0;
    {
        n = tagPage(c, s_pages[which]);
    }
    lua::log("wingmen: d-pad page %s: %d target(s)", which == 0 ? "right" : "left", n);
    c.r[3] = n > 0 ? 1 : 0;
    return true;
}

u32 objectOfHandle(u32 h) { return resolveHandle(h); }

}  // namespace lua::wingcmd

// --- render thread / input poll ----------------------------------------------------------------------------
namespace wingcmd {
namespace hd = detail;

namespace {
constexpr ImU32 kRedLock = IM_COL32(232, 78, 78, 255);    // the torpedo lock's red (the screenshot)
constexpr ImU32 kGreenLock = IM_COL32(90, 220, 120, 255);  // a friendly lock (defend)
constexpr ImU32 kShade = IM_COL32(0, 0, 0, 90);
ImU32 withAlpha(ImU32 c, float a) {
    const int al = std::clamp(int(a * 255.f), 0, 255);
    return (c & 0x00FFFFFFu) | (u32(al) << IM_COL32_A_SHIFT);
}
float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// one arrowhead pointing at the centre from direction (dx, dy): its tip `tip` px out, a notched base
void arrowhead(ImDrawList* dl, ImVec2 c, float dx, float dy, float tip, float len, float half, ImU32 col) {
    const float px = -dy, py = dx;  // (across)
    const ImVec2 t(c.x + dx * tip, c.y + dy * tip);
    const ImVec2 b1(c.x + dx * (tip + len) + px * half, c.y + dy * (tip + len) + py * half);
    const ImVec2 b2(c.x + dx * (tip + len) - px * half, c.y + dy * (tip + len) - py * half);
    const ImVec2 n(c.x + dx * (tip + len * 0.62f), c.y + dy * (tip + len * 0.62f));  // the notch
    dl->AddTriangleFilled(t, b1, n, col);
    dl->AddTriangleFilled(t, n, b2, col);
}
}  // namespace

void draw(ImDrawList* dl, float ui) {
    hd::Hud h;
    {
        std::lock_guard lk(hd::s_mu);
        if (!hd::s_hud.lock && !hd::s_hud.prompt) return;
        h = hd::s_hud;
    }
    if (!hudui::shown()) return;  // (the player's HUD is hidden: a cutscene, dying, out of bounds, paused, ...)
    const float hudA = hudui::fade();
    if (hudA <= 0.01f) return;
    mouse::View v;
    if (!mouse::view(v) || !v.valid || !h.posValid) return;
    const ImU32 kRed = h.green ? kGreenLock : kRedLock;
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
    const float pw = v.aspect > 0.3f ? std::min(W, H * v.aspect) : W, ph = v.aspect > 0.3f ? pw / v.aspect : H;
    const float d[3] = {h.pos[0] - v.eye[0], h.pos[1] - v.eye[1], h.pos[2] - v.eye[2]};
    const float cam[3] = {dot3(d, v.right), dot3(d, v.up), dot3(d, v.back)};
    float clip[4];
    for (int r = 0; r < 4; r++) clip[r] = v.proj[r * 4] * cam[0] + v.proj[r * 4 + 1] * cam[1] + v.proj[r * 4 + 2] * cam[2] + v.proj[r * 4 + 3];
    if (clip[3] <= 0.f) return;  // (behind the camera)
    const ImVec2 c((W - pw) * 0.5f + (clip[0] / clip[3] * 0.5f + 0.5f) * pw, (H - ph) * 0.5f + (0.5f - clip[1] / clip[3] * 0.5f) * ph);
    const double now = hd::realNow();

    // the lock icon
    const float p = std::clamp(h.progress, 0.f, 1.f);
    const bool locked = p >= 1.f;
    const float R = 20.f * ui;
    float pulse = 0.f;
    if (locked && h.lockedAt >= 0) pulse = float(std::max(0.0, 1.0 - (now - h.lockedAt) / 0.35));
    const float ringA = locked ? 0.78f : 0.30f + 0.35f * p;
    const float ringW = (locked ? 3.2f : 2.0f) * ui;
    const float ringR = R * (1.f + 0.25f * pulse);
    dl->AddCircle(c, ringR, withAlpha(kShade, 0.5f * hudA), 32, ringW + 2.f * ui);
    dl->AddCircle(c, ringR, withAlpha(kRed, ringA * hudA), 32, ringW);
    const float ease = 1.f - (1.f - p) * (1.f - p);           // (fast, then settling)
    const float tip = R + 2.f * ui + (1.f - ease) * 46.f * ui;  // far out, sliding in to the ring
    const float len = 15.f * ui, half = 9.f * ui;
    const float arrowA = locked ? 0.80f : 0.35f + 0.45f * p;
    const float dirs[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
    for (const auto& dd : dirs) arrowhead(dl, c, dd[0], dd[1], tip, len, half, withAlpha(kRed, arrowA * hudA));

    // the prompt: rows beside the icon, d-pad arrow + text
    if (!h.prompt || h.rows.empty()) return;
    ImFont* font = ImGui::GetFont();
    const float fs = 15.f * ui, rowH = 21.f * ui, pad = 7.f * ui, arrowW = 16.f * ui;
    float textW = 0;
    for (const hd::Row& r : h.rows) textW = std::max(textW, font->CalcTextSizeA(fs, 1e9f, 0.f, r.text.c_str()).x);
    const float boxW = pad * 2 + arrowW + 6.f * ui + textW, boxH = pad * 2 + rowH * float(h.rows.size());
    float x = c.x + R + 46.f * ui, y = c.y - boxH * 0.5f;
    if (x + boxW > W - 8.f * ui) x = c.x - R - 46.f * ui - boxW;  // (no room on the right: the left)
    y = std::clamp(y, 8.f * ui, std::max(8.f * ui, H - boxH - 8.f * ui));
    const ImVec2 a(x, y), b(x + boxW, y + boxH);
    dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, int(150 * hudA)), 3.f * ui);
    dl->AddRect(a, b, withAlpha(kRed, 0.85f * hudA), 3.f * ui, 0, 1.5f * ui);
    dl->AddLine(ImVec2(c.x + (x > c.x ? R : -R), c.y), ImVec2(x > c.x ? a.x : b.x, c.y), withAlpha(kRed, 0.45f * hudA), 1.2f * ui);
    for (size_t i = 0; i < h.rows.size(); i++) {
        const hd::Row& r = h.rows[i];
        const float ry = y + pad + rowH * float(i);
        const bool lit = h.chosen == r.dir && h.chosenAt >= 0 && now - h.chosenAt < 0.25;
        const ImU32 col = r.disabled ? IM_COL32(150, 150, 150, 140) : lit ? IM_COL32(255, 243, 194, 255) : IM_COL32(255, 214, 200, 240);
        // the d-pad arrow: a small triangle pointing its way
        const ImVec2 ac(x + pad + arrowW * 0.5f, ry + rowH * 0.5f);
        const float s3 = 5.5f * ui;
        ImVec2 t0, t1, t2;
        switch (r.dir) {
        case hd::kUp: t0 = ImVec2(ac.x, ac.y - s3), t1 = ImVec2(ac.x - s3, ac.y + s3), t2 = ImVec2(ac.x + s3, ac.y + s3); break;
        case hd::kDown: t0 = ImVec2(ac.x, ac.y + s3), t1 = ImVec2(ac.x + s3, ac.y - s3), t2 = ImVec2(ac.x - s3, ac.y - s3); break;
        case hd::kLeft: t0 = ImVec2(ac.x - s3, ac.y), t1 = ImVec2(ac.x + s3, ac.y + s3), t2 = ImVec2(ac.x + s3, ac.y - s3); break;
        default: t0 = ImVec2(ac.x + s3, ac.y), t1 = ImVec2(ac.x - s3, ac.y - s3), t2 = ImVec2(ac.x - s3, ac.y + s3); break;
        }
        dl->AddTriangleFilled(t0, t1, t2, r.disabled ? withAlpha(col, 0.55f * hudA) : withAlpha(kRed, 0.95f * hudA));
        dl->AddText(font, fs, ImVec2(x + pad + arrowW + 6.f * ui, ry + (rowH - fs) * 0.5f), withAlpha(col, float((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.f * hudA), r.text.c_str());
    }
}

void filterPad(PADStatus& port1) {
    static u16 held = 0;  // d-pad bits the prompt took and that are still down
    const u16 dpad = u16(port1.button & hd::kDpad);
    if (hd::s_capture.load()) {
        const u16 pressed = u16(dpad & ~held);
        if (pressed) hd::s_presses.fetch_or(pressed);
        held = dpad;
    } else {
        held &= dpad;  // (a direction let go is the game's again)
    }
    port1.button = u16(port1.button & ~held);
    // (keyboard, mouse buttons and controller, as the game gets them: a d-pad press the prompt took is not in it)
    hd::s_padHeld = port1.button;
}

}  // namespace wingcmd

// AiWingmanMove::FollowPlayer? 7FCE7444 (hooks.txt): a defending wingman flies round its anchor (wingmen.defend)
// With no player craft (a custom level in edit mode, the Hangar) there is nobody to follow: FollowPlayer calls through
// the craft and crashed (call to 0 at 7FCE7504, 2026-12-02: the Hangar's AI X-wing). The wingman then just idles.
// WingmanTagTargetGroups? 7FCD170C (hooks.txt): a d-pad page set by wingmen.set_page tags its classes' objects
void hle_WingmanTagTargetGroups(Ctx& c) {
    if (!lua::wingcmd::tagTargetGroups(c)) gfn::WingmanTagTargetGroups_orig(c);
}
void hle_AiWingmanFollowPlayer(Ctx& c) {
    if (!lua::wingcmd::craftNow()) return;
    if (!lua::wingcmd::followPlayer(c)) gfn::AiWingmanFollowPlayer_orig(c);
}
}  // namespace rt
