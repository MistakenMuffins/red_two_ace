// Graphics settings file (gfx_settings.cpp): graphics.json next to red_two.exe pushes the game's
// detail distances further out. The launcher's DISPLAY page has a row for each value (GRAPHICS,
// GLOW AND BLOOM, LIGHTING, FOG; 2026-12-05), or edit the file: the game picks the change up
// within a second (no restart). A missing file is written with the defaults on the first
// run; a value left out (or the file unreadable) keeps the game's own distance.
//
//   model_lod_distance    ModelLodSelect (0x7FC13E18): when a model drops to its lower detail
//                         meshes and, at the last step, stops drawing. Ships, buildings, walkers
//                         and troopers; their low-detail meshes are also the ones without moving
//                         parts, so this is what keeps far animation going too.
//   ground_prop_distance  GroundPropsDrawItems (0x7FCA3DC4): how far trees, rocks and other ground
//                         decoration draw (the game: 1000 for the fading kind, 4000 for the rest).
//   tree_detail_distance  GroundPropsDrawItems too: how far trees keep their full model before the simpler ones
//                         (the game: full under 600, "_1" under 1200, "_2" past it; trees.cpp). Default 3
//                         (2026-12-12: "very low poly"); a file without it gets 3, not 1.
//   animation_distance    AT-ST / AT-PT / AT-AT walk cycles: past 800 (AT-AT 2400) the game steps
//                         them in chunks (down to 2 a second) instead of every frame.
//
// Each value multiplies the game's own distance (1 = original, 2 = twice as far, 0.25..50), or
// "off": never switch down (models: always full detail; props: 50x). Nothing draws past the
// mission's far clip (the per-mission table 0x7FDBB57C), which this file does not change.
//   glow_masks            true / false: textures' glow masks (gfx/glow.h) on or off (default on)
//   glow_gain             multiplies every glow mask's strength (default 1, 0..8)
//   bloom                 true / false: the soft halo round glowing spots (gfx/bloom.h; default on)
//   bloom_strength        how bright the halo is (default 1, 0..8)
//   lighting              true / false: the lighting engine in custom levels (lighting.h; default on)
//   light_strength        the dynamic lights' brightness (default 1, 0..4)
//   god_rays              true / false: sun rays (default on); god_rays_strength 0..4 (default 1)
//   max_lights            lights per pass (default 64, 1..256)
//   shadows               true / false: sun shadows of models (default on); shadow_strength 0..1 (default 0.8)
//   shadow_distance       how far from the camera shadows reach (default 3000, 500..10000)
//   shadow_size           the shadow map's size in pixels, per cascade (default 2048: 1024, 2048 or 4096)
//   lighting_debug        0 off, 1 depth, 2 normals, 3 light only, 4 shadows (debug views)
//   fog_quality           "off" / "low": the game's own fog (and the weather's billboard fog); "medium" / "high":
//                         volumetric fog in custom levels (gfx/fog_volume.h; default "high"; needs "lighting")
//   volume_clouds         true / false: the cloud layer as 3D clouds in the volumetric fog (default on; needs fog_quality
//                         "medium" / "high"); false (or fog "low" / "off"): the Rebel Strike style flat cloud deck with a
//                         white-out as you pass it (weather.h), for slower GPUs
//   volumetric_debug      0 off, 1 fog thickness (white = nothing seen through), 2 the fog's light only
//   heat_haze             true / false: the heat haze over a custom level's water / lava plane (terrain.set_look
//                         water_haze, gfx/warp.cpp; default on); false: the pass never runs, whatever the level asks for
//   debris_field_wide     true / false: the space debris field (Ison's, DEBRIS-FIELD.md) culls its cells with a wider
//                         view than the GameCube's 4:3 one, so pieces at the sides of a wide screen don't vanish
//                         (default on; false = the game's own cull)
//   debris_field_range    1, 2, 3 or 4: how far the space debris field reaches round the camera (DebrisFieldInit
//                         0x7FC9FCE4: its 5x5x5 grid's cells are this many times 240 units). Pieces are drawn as
//                         models out to the grid's edge, fading out gradually over the outer 60%, so none pop in;
//                         1 = the game's own (models to 300, single-pixel dots to 600: made for 480p). The game caps
//                         a cell at 216 pieces, so past 2x the field is thinner. From the next level load. Default 2.
//   effect_limits         1, 2, 4 or 8: the effect pools each level gets (EffectsSystemInit 0x7FC73908, read at the
//                         level's load), our own effect caps (effects.cpp, bolt_end.cpp) and the laser bolt pool
//                         (bolt_pool.h: 320 bolts a bank, AI 256) times this. 1 = the game's own (most levels: 200
//                         fireball sprites, 1000 flames, 1000 smoke puffs, 256 hit sparks...); a full pool skips the
//                         effect / shot. Default 4. API\research\effect-limits\EFFECT-LIMITS.md
//
// Doc: API\research\graphics-settings\GRAPHICS-SETTINGS.md.
#pragma once
#include "ctx.h"

