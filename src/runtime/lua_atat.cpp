// AT-ATs: shot down without the tow cable, made to fall from Lua, their state, "atat_fell" and "atat_down" (lua_atat.h).
#include "lua_atat.h"
#include "bolt_end.h"
#include "control.h"
#include "cutscene.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "objects.h"
#include "runtime.h"
#include "ship_lights.h"
#include "spline_path.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

namespace rt::lua::atat {
void raise(u32 handle, const char* style, const char* cause);  // "atat_fell" (below)
void raiseDown(u32 handle);                                      // "atat_down" (below)
}

namespace rt::atat {
void dropHeads();  // (the fallen-head table, below)
namespace {
// OBJatat fields (ATAT-FALL.md)
constexpr u32 kHealth = 0xE4, kFallen = 0x3E5, kDown = 0x3E6, kDead = 0x3E7, kTow = 0x3E8;  // (bytes)
constexpr u32 kStyle = 0x3EC;  // (a word: 0 up, 1 collapse, 2 side)
constexpr u32 kHeadNode = 0x8A;  // collision record +0x5C = model node + 1: 0x89, the head (Damage takes 0x87-0x89)
const char* const kStyles[] = {"up", "collapse", "side"};

struct Fall {
    u32 handle;
    int style;          // -1: the class file's FallStyle, else the game's pick
    const char* cause;  // "lua" / "damage"
};
struct Fell {
    u32 handle;
    int style;
    const char* cause;
};
std::vector<Fall> s_falls;  // queued (Lua, a standing AT-AT shot to 0): run next frame
std::vector<Fell> s_fell;   // "atat_fell" to raise
std::vector<u32> s_watch;   // fallen, their clip not done yet: "atat_down" when it is (+0x3E6)
std::vector<u32> s_explode;  // world.atat_explode: next frame
std::vector<u32> s_stand;    // a path ride ended: it takes the stand pose next frame (handles)
// The stand pose at a path's end: what OBJatat::StartAction? 7FD14500 does for a level's walker action, the AT-AT stepping
// into its "in" pose (AtatSetPose? 7FD129B0 kind 0, clip atatAIin) and holding it (+0x3E9). OBJatat::Update then asks
// AtatHoldDone? 7FD145CC each frame whether the hold is over; it reads the action record at +0x418 (class 0x1C: +0x60
// script, +0x68..+0x80 conditions), which a spawned AT-AT doesn't have (2.76: a crash reading 200000C2). Ours: an empty
// record (no script, no condition) in the port scratch, and a hold time (+0x410) that never runs out. A new ride makes
// the hold run out (leaveStand): it steps out (kind 1) and walks again, the game's own way.
constexpr u32 kHolding = 0x3E9, kPose = 0x3EA, kHoldLeft = 0x410, kActionRec = 0x418, kActionRan = 0x41C;
constexpr u32 kStandRecord = kPortScratch + 0xE00, kStandRecordSize = 0x84;
static_assert(kStandRecord + kStandRecordSize <= kPortScratch + 0x1000);
// set around our AtatTowHit? call: the style AtatFallStart? gets, and what fell() reports as the cause
u32 s_forObj = 0;
int s_forStyle = -1;
const char* s_forCause = nullptr;

bool queued(u32 handle) {
    return std::any_of(s_falls.begin(), s_falls.end(), [&](const Fall& f) { return f.handle == handle; });
}
}  // namespace

bool isAtat(u32 obj) { return guestPtr(obj) && pk32(obj + 0x80) == gaddr::kAtatVtable; }
bool fallen(u32 obj) { return isAtat(obj) && pk8(obj + kFallen) != 0; }

void damage(Ctx& c, void (*orig)(Ctx&)) {
    const u32 atat = c.r[3], hit = c.r[4];
    if (!isAtat(atat) || !guestPtr(hit)) return orig(c);
    const objects::AtatRules rules = objects::atatRules();
    const u32 type = pk32(hit + 0xC);  // 1 laser, 2 ion, 8-10 scripted kills
    const s32 amount = s32(pk32(hit + 0x10));
    // StandingDamage: health from the hit; at 0 it falls (next frame, as the tow cable makes it). The game's part still
    // runs (sparks, the player-hit counter) and takes nothing.
    if (rules.standingDamage && !pk8(atat + kFallen) && amount > 0 && type != 2 && (type < 8 || type > 10)) {
        const u32 handle = pk32(atat + 0x14);
        s32 hp = s32(pk32(atat + kHealth));
        if (hp > 0 && !queued(handle)) {
            hp -= amount;
            if (hp <= 0 && s_falls.size() < 64) hp = 1, s_falls.push_back({handle, -1, "damage"});
            wr32(atat + kHealth, u32(std::max(hp, 1)));
        }
        return orig(c);
    }
    // A fallen AT-AT: the game's Damage reads the hit's collision record (+0x18) without looking: a hit without one (a
    // splash, world.damage) read address 0x5C, harmless on the GameCube, a crash here. Such a hit gets a record of ours:
    // node 0 (the game's rule: no damage) or, with FallenHitParts "any", the head. A hit with a record keeps it, its
    // part made the head for "any" (so the game's own kill path runs: stats, record bits, the explosion, removal).
    // Where the sparks go (AtatHitFx? reads the record's point): a laser's hit point (the bolt being updated), else a
    // little above its origin. The origin is at its feet: every record-less hit sparked there, head shots too.
    float at[3];
    const bool bolt = boltend::updatingBoltAt(at);
    if (!bolt)
        for (u32 k = 0; k < 3; k++) at[k] = pkf(atat + 0xA8 + 4 * k) + (k == 1 ? 8.f : 0.f);
    if (pk8(atat + kDown) && !pk8(atat + kDead)) {
        const u32 rec = pk32(hit + 0x18);
        if (guestPtr(rec)) {
            const u32 was = pk32(rec + 0x5C);
            if (!rules.fallenAnyPart || (was >= 0x88 && was <= 0x8A)) return orig(c);
            // a bounds-only hit (node 0) has no surface point of its own: a laser's hit point for the call
            u32 point[3] = {pk32(rec), pk32(rec + 4), pk32(rec + 8)};
            if (was == 0 && bolt)
                for (u32 k = 0; k < 3; k++) wr32(rec + 4 * k, fbits(at[k]));
            wr32(rec + 0x5C, kHeadNode);
            orig(c);
            wr32(rec + 0x5C, was);
            for (u32 k = 0; k < 3; k++) wr32(rec + 4 * k, point[k]);
            return;
        }
        const u32 sp = c.r[1];
        const u32 low = (sp - 0xA0u) & ~0xFu, mine = low + 0x20;  // (below the game's frame)
        for (u32 k = 0; k < 0x60; k += 4) wr32(mine + k, 0);
        for (u32 k = 0; k < 3; k++) wr32(mine + 4 * k, fbits(at[k]));  // (where the sparks go)
        wr32(mine + 0x28, 0x3F800000u);  // normal (0, 1, 0)
        wr32(mine + 0x5C, rules.fallenAnyPart ? kHeadNode : 0u);
        wr32(hit + 0x18, mine);
        c.r[1] = low;
        orig(c);
        c.r[1] = sp;
        wr32(hit + 0x18, 0);
        return;
    }
    orig(c);
}

void fallStart(Ctx& c, void (*orig)(Ctx&)) {
    const u32 atat = c.r[3];
    if (isAtat(atat)) {
        // (a path ride walks it in the cutscene mode (flag 0x20, spline_path.cpp): it ends here, or the ride keeps
        //  carrying the fallen body along the path, and the game's fall state (OBJatat::Update, not CutsceneUpdate)
        //  never runs. 2026-12-22, tow-cabled AT-ATs on custom maps slid on until destroyed)
        const bool rode = splinepath::walks(atat);
        if (rode) splinepath::stopRide(atat);
        const u32 rec = pk32(atat + 0xEC);
        const bool noScript = !guestPtr(rec) || pk16(rec + 4) == 0xFFFF;
        if (atat == s_forObj && s_forStyle >= 0) c.r[4] = u32(s_forStyle);
        else if (const int s = objects::atatRules().fallStyle; s >= 0) c.r[4] = u32(s);
        else if (c.r[4] == 0 && (noScript || rode))
            // AtatTowHit? picks style 0 ("up") for an AT-AT without a script id or with the cutscene flag: every
            // spawned one fell the same way. "random" (the class file's default) picks for them as for the levels' own
            c.r[4] = control::guestCall(c, gfn::RandomUpTo_orig, 2);
    }
    orig(c);
}

void fell(u32 obj) {
    if (!isAtat(obj) || s_fell.size() >= 64) return;
    const u32 style = pk32(obj + kStyle);
    const u32 handle = pk32(obj + 0x14);
    s_fell.push_back({handle, style <= 2 ? int(style) : -1, obj == s_forObj && s_forCause ? s_forCause : "tow"});
    if (s_watch.size() < 64 && std::find(s_watch.begin(), s_watch.end(), handle) == s_watch.end()) s_watch.push_back(handle);
}

namespace {
// a down AT-AT dies the game's way: its own Damage (the original, past our rules) gets a hit on its head (collision
// node 0x89) worth more than its health: stats, record bits, the explosion line along its body, removal
void explode(Ctx& c, u32 obj) {
    const u32 hit = (c.r[1] - 0x1000u) & ~0xFu, rec = hit + 0x40;  // (below the stack pointer, above the call's frames)
    for (u32 k = 0; k < 0xA0; k += 4) wr32(hit + k, 0);
    wr32(hit + 0x0, 0xFFFFFFFFu);
    wr32(hit + 0x4, 0xFFFFFFFFu);  // no attacker: no team check, no player stats
    wr32(hit + 0xC, 1);            // a laser's
    wr32(hit + 0x10, u32(std::max<s32>(1000000, s32(pk32(obj + kHealth)) + 1)));  // (more than its health)
    wr32(hit + 0x18, rec);
    for (u32 k = 0; k < 12; k += 4) wr32(rec + k, pk32(obj + 0xA8 + k));  // (its position)
    wr32(rec + 0x28, 0x3F800000u);  // normal (0, 1, 0)
    wr32(rec + 0x5C, kHeadNode);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[1] = hit - 0x100u, t.r[3] = obj, t.r[4] = hit; }, gfn::OBJatatDamage_orig);
}
}  // namespace

