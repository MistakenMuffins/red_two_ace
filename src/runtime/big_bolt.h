// Big bolts, area blasts and cloud flashes (thread "Add orbital bombardment mod", 2026-12-09): the engine pieces a
// Lua mod needs for a capital ship's bombardment (mods\orbital_bombardment does the bombardment itself: when, where,
// how many, colours, the ship), usable by any mod.
//
//   fx.bolt{ from = {x, y, z}, to = {x, y, z}, colour = "#ff2a1a", width = 1, length = 600, bolts = 1, speed = 3000,
//               ground = false, cloud_glow = 1, light = true, on_hit = function(x, y, z) end }  -> id, or nil and why
//       A big laser bolt (a teardrop: round thick head, white middle, solid rim of its colour, tail thinning to
//       nothing; no glow round it), or a line of `bolts` of them one after the other (gaps 2/3 of `length`), flying from `from` to
//       `to`. ground = true: `to` goes down (or up) onto the ground under it first. on_hit runs once, where the first
//       bolt arrives (the mod plays its explosion there, fx.effect, and hurts things, fx.blast). Seen from under
//       the cloud layer only the part under it is drawn, from over it only the part over it; where it comes through
//       the layer the clouds flash in its colour (the fog engine's 3D clouds take it as light, the flat ones get a
//       glow). With the lighting engine on, its head and that flash light the world. Next frame; game time.
//   fx.bolt_stop([id])  -> true / false (no id: all)
//   fx.blast{ x =, y =, z =, radius = 200, damage = 400, owner = handle, hurt_player = true }  -> true, or false and why
//       Next frame: every object within radius takes damage x (1 - distance / radius) (hardpoints::blastAt, the
//       game's own damage; owner = who gets the kills, none by default), the player's craft too unless hurt_player
//       = false.
//   fx.superlaser{ from = {x, y, z}, to = {x, y, z} | target = handle, time = 1, width = 1, dish = 1, colour = "#3cff4c",
//               sound = true, light = true, linger = 0, on_hit = function(x, y, z [, handle]) end, on_end = function() end }
//       -> id, or nil and why. The Death Star's shot, timed as the Battle of Endor opening scene plays it (l09/01c01
//       frames 100-150, API\research\superlaser\SUPERLASER.md): seven thin beams from a ring round the dish come in,
//       meet in front of it, the main beam reaches the target and is cut off; the dish keeps glowing. The scene's own
//       sounds (charge 0x1F9 x3, fire 0x1F8, hit 0x1F6). time = 2: twice as slow. on_hit when the beam arrives (frame
//       135; the mod does the damage), on_end at frame 150 + linger seconds. target: it follows it until the beam is there.
//       width: the main beam's thickness, dish: the size of the ring of beams and the glow (both x 2 % of the distance).
//       Everything is drawn in the world, so `from` must be nearer than the game's far clip (a sky backdrop's Death
//       Star: a point on the way to it, well inside the level).
//   fx.superlaser_stop([id])  -> true / false (no id: all)
//   fx.beam{ from = end, to = end, width = 4, colour = "#ff2a1a", core = 0.45, glow = 0, alpha = 1, caps = 1,
//               light = true, time = -1, fade = 0.15 }  -> id, or nil and why          (2026-12-18, B-wing focus cannon)
//       A straight beam that Lua drives, drawn as fx.bolt's bolts: a solid rim of its colour, a white core (core: its
//       share of the width), round glows on both ends (caps x width); glow > 0: soft all through (soft colour + white middle, a glow x 4 wide, no hard edge). An end is a point {x, y, z} or rides an object:
//       {attach = handle, offset = {right, up, forward}} (its own axes), found again every frame, so it stays on a
//       moving ship; when that object is gone the beam fades out. time > 0: fades out by itself after that many
//       seconds (fade: how long fading takes). light: its `to` end lights the world (lighting engine on). Max 64.
//       (2026-12-20, part 2) pulses = n: bulges sliding from -> to (pulse_speed trips/s 1.5, pulse_size x width 4);
//       swirl = 0..4: short jagged electric arcs scattered all along it at random (more with a higher swirl;
//       swirl_radius x width 0.7 out, swirl_wave world units per kink, default 5 x width, a new pattern swirl_spin x 2.2
//       times a second, default 9), the first 400 kinks from the `from` end.
//   fx.beam_set(id, { from =, to =, width =, colour =, core =, glow =, alpha =, caps =, light =, time =, fade = })
//       -> true, or false and why. Any field left out stays as it is (time restarts its clock).
//   fx.beam_stop([id [, fade]])  -> true / false: fades out over `fade` s (default its own; 0 at once); no id: all
//   fx.beams()  -> { {id =, from = {x, y, z}, to = {x, y, z}, fading =}, ... }
//   world.raycast(from, to) / world.raycast{ from =, to = | dir =, range = 5000, objects = true, ground = true,
//               ignore = {handles}, ignore_player = true }
//       -> {x, y, z, nx, ny, nz, distance, kind = "ground" | "water" | "object", handle} at the first thing the line
//       meets, or nil. The game's own test as a laser bolt asks it (CollisionRay 0x7FCACF80 -> CollisionSweep
//       0x7FCACD0C, flags 2 objects + 8 world shapes, the bolts' category list), so solid placed models, tree trunks,
//       shields and a custom level's water count too (model_collision.cpp's hook). Game thread, any time Lua runs.
//   env.cloud_flash{ x =, y =, z =, radius = 1500, colour =, brightness = 6, time = 0.6 }  -> true
//       A flash of light inside the cloud layer at that point, fading out over `time` (the 3D clouds; custom levels).
//
// Game thread: frame (lua_update.cpp, after hardpoints::frame), draw (hle_SprayParticlesDraw, after boltglow::draw).
// Everything waits while the game is paused and goes when the mission changes or Lua reloads.
#pragma once
#include "ctx.h"

namespace sol {
class state;
}

namespace rt::bigbolt {
void frame(Ctx& c);
void draw();
void clear();
}  // namespace rt::bigbolt

namespace rt::lua::bigbolt {
void bind(sol::state& lua);  // fx.bolt / bolt_stop / superlaser / superlaser_stop / blast / beam / beam_set / beam_stop / beams, world.raycast, env.cloud_flash (lua_core.cpp, after env::bind)
void reset();                // Lua reloading: all of them go
}  // namespace rt::lua::bigbolt
