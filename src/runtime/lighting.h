// The lighting engine (lighting.cpp, gfx/lighting_draw.cpp): per-pixel dynamic lights, god rays and sun shadows, custom
// levels only.
// Doc: API\research\lighting\LIGHTING.md.
//
// How: once per world pass, after the solid models and before the weather, the game's effects, the cockpit and the HUD
// (hle_SprayParticlesDraw), mark() writes the marker 0x7E000000 | kLightingMagic | queue number into the GX stream with
// this pass's light list. At the marker the bridge (gx_bridge.cpp) adds the sun's colour and the game's own glow lights,
// then gfx::lightingDraw (gfx/lighting_draw.cpp):
//   1. copies the frame so far (Aurora resolve_pass: colour, depth, and the normals of lit models: Aurora patch 0042)
//   2. sun shadows (L4): the bridge keeps the triangles of this pass's solid models (view space, decoded from the
//      draws as they go by); they are drawn from the sun into two cascades of depth maps
//   3. god rays (L1): sky pixels near the sun, blurred outward from the sun's spot on the screen (compute, quarter size)
//   4. the light pass (L2): per pixel, the position from the depth; the sun's share taken off where the maps say it is
//      shadowed, then every light near it (laser bolts as line lights, the game's explosion / glow lights as points)
//      added as the surface's colour x the light, plus the rays
// The game's own glow lights (point lights with distance falloff, lit per vertex by the game) are switched off at the
// bridge while the pass runs, so nothing is lit twice; the sun stays the game's (the light filter, environment.cpp).
//
// Original levels: nothing here runs (env::active() is false), the stream is forwarded as before.
//
// graphics.json: "lighting" true/false, "light_strength" 0..4 (1), "god_rays" true/false, "god_rays_strength" 0..4 (1),
// "max_lights" 1..256 (64), "shadows" true/false, "shadow_strength" 0..1 (0.8), "shadow_distance" 500..10000 (3000),
// "shadow_size" 1024/2048/4096, "lighting_debug" 0 off / 1 depth / 2 normals / 3 light only / 4 shadows.
//
// Threads: game thread (mark); the bridge calls lightingDraw on the game thread too (its GPU work runs on Aurora's
// render worker).
#pragma once
#include "ctx.h"

#include <vector>

namespace sol {
class state;
}

namespace rt::lighting {

void mark();  // hle_SprayParticlesDraw, before anything else of the pass

// The game's engine glows become lights (terrain.cpp's hooks call this as each one is drawn): world position, the
// glow's size (world units), colour (0..1) and brightness; source 0 = a glow sprite (GlowSpriteDraw: capital ships, the
// engine FX of player and AI crafts), 1 = a flare (FlareAdd: the AI crafts' engine flare). type: the sprite's glow type
// (lua.log, to learn their colours). Drawn after the pass's lighting marker, so a pass lights with the glows of the
// pass before (a frame late at most). Nothing is kept while the lighting engine is off. owner: the object whose glow it
// is (0 unknown): a small ship's engines light no small ship's hull (lighting.json engine_small_ship).
void noteGlow(const float pos[3], float size, const float rgb[3], float brightness, int source, u32 type, u32 owner);

// Effect flashes (effects.cpp, E2a "flash" layers): point lights in the world, replaced once a game frame; every pass
// lights with the latest list (kind 5, as Lua lights). Nothing shows while the lighting engine is off.
struct EffectLight {
    float pos[3] = {}, rgb[3] = {1.f, 1.f, 1.f};
    float radius = 300.f, brightness = 1.f;
    // a spot (model_damage.cpp: a placed model's flat "_light" marker): its direction (world, unit) and cone half-angle
    // cos; cone 0: a point light
    float dir[3] = {0.f, -1.f, 0.f};
    float cone = 0.f;
};
// source: who sets the list (each keeps its own): 0 effects.cpp, 1 big_bolt.cpp (world.bolt heads and cloud flashes),
// 2 model_damage.cpp (placed custom models' "_light" markers)
void setEffectLights(std::vector<EffectLight>&& lights, int source = 0);

// The level's sun: world direction towards it (unit, above the ground), from the sun record in use (kSunPtr +0x10, as
// terrain.cpp reads it). Any level, lighting engine on or off; false while there is none. Game thread.
bool sunDirection(float out[3]);

}  // namespace rt::lighting

namespace rt::lua::light {
// light.add / set / remove / clear / get / list: mods' own lights in custom levels (LUA-API.md "Lights")
void bind(sol::state& lua);
void reset();  // Lua stopping: every light.add light goes
}  // namespace rt::lua::light

