// Player landing and take-off (2026-12-22): see player_land.h and API\LUA-API.md "Landing and take-off".
//
// The game's own states, as the ship-swap cone drives them (OBJcraftSelect::Update 7FCFC10C):
//   LandStart? (craft vt +0x1F8: craft, carrier handle r4, target pose r5; only from state 0 flying): state 3, the
//     target pose (0x44 bytes as craft +0x84: rows right, up, nose, then the position at +0x24) into +0x650, start
//     pose / speed kept, the wings / S-foils to the landing pose (vt +0x1E8).
//   LandUpdate? (vt +0x200, state 3): eases from the start to the target pose over cfg +0xF0 (3 s, every craft), then
//     LandStop? (vt +0x1F0): state 5, parked, speed and velocity 0. Ends early (vt +0x20C) when the carrier is gone.
//   LaunchStart? (vt +0x1EC: craft, carrier r4, pose r5; not from state 4): state 4, speed 0; each craft's own
//     override opens its wings (X-wing: S-foils). LaunchUpdate? (vt +0x208, state 4): 3 s speeding up along the
//     carrier's up row (+0x90) to cruise speed, then state 0 flying.
// The target is a world pose (the cone gives its spot each frame, vt +0x1FC); the carrier only has to stay alive and
// gives the launch its up. Here the carrier is the craft itself: it never goes, and its up is straight up when parked.
#include "player_land.h"
#include "control.h"
#include "world_spawn.h"

#include "game_addrs.h"
#include "runtime.h"

#include <cmath>
#include <optional>
#include <string>
#include <tuple>

namespace rt::lua::playerland {
namespace {

constexpr u32 kState = 0x370;       // craft state (playercraft_state): 0 flying, 3 landing, 4 taking off, 5 landed
constexpr u32 kMatrix = 0x84;       // rows right, up, nose (3 x 12 bytes), position +0x24
constexpr u32 kPoseSize = 0x44;     // the pose LandStart? / LaunchStart? copy
constexpr u32 kVtLandStart = 0x1F8, kVtLaunchStart = 0x1EC;
constexpr u32 kFlying = 0, kLanded = 5;  // (3 landing, 4 taking off)
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr double kHeight = 4.0;     // default: the craft's middle this far over what it sets down on

u32 craftNow() {
    const u32 c = pk32(gaddr::kPlayer);
    return guestPtr(c) ? c : 0;
}

struct Land {
    std::optional<double> x, y, z, yaw;
    double height = kHeight;
};
std::optional<Land> s_land;
bool s_takeOff = false;

// the craft's virtual vt (craft, its own handle as the carrier, pose)
void callVirtual(Ctx& c, u32 craft, u32 vt, u32 pose) {
    const u32 fn = pk32(pk32(craft + 0x80) + vt);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = craft, t.r[4] = pk32(craft + 0x14), t.r[5] = pose, t.ctr = fn; },
                             [](Ctx& t) { dispatch(t, t.ctr); });
}

void land(Ctx& c, u32 craft, const Land& l) {
    const double px = pkf(craft + kMatrix + 0x24), py = pkf(craft + kMatrix + 0x28), pz = pkf(craft + kMatrix + 0x2C);
    const double x = l.x.value_or(px), z = l.z.value_or(pz);
    double y = 0;
    if (l.y) y = *l.y;
    else if (double gy; ::rt::worldspawn::surfaceHeight(c, x, z, gy, craft)) y = gy + l.height;
    else y = py;
    // level, facing yaw (else its own heading), with the handedness of its own rows
    auto row = [&](int i, int k) { return double(pkf(craft + kMatrix + 12 * i + 4 * k)); };
    const double f0x = row(2, 0), f0y = row(2, 1), f0z = row(2, 2);
    const double yaw = l.yaw ? *l.yaw * kDeg : std::atan2(f0x, f0z);
    const double fx = std::sin(yaw), fz = std::cos(yaw);
    // right = up x nose (as custom_level's setCraftPose), flipped when the craft's own rows go the other way
    double rx = fz, rz = -fx;
    const double u0x = row(1, 0), u0y = row(1, 1), u0z = row(1, 2);
    const double hand = (u0y * f0z - u0z * f0y) * row(0, 0) + (u0z * f0x - u0x * f0z) * row(0, 1) + (u0x * f0y - u0y * f0x) * row(0, 2);
    if (hand < 0) rx = -rx, rz = -rz;
    const u32 pose = ::rt::control::guestScratch(c) + 0x100;
    for (u32 i = 0; i < kPoseSize; i += 4) wr32(pose + i, pk32(craft + kMatrix + i));
    const double rows[3][3] = {{rx, 0, rz}, {0, 1, 0}, {fx, 0, fz}};
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) wrf(pose + 12 * i + 4 * k, rows[i][k]);
    wrf(pose + 0x24, x), wrf(pose + 0x28, y), wrf(pose + 0x2C, z);
    callVirtual(c, craft, kVtLandStart, pose);
    logf("land", "player.land: to x %.1f y %.1f z %.1f facing %.0f -> state %u", x, y, z, yaw / kDeg, pk32(craft + kState));
}

void takeOff(Ctx& c, u32 craft) {
    const u32 pose = ::rt::control::guestScratch(c) + 0x100;
    for (u32 i = 0; i < kPoseSize; i += 4) wr32(pose + i, pk32(craft + kMatrix + i));
    callVirtual(c, craft, kVtLaunchStart, pose);
    logf("land", "player.take_off -> state %u", pk32(craft + kState));
}

}  // namespace

void reset() {
    s_land.reset();
    s_takeOff = false;
}

void frame(Ctx& c, bool inMission) {
    const u32 craft = inMission ? craftNow() : 0;
    if (!craft) return reset();
    if (s_land) {
        const Land l = *s_land;
        s_land.reset();
        if (pk32(craft + kState) == kFlying) land(c, craft, l);
    }
    if (s_takeOff) {
        s_takeOff = false;
        if (pk32(craft + kState) == kLanded) takeOff(c, craft);
    }
}

void bind(sol::state& lua) {
    sol::object po = lua["player"];
    sol::table player = po.is<sol::table>() ? po.as<sol::table>() : lua.create_named_table("player");
    // player.land([spot [, options]]) -> true, or false and why. Starts at the next frame.
    player["land"] = [](sol::optional<sol::table> spot, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "no craft"};
        if (pk32(craft + kState) != kFlying) return {false, "not flying"};
        if (s_land || s_takeOff) return {false, "a landing or take-off is waiting"};
        Land l;
        auto num = [](const sol::table& t, const char* k) -> std::optional<double> {
            const sol::optional<double> v = t[k];
            return v && std::isfinite(*v) ? std::optional<double>(*v) : std::nullopt;
        };
        if (spot) l.x = num(*spot, "x"), l.y = num(*spot, "y"), l.z = num(*spot, "z"), l.yaw = num(*spot, "yaw");
        if (opts) {
            if (const auto h = num(*opts, "height")) l.height = *h;
            if (!l.yaw) l.yaw = num(*opts, "yaw");
        }
        s_land = l;
        return {true, ""};
    };
    // player.take_off() -> true, or false and why (only when landed: player.get_state() 5). At the next frame.
    player["take_off"] = []() -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "no craft"};
        if (pk32(craft + kState) != kLanded) return {false, "not landed"};
        if (s_land || s_takeOff) return {false, "a landing or take-off is waiting"};
        s_takeOff = true;
        return {true, ""};
    };
}

}  // namespace rt::lua::playerland
