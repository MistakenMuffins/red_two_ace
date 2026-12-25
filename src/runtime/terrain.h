// Our own ground for custom levels (terrain rebuild: T1 plain shaded ground, T2 the game's own layer textures).
//
// The game builds its ground each frame from the heightmap (HeightTerrainDraw 0x7FCC163C): only the tiles inside the
// view's spans, with a coarse LOD and a tight draw budget. In a custom level we keep everything the game uses for
// collision and its per-frame bookkeeping (the hull, the spans; the walk and its LOD vertices only when a ground decal
// reads them, groundVertsNeeded), skip its ground draws, and draw the whole
// heightmap ourselves through an Aurora custom draw (gfx/terrain_draw.cpp) at the same spot in the frame: same heights,
// same triangles (the cell split the game's ground sampler uses), the game's projection, depth range, fog and sun, and
// the game's own ground textures: up to 3 repeating layers per 8 x 8-cell tile, blended by the tile's 32 x 32 mask,
// as HeightTerrainMaterialSet 0x7FCC54E0 sets them up (read once per map from what HeightTerrainLoadLayers 0x7FD8AD84
// built).
// Original missions are never touched: hle_HeightTerrainDraw passes straight through outside custom levels.
//
// Game thread, except where noted.
#pragma once
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "ctx.h"

#include <nlohmann/json.hpp>


namespace sol {
class state;
}

