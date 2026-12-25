// A model's box in its own space (model_bounds.cpp): the min / max of its vertex positions, read from its "_ge"
// geometry on the disc (the resource the disc index names for it, level_assets.h), as tools\modelviewer's
// r2_export_models.py reads them. For what stands somewhere when its collision doesn't reach the rays (a landing
// platform brought over from another level: 2026-12-08, the lander went through it): world_spawn.cpp's
// surfaceHeight. Cached per model name (a failure too, unless the disc index wasn't ready yet).
#pragma once
#include "ctx.h"

#include <array>
#include <string>
#include <vector>

namespace rt::modelbounds {

struct Box {
    float mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0};
};
// false: no such model on the disc, its geometry unreadable, or the disc index not ready yet (it is started then:
// ask again later). The first call for a model reads its resource (a few hundred ms unless it is one of the last
// three read). Any thread.
bool localBox(const std::string& model, Box& out);
// The same geometry's vertex positions, in its own space (2026-12-10: fires on a damaged ship's hull, the level
// editor's DAMAGED SHIP / FIRE DAMAGE): at most 1024, spread evenly over the model's list, in a fixed order. false as
// localBox. Any thread.
bool hullPoints(const std::string& model, std::vector<std::array<float, 3>>& out);

}  // namespace rt::modelbounds
