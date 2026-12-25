// The hold-B charged shot for every player craft (thread "Make the hold-B ion shot hookable", 2026-12-20).
// Decode and plan: API\research\charged-shot\CHARGED-SHOT.md. Craft file fields: objects.h ChargedShot.
//
// Every craft's secondary goes through WeaponTrigger 7FC397D4 (hle here, the game's logic written out): a tap fires the
// secondary on release, a hold past ChargeStart charges (with the craft's hum), and the release fires the charged shot
// (by the game's rule only at a full charge). The B-wing, Y-wing and T-16 fire their own ion cannon (WeaponTrigger
// returns 2 to them); any other craft whose file says "ChargedShot": "ion" fires a generic charged ion shot from here;
// "lua" (or player.set_charged_shot("lua")) fires nothing: a mod takes the release (charge_release event).
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

namespace rt::charged {
// Lua events, queued on the game thread (WeaponTrigger), handed over by lua_player.cpp frame():
// kStart "charge_start", kTick "charge" (every charging frame), kRelease "charge_release"
struct Event {
    int kind = 0;
    float charge = 0;  // 0..1 (1 = full)
    float time = 0;    // seconds charged
    bool full = false, fired = false;
    std::string mode;  // "native", "ion", "lua"
};
constexpr int kStart = 0, kTick = 1, kRelease = 2;
std::vector<Event> takeEvents();
// player.set_charged_shot(mode [, hum]): this Lua session's mode for the player's craft over its file's ("native",
// "ion", "none", "lua"; "" = the file's again). hum false: no charge hum while charging (the mod plays its own)
bool setMode(const std::string& mode, bool hum);
// The mode in use for the player's craft ("native", "ion", "none", "lua"; "" no craft)
std::string modeName(u32 craft);
// Seconds from the start of charging to full, and the hold before charging starts (the craft's file; 1.5 / 0.3)
double chargeTime(u32 craft);
double chargeStart(u32 craft);
// Lua reload: the override and the queue go
void reset();
// Every frame (lua_player.cpp frame): a charge hum of ours left playing (the craft gone, swapped, no secondary
// update since) is stopped
void frame(Ctx& c);
}  // namespace rt::charged