void frame(Ctx& c) {
    if (!worldspawn::inMission()) {
        s_falls.clear(), s_fell.clear(), s_watch.clear(), s_explode.clear(), s_stand.clear();
        dropHeads();
        return;
    }
    std::vector<Fall> falls;
    falls.swap(s_falls);
    for (const Fall& f : falls) {
        const u32 obj = control::guestCall(c, gfn::HandleToObject, f.handle);
        if (!isAtat(obj) || pk8(obj + kFallen)) continue;
        s_forObj = obj, s_forStyle = f.style, s_forCause = f.cause;
        control::guestCall(c, gfn::AtatTowHit, obj);  // AtatTowHit? (atat): drops it as a target, the fall, AtatFall
        s_forObj = 0, s_forStyle = -1, s_forCause = nullptr;
        logf("atat", "%08X falls (%s, style %d)", obj, f.cause, int(pk32(obj + kStyle)));
    }
    std::vector<Fell> fell;
    fell.swap(s_fell);
    for (const Fell& f : fell) lua::atat::raise(f.handle, f.style >= 0 ? kStyles[f.style] : nullptr, f.cause);
    std::vector<u32> down;
    for (size_t i = 0; i < s_watch.size();) {
        const u32 obj = control::guestCall(c, gfn::HandleToObject, s_watch[i]);
        if (isAtat(obj) && !pk8(obj + kDown) && !pk8(obj + kDead)) {
            i++;
            continue;
        }
        if (isAtat(obj) && pk8(obj + kDown) && !pk8(obj + kDead)) down.push_back(s_watch[i]);
        s_watch.erase(s_watch.begin() + std::ptrdiff_t(i));
    }
    for (const u32 h : down) lua::atat::raiseDown(h);
    std::vector<u32> stand;
    stand.swap(s_stand);
    for (const u32 h : stand) {
        const u32 obj = control::guestCall(c, gfn::HandleToObject, h);
        if (!isAtat(obj) || pk8(obj + kFallen) || pk8(obj + kTow) || pk8(obj + kHolding) || pk8(obj + kPose)) continue;
        for (u32 k = 0; k < kStandRecordSize; k += 4) wr32(kStandRecord + k, 0);
        wr32(obj + kActionRec, kStandRecord);
        wr8(obj + kActionRan, 1);
        wr32(obj + kHoldLeft, fbits(1e30f));
        control::guestCall(c, gfn::AtatSetPose, obj, 0);
        logf("atat", "%08X stands (its path ended)", obj);
    }
    std::vector<u32> boom;
    boom.swap(s_explode);
    for (const u32 h : boom) {
        const u32 obj = control::guestCall(c, gfn::HandleToObject, h);
        if (!isAtat(obj) || !pk8(obj + kDown) || pk8(obj + kDead)) continue;
        explode(c, obj);
        logf("atat", "%08X exploded (Lua)", obj);
    }
}

