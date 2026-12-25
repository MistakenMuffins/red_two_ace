// The spinning pickup cone as a plain object: see pickup.h (and LUA-API.md "Pickups", API\research\pickup\PICKUP.md).
#include "pickup.h"
#include "world_spawn.h"
#include "control.h"
#include "craft_swap.h"
#include "level_assets.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace rt::lua::pickup {
void raiseOne(u32 handle, u32 obj);  // (below: events.on("pickup") handlers)
}

namespace rt::pickup {
namespace {

// OBJcraftSelect (class 0x0A; Create 7FD900FC, Update 7FCFC10C, Draw 7FCFC8C0)
constexpr u32 kClass = 0x0A;
constexpr gaddr::GameAddr kVtable{0x7FDCF54Cu};   // its function table (Update +0x0C, Draw +0x14, Create +0x54)
constexpr u32 kHighlight = 0xE0;      // u8: green instead of red (script A0F 02 / 03; Tatooine's next waypoint)
constexpr u32 kHasCraft = 0x274;      // u8: a craft swap point (blue). Also what its fly-through does: only for the draw
constexpr u32 kState = 0xF8;          // 0 off, 1 armed, 2-4 craft swap, 5 used (CraftSelectSetState 7FCFD76C)
constexpr u32 kHidden = 0x255;        // u8: not drawn this frame (Update sets it)
constexpr u32 kTurnOff = 0x256;       // u8: off at its next update
constexpr u32 kShowRange = 0x258;     // f32: fades in when the player is nearer than this (1000)
constexpr u32 kFadeState = 0x260;     // 0 hidden, 1 fading in, 2 shown, 3 fading out
constexpr u32 kFade = 0x264;          // f32 0..1: alpha and spin speed
constexpr u32 kSpin = 0x268;          // f32 degrees
constexpr double kSpinRate = 35.0;    // degrees a second at full fade (the game's)
constexpr u32 kArmed = 1, kUsed = 5, kOff = 0;
constexpr u32 kLanding = 3, kSwapped = 4;  // (2 = the craft's files loading)
// OBJcraftSelectCraft, the parked craft of a swap point (classes 0x0B-0x17; New 7FD8F990): +0x1F0 its craft index
constexpr gaddr::GameAddr kParkedVtable{0x7FDCF5A4u};
// The game's three colours (OBJcraftSelect::Draw 7FCFC8C0 picks them): red (orange-red, the default), green (+0xE0 set:
// Tatooine's next waypoint) and blue (+0x274 set: a craft swap point)
enum { kRed, kGreen, kBlue, kOwn };
// A colour of our own (kOwn): "purple" or any "#rrggbb". The cone is drawn as the blue one and the colours it gives its
// model (hle ModelSetColour) are swapped: a pulse from kBlueDark to kBlueLight, then the glow's kBlueGlow.
constexpr u32 kPurple = 0xB040FF;
constexpr u32 kBlueDark = 0x0A, kBlueLight = 0x50;  // (its red byte tells how far the pulse is)
constexpr u32 kBlueGlow = 0xD2;
u32 s_drawRgb = 0;           // the cone being drawn: its own colour
bool s_drawOwn = false;
constexpr const char* kColorNames[] = {"red", "green", "blue"};

struct Known {
    u32 obj;
    u32 last;           // its state last frame
    bool rearm = true;  // false: turns off once used
    int color = kRed;   // its colour (the draw hook)
    double craft = 0;   // the world.spawn handle of the parked craft it swaps with (world.pickup craft), 0 = none
    u32 rgb = 0;        // kOwn: its colour 0xRRGGBB
    std::string name;   // kOwn: as it was set
};
std::vector<Known> s_known;
struct Fired {
    u32 handle, obj;
};
std::vector<Fired> s_fired;  // this frame's fly-throughs, for Lua
// The models a linked cone's swap needs: the parked craft then takes the model of the craft the player leaves
// (CraftSelectCraftSetCraft? 7FCFB884: ModelCreate(CraftWingmanModelName), no check: a level without it stopped the
// game, 2026-12-22 in the Test Range with an X-wing). Brought over from the disc while the cone is linked.
std::vector<std::pair<std::string, int>> s_leaveModels;  // name, requestModels ticket

Known* known(u32 obj) {
    for (Known& k : s_known)
        if (k.obj == obj) return &k;
    return nullptr;
}

}  // namespace

bool isPickup(u32 obj) { return guestPtr(obj) && pk32(obj + 0x80) == kVtable; }
bool isParked(u32 obj) { return guestPtr(obj) && pk32(obj + 0x80) == kParkedVtable; }
// the parked model of the player's craft now is loaded (asked for from the disc when not); false while it isn't
bool leaveModelReady(Ctx& c) {
    const int idx = craftswap::currentIndex();
    if (idx < 0) return false;
    const std::string name = worldspawn::guestStr(::rt::control::guestCall(c, gfn::CraftWingmanModelName, u32(idx)));
    if (name.empty()) return false;
    if (assets::modelLoaded(name)) return true;
    for (const auto& [n, t] : s_leaveModels)
        if (n == name) return false;
    s_leaveModels.push_back({name, assets::requestModels({name}, -1)});
    logf("pickup", "a linked swap point needs the parked model %s of the player's craft: brought over from the disc", name.c_str());
    return false;
}
// the live parked craft a cone of ours is linked to, 0 when none (or it is gone)
u32 parkedOf(const Known& k) {
    const u32 obj = k.craft ? worldspawn::spawnedFrom(k.craft) : 0;
    return isParked(obj) && !worldspawn::asleep(obj) ? obj : 0;
}

void frame(Ctx& c, bool inMission, double dt) {
    if (!inMission) {
        s_known.clear();
        s_leaveModels.clear();
        return;
    }
    const bool flying = guestPtr(pk32(gaddr::kPlayer));
    std::vector<Known> now;
    for (const auto& [obj, cls] : worldspawn::spawnedObjects()) {
        if (cls != kClass || !isPickup(obj)) continue;
        const u32 st = pk32(obj + kState);
        Known k{obj, st};
        if (const Known* was = known(obj)) k = *was;
        // a linked cone is a swap point (its fly-through starts the game's swap chain) only while its parked craft is
        // there: CraftSelectGetCraft giving the chain 0 would stop the game. Not mid-swap (2-4: the chain has it)
        // and the model the parked craft takes from the player's is loaded (until then a fly-through is a plain one)
        if (st < 2 || st > kSwapped) wr8(obj + kHasCraft, parkedOf(k) && flying && leaveModelReady(c) ? 1 : 0);
        if (!flying || worldspawn::asleep(obj)) {
            // edit mode: the game's update doesn't run, so it would stay faded out. Shown and turning, as near the player
            wrf(obj + kFade, 1.0);
            wr32(obj + kFadeState, 2);
            wr8(obj + kHidden, 0);
            wrf(obj + kSpin, std::fmod(pkf(obj + kSpin) - kSpinRate * dt, 360.0));
        } else if (k.last == kArmed && (st == kUsed || st == kLanding)) {
            // used, or a linked cone's swap begins (the landing pose)
            s_fired.push_back({worldspawn::spawnedHandle(obj), obj});
            if (!k.rearm && st == kUsed) {
                wr32(obj + kState, kOff);
                wr8(obj + kTurnOff, 0);
            }
        } else if (k.last == kSwapped && st == kArmed && !k.rearm) {
            // a one-use swap point goes off where the game would arm it again (50 away, its camera put back first)
            wr32(obj + kState, kOff);
            wr8(obj + kTurnOff, 0);
        }
        k.last = pk32(obj + kState);
        now.push_back(k);
    }
    s_known = std::move(now);
    if (!s_fired.empty()) {
        const std::vector<Fired> fired = std::move(s_fired);
        s_fired.clear();
        for (const Fired& f : fired) rt::lua::pickup::raiseOne(f.handle, f.obj);
    }
}

// for the Lua side
bool rearmOf(u32 obj) {
    const Known* k = known(obj);
    return k ? k->rearm : true;
}
void setRearm(u32 obj, bool on) {
    if (Known* k = known(obj)) k->rearm = on;
    else s_known.push_back({obj, pk32(obj + kState), on, kRed});
}
void setOn(u32 obj, bool on) {
    wr8(obj + kTurnOff, 0);
    wr32(obj + kState, on ? kArmed : kOff);
    if (Known* k = known(obj)) k->last = on ? kArmed : kOff;
}
bool onOf(u32 obj) { return pk32(obj + kState) != kOff; }
const char* colorOf(u32 obj) {
    const Known* k = known(obj);
    if (k && k->color == kOwn) return k->name.c_str();
    return kColorNames[k ? k->color : kRed];
}
bool setColor(u32 obj, const std::string& name) {
    for (int i = 0; i < 3; i++)
        if (name == kColorNames[i]) {
            if (Known* k = known(obj)) k->color = i;
            else s_known.push_back({obj, pk32(obj + kState), true, i});
            return true;
        }
    u32 rgb = kPurple;
    if (name != "purple") {
        if (name.size() != 7 || name[0] != '#' || name.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
        rgb = u32(std::strtoul(name.c_str() + 1, nullptr, 16));
    }
    Known* k = known(obj);
    if (!k) k = &s_known.emplace_back(Known{obj, pk32(obj + kState)});
    k->color = kOwn, k->rgb = rgb, k->name = name;
    return true;
}

// OBJcraftSelect::Draw (hle): our pickups get their colour for the draw only. +0x274 also turns a fly-through into a
// craft swap (its Update), so it is set around the draw and put back after.
void draw(Ctx& c) {
    const u32 obj = c.r[3];
    const Known* k = isPickup(obj) ? known(obj) : nullptr;
    if (!k) return gfn::CraftSelectDraw_orig(c);
    const u8 craft = pk8(obj + kHasCraft), green = pk8(obj + kHighlight);
    wr8(obj + kHasCraft, k->color == kBlue || k->color == kOwn ? 1 : 0);
    wr8(obj + kHighlight, k->color == kGreen ? 1 : 0);
    s_drawOwn = k->color == kOwn, s_drawRgb = k->rgb;
    gfn::CraftSelectDraw_orig(c);
    s_drawOwn = false;
    wr8(obj + kHasCraft, craft);
    wr8(obj + kHighlight, green);
}
// ModelSetColour (hle): the blue cone's colours -> its own, only inside draw(). Dark = 0.35 of it, glow = mostly white.
void modelColour(Ctx& c) {
    if (s_drawOwn) {
        const u32 red = c.r[4] & 0xFF;
        const bool glow = red >= kBlueGlow;
        const float t = std::clamp((float(red) - float(kBlueDark)) / float(kBlueLight - kBlueDark), 0.f, 1.f);
        for (int i = 0; i < 3; i++) {
            const float full = float(s_drawRgb >> (16 - 8 * i) & 0xFF);
            c.r[4 + i] = u32(glow ? full + (255.f - full) * 0.8f : full * (0.35f + 0.65f * t));
        }
    }
    gfn::ModelSetColour_orig(c);
}
// CraftSelectGetCraft (hle): a linked cone of ours gets its placed parked craft (it has no level record number for the
// cone's +0x7C); any other cone the game's own lookup
void getCraft(Ctx& c) {
    const u32 obj = c.r[3];
    const Known* k = isPickup(obj) ? known(obj) : nullptr;
    if (k && k->craft) {
        if (const u32 parked = parkedOf(*k)) {
            c.r[3] = parked;
            return;
        }
    }
    gfn::CraftSelectGetCraft_orig(c);
}
double craftOf(u32 obj) {
    const Known* k = known(obj);
    return k ? k->craft : 0;
}
// false: not a parked craft (classes 0x0B-0x17) made by world.spawn; 0 unlinks
bool setCraft(u32 obj, double handle) {
    if (handle != 0 && !isParked(worldspawn::spawnedFrom(handle))) return false;
    if (Known* k = known(obj)) k->craft = handle;
    else s_known.push_back({obj, pk32(obj + kState), true, kRed, handle});
    return true;
}
double showRangeOf(u32 obj) { return pkf(obj + kShowRange); }
void setShowRange(u32 obj, double r) { wrf(obj + kShowRange, std::max(0.0, r)); }

}  // namespace rt::pickup

namespace rt {
void hle_CraftSelectDraw(Ctx& c) { pickup::draw(c); }
void hle_ModelSetColour(Ctx& c) { pickup::modelColour(c); }
void hle_CraftSelectGetCraft(Ctx& c) { pickup::getCraft(c); }
}  // namespace rt

namespace rt::lua::pickup {
namespace {
std::vector<Callback> s_events;
}

void raiseOne(u32 handle, u32 obj) {
    for (size_t i = 0; i < s_events.size(); i++) {  // (by index: a handler may add handlers)
        const Callback cb = s_events[i];
        call(cb, double(handle), double(obj));
    }
}

bool isEvent(const std::string& name) { return name == "pickup"; }
void addEvent(const std::string&, const Callback& fn) { s_events.push_back(fn); }
void reset() { s_events.clear(); }

void bind(sol::state& lua) {
    namespace pk = rt::pickup;
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    auto entry = [](sol::state_view lv, u32 obj) {
        sol::table e = lv.create_table();
        if (const u32 h = rt::worldspawn::spawnedHandle(obj)) e["handle"] = double(h);
        e["object"] = double(obj);
        e["on"] = pk::onOf(obj);
        e["color"] = std::string(pk::colorOf(obj));
        e["rearm"] = pk::rearmOf(obj);
        e["show_range"] = pk::showRangeOf(obj);
        e["craft"] = pk::craftOf(obj);
        return e;
    };
    world["pickups"] = [entry](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        for (const auto& [obj, cls] : rt::worldspawn::spawnedObjects())
            if (pk::isPickup(obj)) out[i++] = entry(lv, obj);
        return out;
    };
    world["pickup"] = [entry](double id, sol::optional<sol::table> set, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        u32 obj = rt::worldspawn::spawnedFrom(id);
        if (!obj && pk::isPickup(u32(int64_t(id)))) obj = u32(int64_t(id));  // (one of the game's own, by its address)
        if (!pk::isPickup(obj))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("not a pickup (a world.spawn handle or object of class 0x0A)"))};
        if (set) {
            const sol::table& t = *set;
            if (const sol::optional<bool> v = t["rearm"]; v) pk::setRearm(obj, *v);
            if (const sol::optional<bool> v = t["on"]; v) pk::setOn(obj, *v);
            if (const sol::optional<std::string> v = t["color"]; v && !pk::setColor(obj, *v))
                return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, "color is \"red\", \"green\", \"blue\", \"purple\" or \"#rrggbb\", not \"" + *v + "\"")};
            if (const sol::optional<double> v = t["show_range"]; v) pk::setShowRange(obj, *v);
            if (const sol::object v = t["craft"]; v.valid()) {
                const double h = v.is<double>() ? v.as<double>() : 0;  // (false / nil-like: unlink)
                if (!pk::setCraft(obj, h))
                    return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("craft is the world.spawn handle of a parked craft (classes 0x0B-0x17), or 0"))};
            }
        }
        return {sol::make_object(ts, entry(sol::state_view(ts), obj)), sol::make_object(ts, sol::lua_nil)};
    };
}

}  // namespace rt::lua::pickup
