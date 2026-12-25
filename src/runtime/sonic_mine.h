// Rebel Strike's sonic mine (WPNsonicMine), ported from its code: API\research\rebel-strike-weapons\RS-WEAPONS.md 2c.
// A weapon file with "Shockwave": { ... } (objects.h Shot::Implode, shell) fires a dumb torpedo (hardpoints.cpp); from
// then on this drives it as RS's WPNsonicMine::Update does: it flies StopAfter s (1.2) or until it hits something,
// vanishes and charges (0.74 s: a glow, the game's sound fading out, a thin streak collapsing into a small disc, two
// columns up and down), then bursts (a glow, the boom, RS's shockwave ring) and a kill band grows in the plane of the
// craft's wings at launch. The ring, the pillar and the columns are RS's own models ("rs:SFXShockWave",
// "rs:SFXBlackHole", "rs:SFXWaterSplash", made from the player's disc by rs_import.cpp; without the disc they are left
// out), drawn with RS's FX parameters (StaticInitFX 7F312318). Game thread; game time (everything waits while paused).
#pragma once
#include "ctx.h"
#include "lua_core.h"
#include "objects.h"

namespace rt::sonicmine {
// hardpoints.cpp, when torpedo `obj` (owner: the shooter's handle) was fired from a "Shockwave" weapon file
void watch(u32 obj, u32 owner, const objects::Shot::Implode& m);
// hardpoints.cpp frame, every frame
void frame(Ctx& c);
// A mine that bursts at a point, with no torpedo or craft (Lua world.sonic_mine; 2026-12-10, trailer shots: "use the
// real sonic mine"): it starts charging at once (RS's 0.74 s, then the boom, ring and band) at `pos`, its plane across
// `up`; `owner` (a game handle, 0 none) is spared with its team unless Friendly. Works in the editor's edit mode too.
void burst(const double pos[3], const double up[3], u32 owner, const objects::Shot::Implode& m);
}  // namespace rt::sonicmine

namespace rt::lua::sonicmine {
// world.sonic_mine(x, y, z [, {up = {x, y, z}, owner = game handle, file = "sonic_mine", shape = "disc" | "sphere",
// friendly = bool}]) -> true, or false and why
void bind(sol::state& lua);
}