void standAtPathEnd(u32 handle) {
    if (s_stand.size() < 64 && std::find(s_stand.begin(), s_stand.end(), handle) == s_stand.end()) s_stand.push_back(handle);
}
void leaveStand(u32 obj) {
    s_stand.erase(std::remove(s_stand.begin(), s_stand.end(), pk32(obj + 0x14)), s_stand.end());
    if (isAtat(obj) && pk32(obj + kActionRec) == kStandRecord && pk32(obj + kHoldLeft) != 0) wr32(obj + kHoldLeft, 0);
}

// (lua side)
void queueFall(u32 handle, int style) { s_falls.push_back({handle, style, "lua"}); }
bool fallQueued(u32 handle) { return queued(handle); }
size_t fallsQueued() { return s_falls.size(); }
void dropQueued() { s_falls.clear(), s_fell.clear(), s_watch.clear(), s_explode.clear(), s_stand.clear(), dropHeads(); }
bool queueExplode(u32 handle) {
    if (s_explode.size() >= 64 || std::find(s_explode.begin(), s_explode.end(), handle) != s_explode.end()) return false;
    s_explode.push_back(handle);
    return true;
}
}  // namespace rt::atat

namespace rt::lua::atat {
namespace {
std::vector<Callback> s_events;  // "atat_fell"
std::vector<Callback> s_down;    // "atat_down"
}

void raise(u32 handle, const char* style, const char* cause) {
    if (s_events.empty()) return;
    sol::state_view l(state());
    for (size_t i = 0; i < s_events.size(); i++) {  // (by index: a handler may add handlers)
        sol::table e = l.create_table();
        e["handle"] = double(handle);
        if (style) e["style"] = style;
        e["cause"] = cause;
        const Callback cb = s_events[i];
        call(cb, e);
    }
}
void raiseDown(u32 handle) {
    if (s_down.empty()) return;
    sol::state_view l(state());
    for (size_t i = 0; i < s_down.size(); i++) {
        sol::table e = l.create_table();
        e["handle"] = double(handle);
        const Callback cb = s_down[i];
        call(cb, e);
    }
}
bool isEvent(const std::string& name) { return name == "atat_fell" || name == "atat_down"; }
void addEvent(const std::string& name, const Callback& fn) { (name == "atat_down" ? s_down : s_events).push_back(fn); }
void reset() {
    s_events.clear();
    s_down.clear();
    rt::atat::dropQueued();
}

void bind(sol::state& lua) {
    sol::table world = apiTable(lua.lua_state(), "world");
    // world.atat_fall(h [, style]) -> true, or false and why: next frame the AT-AT falls the way the tow cable makes it
    // (AtatTowHit? 7FD118DC: no longer a target, its record's script runs, FallenHealth). style "up" / "collapse" /
    // "side"; left out or "random": the class file's FallStyle, else the game's pick.
    world["atat_fall"] = [](double hd, sol::optional<std::string> style) -> std::tuple<bool, std::string> {
        if (!::rt::worldspawn::inMission()) return {false, "not in a mission"};
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (!rt::atat::isAtat(obj)) return {false, "not an AT-AT"};
        if (pk8(obj + rt::atat::kFallen)) return {false, "it has fallen already"};
        int s = -1;
        if (style && *style != "random") {
            s = ::rt::objects::atatStyleOf(*style);
            if (s < 0) return {false, "style is \"up\", \"collapse\", \"side\" or \"random\""};
        }
        const u32 handle = pk32(obj + 0x14);
        if (rt::atat::fallQueued(handle)) return {false, "it falls already (next frame)"};
        if (rt::atat::fallsQueued() >= 64) return {false, "too many waiting (64)"};
        rt::atat::queueFall(handle, s);
        return {true, ""};
    };
    // world.atat_explode(h) -> true, or false and why: next frame a down AT-AT dies the game's way (a head hit)
    world["atat_explode"] = [](double hd) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!rt::atat::isAtat(obj)) return {false, "not an AT-AT"};
        if (pk8(obj + rt::atat::kDead)) return {false, "it is dead already"};
        if (!pk8(obj + rt::atat::kDown)) return {false, "it is not down (its fall has not finished)"};
        if (!rt::atat::queueExplode(pk32(obj + 0x14))) return {false, "it explodes already (next frame)"};
        return {true, ""};
    };
    // world.get_atat_state(h) -> { state, style, tow, health } or nil (not an AT-AT)
    world["get_atat_state"] = [](sol::this_state ts, double hd) -> sol::object {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!rt::atat::isAtat(obj)) return sol::make_object(ts, sol::lua_nil);
        sol::state_view l(ts);
        sol::table t = l.create_table();
        using namespace rt::atat;
        const bool fallen = pk8(obj + kFallen) != 0;
        t["state"] = pk8(obj + kDead) ? "dead" : pk8(obj + kDown) ? "down" : fallen ? "falling" : "standing";
        if (const u32 s = pk32(obj + kStyle); fallen && s <= 2) t["style"] = kStyles[s];
        t["tow"] = pk8(obj + kTow) != 0;
        t["health"] = double(s32(pk32(obj + kHealth)));
        return t;
    };
}
}  // namespace rt::lua::atat