namespace rt::gfxsettings {

// Every value in graphics.json (0 = "off" for the three distances).
struct Values {
    double modelLod = 1.0;     // 0 = off
    double groundProps = 1.0;  // 0 = off
    double treeDetail = 3.0;   // 0 = off (always the full model)
    double animation = 1.0;    // 0 = off
    bool glowMasks = true;     // glow masks drawn (gfx/glow.h)
    double glowGain = 1.0;     // times every mask's gain
    bool bloom = true;         // the glow masks' halo (gfx/bloom.h)
    double bloomStrength = 0.6;  // (2026-12-04: 1 a bit too bright)
    bool lighting = true;         // the lighting engine in custom levels (lighting.h)
    double lightStrength = 1.0;   // its dynamic lights' brightness
    bool godRays = true;
    double godRaysStrength = 1.0;
    int maxLights = 64;
    int lightingDebug = 0;        // 0 off, 1 depth, 2 normals, 3 light only, 4 shadows
    bool shadows = true;          // sun shadows (lighting_draw.cpp)
    double shadowStrength = 0.8;
    double shadowDistance = 3000.0;
    int shadowSize = 2048;
    int fogQuality = 3;           // 0 off, 1 low, 2 medium, 3 high (gfx/fog_volume.h)
    bool volumeClouds = true;     // the 3D cloud layer (false: the flat deck, weather.h)
    int volumetricDebug = 0;      // 0 off, 1 thickness, 2 the fog's light, 3 the clouds only
    bool heatHaze = true;         // the heat haze over a custom level's water plane (gfx/warp.cpp)
    bool debrisWide = true;       // the space debris field culled for a wide PC view (false: the game's own)
    double debrisRange = 2.0;     // the space debris field's reach (1 = the game's own; 1, 2, 3, 4; next level load)
    double effectLimits = 4.0;    // the effect pools and our effect caps times this (1 = the game's own; 1, 2, 4, 8)
};

// The launcher's rows (gfx/menu.cpp): the values now (graphics.json read first if it hasn't been),
// and new ones. set() counts at once (clamped as the file's values are); graphics.json is written
// about 0.3 s after the last change, by flush() (the menu calls it every frame, the game too).
Values current();
void set(const Values& v);
void flush();

// The current multipliers (0 = "off"), reloaded when graphics.json changes. Guest thread.
double modelLod();
double groundProps();
double treeDetail();
// Glow masks (gfx/glow.cpp): the last values read (no file check here: any thread)
bool glowMasks();
double glowGain();
bool bloom();
double bloomStrength();
// The lighting engine (lighting.h): the last values read (any thread)
bool lighting();
double lightStrength();
bool godRays();
double godRaysStrength();
int maxLights();
int lightingDebug();
bool shadows();
double shadowStrength();
double shadowDistance();
int shadowSize();
// The volumetric fog (gfx/fog_volume.h): 0 off, 1 low (the game's fog), 2 medium, 3 high; its debug view (0 - 2)
int fogQuality();
bool volumeClouds();  // the 3D cloud layer allowed (else the flat Rebel Strike style deck)
int volumetricDebug();
bool heatHaze();  // the heat haze pass allowed (gfx/warp.cpp; any thread)
// The effect pools' size and our effect caps: times this (1 = the game's own). Any thread.
double effectLimits();
// The space debris field's reach (1, 2, 3 or 4) as graphics.json has it; applyDebrisRange writes it into the field's
// constants (hle_DebrisFieldInit, at each field's making). debrisCell: the cell size the field now alive was made with.
double debrisRange();
void applyDebrisRange();
float debrisCell();

}  // namespace rt::gfxsettings
