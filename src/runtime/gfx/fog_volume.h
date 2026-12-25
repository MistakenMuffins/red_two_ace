// Volumetric fog (gfx/fog_volume.cpp): the fog of a custom level as a 3D volume the light passes through, instead of
// the game's per-pixel distance fog.
// Doc: API\research\fog-volume\FOG-VOLUME.md.
//
// How: at the lighting engine's marker (gx_bridge.cpp lightingMarker, once per world pass, after the solid models and
// the light pass, before the weather, the game's effects, the cockpit and the HUD) fogVolumeDraw:
//   1. copies the depth so far (Aurora resolve_pass)
//   2. inject (compute): a camera-aligned grid of cells ("froxels", fog_quality: 128 x 72 x 64 to 192 x 108 x 96), the
//      depth slices spaced out exponentially from 4 units to the far clip. Per cell: the fog's density (the level's fog
//      turned into an extinction, times height falloff and drifting noise) and the light it scatters toward the camera:
//      the fog colour, darker where the lighting engine's sun shadow maps say the sun is blocked (light shafts), brighter
//      toward the sun (phase), plus the lighting engine's lights (laser bolts, explosions, engines: gfx/lightbuf.h).
//      Blended with the last frame's grid (reprojected, the slices jittered), so 64 slices look like hundreds.
//   3. integrate (compute): each column front to back, light gathered and transmittance left
//   4. composite (a full-screen custom draw): picture x transmittance + gathered light, at each pixel's depth
// While it runs, environment.cpp writes the game's fog records as "off" (takesOver), so nothing is fogged twice. Draws
// after the marker (effects, weather, the cockpit) are then unfogged. Sky pixels (the game's sky is drawn without fog)
// take only env.volume's "sky" share.
//
// Needs the lighting engine (graphics.json "lighting": its marker); "fog_quality" "low" or "off" = the game's fog as before.
// Original levels: nothing runs.
//
// level.json  "env": { "volume": { "on": true, "density": 1, "floor": 0, "falloff": 0, "noise": 0, "noise_size": 800,
//                                   "glow": 0.35, "shafts": 0.6, "sky": 0, "lights": 3.2, "halo": 0.05, "halo_width": 8.5,
//                                   "bolt_reach": 80, "point_reach": 200, "clear": 100, "engine_glow": 0.3, "engine_width": 100, "wind": { "x": 0, "z": 0 } } }
// Lua env.volume() / env.set_volume{...}, seconds (lua_core: rt::lua::env::bind calls rt::fogvol::bindLua).
//
// Threads: the game thread (settings, Lua, fogVolumeDraw); Aurora's render worker (the encoder task and the draw).
#pragma once
#include "../ctx.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace rt::fogvol {

// PARKED (2026-12-10: "comment out (save for later) the volumetric fog and clouds"): true = nothing here runs
// (fogVolumeDraw draws nothing, takesOver / cloudsTakeOver are false), so every custom level has the game's own fog and
// the regular flat clouds (weather.h Flat, editor SKY > CLOUDS). env.volume / level.json "volume" are still read and
// saved. Set false to bring the volume back (and the editor's FOG rows / launcher rows parked with it).
constexpr bool kParked = true;

struct Volume {
    bool on = true;
    double density = 1.0;     // times the level fog's own density (0 - 8)
    double floor = 0.0;       // world height under which the fog is at full density (with falloff)
    double falloff = 0.0;     // height over which it thins to 1/e above the floor (0 = no height fog: the same everywhere)
    double noise = 0.0;       // 0 - 1: how patchy (drifting noise)
    double noiseSize = 800.0; // the noise's size, world units (50 - 20000)
    double glow = 0.35;       // how much brighter the fog is toward the sun (forward scattering, 0 - 0.9)
    double shafts = 0.6;      // the sun's share of the fog's light: darkened in shadows, which makes light shafts (0 - 1)
    double sky = 0.0;         // how much fog covers the sky (0 = the sky as the game draws it, 1 = full)
    // the bolt values: the tuning, 2026-12-04 (fog_test BOLT TUNER)
    double lights = 3.2;       // how strongly lasers, explosions and engines light the fog (0 - 4)
    double halo = 0.05;        // a laser bolt's own glow in the fog, drawn along it (0 - 4)
    double haloWidth = 8.5;    // that glow's width, world units (0.5 - 30; a bolt is ~1.5 across)
    double boltReach = 80.0;   // how far round a bolt's path the fog takes its light (0 - 400)
    double pointReach = 200.0; // how far round an explosion or other point light (0 - 400)
    double clear = 100.0;      // fog nearer the camera than this takes no light from them (0 - 2000; your own guns sit there)
    double engineGlow = 0.3;   // a round glow in the fog round each point light: engines, explosions (0 - 4)
    double engineWidth = 100.0;  // an engine's glow width, % of its glow sprite's size (1 - 400)
    double windX = 0.0, windZ = 0.0;  // noise drift, world units a second
    // the cloud layer (env.clouds gives cover, heights, size and colour): raymarched in 3D instead of the flat sheets
    bool clouds = true;          // false: the old sheets
    double cloudDensity = 1.0;   // how thick the clouds are inside (0 - 8)
    double cloudDetail = 0.6;    // how much the small noise frays their edges (0 - 4; over 1 it gets finer too)
    double cloudMotion = 1.0;    // how fast their shapes change as they drift (0 = still shapes, 0 - 8)
};

// custom_level.cpp via environment.cpp: level start (env = level.json "env", may be null) / end
void levelStart(const nlohmann::json& env);
void levelEnd();
Volume volume();                                     // asked for (where a fade is going)
Volume shown();                                      // now (mid fade)
std::string setVolume(const Volume& v, double seconds);  // "" done, else why not
bool changed();                                      // not the defaults (level.save writes env.volume)
void toJson(nlohmann::ordered_json& env);            // adds "volume" when changed
// environment.cpp frame(): the volume drew in the last frames, so the game's own fog is switched off
bool takesOver();
// weather.cpp: the volume drew the cloud layer in the last frames, so the sheets and the in-cloud fog step aside
bool cloudsTakeOver();
// Flashes inside the cloud layer (big_bolt.cpp: big bolts (world.bolt) and env.cloud_flash light the clouds they come through in
// their colour): world position, reach (world units), colour 0..1 and brightness (falloff (1 - d / radius)^2, as the
// lights). Replaced once a game frame; the nearest kMaxCloudFlashes to the camera are used. Game thread.
struct CloudFlash {
    float pos[3] = {}, radius = 1000.f;
    float rgb[3] = {1.f, 1.f, 1.f}, brightness = 1.f;
};
constexpr size_t kMaxCloudFlashes = 8;
void setCloudFlashes(std::vector<CloudFlash>&& flashes);
// Lua: env.volume / env.set_volume / env.volume_reset into the env table. Declared where it is called
// (environment.cpp), so this header stays free of sol:   void bindLua(sol::table& env);

}  // namespace rt::fogvol

namespace rt::gfx {
// gx_bridge.cpp lightingMarker, right after lightingDraw (game thread; Aurora's GX state drained up to the marker).
// The fog as environment.cpp shows it now (env::shownFog), the lights, sun and shadows of this pass (lightbuf::last()).
// Returns whether it queued the fog.
bool fogVolumeDraw();
}  // namespace rt::gfx
