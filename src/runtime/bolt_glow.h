// Laser bolt glow (thread "Add custom weapons", 2026-12-08: "make the laser bolts glow brighter, a separate mod").
// The game draws its bolts after the world pass's bloom (LaserBoltsDraw? 7FC6ED24 runs after SprayParticlesDraw? in all 3
// world paths), so glow masks can't give them a halo. Instead every flying bolt gets a soft halo drawn by us: an inner
// and an outer glow along its streak plus a glow ball at its head, in the bolt's own colour (bolt_end.h colourOf),
// added onto the picture (the bridge's particle batch, additive), and its light (lighting.cpp, custom levels with
// lighting on) is made brighter. Off until a mod turns it on (mods\laser_glow):
//   fx.bolt_glow{ on =, strength = 0..4, width = 0.2..5, light = 0..5, who = "all" | "player" | "ai" }
//   fx.bolt_glow() -> the settings now. Back to off when Lua reloads.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::boltglow {
// Once per world pass (hle_game.cpp hle_SprayParticlesDraw, before the bolts are drawn): the halos
void draw();
// lighting.cpp: the bolt lights' brightness x this (1 while off)
float lightGain();
}  // namespace rt::boltglow

namespace rt::lua::boltglow {
void bind(sol::state& lua);  // fx.bolt_glow (bolt_end.cpp's bind)
void reset();                // Lua stopping: off
}  // namespace rt::lua::boltglow
