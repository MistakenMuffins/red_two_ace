// Wingman tuning (wingman_tune.cpp): multipliers for your wingmen's combat speed, damage dealt and taken,
// rate of fire, aim and weapon range, set by mods through wingmen.tune. All 1.0 = the stock game (every
// hook then just calls the original). See API\research\wingmen\WINGMAN-TUNING.md.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::wtune {
// hle_ObjectDamage (object_track.cpp): call before the original with the object (r3) and hit (r4);
// after it, call damageAfter with the returned token. Scales hits from and on wingmen.
struct DamageToken {
    u32 hit = 0;
    u32 amountBefore = 0, amountWritten = 0;
    u32 typeBefore = 0, typeWritten = 0;
    bool amount = false, type = false;
};
DamageToken damageBefore(u32 obj, u32 hit);
void damageAfter(const DamageToken& t);

// hle_AiGunUpdate (hle_game.cpp): before the original (and cheats::aiGunUpdate) with the gun (r3) and
// dt (f1): a wingman's gun runs its countdown faster / slower and gets its range scaled for the call.
struct GunToken {
    u32 gun = 0;
    u32 rangeBefore = 0, rangeWritten = 0;
    bool range = false;
};
GunToken gunBefore(u32 gun, double dt);
void gunAfter(const GunToken& t);

// Guest thread, once a frame (lua_update.cpp): writes the speed and aim constants (stock outside missions).
void frame(bool inMission);
}  // namespace rt::wtune

namespace rt::lua::wtune {
// wingmen.tune / wingmen.tuning (lua_core.cpp start, after player::bind made `wingmen`)
void bind(sol::state& lua);
// Everything back to 1.0 (lua_core.cpp reload: the mod that set them may be gone)
void reset();
}  // namespace rt::lua::wtune
