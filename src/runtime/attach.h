// world.attach (attach.cpp; API\research\attach\WORLD-ATTACH.md): any object rides any other at a fixed spot in the
// parent's own axes, or on one of its model nodes, every frame, turning (and growing) with it.
//   world.attach(child, parent [, opts]) / world.detach(child) / world.attached(child) / world.children(parent)
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::attach {
// Guest thread, after every ObjectListUpdate (world_spawn.cpp hle_ObjectListUpdate, after the pins): the children
// are put on their parents, which have moved already this frame.
void place(Ctx& c);
// Guest thread, once a frame (lua_update.cpp): new pairs are worked out, dead parents / children dropped (dies_with).
void frame(Ctx& c, bool inMission);
bool any();
// An attached child was moved or turned by hand (the level editor's G / R / S, world.set_position): its spot and turn
// on the parent become where it is now (taken on the next frame), so it isn't put back.
void moved(u32 obj);
}  // namespace rt::attach

namespace rt::lua::attach {
void bind(sol::state& lua);  // world.attach / detach / attached / children (lua_core.cpp, after world.* exists)
}  // namespace rt::lua::attach
