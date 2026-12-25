// Routes: the game's path records (class 5 type 3) that objects ride with the shared path follower (the Maw train's
// five cars, Star Destroyers, walkers, shuttles, flight group leaders). Lua reads and steers a rider and hears the
// route's events (route.cpp; research API\research\maw-train\MAW-TRAIN.md).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <string>

namespace rt::route {
// Game thread, once a frame (lua_update.cpp): the queued "route_event" events
void frame(Ctx& c);
}  // namespace rt::route

namespace rt::lua::route {
void bind(sol::state& lua);  // world.get_route, world.set_route_speed, world.set_route_distance
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
void reset();
}  // namespace rt::lua::route
