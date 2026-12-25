// Scorch marks on models: the bridge's half (scorch.h has the game thread's; 2026-12-20).
//
// A model with marks is drawn as it is, inside a gx_bridge.h kScorchMagic window that keeps its solid triangles in
// camera space (drawTriangles, as the wireframe look and the Ship Editor's hull pick). At the window's close this
// cuts, for each spot, the triangles near it that face the spot's way out of the hull to the spot's square (seen
// along its normal), and draws them again with a burn picture projected on them: a mesh decal that sits on the hull
// whatever its shape, rides it as it moves, and needs nothing from the model's own textures or texture coordinates
// (every copy of a model shares one texture: painting it would mark them all). Render thread (the bridge's stream).
#pragma once
#include "gx_bridge.h"

#include <vector>

namespace rt::gfx::scorch {
// tri: 9 floats a triangle in camera space (camera at 0 looking down -z). out gets the batches to draw, in order:
// the burns (alpha blended), then the fresh burns' glow (added on top), each only when it has triangles.
void build(const ScorchSet& set, const std::vector<float>& tri, std::vector<MeshBatch>& out);
// p -> the nearest point of the triangles; false (p kept) when there are none
bool nearest(const std::vector<float>& tri, float p[3]);
}  // namespace rt::gfx::scorch
