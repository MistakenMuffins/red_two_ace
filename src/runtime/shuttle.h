// Shuttles, landers and the cargo drop for Lua. Custom missions only.
//
// The Imperial landers as _custom copies (world.spawn custom = true; world_spawn.cpp kCustomCopies):
//   lander_custom (class 0xA1, OBJimperialLander) and atst_lander_custom (0xA2, OBJimperialATSTLander: carries the
//   cargo box). Their own Update still runs (the game's mover, hum, dust, the AT-ST lander's 32-unit hover and box
//   carry), but their landing script never does: madeCustom sets the state +0x1FC to -1, which
//   OBJimperialLander::Update 7FD2170C skips. Lua flies them (ai.control) and works their gear (lander.gear); when no
//   Lua flies them they hover where they are.
//
// Lua (game thread; the changes are made at the next frame):
//   lander.gear(h, t [, instant])  gear / legs: 1 flight pose, 0 landed. Eases at the game's 0.5 a second
//   lander.drop(h)                 the AT-ST lander lets go of its box (the game's DropCargo 7FD224FC: LanderBoxRelease)
//   lander.box(h)                  the box's handle, or nil
//   lander.box_state(box)          { falling, landed, door = 0..1, open }
//   lander.state(h)                { gear, gear_target, box, custom, parked }
//   ai.wings(h, open [, instant])  winged AI crafts (Lambda shuttle 0x75, AI X-wing / B-wing): the game's WingsOpen?
//                                  7FCE0804 / WingsClose? 7FCE08D4 (vt +0x6C / +0x70); ai.wings(h) -> now, target (0..1)
//   ai.park(h [, on, {height}])    on the ground at its spot (a lander hovers 32 over it, as the game's does), level,
//                                  stopped, asleep (flag 0x10, as world.freeze) once its wings / gear are done;
//                                  takes it from ai.control. false = awake again where it is
//   ai.land_wings(h, "up" / "down")  (and the global landWings) the craft's landing pose: Lambda wings folded / open,
//                                  lander gear down / up, X-wing S-foils closed / open (Lua, in bind)
//   ai.land(h, spot [, {time, height, wings, within}])  the ship-swap pickup landing (phase 3): from where it is it eases
//                                  onto spot (a target name / id or {x, z [, yaw]}: on what stands there, a platform
//                                  too) in `time` (3 s), holds 0.5 s, is parked; within: all of it in that many s
//   ai.takeoff(h [, {height, time, wings}])  unparked, straight up `height` (150) with the same ease
//   ai.landing(h)                  "landing" / "taking_off" / "parked" / nil
//   ai.drop_cargo(h, spot [, opts]) (phase 4, Lua) lands, drops its box, cargo (default an AT-ST) out when the doors
//                                  open, takes off again; ai.drop_state(h)
//   ai.flyby_drop(h, spot [, opts]) Rebel Strike's mid-air drop (RS-FLYBY-DROP.md): never stops; brakes across the spot,
//                                  lets the box go `height` up while moving, speeds off climbing; cargo where the box
//                                  lands (Lua over ai._flyby: the Move with flyby set); ai.flyby_stage(h)
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::shuttle {
// world_spawn.cpp, right after it made a _custom lander (no guest calls: the next frame finishes it)
void madeCustom(u32 obj, u32 cls);
// Game thread, once a frame (lua_update.cpp, after aibrain::frame)
void frame(Ctx& c, bool inMission, double dt);
// The cutscene scrub's LAND / TAKE OFF (cutscene.cpp; game thread):
// - wingsOf: its wings (a winged AI craft, +0x1EC) or gear (a _custom lander): 1 flight pose, 0 landed; NaN: none
// - setWings: snaps them there (the clips set and the model posed, as WingsOpen?'s instant branch)
// - scrubPose: where obj is t s into an ai.land onto (x, z, yaw) within `within` s (land) or an ai.takeoff of
//   `within` s, from where it is now: the same steps (1/60 s) as playing, nothing written. Its place, unit rows (right,
//   up, nose) and wings (in: at the start, out: at t; the fold at the descent's start). surface: the height it sets
//   down on (NaN: found there, as ai.land). false: no pose
float wingsOf(u32 obj);
bool ownsBox(u32 obj);  // a lander box shuttle.cpp carries / keeps (world_spawn's parts leave it alone)
void setWings(Ctx& c, u32 obj, float v);
// - wingsEase: wings / gear at `from` after `seconds` moving to `to` at the game's own rates (the winged craft Update's
//   step, 60 a second): the scrub's WINGS UP / DOWN
float wingsEase(float from, float to, double seconds);
bool scrubPose(Ctx& c, u32 obj, bool land, double x, double z, double yaw, double within, double t, double pos[3], double rows[9],
               float& wings, double surface);
}  // namespace rt::shuttle

namespace rt::lua::shuttle {
void bind(sol::state& lua);  // after aibrain::bind (adds to `ai`)
void reset();
}  // namespace rt::lua::shuttle