namespace rt::gfx {

// One light of the frame, view space (Aurora's eye space: the camera looks down -z)
struct FrameLight2 {
    float a[3] = {};      // a point light's position; a line light's one end
    float b[3] = {};      // a line light's other end (point: unused)
    float rgb[3] = {1.f, 1.f, 1.f};
    float radius = 100.f; // nothing past this distance from the light
    float intensity = 1.f;
    bool line = false;
    bool block = false;  // a point light that a hull in the way blocks (the screen's depth; engine glows always)
    // laser bolts: how its colour was chosen. 0 red (the player's side), 1 green, 2 ion blue; 3 = a game light's colour;
    // 4 = an engine glow; 5 = a Lua light (light.add)
    u8 kind = 0;
    u32 owner = 0;  // a bolt's shooter (handle)
    // a spot light (ship lamps, the game's own light beams: ship_lights.cpp): its cone's half-angle cos (0: not a spot);
    // b = its direction (unit)
    float cone = 0.f;
    float own[4] = {};  // an engine glow's own ship: its sphere (view space, w the radius; 0: a big ship, or not known)
};

struct LightingFrame {
    float sunDir[3] = {};  // towards the sun, view space
    bool hasSun = false;
    // the shadow maps' axes: fixed in the world, across the sun's direction (view space), and the camera's place along
    // them and the sun (world units), so the maps can snap to whole texels of the world
    float sunX[3] = {}, sunY[3] = {}, camLight[3] = {};
    std::vector<FrameLight2> lights;  // the laser bolts, engine glows, Lua lights (the bridge adds the game's glow lights)
    float view[12] = {};              // world -> view, 3 rows of 4 (gfx/lightbuf.h hands it on)
};
constexpr u32 kLightingMagic = 0x5C5300;  // (8 values; 0x5C52F0 is bloom)
u32 lightingQueue(LightingFrame&& f);     // gx_bridge.cpp

// gfx/lighting_draw.cpp, called by the bridge at the marker with Aurora's GX state brought up to it. sun / ambient:
// the scene's colours through the level's light filter. casters: the pass's solid models (ShadowCasters). false: nothing
// was drawn (no depth copy on this device, an offscreen pass, not a perspective view).
//
// A pass's shadow casters. A model with one matrix a draw stays on the GPU (its triangles are sent once, model space)
// and a pass only names it and its matrix; the rest (a matrix a vertex, models animated in place) are loose triangles,
// already in view space.
struct ShadowCasters {
    static constexpr u32 kChunkTris = 32;
    struct Chunk {           // up to kChunkTris triangles of a stored mesh, drawn as one instance
        u32 first, count;    // triangles in the store
        u32 mtx;             // which of mtx
        u32 clip;            // 1: leave out triangles past the reach or with an edge over 1500 (backdrops)
    };
    std::vector<float> loose;   // 9 a triangle
    std::vector<Chunk> chunks;
    std::vector<float> mtx;     // 12 each: model -> view, 3 rows of 4
    float depth = 0.f;          // how far in front of the camera they reach
    void clear() { loose.clear(), chunks.clear(), mtx.clear(), depth = 0.f; }
};
bool lightingDraw(const LightingFrame& f, const float sun[3], const float ambient[3], const ShadowCasters& casters);
// A mesh into the store: tris triangles, 9 floats each. Its first triangle there, or kNoShadowMesh when the store is
// full (loose triangles for the rest of the pass). A full store starts over at the next shadowStoreNextPass, which
// changes shadowStoreGeneration: what was stored before that is gone.
constexpr u32 kNoShadowMesh = ~0u;
u32 shadowStoreAdd(const std::vector<float>& xyz);
u32 shadowStoreGeneration();
void shadowStoreNextPass();
// How far from the camera the bridge keeps shadow casters (the last pass's; 0 = shadows off, capture nothing)
float shadowCasterReach();
// The last pass's largest shadow-casting draw: its bounding radius and its middle (view space) (gx_bridge.cpp, for
// lua.log: a shadow nothing seems to cast)
void shadowBiggestCaster(float& radius, float mid[3]);
// The last pass's solid draws inside the game's sky draw (sky.cpp's window), kept from the shadows (lua.log)
u32 shadowSkyDraws();
// The last pass's numbers, for lua.log (render worker values are a frame late)
struct LightingStats {
    u32 lights = 0, bolts = 0, gameLights = 0, casters = 0;
    bool normals = false, depth = false, rays = false, shadows = false;
    // the game's own glow lights drawn (kind 3 points, not on a bolt): the biggest few, view space (lua.log)
    struct Game { float pos[3], radius, rgb[3], intensity; } game[3] = {};
    u32 gameShown = 0;
};
LightingStats lightingStats();

}  // namespace rt::gfx