namespace rt::atat {
namespace {
// A fallen AT-AT's head lies flat (research ATAT-HEAD-FALL.md, 2026-12-14). The game aims the head with two joint
// controls on the body anim +0x230 (JointAngleSet? 7FC98BD4: 0x18 yaw, 0x1C pitch, radians, + pitch = up), but only
// while it stands (AtatHeadUpdate? 7FD12B38); the fall clip plays in a new anim slot whose controls stay 0, so the head
// pointed straight out of the tipped body into the snow. While fallen and not blown up: the body's tilt (node 0x99 now,
// against how it sat in the AT-AT's own frame while standing), world up in the tilted frame, the forward line laid flat
// -> the yaw / pitch that make the head level, eased, written before the original Update poses the model.
constexpr u32 kBodyNode = 0x99;
constexpr double kHeadMaxPitch = 1.05;  // (60 degrees; the game itself never asks past +30)
constexpr double kHeadMaxYaw = 0.45;    // (26 degrees, the game's own limit)
constexpr double kHeadRate = 2.0;       // radians a second
struct Head {
    u32 obj = 0;
    bool calibrated = false;
    double m[3][3] = {};  // body node axes in the AT-AT's own frame, as it stood
    double yaw = 0, pitch = 0;
};
std::vector<Head> s_heads;

bool unitRows(double ax[3][3]) {
    for (u32 r = 0; r < 3; r++) {
        const double l = std::sqrt(ax[r][0] * ax[r][0] + ax[r][1] * ax[r][1] + ax[r][2] * ax[r][2]);
        if (!(l > 1e-6) || !std::isfinite(l)) return false;
        for (u32 k = 0; k < 3; k++) ax[r][k] /= l;
    }
    return true;
}
// a node's axes (rows right / up / forward) in the world: ModelNodeMatrix 7FC1171C, last frame's pose
bool nodeAxes(Ctx& c, u32 obj, u32 node, double ax[3][3]) {
    const u32 model = pk32(obj + 0xC8);
    if (!model) return false;
    const u32 out = control::guestScratch(c);
    control::guestCall(c, gfn::ModelNodeMatrix, out, model, obj + 0x84, node);
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) ax[r][k] = pkf(out + 12 * r + 4 * k);
    return unitRows(ax);
}
void objAxes(u32 obj, double ax[3][3]) {  // the object matrix +0x84 rows (right, up, forward)
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) ax[r][k] = pkf(obj + 0x84 + 12 * r + 4 * k);
    if (!unitRows(ax))
        for (u32 r = 0; r < 3; r++)
            for (u32 k = 0; k < 3; k++) ax[r][k] = r == k;
}
Head& headOf(u32 obj) {
    for (Head& h : s_heads)
        if (h.obj == obj) return h;
    if (s_heads.size() >= 64) s_heads.erase(s_heads.begin());
    s_heads.push_back({});
    s_heads.back().obj = obj;
    return s_heads.back();
}
void calibrate(Head& h, const double b[3][3], const double o[3][3]) {  // m = B x O^T
    for (u32 i = 0; i < 3; i++)
        for (u32 j = 0; j < 3; j++) h.m[i][j] = b[i][0] * o[j][0] + b[i][1] * o[j][1] + b[i][2] * o[j][2];
    h.calibrated = true;
}
}  // namespace

