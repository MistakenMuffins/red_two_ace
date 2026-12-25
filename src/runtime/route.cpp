// Routes (route.h): an object riding a game path record, read and steered from Lua, and the route's events.
//
// The rider (decode: API\research\maw-train\MAW-TRAIN.md, 2026-12-14; checked in game 2026-12-15):
//   object +0x10C   mover: +0 owner, +4 its record, +8 -> state block: +0 path follower (0xE0 bytes), +0xC mode (0 = a
//                   path: AiMoveStep? 7FCE54F8 steps it with PathFollowerStep? 7FCE59D0)
//   follower +0x00  owner; +0x08 knot count, +0x0C knots (floats: the length is knot[count - 3], as
//                   PathFollowerSetPath? 7FCE55B0 reads it); +0x5C path record; +0x64 speed; +0x68 distance along it;
//                   +0x6C..+0x7D the speed ramp (+0x70 target); +0xC4 start gate (byte: waits for a flag while set);
//                   +0xD0 the next event's distance (1e7 none)
//   records         [[0x7FDECF10] + 0x54] (index from 1): +0 class, +4 the index (u16 each: the words' high halves)
// Lua:
//   world.get_route(h)                      -> { route, distance, length, speed, target_speed, waiting, next_event } or nil
//   world.set_route_speed(h, speed [, s])   -> PathSetSpeed? 7FCE6BB0 (the script's speed change), over s seconds
//   world.set_route_distance(h, d)          -> re-placed d along its route (PathFollowerSetPath?, its speed and gate kept)
//                                             (events it jumps past still run as it rides on: a stop event can stop it)
//   events.on("route_event", fn(e))          e = { handle, route, event, kind, distance }: a rider passed one of its
//                                             route's events (hle PathRunEvent? 7FCE65D8; each rider runs each event)
#include "route.h"
#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"
#include "world_spawn.h"

#include <cmath>
#include <cstring>
#include <tuple>
#include <vector>

namespace rt::route {
namespace {
constexpr float kNoEvent = 1e7f;

// the path follower of an object riding a route; 0: none
u32 followerOf(u32 obj) {
    if (!guestPtr(obj)) return 0;
    const u32 mover = obj + 0x10C;
    if (pk32(mover) != obj) return 0;  // (no mover there: not an AI mover)
    const u32 state = pk32(mover + 8);
    if (!guestPtr(state) || pk32(state + 0xC) != 0) return 0;
    const u32 f = pk32(state);
    if (!guestPtr(f) || pk32(f) != obj || !guestPtr(pk32(f + 0x5C))) return 0;
    return f;
}
double lengthOf(u32 f) {
    const u32 n = pk32(f + 8), knots = pk32(f + 0xC);
    return n >= 3 && guestPtr(knots) ? pkf(knots + n * 4 - 12) : 0.0;
}
u32 recordIndex(u32 rec) { return guestPtr(rec) ? pk16(rec + 4) : 0; }  // (the high half of word 1)
u32 recordAt(u32 index) {  // from 1
    const u32 dat = pk32(u32(gaddr::kLevelTables));
    if (!guestPtr(dat) || index == 0 || index > pk32(dat + 0x50)) return 0;
    const u32 table = pk32(dat + 0x54);
    return guestPtr(table) ? pk32(table + (index - 1) * 4) : 0;
}
const char* kindOf(u32 rec) {
    switch (guestPtr(rec) ? pk16(rec) : 0) {
    case 0x1A: return "script";
    case 0x1B: return "speed";
    case 0x1C: return "walker";
    case 0x1D: return "turn";
    default: return "other";
    }
}

struct Passed {
    u32 handle, route, event;
    const char* kind;
    double distance;
};
std::vector<Passed> s_passed;  // "route_event" to raise (frame)
}  // namespace
}  // namespace rt::route

namespace rt::lua::route {
void raise(const ::rt::route::Passed& p);
bool listening();  // a mod has events.on("route_event")
}

namespace rt::route {
void frame(Ctx&) {
    if (s_passed.empty()) return;
    std::vector<Passed> passed;
    passed.swap(s_passed);
    for (const Passed& p : passed) lua::route::raise(p);
}
}  // namespace rt::route

namespace rt {
// PathRunEvent? 7FCE65D8 (follower r3, event record ref r4: low half its index from 1): the game's own, then the
// event noted for Lua (only while a mod listens)
void hle_PathRunEvent(Ctx& c) {
    const u32 f = c.r[3], ref = c.r[4];
    gfn::PathRunEvent_orig(c);
    namespace rr = ::rt::route;
    if (!::rt::lua::route::listening() || rr::s_passed.size() >= 256) return;
    const u32 obj = guestPtr(f) ? pk32(f) : 0;
    if (!guestPtr(obj)) return;
    const u32 rec = rr::recordAt(ref & 0xFFFF);
    rr::s_passed.push_back({pk32(obj + 0x14), rr::recordIndex(pk32(f + 0x5C)), ref & 0xFFFF, rr::kindOf(rec), pkf(f + 0x68)});
}
}  // namespace rt

