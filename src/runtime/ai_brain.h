// Lua AI brains (ai_brain.cpp).
//
// Phase 0 (2026-12-06): Lua takes over where an AI craft flies; the game's own steering still flies it.
//   ai.control(h) marks a flying AI craft as Lua-driven. Every AI object with a mover steps it once a frame through
//   AiMoveStep 7FCE54F8 (r3 = its move control obj+0x10C: +0 the object, +8 a state block whose +4 is the mover
//   (AiGenericMove and kin, mover+0x54 = the object) and +0xC the mode: 0 record path, 1 flight group slot
//   (AiFlockSteer? 7FCE1C08), 2 the mover's order (vt+0x10 = AiMove::RunOrder? 7FCE25D4), 4 7FCE42CC). The hook
//   (hle_AiMoveStep) runs the game's step for everything else; for a Lua-driven craft it steers instead:
//     AiSteerToPoint? 7FCE0F50(mover, obj+0x84, &goal, &out, &arrived, 0, &mode; f1/f2 = FollowPlayer's constants
//     [r2-0x524C] / [r2-0x51F4], as wingmen.defend does), MtxOrthonormalize?(obj+0x84), AiSetSpeed? 7FCE1A80(mover,
//     obj+0x84; f1 target speed, f2 = mover+0x18 acceleration: eases obj+0xC0, velocity +0xB4 = forward x speed),
//     then the object's vt+0x1C (as the flight group step ends).
//   The craft stays in its flight group (the group just doesn't steer it); its guns are the game's (it still shoots).
//   Ground movers (mover+0x58 & 4: walkers, tanks) and crafts with no mover (a lone placed fighter) are not taken:
//   ai.state says why.
// Evade (2026-12-06, chosen: "both, script picks"): ai.evade(h, "jink" / "roll" / "both" / false, {when = "always" /
//   "aimed", size, pace, range, cone}) pushes the goal off its line before the steer: jinks = swerves to alternate sides
//   (a bit up or down) held 0.35-0.9 s; barrel rolls = one corkscrew turn round its line in 1.1 s while the matrix is
//   rolled round the nose (taken off again before the next steer, so the game's steering never sees it). "aimed": only
//   while the player's craft points at it within range/cone (and 1.5 s after); ai.state threat / threat_dist /
//   threat_aim. Flight groups only jink (their leader is invisible; the fighters follow in formation).
// Custom missions only (2026-12-06): ai.control refuses outside a custom level.
//
// Threads: everything on the game's thread (Lua calls, frame, the hook).
#pragma once
#include <string>
#include <vector>
#include "ctx.h"
#include "lua_core.h"

namespace rt::aibrain {
// Game thread, from hle_AiMoveStep: true = this object is Lua-driven and was steered (skip the game's step).
bool step(Ctx& c);
// Game thread, from hle_OBJflockUpdate: OBJflock::Update turns and moves its members itself, so a Lua-driven member's
// matrix, velocity and speed are kept before it and put back after it (or the result of a steer Lua made inside it).
void flockUpdate(Ctx& c);
// Game thread, once a frame (lua_update.cpp): drops crafts that are gone, and all of them when the mission ends.
void frame(Ctx& c, bool inMission, double dt);
// Lua-driven (ai.control) right now, by handle; release = ai.release(h) (shuttle.cpp: ai.park takes it from Lua)
bool driven(u32 handle);
void release(u32 handle);
// ai.target spots for the editor's drawing (an arrow on the ground pointing its yaw, its name): any thread
struct TargetMark { float x = 0, y = 0, z = 0, yaw = 0; std::string name, side; bool ready = false; };
std::vector<TargetMark> targetMarks();
}  // namespace rt::aibrain

namespace rt::lua::aibrain {
// The table `ai` (lua_core.cpp start)
void bind(sol::state& lua);
// Ctrl+R: every Lua-driven craft goes back to the game's AI.
void reset();
}  // namespace rt::lua::aibrain
