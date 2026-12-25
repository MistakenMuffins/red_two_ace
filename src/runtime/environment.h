// The environment of a custom level (environment.cpp): step 1 of the environment plan is the fog, plus the sky tint
// (a sky darkened or recoloured to match the fog: sky.h setTint) and the scene light (sun and ambient colour filters:
// gx_bridge.h kLightMagic; the ground and every lit model).
// Original levels are never touched.
//
// How the fog works in the game (API\research\sky-haze\SKY-HAZE.md):
//   FogSetLevel 0x7FC085EC (scale f1) reads the render table 0x7FDBB57C: 128 bytes per level, indexed by the level
//   loaded [0x7FDE822C], then a fog record at +0x10 + part x 16 (part [0x7FDE8230]):
//     +0 u32 type    GX fog type: 0 none, 2 linear, 4 exponential, 5 exponential squared (the game uses 4)
//     +4 u8 r, g, b, a  the fog colour
//     +8 f32 start   +0x0C f32 end      (distances from the camera; FogSetLevel multiplies them by its scale)
//   and calls GXSetFog with them. The main draw loop runs it every frame (RenderSceneBegin, the sky, the terrain),
//   so a value written into the record shows on the next frame, on the terrain and every model.
// So this file needs no hook: while a custom level runs, frame() writes the level's fog into all four records of the
// host's table entry. The host's own 64 bytes are saved when the level starts and put back when it ends.
//
// level.json (every field optional; left out = the host level's own fog):
//   "env": { "fog": { "on": true, "colour": "#8aaaba", "start": 3196, "finish": 27616, "type": "exp" } }
//   type: "linear", "exp" or "exp2". level.save writes "env" when the fog differs from the host's, else removes it.
//   "env": { "sky_tint": { "amount": 0.85, "colour": "fog" } }
//   amount 0 - 1 (0 = the sky as it is); colour "fog" (default) follows the fog colour as it fades, or "#rrggbb".
//   "env": { "light": { "sun": "#ffffff", "sun_brightness": 1, "ambient": "#ffffff", "ambient_brightness": 1 } }
//   filters over the map's own light: each colour multiplies it ("#ffffff" = as it is), brightness 0 - 3 on top.
//   "env": { "horizon": { "amount": 1, "height": 6, "colour": "fog" } }
//   the horizon blend of a swapped skybox (sky.h setHorizon); left out = on (1, 6 degrees, the fog colour).
//
// Not in step 1: the view distance (far clip). CameraSetup copies it from the same table into the view object and
// the terrain tables are sized from it at load, so changing it live needs more research.
//
// Threads: the game's thread only (custom_level.cpp frame and the Lua calls).
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <nlohmann/json.hpp>

#include <string>

namespace rt::env {

struct Fog {
    bool on = true;
    int type = 4;               // GX fog type: 2 linear, 4 exp, 5 exp2 (0 is "off", kept in `on` instead)
    u8 r = 0, g = 0, b = 0;     // colour
    double start = 0, finish = 0;  // distance where the fog starts / is full (game units)
};

// custom_level.cpp: the level started in its host (env = level.json "env", may be null) / ended / every game frame
void levelStart(const nlohmann::json& env, int host);
void levelEnd();
void frame();

bool active();           // a custom level's fog is in charge now
Fog fog();               // the fog asked for (where a fade is going)
Fog levelFog();          // the host level's own fog
Fog shownFog();          // the fog shown now (mid fade, rain / snow / cloud changes in): the volumetric fog's input
// Changes the fog, fading over `seconds` (0 = at once). "" done, else why not.
std::string setFog(const Fog& f, double seconds);
std::string reset(double seconds);  // back to the host's own fog
bool changed();          // the fog asked for is not the host's own
struct SkyTint {
    double amount = 0;          // 0 = none, 1 = all tint colour
    bool followFog = true;      // the colour is the fog's (as it fades)
    u8 r = 0, g = 0, b = 0;     // the colour when not following the fog
};
SkyTint skyTint();           // the tint asked for (where a fade is going)
std::string setSkyTint(const SkyTint& t, double seconds);  // "" done, else why not

struct Horizon {
    double amount = 1;          // 0 = off, 1 = solid fog colour below the horizon
    double height = 6;          // degrees above the horizon where the band has faded out
    bool followFog = true;
    u8 r = 0, g = 0, b = 0;     // the colour when not following the fog
};
Horizon horizon();
std::string setHorizon(const Horizon& h, double seconds);

// The heat shimmer the game's sky draws round the camera far off (Tatooine, parts 1-2: a distort mesh at OBJsky +0xE4,
// sky.cpp). In a custom level it is off unless asked for (level.json env "heat_shimmer": true).
bool heatShimmer();
void setHeatShimmer(bool on);

struct Light {
    u8 sunR = 255, sunG = 255, sunB = 255;
    double sun = 1;             // sun brightness (0 - 3)
    u8 ambR = 255, ambG = 255, ambB = 255;
    double ambient = 1;         // ambient brightness (0 - 3)
};
Light light();               // the light filter asked for (where a fade is going); all white, 1 = the map's own
std::string setLight(const Light& l, double seconds);  // "" done, else why not

// Where the sun is (2026-12-10): moved = the level's own direction replaced by angle (degrees round the horizon,
// 0 = +z, 90 = +x) and height (degrees over the horizon). Written into the game's sun light record each frame, so the
// ground, the ships' light, flares and shadows all follow; the map's own put back at the level's end.
struct SunPosition {
    bool moved = false;
    double angle = 0, height = 45;
};
SunPosition sunPosition();   // as set; not moved: angle / height of the map's own sun (when known)
std::string setSunPosition(const SunPosition& s);  // "" done, else why not
// (custom_mission.cpp wrapLeave, right after LevelLightDirs? 7FC07E54 built `count` light directions)
void sunLevelLights(u32 count);
// How far the sun was moved round the horizon from the map's own (radians, + toward +x from +z); 0 when not moved.
// The sky turns by it (sky.cpp, skybox_files.cpp) so the sun painted in it stays with the light.
double sunTurn();

// The fog colour that matches a sky (its sky.json "below_horizon"; "default" = the level's own fog colour). "" or why not.
std::string skyColour(const std::string& sky, u8& r, u8& g, u8& b);

// level.save: the "env" object to write, or null when nothing differs from the host
nlohmann::ordered_json toJson();

// "#8aaaba" <-> colour; "linear" / "exp" / "exp2" <-> GX type. false: not a colour / type
bool parseColour(const std::string& s, u8& r, u8& g, u8& b);
std::string colourText(u8 r, u8 g, u8 b);
bool parseType(const std::string& s, int& type);
const char* typeText(int type);

}  // namespace rt::env

namespace rt::lua::env {
// The env table (lua_core.cpp start, after level::bind)
void bind(sol::state& lua);
}  // namespace rt::lua::env
