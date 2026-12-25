// The lighting engine's light list, sun and shadow maps, handed on to the volumetric fog engine (thread "Plan a
// volumetric fog and cloud engine": fog / clouds read the lights and the sun's shadows from here). Custom levels only.
// Filled by gfx/lighting_draw.cpp at each pass's lighting marker (gx_bridge.cpp lightingMarker), after the surface light
// pass was queued. Order in a pass: resolve > shadow maps > light pass > (fog) > particles.
//
// Agreed with the fog plan, with these differences:
//   - The shadow maps are one Depth32Float 2D array (2 layers, shadow_size square each), not a 2048 x 4096 R32F atlas.
//     Sample with texture_depth_2d_array + a comparison sampler (as kLightShader's shadow_term), or textureLoad.
//   - Lights are points, lines and spots (b.w 3: ship lamps and the game's own light beams, ship_lights.cpp).
#pragma once
#include "../lighting.h"

#include <webgpu/webgpu_cpp.h>

#include <vector>

namespace rt::gfx::lightbuf {

// One light, view space, the GPU layout kLightShader reads (48 bytes; a storage array<Light>)
struct Light {
    float a[4];    // xyz: a point light's position / a line's one end; w: its radius (no light past it)
    float b[4];    // xyz: a line's other end (a spot: its direction x (1 + its cone's cos)); w: 0 point, 1 line, 2 point a
                   // hull in the way blocks, 3 spot
    float col[4];  // rgb, w: intensity (falloff (1 - d / radius)^2)
};
static_assert(sizeof(Light) == 48);

struct Frame {
    u64 pass = 0;               // counts up by one per lighting pass (two a frame)
    std::vector<Light> lights;  // nearest first, at most max_lights (graphics.json; 256 tops)
    float view[12] = {};        // world -> view, 3 rows of 4
    float sunDir[3] = {};       // towards the sun, view space
    float sunCol[3] = {};       // the sun's colour through the level's light filter
    float ambient[3] = {};      // the scene's ambient, as the ground takes it
    bool hasSun = false;
    // the sun's shadows (shadows on): per cascade, 3 rows (view space -> the map's x, y in -1..1 and depth 0..1 from
    // the sun's side); a point is in cascade 0 up to split (distance along -z), cascade 1 up to reach
    bool shadows = false;
    float cascade[2][3][4] = {};
    float split = 0.f, reach = 0.f;
};

// The last pass's (game thread: the fog's own marker handler reads it right after the lighting marker)
const Frame& last();

// The shadow maps (render worker only, inside an encoder task or a custom draw queued after this pass's lighting
// marker; a null view when shadows never ran). Both layers; with Frame::cascade
wgpu::TextureView shadowMaps();

}  // namespace rt::gfx::lightbuf
