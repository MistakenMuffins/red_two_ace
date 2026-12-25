// Wireframe look for models (model_look.h; backlog 57 "wireframe models on the main menu", 2026-12-12).
//
// A model drawn with a look (gx_bridge.h kWireMagic window) isn't drawn as it is: the bridge keeps its triangles in
// camera space (drawTriangles, as the Ship Editor's hull pick) and this turns them into glowing lines. WebGPU has no
// line fill mode, so each line is a thin quad facing the camera. Only the edges that shape the model are kept: the
// outline (an edge one triangle has), and creases where the faces meet at more than the style's crease angle; the
// seams between flat panels are left out. Render thread (the bridge's stream).
#pragma once
#include "gx_bridge.h"

#include <vector>

namespace rt::gfx::wire {
// tri: 9 floats a triangle in camera space (camera at 0 looking down -z). ortho: the view is orthographic (the menus'
// flat pass); projX: the projection's x scale (XF 0x1020). out gets the batches to draw, in order: the hidden faces
// (depth only), the fill, the lines.
void build(const WireStyle& s, const std::vector<float>& tri, bool ortho, float projX, std::vector<MeshBatch>& out);
}  // namespace rt::gfx::wire
