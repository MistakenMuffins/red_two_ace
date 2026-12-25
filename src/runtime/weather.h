// Weather for custom levels (weather.cpp): rain, snow and fog banks. Original levels never get any.
//
// How it is drawn: hle_SprayParticlesDraw (0x7FC82774, hooks.txt) runs once per world pass, after the models and
// before the effects, the cockpit and the HUD. draw() makes the particles for that view and hands them to the GX
// bridge (gx_bridge.h particleQueue + the kParticleMagic marker), which draws them with the game's projection and
// fog: depth tested against the world (no rain inside a hill) but not written, so anything drawn later (the cockpit,
// the HUD) covers them.
//
// The particles stay put in the world, in a box that moves with the camera (a particle leaving the box comes back
// on the other side), so flying faster makes them rush past faster; rain streaks and snow blur stretch along the
// speed of the air past the camera. Nothing is drawn closer than kClear to the camera (no rain inside the canopy).
// Fog banks are soft round puffs between two heights, drifting with the wind, faded by the game's own fog too.
// The player's craft: drops are pushed out of a sphere round it (they swirl past). Its hull as drawn (the bridge keeps
// its triangles, gfx::playerHull) catches rain where it faces the air: a burst of fine spray plus beads that slide
// back over the paint with the airflow and fly off the edges; snow sticks a while, creeps back and blows off. In the
// cockpit view rain drops run across the glass, faster at speed. Heavier rain / snow pulls the fog in and darkens the
// view (visibility(), environment.cpp). The scene's light colours the particles, and laser bolts and explosions light
// them (the bridge keeps each frame's lights).
//
// level.json (environment.h has the rest of "env"):
//   "env": { "weather": { "type": "rain", "amount": 0.7, "wind": [40, 0], "colour": "#b0b8c8" },
//            "fog_banks": { "amount": 0.6, "bottom": 0, "top": 400, "colour": "fog" },
//            "clouds": { "amount": 0.7, "scale": 1, "colour": "#e8eaee" } }  (the height is fixed: kLayerBase / kLayerTop)
//   type "none" / "rain" / "snow"; amount 0 - 1; wind = [x, z] world units a second; colour "#rrggbb" (left out:
//   rain grey-blue, snow white); fog banks between bottom and top (world heights), colour "fog" = the fog colour;
//   clouds: cover 0 - 1 between base and top (world heights), scale = shape size, colour left out = white-grey.
//   "space": { "dust_size": 1, "dust_brightness": 1, "stars_size": 1, "stars_brightness": 1, "stars_amount": 1,
//              "glow_size": 1, "glow_brightness": 1, "glare": 1, "sun_size": 1, "sun2": 0, "sun2_angle": 12,
//              "sun2_colour": "#ffc890", "galaxy": 1, "galaxy_tilt": 60,
//              "galaxy_colour": "#b4bcff" }: over the cloud layer, times the defaults (0 - 4; 0 = none); galaxy_tilt
//              in degrees (0 - 180), galaxy_colour the faint haze along the star band
//
// Threads: the game's thread only.
#pragma once
#include "ctx.h"

#include <nlohmann/json.hpp>

#include <string>

