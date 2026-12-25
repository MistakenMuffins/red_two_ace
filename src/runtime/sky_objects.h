// Sky objects (sky_objects.cpp): our own background objects (planets, moons, suns) in any level's sky.
//
// What the game does (API\research\sky-objects_working_feature\SKY-OBJECTS.md): its planets and moons are sky layers, drawn round the
// eye every frame and pushed to the far plane, so they never grow however far you fly. A sky object is the same: a
// picture (PNG with alpha) on a quad that always faces the camera, at a direction, a size on screen in degrees, drawn
// right after the level's sky (the game's own, a swapped skybox or "none") and behind everything else.
//   parallax 0 (the default) = like the game's: never changes. Over 0 it sits `distance` units from the map's middle
//   (0, 0, 0) in its direction and the eye's movement counts that much (1 = a real object that far away), so it grows
//   as you fly toward it (the hyperspace arrival). Endor's Death Star is about parallax 1 at ~23000.
//
// Where they come from:
//   Lua: sky.add_object{...} (sky_objects.cpp bind; LUA-API.md "Sky objects"). They last for the level they were added
//        in (a new level starts with none) and a mod's go when Lua reloads (Ctrl+R). save = true makes one the level's.
//   level.json "sky_objects": [{...}] (the same fields), made at the custom level's start; image paths are inside the
//        level's own folder. level.save writes the level's ones back.
//   Picture paths: inside the running custom level's folder first, then the calling mod's folder ("assets/moon.png"),
//   or a pick from sky.get_pictures() ("<source>|<path>": every *_sky.png in the level's, a mod's or a built-in
//   tool's folder; the level editor's SKY > OBJECTS list). Saving the level copies a picture from elsewhere into its
//   sky\ folder.
//
// Drawn (draw, from sky::draw in the sky window, game thread): one MeshBatch each (gx_bridge.h kMeshMagic): camera
// space quads at 0.9 x the far plane, depth tested (ships and ground in front hide them), not depth written, with the
// game's fog off as the sky has it. Their pictures: power-of-two GX RGBA8 with mip levels, up to 1024, cached by path.
//
// Threads: the game's thread (Lua, the sky hook, level start / save).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <nlohmann/json.hpp>

#include <string>

namespace rt::skyobj {

// sky::draw: the objects for the view being drawn (r3/r4 as OBJsky::Draw got them; Ctx for the game's fog calls)
void draw(Ctx& c);
// sky::levelChanged: a new level (or the menus): every object goes
void levelChanged();
// custom_level.cpp: the level's own "sky_objects" (a JSON array; anything else: none) with picture paths inside dir
void levelStart(const nlohmann::json& list, const std::string& dir);
// custom_level.cpp save(): the level's own objects as level.json "sky_objects" (null when there are none). dir: the
// folder being saved; a picture from outside it (a mod's, sky.get_pictures) is copied into <dir>\sky\ first, so
// the level carries its own pictures
nlohmann::json levelJson(const std::string& dir);
// lua_play.cpp, a ui.window item image "skypic:<pick>": that picture's file (UTF-8; "" none)
std::string picturePath(const std::string& pick);
// custom_level.cpp, in the "sky" table: add_object, set_object, remove_object, get_objects, clear_objects, get_view,
// get_pictures
void bind(sol::table& sky);

}  // namespace rt::skyobj
