// Ship lights (2026-12-16): the game's own model lights (the glow sprites and light beams the AT-PT lamps, the tanker
// strobes, the shuttle and lander lights use; ModelLightsUpdate 7FC8BB48) on any object, at any point of it, from Lua,
// and the game's own model lights as real lights of the lighting engine. Doc: API\research\ship-lights_working_feature\SHIP-LIGHTS.md.
//
// A ship light rides one object (any: a world.spawn handle, a handle from world.objects, or "player" = your craft,
// whatever craft that is now) at a point in its own axes (right, up, forward: the Ship Editor's node places), or on one
// of its model's nodes (a walker's head), and has
//   - a glow: one of the game's 5 glow sprites (white, blue, green, red, yellow), its size, brightness, push (along
//     its direction) and view cone, drawn the way ModelLightsUpdate queues them (bigger with distance, up to 5000 away);
//   - optionally a blink (off / fade in / on / fade out times, as the game's group descriptor +0xC..+0x18, start
//     on / off / random);
//   - optionally a beam: the game's glw/spot beam along its direction (length, width), faded when looked down;
//   - optionally a spot: a cone light of the lighting engine (custom levels, graphics.json lighting on) that lights
//     everything in front of the lamp per pixel (ground, ships, buildings), fading towards the cone's edge and with
//     distance (lighting.cpp asks addSpotLights for them each pass);
//   - optionally a ground light: the game's own dynamic point light (DynLightPointAdd 7FD34238, as the AT-PT's lamp
//     on the Maw), which lights the terrain and models round it, `ahead` units along its direction.
// Glows, beams and ground lights work in original levels and custom levels alike (the game draws them).
//
// How: hle ModelLightsDraw 7FC8C9A4 first catches the game's own queued beams and glows (they become spots and coloured
// point lights of the lighting engine: light.set_game_lights), then adds this frame's ship glows and beams to the game's
// queues (glows [r13-0x4EB0], count [r13-0x4EAC], per-colour index lists 0x7FDF4660 / counts 0x7FDF4674, cap 200; beams
// [r13-0x4EA8], count [r13-0x4EAA], cap 32) right before the game draws and empties them. hle RenderFrameBegin 7FD29D28
// (once a frame, it empties the dynamic light list) adds the ground lights after it.
//
// Objects' own lights and fires in custom levels: hle ModelLightsUpdate 7FC8BB48 runs an object's model lights only when
// switched on (light.set_model_lights; the level editor's EXTRAS > LIGHTS) or the whole level's are (light.set_level_lights;
// WORLD > LIGHTING > LEVEL LIGHTS); the AT-AT's and AT-PT's, which their Update runs only in one original mission, are run
// after it (walkerLights); hle BalloonEngineFireUpdate 7FD0E89C and
// MawBaseFlareUpdate 7FD0150C keep their fires only when switched on (fx.set_object_fx; EXTRAS > FX). Original missions
// are untouched. The Academy searchlights wait for a mission flag (light.set_game_on switches them on) and can be aimed
// (hle OBJacademySearchLight_Update, light.set_game_aim: the level editor's TRACK PLAYER).
#pragma once
#include "ctx.h"
#include "lighting.h"
#include "lua_core.h"

#include <string>
#include <vector>

namespace rt::shiplights {
// The lighting engine's frame (lighting.cpp, game thread): every ship light's spot and the game's own beams / glows
// caught last, view space (m: world -> view, 3 rows of 4)
void addSpotLights(const float m[12], std::vector<gfx::FrameLight2>& out);
// Lua stopping or light.clear: every ship light, aim, switch and caught game light goes
void clear();
// After a walker's Update (AT-AT, AT-PT; obj = its r3), and once a frame for asleep ones (their Update doesn't run):
// in a custom level, runs its model lights, which the game's Update runs only in its own original mission
void walkerLights(Ctx& c, u32 obj);
// Glows standing at world spots (model_damage.cpp: placed custom models' "_light" / "_glow" markers), drawn with the ship
// lights' glows each pass (the game's glow queue, cap 200, nothing past 5000 units): colour 0 white, 1 blue, 2 green,
// 3 red, 4 yellow; size (world units, grows with distance as the game's, by at most a lamp's growth: 8 units x the
// game's factor); intensity 0..1 (its blink worked out by the caller; a glow bigger than 8 units is dimmed by 8 / size,
// down to 0.35). The list stays until replaced. Game thread.
// obj: pos is in that object's own axes and goes with it as it is drawn (a ship moves on between the caller's frame and the
// draw: a world spot trailed behind it, the more the faster it flew); 0: a world spot
struct StaticGlow {
    u32 obj = 0;
    float pos[3] = {};
    int colour = 0;
    float size = 4.f, intensity = 1.f;
};
void setStaticGlows(std::vector<StaticGlow>&& glows);
}  // namespace rt::shiplights

namespace rt::lua::shiplights {
// light.add's fields that make a ship light (glow, beam, ground, blink or spot): lighting.cpp's light.add / set /
// remove / get / list / clear hand ship lights here (their ids are kFirstId and up)
constexpr unsigned kFirstId = 0x01000000u;
bool isShipSpec(const sol::table& spec);
bool isShipId(unsigned id);
// light.add for a ship light: id, or 0 and why
unsigned add(const sol::table& spec, std::string& why);
// light.set for one: "" or why
std::string set(unsigned id, const sol::table& spec);
bool remove(unsigned id);
void clear();
// light.get for one (nil: gone) and the ids (all, or one object's)
sol::object get(unsigned id, sol::state_view lv);
void listInto(sol::table& out, int& n, double objectOrZero);  // (0 all, -1 the "player" ones)
// light.set_on / is_on, set_game_lights / get_game_lights, set_game_on / is_game_on, set_game_aim / get_game_aim,
// set_model_lights / get_model_lights; fx.set_object_fx / get_object_fx (lua_core.cpp, after light::bind)
void bind(sol::state& lua);
}  // namespace rt::lua::shiplights