namespace rt::weather {

struct Precip {
    int type = 0;                 // 0 none, 1 rain, 2 snow
    double amount = 0;            // 0 - 1 (how many drops)
    double windX = 0, windZ = 0;  // world units a second
    bool ownColour = false;       // false: the type's default colour
    u8 r = 0, g = 0, b = 0;
};
// A cloud layer between base and top: 3D clouds in the volumetric fog (gfx/fog_volume.h), or without them (graphics.json
// volume_clouds false, fog low / off) the Rebel Strike style flat deck at the shader planet's swap line with a cirrus
// ceiling over the camera and a white-out as you pass the deck (weather.cpp); inside the layer the level's fog thickens
// toward the cloud colour (layerHaze, environment.cpp). Rain and snow fall only below its base (so a ground level can
// hide a space zone above it)
// The cloud layer's heights: fixed, the same in every custom level (2026-12-10: "the cloud layer at a fixed height,
// around 5k or 6k"; zones.lua: zone 4 = the lower half, zone 3 = the upper half). level.json / env.set_clouds base and
// top are ignored.
constexpr double kLayerBase = 5000.0, kLayerTop = 6000.0;
// The haze inside the layer (2026-12-11, in place of the game's fog volume box, whose few big triangles showed as
// hard diagonal edges from below and inside): environment.cpp pulls the level's fog (per pixel, by distance) toward the
// cloud colour (or kLayerHazeColour), full at kLayerHazeFar, and tints the sky the same way. layerHaze: 0 - 1, how far
// the camera is into the layer (smooth over kLayerHazeEdge at the base and the top), times the cover (full at 0.6).
constexpr double kLayerHazeFar = 2500.0;
constexpr double kLayerHazeEdge = 150.0;
constexpr unsigned char kLayerHazeColour[3] = {222, 224, 230};
float layerHaze();
void layerHazeColour(u8& r, u8& g, u8& b);
struct Clouds {
    double amount = 0;                           // cover: 0 = none, 1 = overcast
    double base = kLayerBase, top = kLayerTop;   // world heights of the underside and the top (always the fixed ones)
    double scale = 1;                // the size of the cloud shapes (1 = about 3000 units across)
    bool ownColour = false;          // false: white-grey
    u8 r = 0, g = 0, b = 0;
};
struct Banks {
    double amount = 0;            // 0 = none, 1 = thick
    double bottom = 0, top = 400; // world heights
    bool followFog = true;        // the colour is the fog's
    u8 r = 0, g = 0, b = 0;
};

// Over the cloud layer (the space zone): the dust, the stars and the planet's glow, each times its default
struct Space {
    double dustSize = 1, dustBrightness = 1;
    double starsSize = 1, starsBrightness = 1, starsAmount = 1;  // (amount: how many, 1 = 7000)
    double glowSize = 1, glowBrightness = 1;
    double glare = 1;       // the sun's lens flare and glow when looked at
    double sunSize = 1;     // the sun as seen from space
    double sun2 = 0;        // a second sun (Tatooine): its size, 0 = none
    double sun2Angle = 12;  // degrees round from the first sun, along the horizon
    u8 sun2R = 255, sun2G = 200, sun2B = 144;  // its colour
    double galaxy = 1;      // the star band: its share of the stars and its haze
    double galaxyTilt = 60; // degrees, the band's tilt from the horizon
    u8 galaxyR = 180, galaxyG = 188, galaxyB = 255;  // the band's haze colour
    // the sky nebula (stars_draw.cpp; Ison remake 2026-12-09): 0 = none, 1 = Ison Corridor's look
    double nebula = 0;
    double nebulaSize = 70;     // degrees from its middle to its soft edge (10 - 170)
    double nebulaAngle = 0;     // its middle: degrees round the horizon (-180 - 180)
    double nebulaHeight = 10;   // its middle: degrees over the horizon (-90 - 90)
    u8 nebulaR = 79, nebulaG = 160, nebulaB = 96;      // the wisps (Ison's green)
    u8 nebula2R = 227, nebula2G = 242, nebula2B = 230; // the bright cores (Ison's pale green-white)
    double nebulaHole = 0.85;   // the dark eye in the middle (0 - 1)
    double nebulaSwirl = 1;     // how much the wisps curl round it (0 - 4)
    double nebulaSeed = 1;      // another pattern (0 - 999)
    double nebulaMotion = 0;    // how fast the wisps drift and turn (0 still - 4)
};

// The wingtip trails in the cloud layer (weather.cpp, 2026-12-07; drawn like the missile trail OBJFXTrail):
// live (Lua env.trails / env.set_trails, the wisp_test mod's TRAIL TUNER), not saved.
struct Trails {
    bool on = true;
    bool test = false;     // trail everywhere, at full strength (tuning)
    double width = 0.3;    // half-width at the tip (the missile's: 0.125)
    double grow = 4;       // times as wide at the end of its life (the missile's: 5)
    double life = 1.0;     // seconds a point lasts (the missile's: 1)
    double alpha = 0.5;    // most opaque (the missile's: 128 / 255)
    double spacing = 6;    // a point every this many units travelled (the missile's: 12)
};
Trails trails();
std::string setTrails(const Trails& t);  // "" done, else why not

// environment.cpp: a custom level started (env = level.json "env") / ended
void levelStart(const nlohmann::json& env);
void levelEnd();
// environment.cpp, once a game frame: the fog colour now (fog banks that follow the fog); also steps the weather's clock
void setFogColour(u8 r, u8 g, u8 b);
// environment.cpp, once a game frame: the light filter now (sun and ambient, per channel, 1 = the map's own)
void setLight(const float sun[3], const float amb[3]);

Precip precip();
bool fadingOut();  // fading out to none (setPrecip with seconds): precip() is still what falls, and it goes
Banks banks();
std::string setPrecip(const Precip& p, double seconds);  // "" done, else why not
std::string setBanks(const Banks& b, double seconds);
Clouds clouds();
float cloudCover();  // the cloud cover now (0 - 1, fading included; 0 outside custom levels): the fog volume's cloud layer
std::string setClouds(const Clouds& c, double seconds);  // (amount fades over seconds; the rest at once)
Space space();
std::string setSpace(const Space& s);  // (at once)

// The flat (no volume) clouds' look (weather.cpp drawDeck, gx_bridge deckPicture; 2026-12-09 "a cloud (no volume)
// settings page"): editor WORLD > FLAT CLOUDS, Lua env.flat / env.set_flat, level.json env.flat (saved when not the
// default). Only seen while the flat clouds draw (graphics.json volume_clouds false, or the level's CLOUDS TYPE FLAT).
struct Flat {
    bool deck = true;              // the cumulus deck at the ground-to-planet swap line
    double deckOpacity = 1;        // 0 - 1
    double deckSoftness = 1;       // its edges: 1 = Rebel Strike's, more = softer (0.25 - 4)
    double distance = 1;           // how far both sheets reach before fading out, times 15000 units (0.5 - 2)
    double drift = 1;              // drift with the wind, times (0 - 4)
    double cirrus = 1;             // the high cirrus ceiling: its cover times the layer's (0 = none, up to 2)
    double cirrusHeight = 1450;    // units over the camera (300 - 5000; Rebel Strike's 1450)
    double cirrusSize = 1;         // its pattern size (0.25 - 4)
    double cirrusStreaks = 1;      // fibre length: 0 = patchy puffs, 1 = the default, 2 = long streaks (0 - 2)
    double cirrusSoftness = 1.5;   // its edges (0.25 - 4)
    double cirrusOpacity = 1;      // 0 - 1
    bool cirrusOwnColour = false;  // false: white
    u8 cirrusR = 255, cirrusG = 255, cirrusB = 255;
    double whiteOut = 160;         // the white-out: units either side of the deck (0 = none, up to 1000)
    double whiteOutStrength = 1;   // 0 - 1
};
Flat flat();
std::string setFlat(const Flat& f);  // "" done, else why not (at once)
// The flat (no volume) clouds are drawn now: terrain.cpp swaps the ground for the shader planet in one step at their
// deck (the planet's swap line), inside the white-out
bool flatClouds();
bool changed();                       // anything asked for (level.save writes it)
void toJson(nlohmann::ordered_json& env);  // adds "weather" / "fog_banks" / "clouds" / "space" when set
bool parseType(const std::string& s, int& type);
const char* typeText(int type);

// hle_SprayParticlesDraw: one world pass is being drawn
void draw();
// terrain.cpp, after the shader planet's pass over the fading ground: the entry / exit effect and re-entry puffs
void drawOverPlanet();
// hle_CraftDraw, around the game's drawing of a PLAYERcraft (r3): the player's hull is captured for the drops on it
void craftDrawBegin(u32 craft);
void craftDrawEnd();
// How much the rain / snow shortens the view now (0 none .. ~0.85 a full blizzard): environment.cpp pulls the fog in,
// greys it and dims the light by it
float visibility();
// Over the cloud layer now (0 below .. 1 a little over its top; WORLD: SPACE always 1), by the camera's height: the
// space dust's own test (dustNow). custom_level.cpp debrisFrame: the debris field shows only in space unless the level
// keeps it on the ground too
float spaceNow();

}  // namespace rt::weather