void settleHead(Ctx& c, u32 obj) {
    if (pk8(obj + kDead)) return;
    double b[3][3], o[3][3];
    if (!pk8(obj + kFallen)) {  // standing: note how the body node sits in the AT-AT's frame; the head is the game's
        if (nodeAxes(c, obj, kBodyNode, b)) {
            objAxes(obj, o);
            Head& h = headOf(obj);
            calibrate(h, b, o), h.yaw = h.pitch = 0;
        }
        return;
    }
    const u32 anim = pk32(obj + 0x230);
    if (!guestPtr(anim) || !nodeAxes(c, obj, kBodyNode, b)) return;
    Head& h = headOf(obj);
    if (!h.calibrated) objAxes(obj, o), calibrate(h, b, o);  // (placed fallen: no standing pose seen)
    // the AT-AT's frame tilted with the body: O' = m^T x B; world up (0, 1, 0) in it = each axis' y
    double t[3][3];
    for (u32 i = 0; i < 3; i++)
        for (u32 k = 0; k < 3; k++) t[i][k] = h.m[0][i] * b[0][k] + h.m[1][i] * b[1][k] + h.m[2][i] * b[2][k];
    double up[3] = {t[0][1], t[1][1], t[2][1]};
    const double ul = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    double yaw = 0, pitch = 0;
    if (ul > 1e-6 && std::isfinite(ul)) {
        for (double& v : up) v /= ul;
        const double f[3] = {-up[2] * up[0], -up[2] * up[1], 1.0 - up[2] * up[2]};  // forward minus its up part
        const double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (fl > 1e-3) {
            yaw = std::atan2(f[0] / fl, f[2] / fl);
            pitch = std::asin(std::clamp(f[1] / fl, -1.0, 1.0));
        }
    }
    yaw = std::clamp(yaw, -kHeadMaxYaw, kHeadMaxYaw);
    pitch = std::clamp(pitch, 0.0, kHeadMaxPitch);  // (only ever lifts)
    const double step = kHeadRate * std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25);
    h.yaw += std::clamp(yaw - h.yaw, -step, step);
    h.pitch += std::clamp(pitch - h.pitch, -step, step);
    control::guestCall(c, gfn::JointAngleSet, anim, 0x1C, 0, 0, h.pitch);  // head pitch
    control::guestCall(c, gfn::JointAngleSet, anim, 0x18, 0, 0, h.yaw);    // head yaw
}
void dropHeads() { s_heads.clear(); }
}  // namespace rt::atat

