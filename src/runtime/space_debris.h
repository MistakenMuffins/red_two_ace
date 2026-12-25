// Space battle debris stays (thread "Leave ship debris in space battles", 2026-12-09; step 1 of 3).
//
// When a TIE dies, OBJtie*::BreakApart? 7FCF5C98 throws 1-4 OBJtieWingDebris pieces (wings, the ball's halves). The
// game's OBJtieWingDebris::Update 7FCF8214 (hooked: hle_TieWingDebrisUpdate) counts each piece's life (+0x104) down,
// fades it out over its last second (ModelSetAlpha? 7FC108E8) and removes it, and pulls it down with the gravity vector
// 0x7FDCE480 (0,-100,0 a second, unless the piece curves: +0x110). With debris on, in space (no ground under the piece,
// as worldspawn::groundHeight), the piece is kept instead: its life never runs out, gravity is cancelled, it slows to a
// lazy drift and spin, and its smoke trail (+0x111) stops after a few seconds. So the battle fills up with wreckage.
// Past `max` pieces the oldest ones fade away the game's way (life set to 1 s). Ground maps keep the game's own pieces.
//
// Lua (LUA-API.md "Space debris", mods\space_debris):
//   debris.set{ on = true, max = 120, keep_time = 0 (seconds; 0 = for the whole battle), drift = 12 (speed it slows to),
//               settle = 4 (seconds to slow down), spin = 0.4 (radians a second it slows to), smoke_time = 3 }  -> true
//       Keys left out keep their value.
//   debris.get()          -> the settings
//   debris.count()        -> pieces kept now
//   debris.clear()        -> how many: every kept piece fades away now
//   debris.pull(x, y, z, radius, speed)   -> how many: every piece within radius flies to the point (call it each frame)
//   debris.burst(x, y, z, radius, speed)  -> how many: every piece within radius is thrown out, each its own way
// The imploder uses the same three below: it breaks the TIEs it catches apart, holds their pieces in its core and
// throws them out at its end (hardpoints.cpp implodeStep, weapon file "BurstSpeed").
//
// Game thread only (the hook, the implosion, Lua).
#pragma once
#include "ctx.h"

namespace sol {
class state;
}

namespace rt::spacedebris {
bool before(Ctx& c, u32 piece);  // hle_TieWingDebrisUpdate, before the game's Update: true = run after() too
void after(u32 piece);           // after the game's Update, for such a piece: gravity off, slow drift and spin
// A TIE's own wreck pieces thrown out as its death may do (OBJtie*::BreakApart? 7FCF5C98); it lives on, so destroy it
// next. false: not a TIE with pieces, or too many pieces about. below: control.h guestCall
bool breakApart(Ctx& c, u32 obj, u32 below = 0);
size_t pull(const double at[3], double radius, double speed);   // debris.pull
size_t burst(const double at[3], double radius, double speed);  // debris.burst
}  // namespace rt::spacedebris

namespace rt::lua::spacedebris {
void bind(sol::state& lua);  // the table debris (lua_core.cpp)
void reset();                // Lua reloading: debris off, kept pieces fade away
}  // namespace rt::lua::spacedebris
