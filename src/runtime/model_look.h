// Model looks (backlog 57 "wireframe models on the main menu", 2026-12-12): any object's model can be drawn
// another way instead of as it is. The one look so far is "wireframe": glowing lines along the model's outline and
// creases (a hologram), optionally a see-through fill (gfx/wireframe.cpp draws it).
//
// How: hle_ModelDraw (terrain.cpp, every object's model draw) asks drawLook(); for an object with a look its draw is
// bracketed by gfx::kWireMagic | slot / gfx::kWireEnd, the bridge keeps the triangles instead of drawing them and
// draws the look at the close. An object is matched as the Ship Editor's hull pick matches one (ship_nodes.cpp): by its
// model instance (+0xC8) or by the draw matrix standing at its place (+0xA8).
//
// Lua: world.set_look(handle, { look = "wireframe", colour = {r, g, b}, ..., layer = "front" | "backdrop" } | nil),
// world.get_look(handle);
// menu.ship{ ..., look = ... } (menu_ship.cpp) uses the same. LUA-API.md "Model looks".
#pragma once
#include "gfx/gx_bridge.h"
#include "lua_core.h"
#include "ctx.h"

namespace rt::looks {
struct Look {
    gfx::WireStyle style;
    float flicker = 0.f;  // 0..1: how much the brightness shimmers (a hologram's)
};
// sets (or replaces) the look of an object (its address); game thread
void set(u32 obj, const Look& look);
// takes it off (back to its own look)
void clear(u32 obj);
// the object's look, or nullptr
const Look* get(u32 obj);
// a table { look, colour, alpha, width, crease, fill, hidden, flicker, layer } (nil / false / look = "none": no look) into
// a Look; false and why when a field is wrong. Fields left out keep base's.
bool parse(const sol::table& t, Look& out, std::string& why);
// a Look as that table
sol::table toTable(sol::state_view lv, const Look& look);
// game thread, from hle_ModelDraw: true when this draw (model instance r3, world matrix r5) is of an object with a
// look; slot is then the bridge's style for the kWireMagic marker
bool drawLook(u32 instance, u32 matrix, u32& slot);
}  // namespace rt::looks

namespace rt::lua::looks {
void bind(sol::state& lua);  // world.set_look / get_look (lua_core.cpp, after worldspawn::bind)
void reset();                // Ctrl+R: the looks Lua set go
}  // namespace rt::lua::looks