namespace rt {
// (hooks.txt hle names)
void hle_OBJatatDamage(Ctx& c) { atat::damage(c, gfn::OBJatatDamage_orig); }
// OBJatat::Update: the game turns the head toward its target (AtatHeadUpdate) only for AT-ATs with a script id; one
// spawned without (world.spawn free) kept its head straight ahead and fired level, over hills too. The same call for
// those, standing and not in a cutscene (the original levels' AT-ATs all have ids: unchanged). The game's own gate also
// skips the cutscene flag 0x20, which a path ride sets (spline_path.cpp) to walk it: here only the cutscene's own does
// (2026-12-18: an AT-AT dropped and walking its path in a cutscene aimed and fired only after it: 2.167).
// Before the original (it poses the model): a fallen AT-AT's head laid flat (settleHead).
void hle_OBJatatUpdate(Ctx& c) {
    const u32 atat = c.r[3];
    if (atat::isAtat(atat)) atat::settleHead(c, atat);
    gfn::OBJatatUpdate_orig(c);
    if (!atat::isAtat(atat)) return;
    shiplights::walkerLights(c, atat);  // (its lamps in a custom level)
    const u32 rec = pk32(atat + 0xEC);
    if (!guestPtr(rec) || pk16(rec + 4) != 0xFFFF || pk8(atat + atat::kFallen)) return;
    // (the playing cutscene drives it: its puppet / MOVE (the flag, not our ride), or one of its events names it)
    if (cutscene::playing() && (((pk32(atat) & 0x20u) && !splinepath::walks(atat)) ||
                                cutscene::uses(worldspawn::placedId(double(atat)))))
        return;
    // (its target, +0x258, is the AI gun's own (gun block +0x250, +8): left to the game's search, which picks the player
    // in range, else the nearest rebel. Writing the player there made spawned AT-ATs shoot only at the player.)
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = atat, t.r[4] = 0; }, gfn::AtatHeadUpdate);
}
void hle_AtatFallStart(Ctx& c) { atat::fallStart(c, gfn::AtatFallStart_orig); }
}  // namespace rt