namespace rt::terrain {

// own: our ground only (the default in custom levels); game: the game's ground only (ours off); both: the game's
// ground and ours over it (a mismatch shows as the game's ground poking through: the dev compare)
enum class Mode : u8 { Own, Game, Both };
Mode mode();
void setMode(Mode m);
const char* modeName(Mode m);
bool parseMode(const std::string& s, Mode& m);

// The look of the ground: the game's textures (or, with textures off or none found, one plain colour) lit by the
// scene's sun and ambient, the LOD distance (world units at which a 64-cell chunk drops to every second sample;
// doubles each step after), and a grid shift in cells for the alignment check (0 = where the game draws its ground).
struct Look {
    bool textures = true;
    bool shadows = true;      // the game's baked sun shadows (shadow_0) on our ground
    float color[3] = {0.843f, 0.765f, 0.608f};  // the plain colour
    float ambient = 1.0f;     // the ambient light times this (the game's: the level sun's colour)
    float sun = 1.0f;         // the sunlight times this
    float lodDistance = 1500.f;
    float shiftX = 0.f, shiftZ = 0.f;
    // past the map's edge (T3): our ground carries on out to the far plane (no collision there), from the map's edge
    // heights into generated mountains; past the round play area (the circle through the map's corners) the ground
    // bends around a sphere, a small planet seen from space
    bool outer = true;
    float mountains = 2500.f;  // the generated mountains' height (world units)
    float curve = 30000.f;     // the planet's radius (world units); 0: flat
    // the shader planet (2026-12-05: "turn the planet into a shader planet ... hide the planet until we pass the
    // cloud layer"; "the planet can be huge, like how Endor space looks"). Below the cloud layer nothing changes. From
    // the upper part of the layer up (planetSwap of the way from its base to its top; 3000 without a layer) to
    // orbitClimb over its top the real ground fades out over a per-pixel planet sphere (gfx/planet_draw.cpp) and every
    // object under the layer's base stops drawing half way: radius planetRadius, seen from a height that climbs from a
    // tenth of orbitLook (never closer: from low down it looked bad) to orbitLook at the band's end.
    // Ships keep their size. Its colours come from the map's own ground textures (per tile the layers' average colours
    // through its mask and the colour map), so a lava map makes a red planet: the map itself sits under the spot it is
    // on, the rest of the ball is made of the same colours in continent-sized patches (no tiling). Drawing only.
    bool orbit = true;           // the shader planet on (off: the ground stays drawn at any height)
    float planetSwap = 0.5f;     // where in the cloud layer the ground gives way to the planet (0 base - 1 top; 0.5 =
                                 // the editor zones 4 / 3 line, 2026-12-05)
    float planetRadius = 540000.f;  // (defaults from the WORLD > PLANET tuning, 2026-12-08)
    float orbitClimb = 1500.f;   // units over the cloud layer's top (3000 without a layer) to the full height
    float orbitLook = 91000.f;    // the height the planet is then seen from
    // night = how dark the planet's side away from the sun gets (0-1, also the bent ground past the map), haze = the
    // atmosphere glow round the planet's edge (0-1), in hazeColor
    float night = 0.85f;
    float haze = 0.6f;
    float hazeColor[3] = {0.62f, 0.75f, 0.92f};
    // on the shader planet: globeClouds = the weather's cloud cover (env.clouds) as clouds on the ball, drifting with the
    // wind (the 3D cloud layer fades out as they fade in); ocean = the share of the ball under sea (0 none - 1, never
    // on the map itself), in oceanColor; sunset = the orange of the atmosphere edge at the day / night line (0-1)
    bool globeClouds = true;
    float ocean = 0.55f;
    float oceanColor[3] = {0.05f, 0.16f, 0.32f};
    float sunset = 0.7f;
    // the WORLD > PLANET panel (2026-12-08): cloudCover = the planet's cloud amount 0-1 (< 0: the weather's, at
    // least 0.65), cloudSpeed = how fast they drift and change shape (0-5, 1 = as before), relief = the mountain
    // shading's strength (0-3), glint = the sun's glint on its water (0-3)
    float cloudCover = 0.45f;
    float cloudSpeed = 1.6f;
    float relief = 1.6f;
    float glint = 1.f;
    // the game's near-ground extras (TevTerrainLight 0x7FD303AC): detail = the fine sand ripples (an emboss bump of
    // the level's detail texture), clouds = the cloud shadows sliding over the ground, fade = the game's LOD fade
    // (vertex alpha 0: ripples near the camera, colour map further out)
    bool detail = true;
    bool clouds = true;
    bool fade = true;
    bool patchesNear = false;  // the colour map's dark patches near the camera too, the ripples kept (2026-12-12:
                               // Yavin's leafy forest ground; fade false drops the ripples)
    // the ground's textures (and the shader planet's map colours) times this colour: 1, 1, 1 as they are (
    // 2026-12-05 world types: red for lava, blue-white for ice); each 0-2
    float tint[3] = {1.f, 1.f, 1.f};
    // water (2026-12-09, plan "Water for custom levels"): one flat plane at waterHeight (world y), drawn over our
    // ground (gfx/terrain_draw.cpp, after it): the ground hides it wherever it stands higher, so shores come by
    // themselves. waterClear = how much of the ground under it shows through near straight down (0 none - 1),
    // waterWaves = the ripples' strength and speed (0 still - 3), the sun's glint on it = glint. Drawing only (W1)
    bool water = false;
    float waterHeight = 0.f;
    float waterColor[3] = {0.08f, 0.24f, 0.27f};
    float waterClear = 0.35f;
    float waterWaves = 1.f;
    // the plane drawn as lava (2026-12-16): glowing, opaque, its colour the hot one, the waves its flow; no wakes,
    // orange splashes (the fix_lava_splashes option, liquid.cpp)
    bool waterLava = false;
    // heat haze over the plane (2026-12-16): 0 none - 1, the picture shimmers just over it, fading with height
    // (gfx/warp.cpp, a screen-space pass from the depth; nothing runs at 0)
    float waterHaze = 0.f;
};
Look& look();
// level.json "planet": the shader planet's settings that differ from the default (null: none), and back (a field left
// out keeps its default; custom_level.cpp, at the level's load after the look reset)
nlohmann::ordered_json planetJson();
void applyPlanetJson(const nlohmann::json& j);
// level.json "water": { height, color, clear, waves [, style: "lava"] [, haze] } when the water is on; off: false when the ground shape (a copied
// sea map) brings water, else null. Back: null leaves the shape's water as setHeights made it (custom_level.cpp)
nlohmann::ordered_json waterJson();
void applyWaterJson(const nlohmann::json& j);

// A custom level is loading or running in its host, its host has a heightmap and the mode is not game: the game's
// ground draws are skipped and ours replaces them.
bool ownActive();
// Our ground skips the game's span walk and LOD vertices (HeightTerrainWalk, HeightTerrainLevelsDraw?) until a ground
// decal reads them: the first reader of a frame (hle_HeightTerrainDecalDraw / DecalCell / WaterDraw) builds them here
void groundVertsNeeded(Ctx& c);
// Builds them for one map now, without the game's LOD morph (our ground has none)
void buildGroundVerts(Ctx& c, u32 map);
// The water plane's height while it is on in our ground (Look::water, ownActive): the floor crafts skim over, as the
// originals' water (GroundHeightAt's floor output, hle in model_collision.cpp; W2, 2026-12-10). false: no water
bool waterFloor(double& y);
// Our water plane is on and drawn as lava (Look::waterLava): its splashes orange (liquid.cpp applySplash)
bool waterIsLava();
// Our water plane is on with a heat haze (Look::waterHaze > 0): its height and the haze's strength (gfx/warp.cpp mark)
bool waterHaze(float& y, float& strength);
// Once a frame on the game thread (lua_update.cpp, before effects::frame): spray off the water under crafts skimming it
void waterFrame(Ctx& c);
// The shader planet is showing (the camera over the swap point in the cloud layer, last view): the ground isn't drawn.
bool planetView();
// In the planet view: an object at height y is on or near the ground (under the cloud layer's base, 2500 without a
// layer) and isn't drawn (models, their glows and engine flares, ground decorations)
bool hiddenUnderPlanet(float y);
// How far through the ground's fade over the shader planet the last view was: 0 under it (or no planet), 1 past it
// (weather.cpp: the atmosphere entry / exit effect, strongest half way)
float planetBand();
// the planet was laid over the fading ground lately (the last 0.2 s): weather draws its re-entry after it
bool planetOverlaid();
// the entry / exit wobble: the player's craft's matrix turned for its Draw only (hle CraftDraw brackets it)
void craftWobbleBegin(u32 craft);
void craftWobbleEnd();
// An engine glow type record (GlowSpriteDraw r3): the colour of its glow texture, strongest channel 1, cached.
// False (rgb white) when the texture cannot be read
bool glowColour(u32 type, float rgb[3]);

// The sun our ground was lit by (last view): world direction towards it; found false: the level's wasn't readable,
// a stand-in sun was used.
struct SunInfo {
    bool found = false;
    float dir[3] = {};
};
// What the terrain holds now (Lua terrain.info): false when there is no heightmap or no custom level.
struct Info {
    u32 maps = 0;
    u32 tilesX = 0, tilesZ = 0;      // the map in tiles (8 x 8 cells each)
    u32 denseX = 0, denseZ = 0, denseW = 0, denseH = 0;  // the full-detail window, in tiles
    float origin[3] = {};
    float cellX = 0, cellZ = 0, heightScale = 0;
    u32 chunksDrawn = 0;             // last frame
    SunInfo sun;
    std::string textures;            // what the texture read found (the layers, masks and colour map), one line each
};
bool info(Info& out);
// The sun's world direction (towards it) our ground last lit by (weather.cpp: the sun in space); found false: the
// stand-in direction, or none drawn yet (dir 0)
SunInfo sun();
// The planet as last drawn, as a squashed sphere where the eye sees it: under the swap point the bent ground, over it
// the shader planet as a smaller sphere closer in that looks the same from the eye (inside the far plane): centre,
// radius across (x/z) and up (y), with the look's haze (x how far over the cloud top) and haze colour; on false:
// neither drawn in the last 0.2 s (weather.cpp: the sun setting behind it; fog_volume.cpp: the 3D clouds fading out)
struct PlanetInfo {
    bool on = false;
    float centre[3] = {};
    float radius[2] = {};
    float haze = 0.f;
    float hazeColor[3] = {};
    float orbitT = 0.f;  // how far over the cloud top (0 under it .. 1 orbitClimb over it): the 3D cloud layer fades by it
};
PlanetInfo planet();
// The ground's shape in a custom level (2026-12-05): its own heights, flat (the map's textures with no height), or
// another mission map's hills and valleys copied onto it ("load mission maps -> grab its heightmap and apply it to
// ours"). Written into the game's own samples (the dense window, the coarser LOD rings and the per-tile bounds), so
// collision, AI and our ground all follow, live; the baked sun shadow is dropped unless it is the map's own shape.
// heights: kHeightsOwn, kHeightsFlat, or the level number of a map in heightSources().
constexpr int kHeightsOwn = -2, kHeightsFlat = -1;
struct HeightSource {
    int level = -1, part = -1;  // its heightmap's resource lNN/PP on the disc
    const char* name = "";
};
const std::vector<HeightSource>& heightSources();
// A custom level's start (custom_level.cpp, when its host map is in, before it is drawn): keeps the host map's own
// heights (host: its level number; read from the disc when it can be), then gives it this shape. "" done, else why not.
std::string prepareGround(int host, int heights);
// The running level's ground to another shape, at once ("" done, else why not); heights(): its shape now.
std::string setHeights(int heights);
int heights();
// The ground's look (textures, masks, colour map) from another map of the disc (a heightSources() level), live: no
// reload, the heights stay. kGroundMapOwn: the host's own. wait: read now (the level's start), else read on a worker
// thread and swapped in when done (pollGroundMap, each frame). "" asked / done, else why not. groundMap(): the look now.
constexpr int kGroundMapOwn = -1;
std::string setGroundMap(int level, bool wait = false);
int groundMap();
void pollGroundMap();
// A custom mission's load (custom_mission.cpp), once the level is all there: the ground's heights and look built now,
// as an official mission has its ground before its first frame (else the first frame builds them: a stall)
void prebuild(Ctx& c);
// Writes the ground's textures (PNG), masks and numbers (per layer its texture and matrix, per tile its layers and
// mask) to debug\terrain (Lua terrain.dump); returns the folder, empty when there is nothing to write.
std::string dump();

// ---- painting the heights (2026-12-05: "a gui window that we paint on, that converts into a height map. Much
// faster drawing on top of a 2D image than manually brushing. Then we can do touchups with the brush afterwards") ----
// A paint window (a tool's, on the render thread) shows the map's full-detail window (the dense samples, the
// only part with fine collision: the LOD rings outside it stay as the shape left them) as a top-down picture and paints
// a copy of it; each stroke goes to the game thread, which writes the samples (collision, AI, shadows and our ground
// follow at once, as setHeights). Custom levels only, our own ground on. A preset shape (setHeights) drops the paint.
struct PaintGrid {
    u32 cols = 0, rows = 0;          // samples (the dense window: 8 x its tiles + 1 each way)
    std::vector<s8> samples;         // rows of cols, z down
    float origin[2] = {};            // world x, z of sample 0, 0
    float cell[2] = {16.f, 16.f};    // world units between samples
    float baseY = 0.f, scale = 1.f;  // world height = baseY + sample x scale
    bool hasWater = false;
    float water = 0.f;               // sample units
    u32 tilesX = 0, tilesZ = 0, windowX = 0, windowZ = 0;  // the whole map and where the window starts (tiles)
    u64 gen = 0;                     // a new number each time the game's samples change (a stroke, a shape, a reload)
    std::string heightmapPng;        // the level's folder + terrainHeightmap.png (UTF-8; "" no folder): IMPORT reads it
};
// any thread: the grid as the game thread last published it (null: no custom level with a heightmap)
std::shared_ptr<const PaintGrid> paintGrid();
// render thread: a stroke's result for the grid of this gen (cols x rows samples); applied at the next drawn frame. A
// stale gen (the ground changed under the window) is dropped.
void submitPaint(u64 gen, std::vector<s8> samples);
// the samples differ from the shape's (SAVE writes them: custom_level.cpp, heights.s8)
bool painted();
// the paint as a file's bytes ("R2HM", u16 cols, u16 rows big endian, then the samples) / back from one (at the level's
// start, after prepareGround: "" done, else why not)
std::vector<u8> paintedFile();
std::string loadPainted(const std::vector<u8>& file);
// Outer mountains (2026-12-16): the out-of-bounds ground past the dense window (the editable area) gets a plain at the
// window's edge height out to distance (world units), then mountains rising over rise to height (world units over the
// plain; the 256 sample steps cap them), ridged noise of size, roughness 0 smooth domes .. 1 all crests. Written into the
// LOD ring strips (the game's heights out there) and the tile bounds (our ground), never the window. Custom levels with
// our own ground; a shape (setHeights) or paint keeps them on; prepareGround turns them off (the level sets its own).
struct Outer {
    bool on = false;
    float distance = 0.f, height = 250.f, rise = 1500.f, size = 1800.f, roughness = 0.6f;
};
const Outer& outer();
std::string setOuter(const Outer& o);  // "" done, else why not
void resetOuter();
// a paint window is open (a tool's switch; the grid is published while it is)
bool paintOpen();
void setPaintOpen(bool on);
// IMPORT (2026-12-06): terrainHeightmap.png in the level's own folder becomes the full-detail window's heights
// (black lowest, white highest, any size: stretched to the window; 8 or 16 bit, colour is made grey). The paint window
// does it (one UNDO step). heightmapPng(): that file's path for the running custom level, "" none.
std::string heightmapPng();                      // game thread
// An in-world touch-up brush is on (a tool's switch; the grid is published while it is)
bool brushOn();
void setBrushOn(bool on);
// ---- own ground textures (2026-12-08): textures\layer_N.png in the level's folder (N 0-15) replaces the map's
// layer N or adds a new one (textures\textures.json {"layer_12": {"repeat": 512}}: model units per repeat); the
// brush's TEXTURE tool paints which layer covers each heightmap cell (texturepaint.r2t next to level.json). Only our
// own ground (custom levels).
struct TexLayer {
    int layer = 0;
    u8 rgb[3] = {128, 128, 128};  // its texture's average colour
    bool own = false;             // a PNG of the level's
};
std::string loadGroundTextures(const std::string& dir);  // game thread, the level's start (its folder, UTF-8): a note
std::string reloadGroundTextures();                      // game thread (Lua): the PNGs again, the paint kept
std::string groundTexturesDir();                         // that folder\textures ("" none)
bool texturePainted();
std::vector<u8> texturePaintFile();                      // SAVE: "R2TP" ... (empty: nothing painted)
std::vector<TexLayer> textureLayers();                   // any thread: the layers the brush offers
void textureStroke(bool begin);                          // render thread: a stroke starts / ends (one UNDO step)
// render thread: cells (whole-map cell units, 8 a tile; x, z of the centre) within radius take that layer (-1: the
// map's own again)
void textureDab(float cx, float cz, float radius, int layer);
void textureUndo(bool redo);                             // render thread
// trees FOREST (Lua terrain.raise_area / reset_area / paint_area, game thread): squares of half side `half` round
// x, z pairs raised `by` over their pre-raise ground (reset: back to it), applied next drawn frame; painted a layer
int areaChange(const std::vector<float>& pts, float half, float by, bool reset, float slope = 0.f, float bumps = 0.f);
int areaTexture(const std::vector<float>& pts, float half, int layer);
// the forest layer (Yavin's jungle top on any map) and FOREST TINT (0 Yavin's colours .. 1 the map's): game thread
int forestLayer();                  // its layer number (it is added now), -1: Yavin's ground can't be read
void setForestTint(float t);
float forestTint();
bool forestTintFactor(float f[3]);  // the colour factor for the forest's trees and canopy; false: (1, 1, 1)

}  // namespace rt::terrain

