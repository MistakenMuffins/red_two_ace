// Player ion stun (API 2.5, 2026-12-12; the chosen option from the hook audit).
//
// How the game does it: the AI's base damage (ObjectDamage? 7FCDCD14) takes an ion hit (hit +0xC type 2) off an ion
// meter (+0x100), not health; an emptied meter stuns the object (+0x104 seconds, AiIonStunned? 7FCE050C: blue sparks
// IonSparksAttach? 7FC8A500, the AI tumbles). The player's craft never gets that: PLAYERcraft*::Damage 7FC3BD50
// ignores the type, so an ion bolt (SD ion cannons, AiIonBoltFire look 2) only takes health off (amount hit +0x10,
// 10 for the SD's) like any laser.
//
// With player.set_ion_stun(true) (by default on in custom levels, cmission::running: level 99; off in the original
// levels: the game's own way; a mod's set_ion_stun wins either way) an ion hit on your craft drains an ion meter of
// our own instead (hle_PlayerCraftDamage, hle_game.cpp); emptied, your craft is stunned for a while:
//   - the controls are dead (START still pauses) but the craft keeps its momentum, like in real space: the stick and
//     triggers you held when it hit stay held (the same turn, bank and speed), then after half a second the turn
//     eases over 2 s into a slow drift at one gentle angle picked for that stun; the triggers (boost / brake) stay
//     as they were. 2026-12-12: no tumbling (motion sickness), no locking in place;
//   - the game's own blue ion sparks play on it (IonSparksAttach?(craft handle, 0, 0); flag 0: the sparks don't look
//     for an AI stun timer, so they are removed here when the stun ends);
//   - after it the meter is full again. A meter not hit for 2 s refills (recharge points a second).
// Health: an ion hit takes none (as the AI's), unless health = true (then the game's own damage runs too).
#include "player_ion.h"
#include "control.h"
#include "custom_mission.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "runtime.h"

#include <dolphin/pad.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <tuple>