namespace rt::lua::route {
namespace {
std::vector<Callback> s_events;  // "route_event"
namespace rr = ::rt::route;
namespace ws = ::rt::worldspawn;
}  // namespace

void raise(const rr::Passed& p) {
    if (s_events.empty()) return;
    sol::state_view l(state());
    for (size_t i = 0; i < s_events.size(); i++) {  // (by index: a handler may add handlers)
        sol::table e = l.create_table();
        e["handle"] = double(p.handle);
        e["route"] = double(p.route);
        e["event"] = double(p.event);
        e["kind"] = p.kind;
        e["distance"] = p.distance;
        const Callback cb = s_events[i];
        call(cb, e);
    }
}
bool isEvent(const std::string& name) { return name == "route_event"; }
bool listening() { return !s_events.empty(); }
void addEvent(const std::string&, const Callback& fn) { s_events.push_back(fn); }
void reset() {
    s_events.clear();
    rr::s_passed.clear();
}

void bind(sol::state& lua) {
    sol::table world = apiTable(lua.lua_state(), "world");
    // world.get_route(h) -> { route, distance, length, speed, target_speed, waiting, next_event } or nil (not riding one)
    world["get_route"] = [](sol::this_state ts, double hd) -> sol::object {
        const u32 f = rr::followerOf(ws::anyObject(hd));
        if (!f) return sol::make_object(ts, sol::lua_nil);
        sol::state_view l(ts);
        sol::table t = l.create_table();
        t["route"] = double(rr::recordIndex(pk32(f + 0x5C)));
        t["distance"] = pkf(f + 0x68);
        t["length"] = rr::lengthOf(f);
        t["speed"] = pkf(f + 0x64);
        t["target_speed"] = pkf(f + 0x70);
        t["waiting"] = pk8(f + 0xC4) != 0;
        if (const double next = pkf(f + 0xD0); next < rr::kNoEvent) t["next_event"] = next;
        return t;
    };
    // world.set_route_speed(h, speed [, seconds]) -> true, or false and why: the speed it rides at, reached over
    // seconds (left out or 0: now), as a mission script's speed change
    world["set_route_speed"] = [](double hd, double speed, sol::optional<double> seconds) -> std::tuple<bool, std::string> {
        if (!ws::inMission()) return {false, "not in a mission"};
        const u32 f = rr::followerOf(ws::anyObject(hd));
        if (!f) return {false, "not riding a route"};
        if (!std::isfinite(speed) || speed < 0) return {false, "speed must be 0 or more"};
        const double s = seconds.value_or(0.0);
        ::rt::control::guestCall(ws::luaCtx(), gfn::PathSetSpeed, {f, 0}, {speed, std::isfinite(s) && s > 0 ? s : 0.0});
        return {true, ""};
    };
    // world.set_route_distance(h, d) -> true, or false and why: re-placed d along its route (0 .. length), its speed,
    // speed change and start gate kept. The game's event index stays: events it jumped past run as it rides on (seen on
    // Hoth 2026-12-15: a flight group leader moved past its stop event stopped there)
    world["set_route_distance"] = [](double hd, double d) -> std::tuple<bool, std::string> {
        if (!ws::inMission()) return {false, "not in a mission"};
        const u32 f = rr::followerOf(ws::anyObject(hd));
        if (!f) return {false, "not riding a route"};
        const double len = rr::lengthOf(f);
        if (!(len > 0)) return {false, "its route has no length"};
        if (!std::isfinite(d) || d < 0 || d > len) return {false, "distance must be 0 .. " + std::to_string(int(len))};
        // PathFollowerSetPath? sets the speed fields to f1 and clears the gate: kept around it
        u8 keep[0x80 - 0x64];
        for (u32 i = 0; i < sizeof keep; i++) keep[i] = pk8(f + 0x64 + i);
        const u8 gate = pk8(f + 0xC4);
        Ctx& c = ws::luaCtx();
        const double f5 = pkf(c.r[2] - 21132);  // (the constant PathFollowerInit? passes)
        ::rt::control::guestCall(c, gfn::PathFollowerSetPath, {f, pk32(f + 0x5C)}, {pkf(f + 0x64), d / len, 0.0, 0.0, f5});
        for (u32 i = 0; i < sizeof keep; i++)
            if (0x64 + i < 0x68 || 0x64 + i >= 0x6C) wr8(f + 0x64 + i, keep[i]);  // (the distance is SetPath's)
        wr8(f + 0xC4, gate);
        return {true, ""};
    };
}
}  // namespace rt::lua::route