namespace rt::lua::terrain {
// The terrain table (lua_core.cpp start)
void bind(sol::state& lua);
}  // namespace rt::lua::terrain

namespace rt::gfx {
// The handoff to the renderer: the heights once per map (shared, read on the render worker), and per drawn view a
// frame record queued for the stream marker 0x7E000000 | kTerrainMagic | terrainQueue's number.
struct TerrainHeights {
    u32 w = 0, h = 0;          // samples (8 * tiles + 1 each way)
    std::vector<float> y;      // world heights, row by row (z), w per row
    std::vector<u8> shade;     // per sample, as y: 255 where the sun reaches it, 0 in the map's baked shadow (shadow_0
                               // through HeightTerrainShadowAt 0x7FCC71AC); empty: none
    u64 version = 0;           // a new number for each build
};
// The map's textures, read once per map (shared, read on the render worker). Layer textures are decoded to RGBA8 at
// one common size with our own mips; masks go into RG8 atlas layers (R: the mask's intensity, G: its alpha; a single
// mask has both the same), kTerrainMaskAtlas wide, 32 x 32 each.
struct TerrainSurface {
    u32 texW = 0, texH = 0, texLayers = 0, texMips = 0;
    std::vector<u8> texels;     // per texture layer: its mips, level 0 first
    u32 tilesX = 0, tilesZ = 0;
    std::vector<u32> tiles;     // per tile its MetaInfo word: bits 0-1 layers on it, 4-7 / 8-11 / 12-15 the layers,
                                // 16-31 its mask
    u32 masks = 0, maskLayers = 0;
    std::vector<u8> maskTexels;  // maskLayers atlas layers
    float layerMtx[16][8] = {};  // per layer: 2 x 4, the game's model position (col * 16, y, row * 16, 1) -> uv
    u32 layerTex[16] = {};       // per layer: its texture layer
    s32 cutout = -1;             // the layer that cuts holes where it wins a 2-layer blend (-1: none)
    // the map's colour map (one texture over the whole ground that tints the layers; 0 x 0: none), RGBA8 with its
    // mips, and its scale: uv = (x, z) of the model position times it
    u32 colorW = 0, colorH = 0, colorMips = 0;
    std::vector<u8> colorTexels;
    float colorScale = 0;
    // the detail texture (state +0x10C, I4; 0 x 0: none): the sand ripples' emboss bump, uv = (x, z) x detailScale
    u32 detailW = 0, detailH = 0, detailMips = 0;
    std::vector<u8> detailTexels;
    float detailScale = 0;
    // the cloud shadow texture (state +0x154, I4; 0 x 0: none): uv = (x, z) x cloudScale + the frame's scroll
    u32 cloudW = 0, cloudH = 0, cloudMips = 0;
    std::vector<u8> cloudTexels;
    float cloudScale[2] = {};
    u64 version = 0;
    // own ground textures (terrain.cpp dressFull): a surface with the same baseVersion (not 0) as the one uploaded has
    // the same textures; only its tiles and the mask atlas layers from maskKeep on are new
    u64 baseVersion = 0;
    u32 maskKeep = 0;
};
constexpr u32 kTerrainMaskAtlas = 2048;
struct TerrainChunk {
    s32 x = 0, z = 0;          // first sample (outside the map past its edges: the generated ground)
    u32 step = 1;              // sample step (1, 2, 4, 8, 16)
    float skirt = 0;           // how far the chunk's edge skirt drops (hides cracks between steps)
};
struct TerrainFrame {
    std::shared_ptr<const TerrainHeights> heights;
    std::shared_ptr<const TerrainSurface> surface;  // null: the plain colour
    std::vector<TerrainChunk> chunks;
    float view[12] = {};        // world -> view, 3 rows of 4 (the game's camera matrix)
    float origin[3] = {};       // world position of sample 0, 0
    float cellX = 16.f, cellZ = 16.f;
    float color[3] = {};
    float tint[3] = {1.f, 1.f, 1.f};  // Look::tint
    float ambient = 1.f, sun = 1.f;
    float sunDir[3] = {};       // towards the sun, view space (the level's sun direction; hasSun false: none known)
    bool hasSun = false;
    // the level's ground ambient (its sun light record +8, 0-1; the game's COLOR1 / ALPHA0 ambient register, dumped
    // 705854 on Tatooine). The sun itself is the bridge's (light 7, F7EBCE there): TevTerrainLight 0x7FD303AC lights
    // the ground COLOR1 + shadow x COLOR0. hasAmbientColor false: the bridge's ambient
    float ambientColor[3] = {};
    bool hasAmbientColor = false;
    bool shadows = true;        // darken the sun's light by TerrainHeights::shade
    bool outer = false;         // chunks past the map's edge (the generated ground)
    float mountains = 0.f;      // their mountains' height
    float curve = 0.f;          // the planet's radius past the map (0: flat)
    float night = 0.f;          // Look::night (the bent ground's side away from the sun)
    float alpha = 1.f;          // drawn over what is there this much (1 opaque; the climb into the shader planet)
    // the shader planet's fade (alpha < 1): its height over the ball / its radius. The ground stays opaque where the
    // eye's ray meets the ball (the planet is laid over it) and fades by alpha past the ball's edge, where the flat
    // ground would otherwise stand over the space beyond the planet's horizon (2026-12-05 14:44)
    float planetH = 0.f;
    float far = 0.f;            // the view's far distance (past it: squeezed just inside the far depth, not clipped)
    float flatRadius = 0.f;     // the round flat play area's radius around the map's middle (half its diagonal)
    // the sand ripples (TevTerrainDetail 0x7FD30644): light x (1 + a0 x (T(uv) - T(uv + shift))), clamped as the
    // game's TEV does; shift = (bump light dir . bumpT, . bumpB), bumpT / bumpB the game's tangent / binormal (its NBT
    // dummy draw in HeightTerrainGxSetup 0x7FCC1888: +z / +x, 127/64) through its normal matrix (view x the bump
    // scale, HeightTerrainBumpScale 0x7FCC64A4), view space
    bool detail = false;
    float bumpT[3] = {}, bumpB[3] = {};
    float bumpLight[4] = {};    // view space: w 0 = a direction (towards the sun, light 0), 1 = a point (light 7)
    // the cloud shadows (TevTerrainCloudLight 0x7FD30590): the sun term x (1 - cloud)
    bool clouds = false;
    float cloudOffset[2] = {};  // the scroll ([0x800961D8], [0x800961DC])
    // vertex alpha 0 (the game's ground vertices, HeightTerrainVtxMorph 0x7FCC23F0): 1 - the LOD morph, by level
    // (state +0x4C / +0x5C: per level its start (squared model distance) and 1 / band); the coarsest level and
    // outside every band: 1. fade false: 0 everywhere (the colour map in full, no ripples)
    bool fade = false;
    bool patchesNear = false;  // (Look::patchesNear) the colour map in full near the camera as well, the ripples kept
    u32 morphLevels = 0;
    float morphStart[4] = {}, morphScale[4] = {};
    float camModel[2] = {};     // the eye in the map's model units (16 a cell from sample 0, 0)
    // the water plane (Look::water): drawn after the ground in the same draw, a grid round the eye out to far
    bool water = false;
    float waterY = 0.f;
    float waterColor[3] = {};
    float waterClear = 0.35f, waterWaves = 1.f, waterGlint = 1.f;
    bool waterLava = false;     // (Look::waterLava) drawn as lava
    float time = 0.f;           // seconds (the ripples' motion)
};
constexpr u32 kTerrainMagic = 0x5C52E0;  // (8 values)
constexpr u32 kTerrainChunkCells = 64;   // cells along a chunk's side
constexpr u32 kTerrainMaxStep = 64;      // the coarsest sample step (far chunks past the edge)
u32 terrainQueue(TerrainFrame&& f);       // gx_bridge.cpp
// The last drawn main view's half-angle tangents (x: width, widescreen included; y: height), from its projection
// (gfx/terrain_draw.cpp): terrain.cpp leaves out chunks wholly outside the view's sides. False before the first draw
bool terrainViewTan(float& tanX, float& tanY);

// The shader planet (terrain.h Look::orbit; planet_draw.cpp): drawn instead of the ground at the same marker spot
// (0x7E000000 | kPlanetMagic | planetQueue's number) once the camera is over the swap point in the cloud layer.
// The map's colours, once per map: per tile the average of its layers through its mask, times the colour map
// (RGBA8, tilesX x tilesZ, row by row in z), blurred over a few tiles, with mips
struct PlanetMap {
    u32 w = 0, h = 0, mips = 1;
    std::vector<u8> rgba;       // softened (no tile-by-tile pattern), then its mips, level 0 first
    u64 version = 0;
};
struct PlanetFrame {
    std::shared_ptr<const PlanetMap> map;
    float view[12] = {};        // world -> view, 3 rows of 4 (the game's camera matrix; only its rotation is used)
    float height = 0.f;         // the height the planet is seen from (its surface under the eye)
    float radius = 0.f;
    // planet-local = spin x world direction from the planet's centre: the map's middle is planet-local +y, the eye's
    // spot over the map is world up; cloudSpin: the same for the clouds (their drift added)
    float spin[9] = {};
    float cloudSpin[9] = {};
    float mapCentre[2] = {};    // world x, z of the map's middle (planet-local +y)
    float mapOrigin[2] = {};    // world x, z of the map's tile 0, 0 corner
    float tileSize[2] = {};     // world units a tile (8 cells)
    float mapRadius = 0.f;      // the map's own round area on the ball (half its diagonal)
    float sunDir[3] = {};       // world, towards the sun
    bool hasSun = false;
    float ambientColor[3] = {};
    bool hasAmbientColor = false;
    float color[3] = {};        // the plain colour (no map colours)
    float tint[3] = {1.f, 1.f, 1.f};  // Look::tint (times the map colours)
    float night = 0.f, haze = 0.f, sunset = 0.f;
    float hazeColor[3] = {};
    float ocean = 0.f;
    float oceanColor[3] = {};
    float cover = 0.f;          // the cloud cover on the ball (0: none), times how far over the cloud top
    // the atmosphere glowing out past the edge (in hazeColor): strength (haze x how far over the cloud top x the SKY >
    // SPACE glow brightness) and thickness (a share of the radius, x the glow size)
    float glow = 0.f, glowWidth = 0.f;
    // > 0: a second pass drawn right after the ground, over it, at this opacity (no depth test or write): the ground's
    // fade towards the planet. Fading the ground itself showed its overlapping strips and skirts as dark lines
    // (2026-12-05 14:03 "lines everywhere" going down)
    float overlay = 0.f;
    float cloudTime = 0.f;  // seconds: the clouds slowly change shape (planet_draw.cpp cloud_at)
    float relief = 1.f;     // Look::relief: the mountain shading's strength
    float glint = 1.f;      // Look::glint: the sun's glint on the water
};
constexpr u32 kPlanetMagic = 0x5C5320;   // (8 values)
u32 planetQueue(PlanetFrame&& f);         // gx_bridge.cpp
// planet_draw.cpp, called by the bridge at the marker (as terrainDraw): ambient / sun as terrainDraw's
void planetDraw(const PlanetFrame& f, const float ambient[3], const float sun[3]);

// terrain_draw.cpp, called by the bridge at the marker (game thread, Aurora's GX worker drained): pushes the frame
// as an Aurora custom draw with the GX state as it stands. ambient / sun: the light colours (0-1, through the level's
// light filter), used when the frame has no sun colour of its own; the direction is the frame's (TerrainFrame::sunDir).
void terrainDraw(const TerrainFrame& f, const float ambient[3], const float sun[3]);
// terrain_draw.cpp (game thread): drains Aurora's GX worker, then the GX state as text (TEV stages, colour registers,
// konst colours, colour channels, lights) for terrain.dump: taken right after the game's own ground draw.
std::string gxSnapshot();
}  // namespace rt::gfx