namespace rt::lua::playerion {
namespace {

constexpr u32 kHitType = 0xC, kHitAmount = 0x10;
constexpr u32 kIonHit = 2;
constexpr u32 kCraftHealth = 0x6F4;  // f32 (lua_player.cpp)
constexpr double kRechargeDelay = 2.0;

struct Settings {
    bool on = false;
    bool asked = false;      // set_ion_stun was called (else: on in custom levels only, onNow)
    double points = 40.0;    // ion damage before a stun (the SD ion cannon's bolt: 10)
    double time = 3.0;       // s stunned
    double recharge = 10.0;  // points a second, after 2 s without an ion hit
    bool health = false;     // true: an ion hit also takes health (the game's own damage)
    double drift = 0.15;     // 0..1: how fast it turns while it floats stunned (0: flies straight)
};
Settings s_set;
double s_meter = 40.0;
double s_sinceHit = 1e9;
double s_stunLeft = 0.0;
u32 s_craft = 0;
u32 s_sparks = 0;        // the sparks' handle (0: none)
bool s_wantSparks = false;
std::vector<Hit> s_hits;
u32 s_floatFrames = 0;  // (input thread: frames since the stun started)
// read by the input thread
std::atomic<bool> s_stunnedNow{false};
std::atomic<float> s_driftNow{0.15f};

u32 craftNow() {
    const u32 c = pk32(gaddr::kPlayer);
    return guestPtr(c) ? c : 0;
}
sol::object nilOf(sol::this_state ts) { return sol::make_object(ts, sol::lua_nil); }


void startStun(double seconds) {
    if (s_stunLeft <= 0) s_wantSparks = true;
    s_stunLeft = std::max(s_stunLeft, seconds);
    s_stunnedNow = true;
}
void endStun(Ctx* c) {
    s_stunLeft = 0, s_stunnedNow = false, s_wantSparks = false;
    if (s_sparks && c)
        if (const u32 obj = ::rt::control::guestCall(*c, gfn::HandleToObject, s_sparks); guestPtr(obj)) ::rt::control::guestCall(*c, gfn::ObjectRemove, obj);  // HandleToObject, ObjectRemove?
    s_sparks = 0;
}

// on now: as set_ion_stun asked, else in custom levels (2026-12-16: a turret with WEAPON ion should ion you there)
bool onNow() { return s_set.asked ? s_set.on : ::rt::cmission::running(); }
}  // namespace

void reset() {
    s_set = Settings{};
    s_meter = s_set.points, s_sinceHit = 1e9;
    s_stunLeft = 0, s_stunnedNow = false, s_wantSparks = false;
    s_sparks = 0;  // (the game removes the sparks with the level; a reload mid-stun leaves them until the level ends)
    s_driftNow = float(s_set.drift);
    s_hits.clear();
}

bool damage(Ctx& c) {
    const u32 craft = c.r[3], hit = c.r[4];
    if (!onNow() || !guestPtr(hit) || craft != craftNow() || pk32(hit + kHitType) != kIonHit) return false;
    const double amount = double(s32(pk32(hit + kHitAmount)));
    if (!(amount > 0)) return false;
    s_sinceHit = 0;
    bool stunned = false;
    if (s_stunLeft <= 0) {
        s_meter = std::max(0.0, s_meter - amount);
        if (s_meter <= 0) {
            startStun(s_set.time);
            stunned = true;
        }
    }
    if (s_hits.size() < 64) s_hits.push_back({amount, s_meter, stunned, pk32(hit + 0)});
    if (s_set.health) return false;
    const float hp = pkf(craft + kCraftHealth);
    c.r[3] = u32(s32(std::isfinite(hp) ? hp : 0.f));  // (Damage returns the health it has)
    return true;
}

void frame(Ctx& c, bool inMission, double dt) {
    const u32 craft = inMission ? craftNow() : 0;
    if (craft != s_craft) {  // a new mission, a respawn or a swap: a fresh meter, no stun
        if (s_stunLeft > 0 || s_sparks) endStun(craft && s_craft ? &c : nullptr);
        s_craft = craft;
        s_meter = s_set.points, s_sinceHit = 1e9;
    }
    if (!craft) return;
    if (s_wantSparks) {
        s_wantSparks = false;
        if (!s_sparks) s_sparks = ::rt::control::guestCall(c, gfn::IonSparksAttach, pk32(craft + 0x14), 0, 0);  // IonSparksAttach?(handle, kind 0, flag 0)
    }
    if (dt <= 0) return;
    if (s_stunLeft > 0) {
        s_stunLeft -= dt;
        if (s_stunLeft <= 0) {
            endStun(&c);
            s_meter = s_set.points;
        }
        return;
    }
    s_sinceHit += dt;
    if (s_sinceHit >= kRechargeDelay && s_meter < s_set.points) s_meter = std::min(s_set.points, s_meter + s_set.recharge * dt);
}

void filterPad(PADStatus& p1) {
    if (!s_stunnedNow.load(std::memory_order_relaxed) || p1.err != PAD_ERR_NONE) {
        s_floatFrames = 0;
        return;
    }
    // what you held when it hit (kept: momentum), and one gentle drift direction for this stun (mostly a slow yaw
    // with a little pitch)
    static double heldX = 0, heldY = 0, dirX = 0, dirY = 0;
    static u8 heldL = 0, heldR = 0;
    static u16 heldClicks = 0;
    static u32 seed = 0x9E3779B9u;
    if (s_floatFrames == 0) {
        heldX = p1.stickX, heldY = p1.stickY;
        heldL = p1.triggerLeft, heldR = p1.triggerRight;
        heldClicks = u16(p1.button & (PAD_TRIGGER_L | PAD_TRIGGER_R));
        seed = seed * 1664525u + 1013904223u;
        const double a = double(seed >> 8) / double(1u << 24) * 6.2831853;
        dirX = std::cos(a), dirY = 0.4 * std::sin(a);
    }
    const double t = double(s_floatFrames++) / 60.0;  // (input frames at 60 a second)
    const double u = std::clamp((t - 0.5) / 2.0, 0.0, 1.0), ease = u * u * (3.0 - 2.0 * u);
    const double k = 127.0 * std::clamp(double(s_driftNow.load()), 0.0, 1.0);
    p1.stickX = s8(std::lround(std::clamp(heldX + (k * dirX - heldX) * ease, -127.0, 127.0)));
    p1.stickY = s8(std::lround(std::clamp(heldY + (k * dirY - heldY) * ease, -127.0, 127.0)));
    p1.substickX = p1.substickY = 0;
    p1.triggerLeft = heldL, p1.triggerRight = heldR;
    p1.button = u16((p1.button & PAD_BUTTON_START) | heldClicks);
}

std::vector<Hit> takeHits() {
    std::vector<Hit> v;
    v.swap(s_hits);
    return v;
}

void bind(sol::state& lua) {
    sol::table player = ::rt::lua::apiTable(lua.lua_state(), "player");
    // player.set_ion_stun(on [, {points, time, recharge, health, drift}]): ion shots stun your craft (true) or only
    // take health, the game's own way (false). Default: on in custom levels, off in the original ones. true, or false and why
    player["set_ion_stun"] = [](bool on, sol::optional<sol::table> opt) -> std::tuple<bool, std::string> {
        Settings s = s_set;
        s.on = on, s.asked = true;
        if (opt) {
            const sol::table& o = *opt;
            if (sol::optional<double> v = o["points"]; v) {
                if (!(*v > 0) || *v > 1e6) return {false, "points is above 0"};
                s.points = *v;
            }
            if (sol::optional<double> v = o["time"]; v) {
                if (!(*v > 0) || *v > 120) return {false, "time is seconds, above 0 (at most 120)"};
                s.time = *v;
            }
            if (sol::optional<double> v = o["recharge"]; v) {
                if (!(*v >= 0) || *v > 1e6) return {false, "recharge is points a second, 0 or more"};
                s.recharge = *v;
            }
            if (sol::optional<bool> v = o["health"]; v) s.health = *v;
            if (sol::optional<double> v = o["drift"]; v) {
                if (!(*v >= 0 && *v <= 1)) return {false, "drift is 0 to 1"};
                s.drift = *v;
            }
        }
        const bool pointsChanged = s.points != s_set.points;
        s_set = s;
        s_driftNow = float(s.drift);
        if (pointsChanged || !on) s_meter = s.points;
        return {true, ""};
    };
    player["get_ion_stun"] = [](sol::this_state ts) {
        sol::table t = sol::state_view(ts).create_table();
        t["on"] = onNow(), t["points"] = s_set.points, t["time"] = s_set.time, t["recharge"] = s_set.recharge;
        t["health"] = s_set.health, t["drift"] = s_set.drift;
        return t;
    };
    // player.get_ion(): the ion meter left, its full value
    player["get_ion"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (!craftNow()) return {nilOf(ts), sol::make_object(ts, "not in a mission")};
        return {sol::make_object(ts, s_meter), sol::make_object(ts, s_set.points)};
    };
    player["set_ion"] = [](double v) -> std::tuple<bool, std::string> {
        if (!std::isfinite(v) || v < 0) return {false, "0 or more"};
        s_meter = std::min(v, s_set.points);
        return {true, ""};
    };
    // player.set_stunned(seconds): stuns your craft now (0: ends a stun); works with set_ion_stun off too
    player["set_stunned"] = [](double seconds) -> std::tuple<bool, std::string> {
        if (!craftNow()) return {false, "not in a mission"};
        if (!std::isfinite(seconds) || seconds < 0 || seconds > 120) return {false, "seconds, 0 to 120"};
        if (seconds == 0) {
            s_stunLeft = 0.001;  // (frame() ends it and removes the sparks, on the game's frame)
            return {true, ""};
        }
        startStun(seconds);
        s_stunLeft = seconds;
        return {true, ""};
    };
    // player.is_stunned(): true and the seconds left, or false
    player["is_stunned"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (s_stunLeft > 0) return {true, sol::make_object(ts, s_stunLeft)};
        return {false, nilOf(ts)};
    };
    // player.get_handle(): your craft's handle (world.damage, world.info, ...), or nil outside a mission
    player["get_handle"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return nilOf(ts);
        return sol::make_object(ts, double(pk32(craft + 0x14)));
    };
}

}  // namespace rt::lua::playerion
