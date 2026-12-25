// The game's liquid plane: the Maw's lava, Kothlis's sea (liquid.cpp; Lua terrain.get_liquid / set_liquid /
// reset_liquid / is_in_liquid). Research API\research\maw-lava\MAW-LAVA.md.
//
// How the game has it: a heightmap whose header has +0x47E on has one flat liquid plane. WaterInit? 7FCC6D00 puts its
// height at 0x80095FC8 and calls LiquidSurfaceCreate? 7FD416C8 (outputs r3 / r4: the map's water block +0xC / +0x10),
// which picks the look by the level number (0x7FDE822C): 4 the Maw = lava (water/lavacol1, lava1, lava_ref, flags off),
// 6 Kothlis / 0x11 / 7 Academy = water. It makes the 0xA4-byte surface object [0x80096240] and writes a row of shared
// look values (bump scales, flow angles, fades, two colours, the kind-29 mesh warp) that LiquidSurfaceDraw? 7FD41D60
// reads every frame. LiquidSurfaceFree? 7FD41D14 drops the object at level unload.
// What this file adds (hle LiquidSurfaceCreate, hooks.txt): the level's own values kept (reset_liquid); a style swap
// frees the surface and makes it again with the other style's level number in place for the call (the game's own
// textures and numbers for that style); the look values written at once or faded over seconds (frame).
// Game thread.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::liquid {
void frame(Ctx& c);  // fades (lua_update.cpp, every frame)
}  // namespace rt::liquid

namespace rt::lua::liquid {
// Adds terrain.get_liquid / set_liquid / reset_liquid / is_in_liquid (lua_core.cpp start)
void bind(sol::state& lua);
}  // namespace rt::lua::liquid
