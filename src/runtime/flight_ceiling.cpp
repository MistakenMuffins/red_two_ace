// An extra flight ceiling for the player's craft: see flight_ceiling.h.
#include "flight_ceiling.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <cmath>

namespace rt::flightceil {
namespace {
constexpr gaddr::GameAddr kBoundsFlag{0x7FDEFF08u};  // byte: the level has a bounds box (CraftAltitudeLimit runs)
constexpr gaddr::GameAddr kBoxMinY{0x7FDEFF10u};     // the box's min y: CraftAltitudeLimit's floor
constexpr gaddr::GameAddr kLevelNum{0x7FDE822Cu};    // the level running (and its part, +4)
constexpr gaddr::GameAddr kLevelPart{0x7FDE8230u};
constexpr u32 kGroundLevel = 13;                     // a level CraftAltitudeLimit runs on (the custom levels' host)
std::optional<double> s_ceiling;

bool spaceLevel(u32 level, u32 part) {  // (CraftAltitudeLimit's own list: it does nothing on these)
    return level == 2 || level == 5 || level == 9 || level == 12 || (level == 4 && part == 0) || (level == 8 && part == 0) ||
           (level == 10 && part == 1);
}
bool mine(u32 craft) { return s_ceiling && craft && craft == rd32(gaddr::kPlayer) && rd32(gaddr::kMainMode) == 3; }
}  // namespace

void set(std::optional<double> height) {
    if (height && !std::isfinite(*height)) height.reset();
    s_ceiling = height;
}
std::optional<double> get() { return s_ceiling; }

void clampMax(Ctx& c, u32 craft) {
    if (mine(craft) && c.f[1] > *s_ceiling) c.f[1] = *s_ceiling;
}

void altitudeLimit(Ctx& c) {
    const u32 craft = c.r[3];
    if (!mine(craft)) {
        gfn::CraftAltitudeLimit_orig(c);
        return;
    }
    // (only for this call: the bounds flag on, no floor where the level has no box, a space level run as a ground one)
    const u8 flag = rd8(kBoundsFlag);
    const u32 floorBits = rd32(kBoxMinY), level = rd32(kLevelNum);
    const bool space = spaceLevel(level, rd32(kLevelPart));
    if (!flag) wr8(kBoundsFlag, 1), wrf(kBoxMinY, -1.0e9);
    if (space) wr32(kLevelNum, kGroundLevel);
    gfn::CraftAltitudeLimit_orig(c);
    if (space) wr32(kLevelNum, level);
    if (!flag) wr8(kBoundsFlag, 0), wr32(kBoxMinY, floorBits);
}
}  // namespace rt::flightceil
