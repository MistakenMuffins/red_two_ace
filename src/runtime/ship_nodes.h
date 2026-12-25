// Ship nodes (thread "Build the ship editor with hull nodes", 2026-12-09): named points on a ship's hull that
// mods use (the capital ship laser mod fires from a blockade runner's "laser" nodes). The Ship Editor (mods\ship_editor,
// EXTRAS > SHIP EDITOR) places them by clicking the hull; the files and the Lua table "nodes" are here.
//
// Files: <exe>\nodes\class_XX.json (XX = the class id in hex, two digits, lower case), the base set the Ship Editor
// writes; every enabled mod's nodes\class_XX.json adds nodes or replaces ones of the same name. A node: name, pos
// (the ship's own axes: right, up, forward from its origin, at its real size), normal (out of the hull), tags, and since
// 2026-12-17 (BUGS 2.146) part / part_pos / part_normal: the model part (model node) it was placed on and the spot in
// that part's own axes, so it rides the part whatever pose the model is in (a walker's head, a turret's gun).
// A custom level's own nodes\class_XX.json (map > user copy > engine defaults) is read last, in that level only: its
// nodes add or replace by name, its "removed": [names] leave nodes out, its "settings" change single fields.
// The same file's "settings" ({key: {...}}) is the ship's own settings for mods (2026-12-11: Extra Guns' turrets
// per ship, set from a Ship Editor panel): nodes.settings / nodes.set_settings.
//
// Hull picking: while a target object is set (nodes.hull_target), terrain.cpp's ModelDraw hook brackets that object's
// draws with gfx::kPickHullMagic, the bridge keeps their triangles in camera space (gx_bridge.h pickHull) and this keeps
// the camera's view matrix of that draw, so nodes.pick() can cast the mouse pointer's ray (free camera) against them.
// The capture keeps each triangle's position matrix too (gx_bridge.h Hull::mtx): matched against the model nodes' poses
// it tells which part a pick landed on (nodes.pick's part, nodes.get_part).
#pragma once
#include "lua_core.h"
#include "ctx.h"

#include <array>
#include <string>
#include <vector>

namespace rt::shipnodes {
// game thread, from hle_ModelDraw: true when this draw (model instance r3, world matrix r5) is the hull target's; it
// then keeps the camera view for the capture
bool drawIsTarget(u32 instance, u32 matrix);
// Hardpoints "nodes:<name or tag>" (objects.cpp, 2026-12-15: the TIE interceptor's guns): the positions (the ship's own
// axes: right, up, forward) of class `cls`'s node of that name, else of every node with that tag. Any thread.
std::vector<std::array<double, 3>> nodePoints(int cls, const std::string& nameOrTag);
}  // namespace rt::shipnodes

namespace rt::lua::shipnodes {
void bind(sol::state& lua);  // the table nodes (lua_core.cpp, after camera::bind and worldspawn::bind)
void reset();                // Ctrl+R: no hull target, files read again on next use
}  // namespace rt::lua::shipnodes
