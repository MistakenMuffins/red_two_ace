// Model nodes from Lua: where a node of an object's model is now, its animation included (2026-12-14).
// Any object with a model (+0xC8).
//
//   world.get_node_position(h, node) -> x, y, z (world), or nil and why
//   world.set_node_hidden(h, node [, on = true]) -> true, or false and why: that node's pieces are not drawn
//   world.is_node_hidden(h, node) -> true while hidden
//
// Through the game's own ModelNodeMatrix 7FC1171C (the object's matrix +0x84 x the node's posed matrix), as the walkers'
// head mount (walker.cpp). Nodes are the model's own numbers (the AT-AT's head 0x93, research\atat\ATAT-HEAD-MESHES.md); node 0 is the
// object itself.
#pragma once
#include "ctx.h"
#include "lua_core.h"

// Hiding: around each ModelDraw of the object's model (terrain.cpp hle_ModelDraw) the hidden nodes' posed matrices
// ([model +0xC +0x14C] + (node - 1) x 0x30) get a zero 3x3 (the translation kept), so every vertex of their meshes
// lands on one point; restored after the draw (collision, positions and the animation see the real pose). The game
// builds a model's matrix palette at its first draw of a frame (ModelDrawMeshes? 7FD25E08), so every draw is covered.
// Node numbers are the model's own; e.g. the AT-AT: head 0x93, chin guns 0x8E / 0x91, neck 0x87-0x89, body 0x99
// (research\atat\ATAT-HEAD-MESHES.md).
namespace rt::modelnodes {
void drawBegin(u32 model);  // (terrain.cpp hle_ModelDraw, r3 = the model handle)
void drawEnd();
void reset();               // every hidden node shown again (Lua reloads, level unload)
// LOOK POINT (2026-12-20: a B-wing's wing change "keeps its origin point in the center, off-setting the
// camera/model. Since the camera is locked on its origin, theres no way to move the camera or keyframe"): where an
// object's body is drawn now, for the cameras and tools that frame / follow / turn it. Its origin (+0xA8) for every
// object but those whose animation swings the body off it: the B-wing (vt 0x7FDD2EC0), whose folding (wings 0, landing
// pose) turns the whole body 90 degrees about the cockpit (measured on a placed B-wing, local right / up / nose: the
// cockpit node 16 at (0, 7.1, 2.9) both ways; wing tip node 14 at (0.5, -8.0, 3.7) open, (-15.4, 7.0, 3.7) folded).
// Its look point is the middle of nodes 14 and 16 as posed now (about the origin when open), on the origin's nose
// plane. The game's origin, collision, AI and saves stay as they are.
// Nudges: engine_scripts\look_point.json beside the exe (bwing_open_* / bwing_folded_*: units right / up / forward in
// its own axes, blended by its wings; live, no rebuild).
// lookPoint: any thread; the posed offset comes from lookFrame (game thread, once a frame) for objects asked about
// in the last 2 s (the first ask: the origin until the next frame). false: no object
bool lookPoint(u32 obj, double out[3]);
void lookFrame(Ctx& c);
}  // namespace rt::modelnodes

namespace rt::lua::modelnodes {
void bind(sol::state& lua);  // (lua_core.cpp)
}  // namespace rt::lua::modelnodes
