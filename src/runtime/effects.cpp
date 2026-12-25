// Effect files E1: see effects.h (and OBJECT-JSON.md section 16 "E1").
#include "effects.h"
#include "control.h"
#include "custom_sound.h"
#include "gfx/gx_bridge.h"
#include "gfx/warp.h"
#include "lighting.h"
#include "game_addrs.h"
#include "gfx_settings.h"
#include "mod_config.h"  // (nlohmann/json)
#include "runtime.h"
#include "game_funcs.h"
#include "scorch.h"  // (snapAsk: a spot onto the drawn hull)
#include "wingman_cmd.h"
#include "weapon_models.h"  // (readPng)
#include "world_spawn.h"
#include "rs_import.h"


#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <fstream>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace rt::effects {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr size_t kPendingMax = 256;  // layers waiting (more are dropped)
// game effect calls a frame: 16 x graphics.json effect_limits (the game's pools grow with it too: the fireball sprite
// pool 0x7FDF26B8 has 200 at 1x, EffectsSystemInit in gfx_settings.cpp)
int maxPerFrame() { return int(16 * gfxsettings::effectLimits()); }
// HitEffect's numbers as the game's ground hits pass them (WorldHitEffect 7FCEFFC8); f3 (25) grows with the scale
constexpr double kSpark[5] = {0.1, 10.0, 25.0, 0.3, 40.0};

std::minstd_rand s_rng{20261206};
double rnd01() { return std::uniform_real_distribution<double>(0.0, 1.0)(s_rng); }

struct Layer {
    enum class Type { Puff, Fireball, Cluster, Spark, Blast, Sound, Smoke, Sprite, Ring, Streaks, Flash, Warp, Fire, SmokePlume, Debris } type = Type::Puff;
    double delay = 0, every = 0.1;
    int repeat = 1;
    double size = 6, sizeEnd = 6, sizeRandom = 0;
    int kind = 0;
    bool sound = false;
    int count = 1, countMax = 1;               // copies each time (cluster: its fireballs, count..countMax)
    double scatter = 0, scatterEnd = 0;        // how far from the spot (random direction), first time .. last time
    bool surface = false;                      // on the scatter sphere (else anywhere inside it)
    double spreadMin = 2.5, spreadMax = 5;     // cluster: its fireballs' scatter
    double grow = 1, growRandom = 0;           // sprite +0x10 (puff / fireball f3, cluster f5): how fast it grows?
    double growTo = 10, growToRandom = 20;     // smoke: its size at the end = Size + GrowTo (+ random)
    double rise = 20;                          // smoke: upward speed (units / s)
    double offset[3] = {};
    int soundId = 0x92;
    std::string file;                          // sound: a custom sound file (objects\sounds\<File>.wav) instead
    std::string orElse;                        // sound "Else": played instead when File is missing ("rs:..." with no Rebel Strike disc)
    double volume = 1, range = 3000;           // sound File: loudness (0-4), silent this far from the camera
    double chance = 1;
    // E2a drawn layers (sprite / ring / streaks / flash: ours, not the game's), over their Life (s, x the play's time):
    // Size .. EndSize, Alpha .. EndAlpha (0-255), Colour .. EndColour, Radius .. EndRadius (ring: its radius; flash:
    // the light's reach), Brightness .. EndBrightness (flash), Length (streaks: the tail, a share of the way in), Cell
    double life = 1, endSize = -1, alpha = 255, endAlpha = -1, radius = 50, endRadius = -1, brightness = 1, endBrightness = -1;
    double length = 0.15;
    u8 rgb[3] = {255, 255, 255}, endRgb[3] = {255, 255, 255};
    int cell = 2;  // the particle atlas: 0 streak, 1 flake (sharp dot), 2 puff (soft ball), 4 wisp, 5 solid, 6 glow
    // E2b warp (gfx/warp.h): Radius .. EndRadius (world units), Strength .. EndStrength, Shape lens (0) / shock (1)
    double strength = 0.5, endStrength = -100;
    int shape = 0;
    // "Colour" / "EndColour": "bolt": the colour of the laser bolt that played the effect (bolt_end.cpp; fx.effect
    // colour =), else the layer's own (white unless given)
    bool rgbBolt = false, endRgbBolt = false;
    bool outward = false;  // streaks: fly out from the spot (sparks) instead of in to it
    // ring "Flat": true: the circle lies in the plane across the play's direction (fx.effect dx/dy/dz; none: level
    // with the ground) instead of facing the camera, so it reads as a disc's edge from the side (the sonic mine)
    bool flat = false;
    bool easeOut = false;  // "Ease": "out": Radius .. EndRadius fast first, slowing (1 - (1 - f)^2), as the sonic mine's disc grows
    bool additive = false;  // sprites / rings / streaks "Blend": "add": added onto the picture (bright where they overlap), not alpha blended
    // the game's own emitters (fire decode 2026-12-09, API/research/fire/GAME-FIRE.md): fire = FireEmitterCreate 7FC7D5A8
    // ('explo' flipbook flames, the Endor Star Destroyer's), smoke_plume = SmokePlumeCreate 7FC8280C (black -> grey puffs).
    // Speed, Size (fire: flame width; plume: puff start size, EndSize its end), SpawnRadius / SpawnRadiusMin, Spread
    // (fire: cone 0..Spread; plume: SpreadMin .. SpreadMax), Life (one flame / puff, s), Rate (fire: x 40 flames / s;
    // plume: puffs / s), Random (plume: +- share on rate, life, speed, sizes; fire is always +- 20 %), Prewarm (plume:
    // starts full), Duration (s it burns when played as an effect; emitters: until stopped), Fade (s it dies down)
    double speed = 24, spawnRadius = 4, spawnRadiusMin = 0, spread = 10, rate = 0.7, random = 0.2, prewarm = 1;
    double duration = 4, fade = 1;
    // debris: the game's own hit-debris spew, EmitterSpawn? 7FC78D1C (Rebel Strike damage decode 2026-12-09,
    // API/research/rebel-strike-damage/RS-DAMAGE-FX.md): Count .. CountMax pieces thrown out round the direction the play
    // gives (fx.effect dx/dy/dz: they fly back from it, as sparks), Spread (degrees), Speed + SpeedRandom, Size +
    // SizeRandom (a piece's size at the start; it ends at 1), Life + LifeRandom (s). Defaults: the landers' hit debris
    double speedRandom = 50, lifeRandom = 0.5;
    // sprites "Texture": "rs:<name>": a Rebel Strike flipbook from the player's disc instead of an atlas cell
    // (rs_import.h textureFrames; "rs:smoke": the missile smoke trail, VFX_wpnPlyMslSmkTrail, RS-WEAPONS.md 2d). Each
    // puff plays the Frames over its life (RS: frame += anim time scale x 20 x dt, gone at the last), turned at a random
    // angle and Spin deg / s (one direction a play, RS: one an emitter), Life .. LifeMax s, rising 0 .. Rise units / s;
    // "ColourPick": "random": one of 16 steps from Colour / Alpha to EndColour / EndAlpha, kept all its life (RS's
    // lerpColorPairs). Alpha blended as RS (source alpha, 1 - source alpha; texture x colour), depth tested, not written;
    // it fades out when it fills the view (RS 7F57BD7C: half-size on screen 0.5 .. 1.5).
    // "Texture": "<name>": a picture of our own, objects\textures\<name>.png (exe folder, mod or map): Frames frames
    // in a grid, Columns across, left to right and down, alpha as the PNG's. A list of names: each sprite picks one at
    // random. FrameEase over 1 plays the first frames faster and the last slower (1 - (1 - f)^FrameEase); Mirror: half
    // the sprites are flipped (with the random turn, the same picture seldom looks the same twice)
    std::vector<std::string> textures;
    int frames = 20, columns = 0;
    double frameEase = 1;
    bool mirror = false;
    double spin = 0, lifeMax = -1;
    bool pickColour = false, riseSet = false;
    // thrown sprites (2026-12-16, research lava-pops_working_feature): each sprite leaves at Throw units / s (+- the
    // ThrowRandom share) in a cone of ThrowSpread degrees round straight up, Gravity units / s2 pulls it down; Land:
    // gone when it falls back to the height it started at (drops falling back into lava or water). 0 Throw and 0
    // Gravity: as before
    double throwSpeed = 0, throwRandom = 0.3, throwSpread = 30, gravity = 0;
    bool land = false;
    // hits on a hull (2026-12-23): "Out" = the way back out of it, against the play's direction (fx.effect dx/dy/dz).
    // Spray (degrees, 0 off): scatter, outward streaks and thrown sprites stay in a cone of that many degrees round Out.
    // Align: a textured sprite stands on the spot with its top toward Out (Root: how far below its middle the spot is,
    // in half sizes), shorter the more it points at the camera, turned at random by up to AlignTurn degrees;
    // with "Flat": true it lies on the hull there instead.
    // Ride: an effect played on an object (fx.effect attach) moves with it; false leaves this layer behind (smoke)
    double spray = 0, root = 0.6, alignTurn = 12;
    bool align = false, ride = true;
};
using Layers = std::vector<Layer>;
std::map<std::string, std::shared_ptr<const Layers>> s_files;
std::map<std::string, fs::path> s_textures;  // our own flipbooks: name -> objects\textures\<name>.png

constexpr u32 kNoHandle = 0xFFFFFFFFu;
struct Pending {
    std::shared_ptr<const Layers> file;  // (keeps the layer alive over a reload)
    size_t layer = 0;
    double pos[3], dir[3], scale, time;
    int tint = -1;  // 0xRRGGBB for "Colour": "bolt" layers (-1: none given)
    u32 ride = kNoHandle;  // the object it is played on (moveRiders)
    double at = 0;  // game time of the next one
    int done = 0;
    u32 snap = 0;       // it waits for its spot on the drawn hull (scorch.h snapAsk) until snapBy
    double snapBy = 0;
};
std::vector<Pending> s_pending;
// E2a: the drawn particles alive (drawn every world pass by draw(), aged by frame())
struct Drawn {
    const Layer* l;                       // (its file is held by `file`)
    std::shared_ptr<const Layers> file;
    double pos[3];                        // world: the spot (streaks: the centre they fly into)
    double dir[3];                        // streaks: from the centre out to where it started (unit), r0 that far
    double r0 = 0;
    double age = 0, life = 1, scale = 1;
    int tint = -1;
    // textured sprites ("Texture"): its turn (rad) and rad / s, rise (units / s), colour step (0-15, -1: Colour .. EndColour)
    double angle = 0, spin = 0, rise = 0;
    int pick = -1;
    const std::string* texture = nullptr;  // (one of the layer's textures; none: its Cell)
    bool flip = false;
    // thrown sprites: velocity (units / s), its pull down, the height it started at (Land)
    double vel[3] = {0, 0, 0}, gravity = 0, y0 = 0;
    bool land = false;
    u32 ride = kNoHandle;  // the object it moves with (moveRiders)
};
// a drawn layer's colour now (f 0 .. 1 of its life), "bolt" ends taking the play's tint
void colourAt(const Layer& l, int tint, double f, double out[3]) {
    for (int k = 0; k < 3; k++) {
        const double t = tint >= 0 ? double((tint >> (16 - 8 * k)) & 0xFF) : -1;
        const double a = l.rgbBolt && t >= 0 ? t : l.rgb[k], z = l.endRgbBolt && t >= 0 ? t : l.endRgb[k];
        out[k] = a + (z - a) * f;
    }
}
std::vector<Drawn> s_drawn;
constexpr size_t kDrawnMax = 1500;
double s_now = 0;     // game time (s), runs only while the game runs
u32 s_craft = 0;      // the player's craft when they were queued (another one: a new mission, dropped)

// one layer of an effect file; why it is not one in `why`
bool layerOf(const json& e, Layer& l, std::string& why) {
    if (!e.is_object()) return why = "a layer is not an object", false;
    const std::string type = e.contains("Type") && e["Type"].is_string() ? e["Type"].get<std::string>() : "";
    using T = Layer::Type;
    if (type == "puff") l.type = T::Puff;
    else if (type == "fireball") l.type = T::Fireball, l.size = 15, l.sizeRandom = 20, l.kind = 1, l.grow = 2, l.growRandom = 0.5;
    else if (type == "cluster") l.type = T::Cluster, l.size = 7.5, l.sizeRandom = 20, l.kind = 1, l.count = 5, l.countMax = 10, l.grow = 1.5;
    else if (type == "spark") l.type = T::Spark, l.size = 1;
    else if (type == "blast") l.type = T::Blast, l.kind = 1;
    else if (type == "sound") l.type = T::Sound;
    else if (type == "sprite") l.type = T::Sprite, l.size = 10;
    else if (type == "ring") l.type = T::Ring, l.size = 10, l.count = 24;
    else if (type == "streaks") l.type = T::Streaks, l.size = 2, l.scatter = 300, l.surface = true, l.cell = 0;
    else if (type == "flash") l.type = T::Flash, l.radius = 300;
    else if (type == "warp") l.type = T::Warp, l.radius = 200;
    else if (type == "smoke") l.type = T::Smoke, l.size = 1, l.sizeRandom = 1, l.soundId = 0x177;
    // (defaults: the Star Destroyer bridge kill's fire, OBJsdComDeck::Killed? 7FD0A678; l06's smoke columns)
    else if (type == "fire") l.type = T::Fire, l.size = 15, l.life = 1.6;
    else if (type == "debris")
        l.type = T::Debris, l.size = 0.5, l.sizeRandom = 0.5, l.count = 1, l.countMax = 2, l.spread = 20, l.speed = 100, l.life = 1;
    else if (type == "smoke_plume")
        l.type = T::SmokePlume, l.size = 15, l.endSize = 20, l.life = 1, l.speed = 11, l.rate = 3, l.spreadMin = 0.8, l.spreadMax = 4,
        l.spawnRadiusMin = 0.2, l.spawnRadius = 0.5;
    else return why = "Type \"" + type + "\" is not puff, fireball, cluster, spark, blast, sound, smoke, sprite, ring, streaks, flash, warp, fire, smoke_plume or debris", false;
    auto num = [&](const char* k, double& v, double lo, double hi) {
        if (e.contains(k) && e[k].is_number() && std::isfinite(e[k].get<double>())) v = std::clamp(e[k].get<double>(), lo, hi);
    };
    auto whole = [&](const char* k, int& v, int lo, int hi) {
        double d = v;
        num(k, d, lo, hi);
        v = int(std::lround(d));
    };
    num("Delay", l.delay, 0, 60);
    num("Every", l.every, 0, 60);
    whole("Repeat", l.repeat, 1, 500);
    num("Size", l.size, 0, 2000);
    l.sizeEnd = l.size;
    num("SizeEnd", l.sizeEnd, 0, 2000);
    num("SizeRandom", l.sizeRandom, 0, 2000);
    whole("Kind", l.kind, 0, 255);
    if (e.contains("Sound") && e["Sound"].is_boolean()) l.sound = e["Sound"].get<bool>();
    whole("Count", l.count, 0, 64);
    l.countMax = std::max(l.countMax, l.count);
    whole("CountMax", l.countMax, l.count, 64);
    num("Scatter", l.scatter, 0, 20000);
    l.scatterEnd = l.scatter;
    num("ScatterEnd", l.scatterEnd, 0, 20000);
    if (e.contains("Surface") && e["Surface"].is_boolean()) l.surface = e["Surface"].get<bool>();
    num("SpreadMin", l.spreadMin, 0, 2000);
    num("SpreadMax", l.spreadMax, l.spreadMin, 2000);
    num("Grow", l.grow, -100, 100);
    num("GrowRandom", l.growRandom, 0, 100);
    num("GrowTo", l.growTo, 0, 2000);
    num("GrowToRandom", l.growToRandom, 0, 2000);
    num("Rise", l.rise, -1000, 1000);
    l.riseSet = e.contains("Rise");
    if (e.contains("Texture")) {
        const json& t = e["Texture"];
        if (t.is_string()) l.textures.push_back(t.get<std::string>());
        else if (t.is_array())
            for (const json& one : t)
                if (one.is_string()) l.textures.push_back(one.get<std::string>());
        std::erase(l.textures, std::string());
    }
    whole("Frames", l.frames, 1, 64);
    whole("Columns", l.columns, 0, 64);
    num("FrameEase", l.frameEase, 0.1, 8);
    if (e.contains("Mirror") && e["Mirror"].is_boolean()) l.mirror = e["Mirror"].get<bool>();
    num("Spin", l.spin, -3600, 3600);
    num("LifeMax", l.lifeMax, -1, 60);
    if (e.contains("ColourPick") && e["ColourPick"].is_string()) l.pickColour = e["ColourPick"].get<std::string>() == "random";
    if (e.contains("Offset") && e["Offset"].is_array() && e["Offset"].size() == 3)
        for (size_t k = 0; k < 3; k++)
            if (e["Offset"][k].is_number()) l.offset[k] = e["Offset"][k].get<double>();
    whole("SoundId", l.soundId, 0, 0xFFFF);
    if (e.contains("File") && e["File"].is_string()) l.file = e["File"].get<std::string>();
    if (e.contains("Else") && e["Else"].is_string()) l.orElse = e["Else"].get<std::string>();
    num("Volume", l.volume, 0, 4);
    num("Range", l.range, 1, 100000);
    num("Chance", l.chance, 0, 1);
    // E2a
    num("Life", l.life, 0.01, 60);
    num("EndSize", l.endSize, 0, 20000);
    num("Alpha", l.alpha, 0, 255);
    num("EndAlpha", l.endAlpha, 0, 255);
    num("Radius", l.radius, 0, 50000);
    num("EndRadius", l.endRadius, 0, 50000);
    num("Brightness", l.brightness, 0, 50);
    num("EndBrightness", l.endBrightness, 0, 50);
    num("Length", l.length, 0, 1);
    num("Strength", l.strength, -2, 2);
    num("EndStrength", l.endStrength, -2, 2);
    if (l.endStrength < -2) l.endStrength = l.strength;
    if (e.contains("Shape") && e["Shape"].is_string()) l.shape = e["Shape"].get<std::string>() == "shock" ? 1 : 0;
    if (e.contains("Outward") && e["Outward"].is_boolean()) l.outward = e["Outward"].get<bool>();
    if (e.contains("Flat") && e["Flat"].is_boolean()) l.flat = e["Flat"].get<bool>();
    if (e.contains("Ease") && e["Ease"].is_string()) l.easeOut = e["Ease"].get<std::string>() == "out";
    if (e.contains("Blend") && e["Blend"].is_string()) l.additive = e["Blend"].get<std::string>() == "add";
    if (l.type == T::Ring) whole("Count", l.count, 0, 256);  // (a ring's sprites: more than the game effects' 64)
    num("Speed", l.speed, 0, 5000);
    num("SpawnRadius", l.spawnRadius, 0, 5000);
    num("SpawnRadiusMin", l.spawnRadiusMin, 0, l.spawnRadius);
    num("Spread", l.spread, 0, 180);
    num("Rate", l.rate, 0.01, 200);
    num("Random", l.random, 0, 0.95);
    num("Prewarm", l.prewarm, 0, 10);
    num("Duration", l.duration, 0, 600);
    num("Fade", l.fade, 0, 60);
    num("SpeedRandom", l.speedRandom, 0, 5000);
    num("Throw", l.throwSpeed, 0, 5000);
    num("ThrowRandom", l.throwRandom, 0, 1);
    num("ThrowSpread", l.throwSpread, 0, 180);
    num("Gravity", l.gravity, -5000, 5000);
    if (e.contains("Land") && e["Land"].is_boolean()) l.land = e["Land"].get<bool>();
    num("LifeRandom", l.lifeRandom, 0, 60);
    num("Spray", l.spray, 0, 180);
    num("Root", l.root, -1, 1);
    num("AlignTurn", l.alignTurn, 0, 180);
    if (e.contains("Align") && e["Align"].is_boolean()) l.align = e["Align"].get<bool>();
    if (e.contains("Ride") && e["Ride"].is_boolean()) l.ride = e["Ride"].get<bool>();
    if (l.endSize < 0) l.endSize = l.size;
    if (l.endAlpha < 0) l.endAlpha = l.alpha;
    if (l.endRadius < 0) l.endRadius = l.radius;
    if (l.endBrightness < 0) l.endBrightness = l.brightness;
    auto colour = [&](const char* k, u8* out) {
        if (!e.contains(k) || !e[k].is_string()) return false;
        const std::string v = e[k].get<std::string>();
        if (v.size() != 7 || v[0] != '#' || v.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) {
            why = std::string(k) + " \"" + v + "\" is not \"#rrggbb\" (left white)";
            return false;
        }
        for (int i = 0; i < 3; i++) out[i] = u8(std::stoi(v.substr(1 + 2 * size_t(i), 2), nullptr, 16));
        return true;
    };
    const auto isBolt = [&](const char* k) { return e.contains(k) && e[k].is_string() && e[k].get<std::string>() == "bolt"; };
    l.rgbBolt = isBolt("Colour");
    if (!l.rgbBolt) colour("Colour", l.rgb);
    for (int i = 0; i < 3; i++) l.endRgb[i] = l.rgb[i];
    l.endRgbBolt = e.contains("EndColour") ? isBolt("EndColour") : l.rgbBolt;
    if (!isBolt("EndColour")) colour("EndColour", l.endRgb);
    if (!why.empty()) logf("effects", "%s", why.c_str()), why.clear();
    if (e.contains("Cell") && e["Cell"].is_string()) {
        const std::string c = e["Cell"].get<std::string>();
        l.cell = c == "streak" ? 0 : c == "dot" ? 1 : c == "solid" ? 5 : c == "wisp" ? 4 : c == "glow" ? 6 : 2;
    }
    return true;
}

// our scratch on the guest stack, 0x80 below the caller's frame, and calls into the game from there
// (control::guestCall: registers back as they were after, the callee's stack 0x200 below the scratch)
struct Scratch {
    Ctx& c;
    const u32 scratch;
    explicit Scratch(Ctx& ctx) : c(ctx), scratch((ctx.r[1] - 0x80u) & ~0xFu) {}
    u32 call(void (*fn)(Ctx&), std::initializer_list<u32> rs, std::initializer_list<double> fs = {}) {
        return ::rt::control::guestCall(c, fn, rs, fs, scratch);
    }
    // scratch: vec3 at +0, matrix (0x48) at +0x10
    u32 vec(const double p[3]) {
        for (u32 k = 0; k < 3; k++) wrf(scratch + 4 * k, p[k]);
        return scratch;
    }
    // an object matrix at p: right +0x00, up +0x0C (= u), forward +0x18, position +0x24, 0 after
    u32 matrix(const double p[3], const double* up) {
        double u[3] = {0, 1, 0};
        if (up) {
            const double n = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
            if (n > 1e-6)
                for (int k = 0; k < 3; k++) u[k] = up[k] / n;
        }
        const double ref[3] = {std::fabs(u[1]) < 0.9 ? 0.0 : 1.0, std::fabs(u[1]) < 0.9 ? 1.0 : 0.0, 0.0};
        double r[3] = {ref[1] * u[2] - ref[2] * u[1], ref[2] * u[0] - ref[0] * u[2], ref[0] * u[1] - ref[1] * u[0]};
        const double rn = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        for (double& v : r) v /= rn;
        const double f[3] = {r[1] * u[2] - r[2] * u[1], r[2] * u[0] - r[0] * u[2], r[0] * u[1] - r[1] * u[0]};
        const u32 m = scratch + 0x10;
        for (u32 k = 0; k < 3; k++) {
            wrf(m + 0x00 + 4 * k, r[k]);
            wrf(m + 0x0C + 4 * k, u[k]);
            wrf(m + 0x18 + 4 * k, f[k]);
            wrf(m + 0x24 + 4 * k, p[k]);
        }
        for (u32 o = 0x30; o < 0x48; o += 4) wr32(m + o, 0);
        return m;
    }
};

bool finitePos(const double p[3]) {
    for (int k = 0; k < 3; k++)
        if (!std::isfinite(p[k]) || std::fabs(p[k]) > 1e6) return false;
    return true;
}
bool finitePosAny(const double p[3]) { return finitePos(p); }

// ---- the game's own emitters (fire / smoke_plume layers) ----
constexpr gaddr::GameAddr kEmitterVt{0x7FDC9FD4u};  // PARTICLEemitter (EmitterCreate? 7FC8C9C8)
// game emitters we keep track of (more: not started): 96 x effect_limits
size_t liveMax() { return size_t(96 * gfxsettings::effectLimits()); }
struct Live {
    u32 handle = 0, obj = 0;
    double stopAt = -1;  // game time to put it out (-1: when told)
    double fade = 1;
    int owner = 0;       // the emitter id (fx.emitter) it belongs to, 0: a played effect's
};
std::vector<Live> s_live;
bool liveOk(Scratch& g, const Live& v) {
    return v.obj && g.call(gfn::HandleToObject, {v.handle}) == v.obj && rd32(v.obj + 0x80) == kEmitterVt;  // (HandleToObject)
}
void stopLive(Scratch& g, const Live& v, double fade) {
    if (liveOk(g, v)) g.call(gfn::FireEmitterStop, {v.handle}, {std::max(0.0, fade)});  // FireEmitterStop (any emitter)
}
// A parent's pose: right / up / forward rows (obj +0x84 / +0x90 / +0x9C) and position (+0xA8); false when it is gone
bool poseOf(u32 obj, double rows[3][3], double pos[3]) {
    if (!obj || (obj & 3) || obj < 0x7E000000u || obj >= kGuestRamEnd) return false;
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) rows[r][k] = bflt(rd32(obj + 0x84 + 0xC * r + 4 * k));
    for (u32 k = 0; k < 3; k++) pos[k] = bflt(rd32(obj + 0xA8 + 4 * k));
    return finitePosAny(pos);
}
bool parentPose(Scratch& g, u32 handle, double rows[3][3], double pos[3]) {
    return (handle >> 16) != 0xFFFF && poseOf(g.call(gfn::HandleToObject, {handle}), rows, pos);
}
// Starts one game emitter for layer l at pos (world; scale grows speed, sizes and radii). parent = a game handle to ride
// (-1 none) at node (-1 the whole object; a node sits on that model node, without offset); local = the offset from the
// parent (its own axes) when riding the whole object. The emitter's handle, 0 when the game made none.
u32 startEmitter(Scratch& g, const Layer& l, const double pos[3], double scale, u32 parent, int node, const double local[3]) {
    const u32 blk = (g.scratch - 0x100u) & ~0xFu;  // (below our scratch, above the callee's stack)
    const double up[3] = {0, 1, 0};
    if (l.type == Layer::Type::Fire) {
        // FireEmitterCreate 7FC7D5A8 (params r3: speed, size, radius max, radius min, spread, life, rate; world matrix r4;
        // parent r5; node r6; r7 0): riding the whole object, the game turns the world matrix into the parent's own space
        const double v[7] = {l.speed * scale, l.size * scale, l.spawnRadius * scale, l.spawnRadiusMin * scale, l.spread, l.life, l.rate};
        for (u32 i = 0; i < 7; i++) wrf(blk + 4 * i, v[i]);
        const u32 h = g.call(gfn::FireEmitterCreate, {blk, g.matrix(pos, up), parent, u32(node), 0});
        return (h >> 16) == 0xFFFF ? 0 : h;
    }
    // SmokePlumeCreate 7FC8280C (template r3 0x60 bytes, matrix r4, parent r5, node r6): values with a random share;
    // riding something, the matrix is in the parent's own space (template +0x5D = 0), so pass the local offset
    const double r = l.random;
    const auto pair = [&](u32 o, double v) { wrf(blk + o, v), wrf(blk + o + 4, r); };
    wr32(blk + 0x00, 0);
    pair(0x04, l.rate);
    wrf(blk + 0x0C, 0), wrf(blk + 0x10, 0);
    wr32(blk + 0x14, 0xFFFFFFFFu);
    pair(0x18, l.life);
    pair(0x20, l.speed * scale);
    pair(0x28, l.size * scale);
    pair(0x30, l.endSize * scale);
    wrf(blk + 0x38, l.spreadMin), wrf(blk + 0x3C, l.spreadMax);
    wrf(blk + 0x40, l.spawnRadiusMin * scale), wrf(blk + 0x44, l.spawnRadius * scale);
    wr32(blk + 0x48, 0x000000FFu), wr32(blk + 0x4C, 0x404040FFu);  // (black -> grey, as the levels' class 0xAA records)
    wr32(blk + 0x50, 0), wr32(blk + 0x54, 0);
    wrf(blk + 0x58, l.prewarm);
    wr32(blk + 0x5C, 0);
    u32 m;
    if ((parent >> 16) != 0xFFFF) {
        double rows[3][3], ppos[3];
        if (!parentPose(g, parent, rows, ppos)) return 0;
        const double lup[3] = {rows[0][1], rows[1][1], rows[2][1]};  // (the world's up in the parent's axes)
        m = g.matrix(local, lup);
    } else {
        m = g.matrix(pos, up);
    }
    const u32 h = g.call(gfn::SmokePlumeCreate, {blk, m, parent, u32(node)});
    return (h >> 16) == 0xFFFF ? 0 : h;
}
void track(Scratch& g, u32 h, double stopAt, double fade, int owner) {
    if (!h) return;
    Live v;
    v.handle = h, v.obj = g.call(gfn::HandleToObject, {h}), v.stopAt = stopAt, v.fade = fade, v.owner = owner;
    if (s_live.size() < liveMax()) s_live.push_back(v);
    else stopLive(g, v, 0);  // (too many: out at once)
}
bool isEmitterLayer(const Layer& l) { return l.type == Layer::Type::Fire || l.type == Layer::Type::SmokePlume; }

// a random direction in the cone of `degrees` round `axis` (unit)
void inCone(const double axis[3], double degrees, double out[3]) {
    const double z = 1.0 - rnd01() * (1.0 - std::cos(degrees * 0.017453292519943295)), s = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double turn = rnd01() * 6.283185307179586;
    const double ref[3] = {std::fabs(axis[1]) < 0.9 ? 0.0 : 1.0, std::fabs(axis[1]) < 0.9 ? 1.0 : 0.0, 0.0};
    double u[3] = {ref[1] * axis[2] - ref[2] * axis[1], ref[2] * axis[0] - ref[0] * axis[2], ref[0] * axis[1] - ref[1] * axis[0]};
    const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    for (double& v : u) v /= ul;
    const double w[3] = {axis[1] * u[2] - axis[2] * u[1], axis[2] * u[0] - axis[0] * u[2], axis[0] * u[1] - axis[1] * u[0]};
    for (int k = 0; k < 3; k++) out[k] = axis[k] * z + (u[k] * std::cos(turn) + w[k] * std::sin(turn)) * s;
}
// the way out of the hull for a play's direction (unit; none given: up)
void outOf(const double dir[3], double out[3]) {
    const double n = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    for (int k = 0; k < 3; k++) out[k] = n > 1e-6 ? -dir[k] / n : (k == 1 ? 1.0 : 0.0);
}

// Effects played on an object: what is pending or drawn there moves and turns with it, by the step it made since the
// last frame. The object gone: they stay where they are.
struct Pose {
    double rows[3][3], pos[3];  // (its axes in the world, its place)
};
std::map<u32, Pose> s_rides;
void moveRiders(Ctx& c) {
    std::map<u32, Pose> now;
    Scratch g(c);
    const auto step = [&](u32& ride, std::initializer_list<double*> points, std::initializer_list<double*> ways) {
        if (ride == kNoHandle) return;
        auto it = now.find(ride);
        if (it == now.end()) {
            Pose p;
            if (!parentPose(g, ride, p.rows, p.pos)) return void(ride = kNoHandle);
            it = now.emplace(ride, p).first;
        }
        const auto was = s_rides.find(ride);
        if (was == s_rides.end()) return;  // (its first frame)
        const Pose &a = was->second, &b = it->second;
        // (the rows carry the object's size: a point divides by their length squared, a way keeps its own length)
        const auto turn = [&](double* v, bool way) {
            double in[3];
            for (int r = 0; r < 3; r++) {
                const double a2 = a.rows[r][0] * a.rows[r][0] + a.rows[r][1] * a.rows[r][1] + a.rows[r][2] * a.rows[r][2];
                const double b2 = b.rows[r][0] * b.rows[r][0] + b.rows[r][1] * b.rows[r][1] + b.rows[r][2] * b.rows[r][2];
                const double by = way ? std::sqrt(a2 * b2) : a2;
                in[r] = by > 1e-12 ? (v[0] * a.rows[r][0] + v[1] * a.rows[r][1] + v[2] * a.rows[r][2]) / by : 0.0;
            }
            for (int k = 0; k < 3; k++) v[k] = in[0] * b.rows[0][k] + in[1] * b.rows[1][k] + in[2] * b.rows[2][k];
        };
        for (double* p : points) {
            for (int k = 0; k < 3; k++) p[k] -= a.pos[k];
            turn(p, false);
            for (int k = 0; k < 3; k++) p[k] += b.pos[k];
        }
        for (double* w : ways) turn(w, true);
    };
    for (Pending& p : s_pending) step(p.ride, {p.pos}, {p.dir});
    for (Drawn& d : s_drawn) step(d.ride, {d.pos}, {d.dir, d.vel});
    s_rides = std::move(now);
}
// Effects waiting for their spot on the drawn hull (play onHull): moved there, pointing out of the hull from it, once
// the object has been drawn; not drawn in time (out of sight) or the hull too far off: played at the spot they came with
constexpr double kSnapWait = 0.1, kSnapMax = 100;
void snapPending() {
    std::map<u32, Pose> got;  // snap -> its spot (pos), in the object's axes
    for (Pending& p : s_pending) {
        if (!p.snap) continue;
        auto it = got.find(p.snap);
        if (it == got.end()) {
            float l[3];
            if (scorch::snapAnswer(p.snap, l)) it = got.emplace(p.snap, Pose{{}, {l[0], l[1], l[2]}}).first;
        }
        const auto ship = s_rides.find(p.ride);
        if (it != got.end() && ship != s_rides.end()) {
            double at[3], out[3], way[3], gap = 0, front = 0;
            outOf(p.dir, way);
            for (int k = 0; k < 3; k++) {
                at[k] = ship->second.pos[k];
                for (int r = 0; r < 3; r++) at[k] += it->second.pos[r] * ship->second.rows[r][k];
                out[k] = p.pos[k] - at[k], gap += out[k] * out[k], front += out[k] * way[k];
            }
            gap = std::sqrt(gap);
            if (gap <= kSnapMax)
                for (int k = 0; k < 3; k++) {
                    if (gap > 1 && front > 0) p.dir[k] = -out[k] / gap;  // (the hull's own way out there)
                    p.pos[k] = at[k];
                }
        } else if (s_now < p.snapBy) {
            continue;
        } else {
            scorch::snapDrop(p.snap);
        }
        p.at += s_now - (p.snapBy - kSnapWait);
        p.snap = 0;
    }
}

// Where to tell the game's explosion sprites to start (at -> at) so that riding the object they show at `at`. They keep
// their spot in its axes (matrix obj +0x84, times the float at +0xC4) as if those were one long: on a scaled object they
// would land the scale squared away. The factor for lengths round that spot.
double rideSpot(Scratch& g, u32 ride, double at[3]) {
    const u32 obj = g.call(gfn::HandleToObject, {ride});
    double rows[3][3], o[3];
    if (!poseOf(obj, rows, o)) return 1;
    const double s = bflt(rd32(obj + 0xC4));
    double d[3], out[3] = {o[0], o[1], o[2]}, by = 0;
    bool unit = true;
    for (int k = 0; k < 3; k++) d[k] = at[k] - o[k];
    for (const auto& r : rows) {
        const double l2 = r[0] * r[0] + r[1] * r[1] + r[2] * r[2], f = l2 * s * s;
        if (!(f > 1e-6) || !std::isfinite(f)) return 1;
        if (std::fabs(f - 1) > 1e-3) unit = false;
        const double in = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / (f * l2);
        for (int k = 0; k < 3; k++) out[k] += in * r[k];
        by += 1 / f / 3;
    }
    if (unit) return 1;
    for (int k = 0; k < 3; k++) at[k] = out[k];
    return by;
}

// one go of layer l of a pending effect (the done-th of its Repeat); the number of game calls made
int fire(Ctx& c, const Pending& p, const Layer& l) {
    if (l.chance < 1 && rnd01() >= l.chance) return 0;
    const double f = l.repeat > 1 ? double(p.done) / double(l.repeat - 1) : 0.0;  // 0 first .. 1 last
    const double size = (l.size + (l.sizeEnd - l.size) * f) * p.scale;
    const double scatter = (l.scatter + (l.scatterEnd - l.scatter) * f) * p.scale;
    using T = Layer::Type;
    const int copies = l.type == T::Cluster || l.type == T::Sound || l.type == T::Ring || l.type == T::Flash || l.type == T::Warp ||
                               l.type == T::Debris ? 1 : l.count;
    Scratch g(c);
    if (isEmitterLayer(l) && s_live.size() >= liveMax()) return 0;
    int calls = 0;
    const u32 ride = l.ride ? p.ride : kNoHandle;  // (the game's fireballs ride it too: made at a world spot, kept in its axes)
    double way[3];
    outOf(p.dir, way);
    const double spinNow = l.spin * 0.017453292519943295 * (rnd01() < 0.5 ? -1.0 : 1.0);  // (textured sprites: one way a play)
    for (int n = 0; n < copies; n++) {
        double at[3];
        for (int k = 0; k < 3; k++) at[k] = p.pos[k] + l.offset[k] * p.scale;
        if (scatter > 0) {
            double d[3], len = 0;
            do {
                for (double& v : d) v = rnd01() * 2.0 - 1.0;
                len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            } while (len > 1.0 || len < 1e-3);
            if (l.spray > 0) {  // (the same spread of distances, only out of the hull)
                double to[3];
                inCone(way, l.spray, to);
                for (int k = 0; k < 3; k++) d[k] = to[k] * len;
            }
            const double r = l.surface ? scatter / len : scatter;
            for (int k = 0; k < 3; k++) at[k] += d[k] * r;
        }
        if (!finitePos(at)) continue;
        const double sz = size + l.sizeRandom * p.scale * rnd01();
        const double grow = l.grow + l.growRandom * rnd01();
        if (l.type == Layer::Type::Sprite || l.type == Layer::Type::Ring || l.type == Layer::Type::Streaks ||
            l.type == Layer::Type::Flash || l.type == Layer::Type::Warp) {  // E2a / E2b: ours, drawn from now on (draw(), frame())
            if (s_drawn.size() >= kDrawnMax) continue;
            Drawn d;
            d.l = &l, d.file = p.file, d.life = l.life * p.time, d.scale = p.scale, d.tint = p.tint;
            d.ride = ride;
            for (int k = 0; k < 3; k++) d.pos[k] = at[k];
            if (l.type == Layer::Type::Sprite && !l.textures.empty()) {
                d.texture = &l.textures[std::min(l.textures.size() - 1, size_t(rnd01() * double(l.textures.size())))];
                d.flip = l.mirror && rnd01() < 0.5;
                if (l.lifeMax > l.life) d.life = (l.life + (l.lifeMax - l.life) * rnd01()) * p.time;
                d.angle = (rnd01() * 2.0 - 1.0) * 3.141592653589793, d.spin = spinNow;
                d.rise = l.riseSet ? l.rise * rnd01() * p.scale : 0.0;
                d.pick = l.pickColour ? std::min(15, int(rnd01() * 16.0)) : -1;
                if (l.align) {  // (its turn is then the lean off Out)
                    for (int k = 0; k < 3; k++) d.dir[k] = way[k];
                    d.angle *= l.alignTurn / 180.0;
                }
            }
            if (l.type == Layer::Type::Sprite && (l.throwSpeed > 0 || l.gravity != 0)) {  // (thrown: Throw / Gravity / Land)
                const double sp = l.throwSpeed * (1.0 + l.throwRandom * (rnd01() * 2.0 - 1.0)) * p.scale;
                const double tilt = l.throwSpread * 0.017453292519943295 * std::sqrt(rnd01()), turn = rnd01() * 6.283185307179586;
                d.vel[0] = sp * std::sin(tilt) * std::cos(turn), d.vel[1] = sp * std::cos(tilt), d.vel[2] = sp * std::sin(tilt) * std::sin(turn);
                if (l.spray > 0) {
                    double to[3];
                    inCone(way, l.spray, to);
                    for (int k = 0; k < 3; k++) d.vel[k] = to[k] * sp;
                }
                d.gravity = l.gravity * p.scale, d.y0 = at[1], d.land = l.land;
            }
            if (l.type == Layer::Type::Streaks) {  // (they start where the scatter put them and fly to the spot)
                double len = 0;
                for (int k = 0; k < 3; k++) d.pos[k] = p.pos[k] + l.offset[k] * p.scale, d.dir[k] = at[k] - d.pos[k], len += d.dir[k] * d.dir[k];
                d.r0 = std::sqrt(len);
                if (d.r0 < 1e-3) continue;
                for (double& v : d.dir) v /= d.r0;
            }
            if (l.type == Layer::Type::Ring && l.flat) {  // (the plane's normal: the play's direction)
                const double n = std::sqrt(p.dir[0] * p.dir[0] + p.dir[1] * p.dir[1] + p.dir[2] * p.dir[2]);
                for (int k = 0; k < 3; k++) d.dir[k] = n > 1e-6 ? p.dir[k] / n : (k == 1 ? 1.0 : 0.0);
            }
            s_drawn.push_back(std::move(d));
            continue;
        }
        double by = 1;
        if (ride != kNoHandle && (l.type == T::Puff || l.type == T::Fireball || l.type == T::Cluster)) by = rideSpot(g, ride, at);
        switch (l.type) {
        case Layer::Type::Puff:  // ExplosionSmallSound 7FC7C878 (pos r3, kind r4, quiet r5; f1 size, f2 random, f3 grow)
            if (ride == kNoHandle) {
                g.call(gfn::ExplosionSmallSound, {g.vec(at), u32(l.kind), l.sound ? 0u : 1u}, {sz, 0.0, grow});
                break;
            }
            [[fallthrough]];  // (the same sprite, on an object)
        case Layer::Type::Fireball:  // ExplosionEffect 7FC7C718 (attach handle r3 (-1), pos r4, kind r5, quiet r6; f1 size, f2 random, f3)
            g.call(gfn::ExplosionFireball, {ride, g.vec(at), u32(l.kind), l.sound ? 0u : 1u}, {sz, 0.0, grow});
            break;
        case Layer::Type::Cluster:  // ExplosionCluster 7FC7C910 (attach r3, pos r4, count r5..r6, kind r7, quiet r8; f1/f2 scatter, f3 size, f4 random, f5)
            g.call(gfn::ExplosionCluster, {ride, g.vec(at), u32(l.count), u32(l.countMax), u32(l.kind), l.sound ? 0u : 1u},
                   {l.spreadMin * p.scale * by, l.spreadMax * p.scale * by, size, l.sizeRandom * p.scale, grow});
            break;
        case Layer::Type::Spark: {  // HitEffect 7FC85500 (matrix r3, attach r4 -1; f1..f5): sprays back along dir
            const double up[3] = {-p.dir[0], -p.dir[1], -p.dir[2]};
            g.call(gfn::HitEffect, {g.matrix(at, up), 0xFFFFFFFFu}, {kSpark[0], kSpark[1], kSpark[2] * sz, kSpark[3], kSpark[4]});
            break;
        }
        case Layer::Type::Blast:  // ExplosionSpawn 7FC794C4 (kind r3: 0 torpedo, 1 bomb; matrix r4, 0x44 bytes copied)
            g.call(gfn::ExplosionSpawn, {u32(std::min(l.kind, 1)), g.matrix(at, nullptr)});
            break;
        case Layer::Type::Sound:  // a custom sound file (custom_sound.cpp), else ExplosionSound 7FD50CF8 (pos r3, id r4, r5 0xFFFF)
            if (!l.file.empty()) {
                if (!csound::play(l.file, l.volume, at, l.range * p.scale) &&
                    (l.orElse.empty() || !csound::play(l.orElse, l.volume, at, l.range * p.scale))) {
                    static std::string s_missing;  // (logged once a name)
                    if (s_missing != l.file) s_missing = l.file, logf("effects", "no sound file sounds\\%s.wav (or it does not load)", l.file.c_str());
                }
            } else {
                g.call(gfn::ExplosionSound, {g.vec(at), u32(l.soundId), 0xFFFFu});
            }
            break;
        case Layer::Type::Sprite:
        case Layer::Type::Ring:
        case Layer::Type::Streaks:
        case Layer::Type::Flash:
        case Layer::Type::Warp:
            break;
        case Layer::Type::Fire:
        case Layer::Type::SmokePlume: {  // a game emitter that burns Duration (x time) and then dies down over Fade
            const double none[3] = {0, 0, 0};
            const u32 h = startEmitter(g, l, at, p.scale, 0xFFFFFFFFu, -1, none);
            track(g, h, s_now + std::max(0.05, l.duration * p.time), l.fade * p.time, 0);
            break;
        }
        case Layer::Type::Debris: {  // EmitterSpawn? 7FC78D1C (matrix r3: its up = the way they fly; pieces r4;
            // f1 rate (10000: all at once), f2 size, f3 size + random, f4 spread (deg), f5 speed, f6 speed random, f7 life,
            // f8 life random); -1 when the game's debris is off ([0x7FDF2664] 0)
            const double up[3] = {-p.dir[0], -p.dir[1], -p.dir[2]};
            const int span = std::max(0, l.countMax - l.count);
            const u32 pieces = u32(std::max(1, l.count + int(rnd01() * (span + 1) - 1e-9)));
            const double s0 = l.size * p.scale;
            g.call(gfn::EmitterSpawn, {g.matrix(at, up), pieces},
                   {10000.0, s0, s0 + l.sizeRandom * p.scale, l.spread, l.speed * p.scale, l.speedRandom * p.scale, l.life * p.time,
                    l.lifeRandom * p.time});
            break;
        }
        case Layer::Type::Smoke: {  // SmokePuffAdd 7FC82D9C (pos r3, velocity r4; f1 start size, f2 end size, f3 0):
            // the black flak smoke of l03 (OBJflakSmokeHarvey::Update 7FC83A28: start 1-2, end + 10-30, rising 20 / s,
            // then sound 0x177 at it, SoundPlayAt? 7FD51370 (id r3, pos r4, r5 0)); a damaged craft's smoke too
            const u32 v = g.scratch + 0x10;
            wrf(v, 0.0), wrf(v + 4, l.rise * p.scale), wrf(v + 8, 0.0);
            const double end = sz + (l.growTo + l.growToRandom * rnd01()) * p.scale;
            g.call(gfn::SmokePuffAdd, {g.vec(at), v}, {sz, end, 0.0});
            if (l.sound) g.call(gfn::SoundPlayAt_7FD51370, {u32(l.soundId), g.vec(at), 0});
            break;
        }
        }
        calls++;
    }
    return calls;
}

// a default effect file: its layers
json defaultLayers(std::initializer_list<json> layers) {
    json j = json::object();
    j["Layers"] = json::array();
    for (const json& l : layers) j["Layers"].push_back(l);
    return j;
}
}  // namespace

bool play(const std::string& name, const double pos[3], double scale, double time, const double* dir, int tint, u32 ride, bool onHull) {
    const auto it = s_files.find(name);
    if (it == s_files.end() || it->second->empty() || !finitePos(pos)) return false;
    if (!(scale > 0) || !std::isfinite(scale)) scale = 1;
    if (!(time > 0) || !std::isfinite(time)) time = 1;
    s_craft = rd32(kPlayerPtr);
    u32 snap = 0;
    if (ride != kNoHandle) {
        const u32 obj = lua::wingcmd::objectOfHandle(ride);
        const float at[3] = {float(pos[0]), float(pos[1]), float(pos[2])};
        if (onHull) snap = scorch::snapAsk(obj, at);
        if (Pose now; !s_rides.count(ride) && poseOf(obj, now.rows, now.pos)) s_rides.emplace(ride, now);  // (it moves on from here)
    }
    for (size_t i = 0; i < it->second->size() && s_pending.size() < kPendingMax; i++) {
        Pending p;
        p.file = it->second, p.layer = i;
        for (int k = 0; k < 3; k++) p.pos[k] = pos[k], p.dir[k] = dir ? dir[k] : (k == 1 ? -1.0 : 0.0);
        p.scale = std::min(scale, 50.0), p.time = std::min(time, 20.0), p.tint = tint, p.ride = ride;
        p.at = s_now + (*it->second)[i].delay * p.time;
        p.snap = snap, p.snapBy = s_now + kSnapWait;
        s_pending.push_back(std::move(p));
    }
    return true;
}

bool exists(const std::string& name) { return s_files.count(name) != 0; }

void glow(const double pos[3], double size, double endSize, double life, const u8 rgb[3], double endAlpha) {
    if (!finitePos(pos) || !(life > 0) || s_drawn.size() >= kDrawnMax) return;
    auto file = std::make_shared<Layers>(1);  // (a one-layer sprite of its own)
    Layer& l = file->front();
    l.type = Layer::Type::Sprite, l.size = size, l.endSize = endSize, l.life = life, l.alpha = 255, l.cell = 6;
    l.endAlpha = std::clamp(endAlpha, 0.0, 255.0);
    l.additive = true;
    for (int k = 0; k < 3; k++) l.rgb[k] = l.endRgb[k] = rgb[k];
    Drawn d;
    d.l = &l, d.file = file, d.life = life;
    for (int k = 0; k < 3; k++) d.pos[k] = pos[k];
    s_craft = rd32(kPlayerPtr);
    s_drawn.push_back(std::move(d));
}

void setFiles(const std::map<std::string, std::string>& files) {
    std::map<std::string, std::shared_ptr<const Layers>> out;
    for (const auto& [name, text] : files) {
        const json j = json::parse(text, nullptr, false);
        const json* list = j.is_object() && j.contains("Layers") ? &j["Layers"] : nullptr;
        if (!list || !list->is_array()) {
            logf("effects", "effects\\%s.json: no \"Layers\" list (ignored)", name.c_str());
            continue;
        }
        auto layers = std::make_shared<Layers>();
        for (const json& e : *list) {
            Layer l;
            std::string why;
            if (layerOf(e, l, why)) layers->push_back(l);
            else logf("effects", "effects\\%s.json: %s (that layer ignored)", name.c_str(), why.c_str());
        }
        out[name] = std::move(layers);
    }
    s_files = std::move(out);
    logf("effects", "%zu effect files", s_files.size());
}

void setTextures(const std::map<std::string, fs::path>& files) { s_textures = files; }

void seed(const fs::path& dir) {
    const std::map<std::string, json> defaults = {
        // spray off a custom level's water under a craft skimming it (terrain.cpp waterFrame, W4; scale = how low and
        // fast, about 0.1 - 1.8; played every few frames, so short)
        {"water_wake", defaultLayers({{{"Type", "sprite"}, {"Colour", "#f2f7fb"}, {"Size", 4}, {"EndSize", 14}, {"Alpha", 170},
                                       {"EndAlpha", 0}, {"Life", 0.7}, {"Count", 3}, {"Scatter", 7}},
                                      {{"Type", "sprite"}, {"Cell", "wisp"}, {"Colour", "#d9e6ee"}, {"Size", 8}, {"EndSize", 24}, {"Alpha", 80},
                                       {"EndAlpha", 0}, {"Life", 1.2}, {"Scatter", 3}, {"Offset", {0, 3, 0}}}})},
        // a torpedo / cluster missile's blast (BlastRadius; scale = radius / 80)
        // a destroyed placed custom model (model_damage.cpp DeathEffect default; scale = its size / 40): a blast, fireballs
        // round it, a flash and smoke going up
        {"building_explode", defaultLayers({{{"Type", "puff"}, {"Size", 50}, {"Sound", true}},
                                            {{"Type", "fireball"}, {"Size", 25}, {"SizeRandom", 20}},
                                            {{"Type", "cluster"}, {"Count", 5}, {"CountMax", 9}, {"SpreadMin", 10}, {"SpreadMax", 35},
                                             {"Size", 12}, {"SizeRandom", 15}},
                                            {{"Type", "flash"}, {"Colour", "#ffb060"}, {"Radius", 500}, {"Brightness", 3}, {"EndBrightness", 0}, {"Life", 0.8}},
                                            {{"Type", "cluster"}, {"Delay", 0.35}, {"Count", 3}, {"CountMax", 5}, {"SpreadMin", 15},
                                             {"SpreadMax", 40}, {"Size", 10}, {"SizeRandom", 10}},
                                            {{"Type", "puff"}, {"Delay", 0.5}, {"Repeat", 6}, {"Every", 0.25}, {"Scatter", 20},
                                             {"Offset", {0, 15, 0}}, {"Size", 30}}})},
        {"blast", defaultLayers({{{"Type", "puff"}, {"Size", 40}, {"Sound", true}},
                                 {{"Type", "fireball"}, {"Size", 20}, {"SizeRandom", 15}},
                                 {{"Type", "cluster"}, {"Count", 4}, {"CountMax", 7}, {"SpreadMin", 10}, {"SpreadMax", 25},
                                  {"Size", 10}, {"SizeRandom", 15}}})},
        // the imploder (scale = PullRadius / 300; time = HoldTime / 1 s, PullTime / 2.5 s)
        // E2a look (2026-12-07): a dark core with a blue-violet halo that pulses while it hangs, a white-blue flash and
        // shockwave ring when it bursts, streaks rushing in and a closing ring while the core swells, then the core snaps
        // shut in a white flash and an outward ring; the implosion sound (objects\sounds\implosion.wav) over the pull
        {"imploder_hold", defaultLayers({{{"Type", "sprite"}, {"Colour", "#6a5cff"}, {"Size", 6}, {"EndSize", 22}, {"Alpha", 150}, {"EndAlpha", 0},
                                          {"Life", 0.25}, {"Repeat", 5}, {"Every", 0.2}},
                                         {{"Type", "sprite"}, {"Colour", "#030008"}, {"Size", 2}, {"EndSize", 12}, {"Alpha", 220}, {"Life", 1.0}},
                                         {{"Type", "flash"}, {"Colour", "#6a5cff"}, {"Radius", 150}, {"Brightness", 0.5}, {"EndBrightness", 2}, {"Life", 1.0}},
                                         {{"Type", "warp"}, {"Radius", 40}, {"EndRadius", 70}, {"Strength", 0.03}, {"EndStrength", 0.15}, {"Life", 1.0}}})},
        {"imploder_explode", defaultLayers({{{"Type", "puff"}, {"Size", 60}, {"Sound", true}},
                                            {{"Type", "flash"}, {"Colour", "#cfe0ff"}, {"Radius", 600}, {"Brightness", 4}, {"EndBrightness", 0}, {"Life", 0.6}},
                                            {{"Type", "sprite"}, {"Colour", "#e8f0ff"}, {"Size", 40}, {"EndSize", 120}, {"Alpha", 255}, {"EndAlpha", 0}, {"Life", 0.35}},
                                            {{"Type", "ring"}, {"Colour", "#bcd4ff"}, {"Count", 28}, {"Radius", 10}, {"EndRadius", 300}, {"Size", 18},
                                             {"EndSize", 30}, {"Alpha", 220}, {"EndAlpha", 0}, {"Life", 0.6}},
                                            {{"Type", "warp"}, {"Shape", "shock"}, {"Radius", 20}, {"EndRadius", 250}, {"Strength", 0.3},
                                             {"EndStrength", 0}, {"Life", 0.6}}})},
        {"imploder_pull", defaultLayers({{{"Type", "sprite"}, {"Colour", "#4b3cff"}, {"Size", 30}, {"EndSize", 60}, {"Alpha", 90}, {"EndAlpha", 140}, {"Life", 2.4}},
                                         {{"Type", "sprite"}, {"Colour", "#000000"}, {"Size", 14}, {"EndSize", 40}, {"Alpha", 235}, {"Life", 2.4}},
                                         {{"Type", "streaks"}, {"Colour", "#cfd8ff"}, {"Repeat", 60}, {"Every", 0.04}, {"Count", 3}, {"Scatter", 300},
                                          {"Size", 2.5}, {"Alpha", 120}, {"EndAlpha", 255}, {"Life", 0.7}, {"Length", 0.25}},
                                         {{"Type", "ring"}, {"Colour", "#8f80ff"}, {"Count", 32}, {"Radius", 300}, {"EndRadius", 20}, {"Size", 10},
                                          {"Alpha", 0}, {"EndAlpha", 180}, {"Life", 2.5}},
                                         {{"Type", "flash"}, {"Colour", "#5a4cff"}, {"Radius", 400}, {"Brightness", 0.5}, {"EndBrightness", 2}, {"Life", 2.5}},
                                         {{"Type", "sound"}, {"File", "implosion"}, {"Volume", 1.5}, {"Range", 6000}},
                                         {{"Type", "warp"}, {"Radius", 80}, {"EndRadius", 140}, {"Strength", 0.05}, {"EndStrength", 0.4}, {"Life", 2.5}}})},
        {"imploder_end", defaultLayers({{{"Type", "puff"}, {"Size", 30}},
                                        {{"Type", "flash"}, {"Colour", "#ffffff"}, {"Radius", 700}, {"Brightness", 5}, {"EndBrightness", 0}, {"Life", 0.5}},
                                        {{"Type", "sprite"}, {"Colour", "#ffffff"}, {"Size", 10}, {"EndSize", 150}, {"Alpha", 255}, {"EndAlpha", 0}, {"Life", 0.3}},
                                        {{"Type", "ring"}, {"Colour", "#d8e2ff"}, {"Count", 32}, {"Radius", 5}, {"EndRadius", 400}, {"Size", 14},
                                         {"EndSize", 28}, {"Alpha", 255}, {"EndAlpha", 0}, {"Life", 0.7}},
                                        {{"Type", "warp"}, {"Shape", "shock"}, {"Radius", 10}, {"EndRadius", 350}, {"Strength", 0.4},
                                         {"EndStrength", 0}, {"Life", 0.7}}})},
        // the sonic mine (2026-12-09, RS-WEAPONS.md 2c): its glows, pillar, columns and ring are Rebel Strike's own,
        // drawn by sonic_mine.cpp; these are its sounds. sonic_release: RS's release sound as it leaves the craft
        // (LaunchEffect); sonic_xplo: the boom (rs:player_jsf_sonic_mine_xplo, made from the player's disc by
        // rs_import.cpp; without the disc the stand-in objects\sounds\sonic_boom.wav).
        {"sonic_release", defaultLayers({{{"Type", "sound"}, {"File", "rs:player_jsf_sonic_mine_release_ext"}, {"Volume", 1.5}, {"Range", 3000}}})},
        {"sonic_xplo", defaultLayers({{{"Type", "sound"}, {"File", "rs:player_jsf_sonic_mine_xplo"}, {"Else", "sonic_boom"}, {"Volume", 2}, {"Range", 8000}}})},
        // Rebel Strike's missile smoke (2026-12-09, RS-WEAPONS.md 2b: the RS missiles leave smoke, not RL's white streak):
        // played behind the missile every TrailEvery s (a weapon file's TrailEffect): a small hot spark and a soft grey
        // puff that swells and fades
        {"rs_missile_smoke", defaultLayers({{{"Type", "sprite"}, {"Colour", "#fff2c0"}, {"Size", 1.2}, {"EndSize", 0.4}, {"Alpha", 220}, {"EndAlpha", 0}, {"Life", 0.12}},
                                            {{"Type", "sprite"}, {"Colour", "#d8d8d8"}, {"EndColour", "#8a8a8a"}, {"Size", 1.0}, {"EndSize", 4.5},
                                             {"Alpha", 150}, {"EndAlpha", 0}, {"Life", 0.9}}})},
        // Rebel Strike's player missile smoke, its own numbers and look (VFX_wpnPlyMslSmkTrail, FXPARAM_MissileSmokeTrail
        // 7F848A30, drawn by FXPDLMissileSmokeTrail 7F57BB6C; RS-WEAPONS.md 2d, 2026-12-09): 300 puffs a second (12 every
        // 0.04 s: TrailEvery), born 0.05-0.5 off the line, each playing the 20 frames of RS's "smoke" flipbook (from the
        // player's disc) once at 3.3-4 x a second (life 0.25-0.3 s), size 0.2-0.3 growing 6-8 / s, turning 360 deg / s,
        // rising 0-0.6 / s, one of 16 greys from 137,137,137 alpha 100 to 57,57,57 alpha 160 (alpha loss 10/255 a second:
        // left out). Without the disc: the atlas' soft puff.
        {"rs_player_missile_smoke", defaultLayers({{{"Type", "sprite"}, {"Texture", "rs:smoke"}, {"Frames", 20}, {"Colour", "#898989"},
                                                    {"EndColour", "#393939"}, {"Alpha", 100}, {"EndAlpha", 160}, {"ColourPick", "random"},
                                                    {"Count", 12}, {"Scatter", 0.5}, {"Size", 0.25}, {"EndSize", 2.2}, {"Spin", 360},
                                                    {"Rise", 0.6}, {"Life", 0.25}, {"LifeMax", 0.3}}})},
        // Rebel Strike's concussion missile hit (WPNconcussionMissileEx's flight 7F309FB8 at 7F30A600: VFX_concussionHit /
        // VFX_concussionHitPlayer and the sound generic_xplo_small): the sound from the player's disc; the picture is
        // still the game's own explosion (RS's VFX not ported yet)
        {"rs_missile_hit", defaultLayers({{{"Type", "sound"}, {"File", "rs:generic_xplo_small"}, {"Volume", 1.5}, {"Range", 4000}}})},
        // a film-style laser burst (the reference pictures 2026-12-07, the bolt_puffs mod): the bolt's colour, flash,
        // sparks flying out, orange core, grey smoke
        {"laser_burst", json::parse(R"({
 "Layers": [
  {
   "Type": "sprite",
   "Colour": "bolt",
   "Size": 4,
   "EndSize": 12,
   "Alpha": 255,
   "EndAlpha": 0,
   "Life": 0.25
  },
  {
   "Type": "sprite",
   "Colour": "#ffffff",
   "EndColour": "bolt",
   "Size": 2,
   "EndSize": 6,
   "Alpha": 255,
   "EndAlpha": 0,
   "Life": 0.15,
   "Cell": "dot"
  },
  {
   "Type": "sprite",
   "Delay": 0.04,
   "Colour": "#ffffff",
   "EndColour": "#ffe2b0",
   "Count": 6,
   "Scatter": 3,
   "Size": 2.5,
   "EndSize": 6,
   "Alpha": 255,
   "EndAlpha": 0,
   "Life": 0.35
  },
  {
   "Type": "streaks",
   "Delay": 0.04,
   "Outward": true,
   "Surface": false,
   "Colour": "#fff2c8",
   "EndColour": "#ff8a40",
   "Count": 22,
   "Scatter": 16,
   "Size": 0.35,
   "Length": 0.25,
   "Alpha": 255,
   "EndAlpha": 0,
   "Life": 0.6,
   "Cell": "streak"
  },
  {
   "Type": "sprite",
   "Delay": 0.15,
   "Colour": "#ffb060",
   "EndColour": "#ff4a30",
   "Count": 3,
   "Scatter": 2,
   "Size": 3,
   "EndSize": 4,
   "Alpha": 230,
   "EndAlpha": 0,
   "Life": 0.9
  },
  {
   "Type": "streaks",
   "Delay": 0.2,
   "Outward": true,
   "Surface": false,
   "Colour": "#ffd890",
   "EndColour": "#ff6030",
   "Count": 8,
   "Scatter": 6,
   "Size": 0.3,
   "Length": 0.3,
   "Alpha": 220,
   "EndAlpha": 0,
   "Life": 0.8,
   "Cell": "streak"
  },
  {
   "Type": "sprite",
   "Delay": 0.18,
   "Colour": "#c8c8d2",
   "EndColour": "#8a8c98",
   "Count": 7,
   "Scatter": 4,
   "Size": 3,
   "EndSize": 9,
   "Alpha": 150,
   "EndAlpha": 0,
   "Life": 1.6
  },
  {
   "Type": "sprite",
   "Delay": 0.35,
   "Colour": "#ff5040",
   "EndColour": "#a03030",
   "Size": 2.5,
   "EndSize": 3.5,
   "Alpha": 140,
   "EndAlpha": 0,
   "Life": 0.9
  },
  {
   "Type": "flash",
   "Colour": "bolt",
   "EndColour": "#ffd8a0",
   "Radius": 60,
   "EndRadius": 40,
   "Brightness": 3,
   "EndBrightness": 0,
   "Life": 0.4
  }
 ]
})")},
        // examples: the game's bomb impact, a fighter's death as the TIE's (OBJtieFighter death 7FCDFB2C)
        {"bomb_explosion", defaultLayers({{{"Type", "blast"}, {"Kind", 1}}, {{"Type", "sound"}, {"SoundId", 0x91}}})},
        {"fighter_explosion", defaultLayers({{{"Type", "fireball"}, {"Size", 15}, {"SizeRandom", 20}, {"Sound", true}},
                                             {{"Type", "cluster"}, {"Count", 5}, {"CountMax", 10}}})},
        // the grey smoke puff of a laser hitting the ground (WorldHitEffect 7FCEF914 at 7FCEFFC8: HitEffect, then
        // ExplosionSmallSound kind 1, quiet, size 1, grow 8)
        {"smoke_puff", defaultLayers({{{"Type", "puff"}, {"Kind", 1}, {"Size", 1}, {"Grow", 8}}})},
        // the black flak smoke puff of l03 (OBJflakSmokeHarvey), with its sound; with the small fireball for bolt ends
        // (2026-12-07: no sparks)
        {"laser_smoke", defaultLayers({{{"Type", "puff"}, {"Size", 6}}, {{"Type", "smoke"}}})},
        {"flak_smoke", defaultLayers({{{"Type", "smoke"}, {"Sound", true}}})},
        // space flak (research space-flak, 2026-12-15): the space battles' quiet flak burst, the level effects object's
        // (FXHarveyEndor::Update 7FC7E388 round the camera: ExplosionSmallSound 7FC7C878 kind 0, quiet, size 5 + 0..40,
        // growth 1.2 .. 2.6); the level editor's FLAK zone, style SPACE
        {"space_flak", defaultLayers({{{"Type", "puff"}, {"Kind", 0}, {"Size", 5}, {"SizeRandom", 40}, {"Grow", 1.2}, {"GrowRandom", 1.4}}})},
        // a custom ship's "_smoke" spots as its guns fire (ship_parts.cpp): a grey puff left behind that swells and fades
        {"gun_smoke", defaultLayers({{{"Type", "sprite"}, {"Colour", "#d0d0d0"}, {"EndColour", "#808080"}, {"Size", 0.5}, {"EndSize", 2.2},
                                      {"Alpha", 130}, {"EndAlpha", 0}, {"Life", 0.9}}})},
        // the laser bolt ends' own (LaserEnd "puff" / "spark" as files)
        {"laser_puff", defaultLayers({{{"Type", "puff"}, {"Size", 6}}})},
        {"laser_spark", defaultLayers({{{"Type", "spark"}}})},
        // the game's own fire and smoke columns (fire decode 2026-12-09): played as an effect they burn Duration s; as
        // fx.emitter until stopped. fire = the Star Destroyer bridge kill's, sd_fire = Endor's burning Star Destroyer
        // (class 0xAB records), big_fire = l06's, smoke_plume = l06's smoke columns (class 0xAA), fire_smoke = both
        {"fire", defaultLayers({{{"Type", "fire"}, {"Speed", 24}, {"Size", 15}, {"SpawnRadius", 4}, {"Spread", 10}, {"Life", 1.6},
                                 {"Rate", 0.7}, {"Duration", 4}, {"Fade", 1}}})},
        {"sd_fire", defaultLayers({{{"Type", "fire"}, {"Speed", 5}, {"Size", 4}, {"SpawnRadius", 1}, {"Spread", 15}, {"Life", 4},
                                    {"Rate", 1}, {"Duration", 6}, {"Fade", 2}}})},
        {"big_fire", defaultLayers({{{"Type", "fire"}, {"Speed", 30}, {"Size", 30}, {"SpawnRadius", 1}, {"Spread", 15}, {"Life", 4},
                                     {"Rate", 1}, {"Duration", 6}, {"Fade", 2}}})},
        {"smoke_plume", defaultLayers({{{"Type", "smoke_plume"}, {"Rate", 3}, {"Life", 1}, {"Speed", 11}, {"Size", 15}, {"EndSize", 20},
                                        {"SpreadMin", 0.8}, {"SpreadMax", 4}, {"SpawnRadiusMin", 0.2}, {"SpawnRadius", 0.5},
                                        {"Random", 0.2}, {"Prewarm", 1}, {"Duration", 6}, {"Fade", 2}}})},
        // the damage_fx mod (Rebel Strike's FXCraftDamage, API/research/rebel-strike-damage/RS-DAMAGE-FX.md): a small pop on
        // the hull (2026-12-09: smaller than a normal hit explosion), debris pieces + sparks thrown out, and the
        // fire that stays on the hull for a while
        {"damage_pop", defaultLayers({{{"Type", "fireball"}, {"Size", 4}, {"SizeRandom", 4}, {"Grow", 1.5}},
                                      {{"Type", "puff"}, {"Size", 3}, {"Kind", 1}, {"Grow", 4}, {"Chance", 0.5}}})},
        {"damage_debris", defaultLayers({{{"Type", "debris"}, {"Count", 2}, {"CountMax", 5}, {"Speed", 90}, {"SpeedRandom", 60},
                                          {"Spread", 35}, {"Life", 1.4}, {"LifeRandom", 0.8}},
                                         {{"Type", "spark"}, {"Size", 0.6}},
                                         {{"Type", "fireball"}, {"Size", 3}, {"SizeRandom", 3}, {"Grow", 1.5}}})},
        {"damage_fire", defaultLayers({{{"Type", "fire"}, {"Speed", 14}, {"Size", 7}, {"SpawnRadius", 2}, {"Spread", 12}, {"Life", 1.2},
                                        {"Rate", 0.5}, {"Duration", 5}, {"Fade", 1.5}},
                                       {{"Type", "smoke_plume"}, {"Rate", 2}, {"Life", 1.5}, {"Speed", 10}, {"Size", 8}, {"EndSize", 16},
                                        {"SpreadMin", 0.8}, {"SpreadMax", 3}, {"SpawnRadiusMin", 0.2}, {"SpawnRadius", 0.5},
                                        {"Random", 0.2}, {"Prewarm", 0}, {"Duration", 5}, {"Fade", 2}}})},
        {"fire_smoke", defaultLayers({{{"Type", "fire"}, {"Speed", 24}, {"Size", 15}, {"SpawnRadius", 4}, {"Spread", 10}, {"Life", 1.6},
                                       {"Rate", 0.7}, {"Duration", 6}, {"Fade", 2}},
                                      {{"Type", "smoke_plume"}, {"Rate", 3}, {"Life", 1.5}, {"Speed", 14}, {"Size", 15}, {"EndSize", 25},
                                       {"SpreadMin", 0.8}, {"SpreadMax", 4}, {"SpawnRadiusMin", 0.2}, {"SpawnRadius", 0.5},
                                       {"Random", 0.2}, {"Prewarm", 1}, {"Duration", 6}, {"Fade", 2}}})},
    };
    std::error_code ec;
    fs::create_directories(dir, ec);
    int wrote = 0;
    for (const auto& [name, j] : defaults) {
        const fs::path p = dir / (name + ".json");
        if (fs::exists(p, ec)) continue;
        json out = json::object();
        out["_about"] = "AceLoader effect: a list of layers, each one of the game's effects (OBJECT-JSON.md section 16 "
                        "\"E1\"). Edit it, or copy it under a new name and name that from a weapon file.";
        out["Layers"] = j["Layers"];
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (f && (f << out.dump(2) << "\n")) wrote++;
    }
    if (wrote) logf("effects", "%d default effect files written", wrote);
}

// ---- emitters (fx.emitter): an effect file's fire / smoke_plume layers as game emitters that burn until stopped,
// riding an object (and one of its model nodes) or standing at a spot ----
namespace {
struct Emitter {
    std::string name;
    std::shared_ptr<const Layers> file;
    EmitterSpec spec;
    bool started = false, stop = false;
    double stopFade = 1;
};
std::map<int, Emitter> s_emitters;
int s_nextId = 1;
}  // namespace

static void emittersFrame(Ctx& c) {
    if (s_live.empty() && s_emitters.empty()) return;
    Scratch g(c);
    const bool running = rd32(gaddr::kGameState) == 0;
    // asked to stop, or the object it rides is gone: out (with its fade)
    for (auto it = s_emitters.begin(); it != s_emitters.end();) {
        Emitter& e = it->second;
        const bool attached = (e.spec.attach >> 16) != 0xFFFF;
        const bool gone = attached && e.started && g.call(gfn::HandleToObject, {e.spec.attach}) == 0;
        if (e.stop || gone) {
            const double fade = e.stop ? e.stopFade : e.spec.fade;
            std::erase_if(s_live, [&](const Live& v) { return v.owner == it->first ? (stopLive(g, v, fade), true) : false; });
            it = s_emitters.erase(it);
            continue;
        }
        if (!e.started && running) {
            e.started = true;
            double world[3] = {e.spec.pos[0], e.spec.pos[1], e.spec.pos[2]};
            if (attached) {
                double rows[3][3], ppos[3];
                if (!parentPose(g, e.spec.attach, rows, ppos)) {
                    logf("effects", "emitter %d (%s): the object it rides is gone", it->first, e.name.c_str());
                    it = s_emitters.erase(it);
                    continue;
                }
                for (int k = 0; k < 3; k++)
                    world[k] = ppos[k] + e.spec.offset[0] * rows[0][k] + e.spec.offset[1] * rows[1][k] + e.spec.offset[2] * rows[2][k];
            }
            int made = 0;
            for (const Layer& l : *e.file) {
                if (!isEmitterLayer(l) || s_live.size() >= liveMax()) continue;
                const u32 h = startEmitter(g, l, world, e.spec.scale, e.spec.attach, attached ? e.spec.node : -1, e.spec.offset);
                if (h) track(g, h, e.spec.life > 0 ? s_now + e.spec.life : -1, e.spec.fade, it->first), made++;
            }
            if (!made) {
                logf("effects", "emitter %d (%s): the game made no emitter (no fire / smoke_plume layer, or none free)", it->first, e.name.c_str());
                it = s_emitters.erase(it);
                continue;
            }
        }
        ++it;
    }
    // timed ones out; ones the game removed (a new level, burnt out) forgotten
    std::erase_if(s_live, [&](const Live& v) {
        if (!liveOk(g, v)) return true;
        if (running && v.stopAt >= 0 && s_now >= v.stopAt) return stopLive(g, v, v.fade), true;
        return false;
    });
    std::erase_if(s_emitters, [&](const auto& kv) {
        if (!kv.second.started) return false;
        for (const Live& v : s_live)
            if (v.owner == kv.first) return false;
        return true;
    });
}

int emitterStart(const std::string& name, const EmitterSpec& spec, std::string& why) {
    const auto it = s_files.find(name);
    if (it == s_files.end()) return why = "no effect file effects\\" + name + ".json", 0;
    if (std::none_of(it->second->begin(), it->second->end(), isEmitterLayer))
        return why = "effects\\" + name + ".json has no fire or smoke_plume layer", 0;
    if ((spec.attach >> 16) == 0xFFFF && !finitePos(spec.pos)) return why = "no position", 0;
    if (s_emitters.size() >= 64) return why = "64 emitters already", 0;
    Emitter e;
    e.name = name, e.file = it->second, e.spec = spec;
    if (!(e.spec.scale > 0) || !std::isfinite(e.spec.scale)) e.spec.scale = 1;
    e.spec.scale = std::min(e.spec.scale, 50.0);
    const int id = s_nextId++;
    s_emitters[id] = std::move(e);
    return id;
}

bool emitterStop(int id, double fade) {
    const auto it = s_emitters.find(id);
    if (it == s_emitters.end()) return false;
    it->second.stop = true, it->second.stopFade = std::isfinite(fade) ? std::clamp(fade, 0.0, 60.0) : 1.0;
    return true;
}

void emitterStopAll(double fade) {
    for (auto& [id, e] : s_emitters) e.stop = true, e.stopFade = fade;
}

std::vector<EmitterInfo> emitterList() {
    std::vector<EmitterInfo> out;
    for (const auto& [id, e] : s_emitters) {
        EmitterInfo i;
        i.id = id, i.name = e.name, i.started = e.started, i.attach = e.spec.attach, i.node = e.spec.node;
        for (const Live& v : s_live) i.burning += v.owner == id;
        out.push_back(i);
    }
    return out;
}

// ---- placed emitters (the level editor's EMITTERS, 2026-12-09): invisible spots that keep an effect file's
// fire / smoke_plume layers burning, saved with the level ("emitters" in level.json, custom_level.cpp). Each keeps one
// fx.emitter alive and starts it again when it went out (a Lua reload, the game clearing its particles), so they
// last through FLY / PLAY SCENE / STOP. One with a parent (a placed object's id) rides that object: its pos is the
// offset in the object's own axes, and it waits while the object is gone (destroyed, or not made yet).
// Threads: the game thread (frame, Lua) and a tool on the render thread (the store below) share s_pmu.
namespace detail {
std::mutex s_pmu;
std::map<int, Placed> s_placed;
int s_nextPlaced = 1;
int s_selPlaced = 0;         // the editor's selected one (0 none)
int s_placedPicks = 0;       // clicks that picked one (Lua: the panel opens on a pick)
bool s_placedShow = false;   // drawn and clickable (the level editor in level edit)
bool s_placedHold = false;   // a drag / G holds one: not started again until it ends
// a world spot in the parent's own axes (rows) from its spot ppos
void toLocal(const double rows[3][3], const double ppos[3], const double w[3], double out[3]) {
    const double d[3] = {w[0] - ppos[0], w[1] - ppos[1], w[2] - ppos[2]};
    for (int r = 0; r < 3; r++) {
        const double n = rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2];
        out[r] = n > 1e-9 ? (d[0] * rows[r][0] + d[1] * rows[r][1] + d[2] * rows[r][2]) / n : 0;
    }
}
}  // namespace detail
using namespace detail;

namespace {
constexpr size_t kPlacedMax = 32;

// an object's axes (rows: its right, up, forward in world) and spot, as the emitters' parentPose reads them
bool objPose(u32 obj, double rows[3][3], double pos[3]) {
    if (!obj || (obj & 3) || obj < 0x7E000000u || obj >= kGuestRamEnd) return false;
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++) rows[r][k] = bflt(rd32(obj + 0x84 + 0xC * r + 4 * k));
    for (u32 k = 0; k < 3; k++) pos[k] = bflt(rd32(obj + 0xA8 + 4 * k));
    return finitePos(pos);
}
void toWorld(const double rows[3][3], const double ppos[3], const double off[3], double out[3]) {
    for (int k = 0; k < 3; k++) out[k] = ppos[k] + off[0] * rows[0][k] + off[1] * rows[1][k] + off[2] * rows[2][k];
}
// the parent's pose now (game thread); false: none, or not in the level now
bool parentNow(u32 uid, double rows[3][3], double ppos[3], u32* handle = nullptr) {
    if (!uid) return false;
    const u32 obj = ::rt::worldspawn::objectOfId(uid);
    const u32 h = obj ? ::rt::worldspawn::spawnedHandle(obj) : 0;
    if (!h || !objPose(obj, rows, ppos)) return false;
    if (handle) *handle = h;
    return true;
}
std::string placedCheck(const PlacedEmitter& p) {
    const auto it = s_files.find(p.effect);
    if (it == s_files.end()) return "no effect file effects\\" + p.effect + ".json";
    if (std::none_of(it->second->begin(), it->second->end(), isEmitterLayer))
        return "effects\\" + p.effect + ".json has no fire or smoke_plume layer";
    if (!finitePos(p.pos)) return "no position";
    return "";
}
void placedOut(Placed& e, double fade = 0.0) {
    if (e.live) emitterStop(e.live, fade);
    e.live = 0, e.liveHandle = 0, e.retryAt = 0;
}
}  // namespace

static void placedFrame() {
    std::lock_guard lk(s_pmu);
    for (auto& [id, e] : s_placed) {
        if (e.live && !s_emitters.count(e.live)) e.live = 0;  // (it went out: again below)
        u32 handle = 0xFFFFFFFFu;
        if (e.p.parent) {
            e.parentOk = parentNow(e.p.parent, e.rows, e.ppos, &handle);
            if (!e.parentOk) {  // (its object is gone: the fire dies down, and waits for it)
                if (e.live) placedOut(e, 1.0);
                continue;
            }
            toWorld(e.rows, e.ppos, e.p.pos, e.world);
        } else {
            for (int k = 0; k < 3; k++) e.world[k] = e.p.pos[k];
        }
        if (e.live && (!e.p.on || (e.dirty && !s_placedHold) || (e.p.parent && e.liveHandle != handle))) placedOut(e);
        if (e.dirty && !s_placedHold) e.dirty = false, e.retryAt = 0;
        if (!e.p.on || e.live || e.dirty || s_now < e.retryAt) continue;
        EmitterSpec s;
        for (int k = 0; k < 3; k++) {
            if (e.p.parent) s.offset[k] = e.p.pos[k];
            else s.pos[k] = e.p.pos[k];
        }
        s.attach = handle;
        s.scale = e.p.scale, s.life = -1, s.fade = 1;
        std::string why;
        e.live = emitterStart(e.p.effect, s, why);
        e.liveHandle = e.p.parent ? handle : 0;
        e.retryAt = s_now + 2.0;  // (a start the game refuses is not tried every frame)
        if (!e.live) logf("effects", "placed emitter %d (%s): %s", id, e.p.effect.c_str(), why.c_str());
    }
}

int placedAdd(const PlacedEmitter& p, std::string& why, bool worldPos) {
    std::lock_guard lk(s_pmu);
    if (s_placed.size() >= kPlacedMax) return why = "32 emitters already", 0;
    if (why = placedCheck(p); !why.empty()) return 0;
    Placed e;
    e.p = p;
    e.p.id = p.id > 0 && !s_placed.count(p.id) ? p.id : s_nextPlaced;
    e.p.scale = std::isfinite(p.scale) ? std::clamp(p.scale, 0.1, 50.0) : 1.0;
    for (int k = 0; k < 3; k++) e.world[k] = p.pos[k];
    if (p.parent && worldPos) {  // (given in world: its offset from the parent as it stands now)
        if (!parentNow(p.parent, e.rows, e.ppos)) return why = "its parent object is not in the level now", 0;
        toLocal(e.rows, e.ppos, p.pos, e.p.pos);
        e.parentOk = true;
    }
    s_nextPlaced = std::max(s_nextPlaced, e.p.id + 1);
    const int id = e.p.id;
    s_placed[id] = std::move(e);
    return id;
}

std::string placedSet(const PlacedEmitter& p, bool worldPos) {
    std::lock_guard lk(s_pmu);
    const auto it = s_placed.find(p.id);
    if (it == s_placed.end()) return "no such emitter";
    Placed& e = it->second;
    PlacedEmitter n = p;
    n.scale = std::isfinite(p.scale) ? std::clamp(p.scale, 0.1, 50.0) : e.p.scale;
    if (const std::string why = placedCheck(n); !why.empty()) return why;
    double rows[3][3], ppos[3];
    if (n.parent && worldPos) {
        if (!parentNow(n.parent, rows, ppos)) return "its parent object is not in the level now";
        toLocal(rows, ppos, p.pos, n.pos);
        std::memcpy(e.rows, rows, sizeof rows), std::memcpy(e.ppos, ppos, sizeof ppos), e.parentOk = true;
    }
    placedOut(e);  // (out at once, in again next frame as it is now)
    e.p = n;
    if (!n.parent) for (int k = 0; k < 3; k++) e.world[k] = n.pos[k];
    else toWorld(e.rows, e.ppos, n.pos, e.world);
    return "";
}

bool placedRemove(int id) {
    std::lock_guard lk(s_pmu);
    const auto it = s_placed.find(id);
    if (it == s_placed.end()) return false;
    placedOut(it->second);
    s_placed.erase(it);
    if (s_selPlaced == id) s_selPlaced = 0;
    return true;
}

void placedClear() {
    std::lock_guard lk(s_pmu);
    for (auto& [id, e] : s_placed) placedOut(e);
    s_placed.clear();
    s_nextPlaced = 1, s_selPlaced = 0, s_placedHold = false;
}

std::vector<PlacedInfo> placedList() {
    std::lock_guard lk(s_pmu);
    std::vector<PlacedInfo> out;
    for (const auto& [id, e] : s_placed) {
        PlacedInfo i;
        i.p = e.p;
        for (int k = 0; k < 3; k++) i.world[k] = e.world[k];
        i.parentHere = !e.p.parent || e.parentOk;
        for (const Live& v : s_live) i.burning += e.live && v.owner == e.live;
        out.push_back(i);
    }
    return out;
}

nlohmann::json placedJson() {
    std::lock_guard lk(s_pmu);
    nlohmann::json a = nlohmann::json::array();
    const auto r1 = [](double v) { return std::round(v * 10.0) / 10.0; };
    for (const auto& [id, e] : s_placed) {
        nlohmann::json o = {{"id", id}, {"effect", e.p.effect}, {"pos", {r1(e.p.pos[0]), r1(e.p.pos[1]), r1(e.p.pos[2])}}};
        if (e.p.parent) o["parent"] = e.p.parent;  // (pos: the offset in the parent's own axes)
        if (e.p.scale != 1.0) o["scale"] = std::round(e.p.scale * 100.0) / 100.0;
        if (!e.p.on) o["on"] = false;
        a.push_back(std::move(o));
    }
    return a;
}

int placedLoad(const nlohmann::json& a, std::string& why) {
    placedClear();
    if (!a.is_array()) return 0;
    int n = 0;
    for (const auto& o : a) {
        if (!o.is_object() || !o.contains("effect") || !o["effect"].is_string() || !o.contains("pos") || !o["pos"].is_array() ||
            o["pos"].size() != 3) {
            why = "an emitter without effect / pos [x, y, z] skipped";
            continue;
        }
        PlacedEmitter p;
        p.effect = o["effect"].get<std::string>();
        bool ok = true;
        for (int k = 0; k < 3; k++) ok = ok && o["pos"][k].is_number(), p.pos[k] = ok ? o["pos"][k].get<double>() : 0;
        if (!ok) { why = "an emitter's pos is not 3 numbers"; continue; }
        if (o.contains("id") && o["id"].is_number_integer()) p.id = o["id"].get<int>();
        if (o.contains("parent") && o["parent"].is_number_integer() && o["parent"].get<int>() > 0) p.parent = o["parent"].get<u32>();
        if (o.contains("scale") && o["scale"].is_number()) p.scale = o["scale"].get<double>();
        if (o.contains("on") && o["on"].is_boolean()) p.on = o["on"].get<bool>();
        std::string w;
        if (placedAdd(p, w, false)) n++;
        else why = p.effect + ": " + w;
    }
    return n;
}

int placedSelected(int* picks) {
    std::lock_guard lk(s_pmu);
    if (picks) *picks = s_placedPicks;
    return s_selPlaced;
}
void placedSelect(int id) {
    std::lock_guard lk(s_pmu);
    s_selPlaced = s_placed.count(id) ? id : 0;
}
void placedShow(bool on) {
    std::lock_guard lk(s_pmu);
    s_placedShow = on;
}
bool placedShown() {
    std::lock_guard lk(s_pmu);
    return s_placedShow;
}

std::vector<std::string> emitterEffects() {
    std::vector<std::string> out;
    for (const auto& [name, f] : s_files)
        if (std::any_of(f->begin(), f->end(), isEmitterLayer)) out.push_back(name);
    return out;
}

void frame(Ctx& c, double seconds) {
    const double dt = std::clamp(seconds, 0.0, 0.1);
    const bool running = rd32(gaddr::kGameState) == 0;  // (paused, a cutscene: everything waits)
    if (running) s_now += dt;  // (also with no layers pending: timed emitters go out on it)
    placedFrame();
    emittersFrame(c);
    if (s_pending.empty() && s_drawn.empty()) {
        s_rides.clear();  // (an old pose would throw the next effect on that object off by all it moved since)
        return;
    }
    // (the mission ended or changed: another craft. No craft at all is fine: the level editor's PLAY SCENE and edit
    //  mode have none, and dropping their effects here hid every fx.effect in editor cutscenes, 2026-12-17: the
    //  ION SHOCK action's blue sparks never showed)
    if (rd32(kPlayerPtr) != s_craft) {
        clear();
        return;
    }
    if (!running) return;
    moveRiders(c);
    snapPending();
    // E2a: the drawn particles age; the flashes are this frame's lights (lighting.cpp, custom levels with lighting on)
    std::erase_if(s_drawn, [&](Drawn& d) {
        d.angle += d.spin * dt;  // (textured sprites: their turn and rise; 0 for the rest)
        d.pos[1] += d.rise * dt;
        if (d.vel[0] != 0 || d.vel[1] != 0 || d.vel[2] != 0 || d.gravity != 0) {  // (thrown sprites)
            d.vel[1] -= d.gravity * dt;
            for (int k = 0; k < 3; k++) d.pos[k] += d.vel[k] * dt;
            if (d.land && d.vel[1] < 0 && d.pos[1] <= d.y0) return true;
        }
        return (d.age += dt) >= d.life;
    });
    std::vector<lighting::EffectLight> lights;
    for (const Drawn& d : s_drawn) {
        if (d.l->type != Layer::Type::Flash) continue;
        const double f = d.age / d.life;
        lighting::EffectLight L;
        double rgb[3];
        colourAt(*d.l, d.tint, f, rgb);
        for (int k = 0; k < 3; k++) L.pos[k] = float(d.pos[k]), L.rgb[k] = float(rgb[k] / 255.0);
        L.radius = float((d.l->radius + (d.l->endRadius - d.l->radius) * f) * d.scale);
        L.brightness = float(d.l->brightness + (d.l->endBrightness - d.l->brightness) * f);
        lights.push_back(L);
    }
    lighting::setEffectLights(std::move(lights));
    int budget = maxPerFrame();
    std::erase_if(s_pending, [&](Pending& p) {
        const Layer& l = (*p.file)[p.layer];
        while (budget > 0 && !p.snap && p.at <= s_now && p.done < l.repeat) {
            budget -= std::max(1, fire(c, p, l));
            p.done++;
            p.at += std::max(l.every * p.time, 1e-3);
        }
        return p.done >= l.repeat;
    });
}

void clear() {
    s_pending.clear();
    s_drawn.clear();
    s_rides.clear();
    lighting::setEffectLights({});
}

// E2a: the drawn particles as camera-facing quads (the bridge's particle batch, as weather.cpp's: the particle atlas,
// alpha blended ("Blend": "add": a second batch, added), depth tested, not written, in their own colours), once per
// Flipbooks for textured sprites: Rebel Strike's ("Texture": "rs:<name>", the frames read from the disc: rs_import.h
// textureFrames) or our own PNG (objects\textures\<name>.png). Read once, on a thread of their own, packed in one GX
// RGBA8 atlas (cols x rows of frames, powers of two) for the bridge's effect meshes (gfx::MeshBatch fx 1: texture x
// vertex colour, alpha blended, depth not written). A Rebel Strike sprite is drawn with its atlas Cell until its book is
// ready, or with no disc; one of our own isn't drawn until then (its Cell only when the file can't be used).
struct FlipBook {
    bool own = false;
    std::atomic<int> state{0};  // 0 loading, 1 ready, 2 failed
    std::shared_ptr<std::vector<u8>> gc;
    u32 w = 0, h = 0, texId = 0;
    int cols = 1, rows = 1, frames = 1;
    float fw = 1, fh = 1;  // one frame's width / height as a share of the atlas
};
std::map<std::string, std::shared_ptr<FlipBook>> s_books;
// RGBA8 rows (W x H, multiples of 4) -> GX RGBA8: 4 x 4 tiles, AR then GB (weapon_models.cpp's)
std::shared_ptr<std::vector<u8>> gxTiles(const std::vector<u8>& rgba, u32 W, u32 H) {
    auto gc = std::make_shared<std::vector<u8>>(size_t(W) * H * 4);
    u8* out = gc->data();
    for (u32 by = 0; by < H; by += 4)
        for (u32 bx = 0; bx < W; bx += 4, out += 64)
            for (u32 k = 0; k < 16; k++) {
                const u8* q = rgba.data() + (size_t(by + (k >> 2)) * W + bx + (k & 3)) * 4;
                out[2 * k] = q[3], out[2 * k + 1] = q[0];
                out[32 + 2 * k] = q[1], out[33 + 2 * k] = q[2];
            }
    return gc;
}
// our own PNG into the book (its thread): the picture as it is in the corner of a power of two texture
void readOwnBook(FlipBook& book, const std::string& name, const fs::path& path, int frames, int columns) {
    const auto bad = [&](const char* why) {
        logf("effects", "textures\\%s.png: %s (the sprite's Cell is drawn instead)", name.c_str(), why);
        book.state.store(2);
    };
    std::ifstream f(path, std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<u8> pic;
    u32 w = 0, h = 0;
    if (raw.empty() || !wmodels::readPng(reinterpret_cast<const u8*>(raw.data()), raw.size(), pic, w, h)) return bad("not a readable PNG");
    if (w > 1024 || h > 1024) return bad("larger than 1024 x 1024");
    const int cols = columns > 0 ? std::min(columns, frames) : int(std::ceil(std::sqrt(double(frames)))), rows = (frames + cols - 1) / cols;
    if (u32(cols) > w || u32(rows) > h) return bad("smaller than its Columns / Frames");
    u32 W = 4, H = 4;
    while (W < w) W <<= 1;
    while (H < h) H <<= 1;
    std::vector<u8> rgba(size_t(W) * H * 4, 0);
    for (u32 y = 0; y < h; y++) std::memcpy(&rgba[size_t(y) * W * 4], &pic[size_t(y) * w * 4], size_t(w) * 4);
    book.gc = gxTiles(rgba, W, H);
    book.w = W, book.h = H, book.cols = cols, book.rows = rows, book.frames = frames;
    book.fw = float(w) / float(cols) / float(W), book.fh = float(h) / float(rows) / float(H);
    logf("effects", "textures\\%s.png: %d frames, %d x %d, %ux%u", name.c_str(), frames, cols, rows, w, h);
    book.state.store(1);
}
FlipBook* flipBook(const std::string& texture, int frames, int columns) {
    const bool rs = texture.compare(0, 3, "rs:") == 0;
    const std::string name = rs ? texture.substr(3) : texture;
    const auto own = rs ? s_textures.end() : s_textures.find(name);
    const bool mine = own != s_textures.end();  // (a bare name that is no file of ours: Rebel Strike's, as before)
    // (our own: by its path and grid too, so a map's or mod's file of the same name is another book)
    const std::u8string where = mine ? own->second.u8string() : std::u8string();
    auto& slot = s_books[mine ? std::string(where.begin(), where.end()) + "|" + std::to_string(frames) + "|" + std::to_string(columns) : name];
    if (!slot && mine) {
        slot = std::make_shared<FlipBook>();
        slot->own = true;
        std::thread([book = slot, name, path = own->second, frames, columns] { readOwnBook(*book, name, path, frames, columns); }).detach();
    }
    if (!slot) {
        slot = std::make_shared<FlipBook>();
        std::thread([book = slot, name, frames] {
            std::vector<std::vector<u8>> fr;
            unsigned fw = 0, fh = 0;
            std::string why;
            if (!rsimport::textureFrames(name, unsigned(frames), fr, fw, fh, why) || fr.empty()) {
                logf("effects", "Texture \"rs:%s\": %s (the sprite's Cell is drawn instead)", name.c_str(), why.c_str());
                return book->state.store(2);
            }
            const auto pow2 = [](u32 v) {
                u32 p = 1;
                while (p < v) p <<= 1;
                return p;
            };
            const int n = int(fr.size());
            int cols = 1;
            while (cols * cols < n) cols <<= 1;
            const int rows = (n + cols - 1) / cols;
            const u32 W = pow2(u32(cols) * fw), H = pow2(u32(rows) * fh);
            if (W > 2048 || H > 2048) {
                logf("effects", "Texture \"rs:%s\": %d frames of %ux%u do not fit one texture", name.c_str(), n, fw, fh);
                return book->state.store(2);
            }
            std::vector<u8> rgba(size_t(W) * H * 4, 0);
            for (int i = 0; i < n; i++)
                for (u32 y = 0; y < fh; y++)
                    std::memcpy(&rgba[((size_t(i / cols) * fh + y) * W + size_t(i % cols) * fw) * 4], &fr[size_t(i)][size_t(y) * fw * 4], size_t(fw) * 4);
            book->gc = gxTiles(rgba, W, H);
            book->w = W, book->h = H, book->cols = cols, book->rows = rows, book->frames = n;
            // (the frames' share of the atlas: cols * fw / W across, rows * fh / H down)
            book->fw = float(fw) / float(W), book->fh = float(fh) / float(H);
            logf("effects", "Texture \"rs:%s\": %d frames of %ux%u from the Rebel Strike disc", name.c_str(), n, fw, fh);
            book->state.store(1);
        }).detach();
    }
    return slot.get();
}

// the game's camera now: world -> camera space (it looks down -z)
struct View {
    float eye[3], rot[9];
    bool read() {
        const u32 view = peekGuest32(gaddr::kViewPtr);
        if ((view & 3) || view < 0x7E000000u || view >= kGuestRamEnd) return false;
        for (u32 i = 0; i < 3; i++) eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
        for (u32 r = 0; r < 3; r++)
            for (u32 c = 0; c < 3; c++) rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
        return std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
    }
    void to(const double w[3], float out[3]) const {
        const float rel[3] = {float(w[0] - eye[0]), float(w[1] - eye[1]), float(w[2] - eye[2])};
        for (int r = 0; r < 3; r++) out[r] = rot[r * 3] * rel[0] + rot[r * 3 + 1] * rel[1] + rot[r * 3 + 2] * rel[2];
    }
};
// one frame of a flipbook on a quad round c (camera space), half size `size` (x tall up its own height), turned by (cos, sin)
void bookQuad(gfx::MeshBatch& mb, const FlipBook& book, int frame, const float c[3], float size, float cosT, float sinT, bool flip, u32 col,
              float tall = 1.f) {
    const float u0 = float(frame % book.cols) * book.fw, v0 = float(frame / book.cols) * book.fh;
    const float ca = cosT * size, sa = sinT * size;
    const float rx[2] = {ca, sa}, uy[2] = {-sa * tall, ca * tall};  // (the turned right and up, x size: RS's quad, 7F57BC28)
    const float q[4][2] = {{-rx[0] + uy[0], -rx[1] + uy[1]}, {rx[0] + uy[0], rx[1] + uy[1]},
                           {rx[0] - uy[0], rx[1] - uy[1]}, {-rx[0] - uy[0], -rx[1] - uy[1]}};
    const float ul = flip ? u0 + book.fw : u0, ur = flip ? u0 : u0 + book.fw;
    const float st[4][2] = {{ul, v0}, {ur, v0}, {ur, v0 + book.fh}, {ul, v0 + book.fh}};
    for (int k : {0, 1, 2, 0, 2, 3}) {
        mb.xyz.push_back(c[0] + q[k][0]), mb.xyz.push_back(c[1] + q[k][1]), mb.xyz.push_back(c[2]);
        mb.rgba.push_back(col);
        mb.st.push_back(st[k][0]), mb.st.push_back(st[k][1]);
    }
}
// the flipbooks' quads into the GX stream, one mesh batch a book (the bridge's effect meshes, weapon_models.cpp's marker)
void sendBooks(std::map<FlipBook*, gfx::MeshBatch>& books, u8 fx) {
    for (auto& [book, mb] : books) {
        if (mb.rgba.empty()) continue;
        if (!book->texId) book->texId = gfx::newTextureId();
        mb.tex = book->gc, mb.texW = book->w, mb.texH = book->h, mb.texId = book->texId, mb.fx = fx;
        const u32 n = gfx::meshQueue(std::move(mb));
        wr8(0xCC008000, 0x61);
        wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
    }
}

// world pass (hle_SprayParticlesDraw)
void draw() {
    std::vector<gfx::warp::Spot> warps;  // E2b: this pass's warp spots (gfx/warp.h; none = no warp pass)
    if (s_drawn.empty()) return gfx::warp::set({});
    View view;
    if (!view.read()) return gfx::warp::set({});
    const auto cam = [&](const double w[3], float out[3]) { view.to(w, out); };
    gfx::ParticleBatch batches[2];  // alpha blended, added
    for (gfx::ParticleBatch& one : batches) one.texture = 0, one.lit = 0.f;
    batches[1].additive = true;
    gfx::ParticleBatch* cur = &batches[0];
    std::map<FlipBook*, gfx::MeshBatch> books;  // textured sprites, one mesh batch a flipbook
    const auto corner = [&](const float p[3], u32 col, int cell, float u, float v) {
        gfx::ParticleBatch& b = *cur;
        for (int k = 0; k < 3; k++) b.xyz.push_back(p[k]);
        b.rgba.push_back(col);
        constexpr float kInset = 0.5f / 128.f;  // (the bridge's 128 x 128 atlas, a 4 x 4 grid of cells)
        const float u0 = float(cell % 4) * 0.25f + kInset, v0 = float(cell / 4) * 0.25f + kInset, span = 0.25f - 2.f * kInset;
        b.st.push_back(u0 + u * span);
        b.st.push_back(v0 + v * span);
    };
    const auto sprite = [&](const float c[3], float r, u32 col, int cell) {
        const float q[4][3] = {{c[0] - r, c[1] + r, c[2]}, {c[0] + r, c[1] + r, c[2]}, {c[0] + r, c[1] - r, c[2]}, {c[0] - r, c[1] - r, c[2]}};
        corner(q[0], col, cell, 0, 0), corner(q[1], col, cell, 1, 0), corner(q[2], col, cell, 1, 1), corner(q[3], col, cell, 0, 1);
    };
    // a quad from a to b (camera space), w wide, facing the camera (weather.cpp streakQuad)
    const auto streak = [&](const float a[3], const float e[3], float w, u32 head, u32 tail, int cell) {
        const float d[3] = {e[0] - a[0], e[1] - a[1], e[2] - a[2]};
        float x[3] = {d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0]};
        const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        if (xl < 1e-6f) return;
        for (float& v : x) v *= 0.5f * w / xl;
        const float p0[3] = {a[0] + x[0], a[1] + x[1], a[2] + x[2]}, p1[3] = {a[0] - x[0], a[1] - x[1], a[2] - x[2]};
        const float p2[3] = {e[0] - x[0], e[1] - x[1], e[2] - x[2]}, p3[3] = {e[0] + x[0], e[1] + x[1], e[2] + x[2]};
        corner(p0, head, cell, 0, 0), corner(p1, head, cell, 1, 0), corner(p2, tail, cell, 1, 1), corner(p3, tail, cell, 0, 1);
    };
    for (const Drawn& d : s_drawn) {
        const Layer& l = *d.l;
        if (l.type == Layer::Type::Flash) continue;
        cur = &batches[l.additive ? 1 : 0];
        const double f = std::clamp(d.age / d.life, 0.0, 1.0);
        const auto mix = [&](double a, double z) { return a + (z - a) * f; };
        if (l.type == Layer::Type::Warp) {
            gfx::warp::Spot w;
            cam(d.pos, w.pos);
            w.radius = float(mix(l.radius, l.endRadius) * d.scale);
            w.strength = float(mix(l.strength, l.endStrength));
            w.shape = l.shape;
            if (w.pos[2] < -1.f && w.radius > 0.f && w.strength != 0.f) warps.push_back(w);
            continue;
        }
        const float size = float(mix(l.size, l.endSize) * d.scale);
        const float alpha = float(mix(l.alpha, l.endAlpha));
        u8 rgb[3];
        double now[3];
        colourAt(l, d.tint, f, now);
        for (int k = 0; k < 3; k++) rgb[k] = u8(std::clamp(std::lround(now[k]), 0L, 255L));
        const u32 col = (u32(rgb[0]) << 24) | (u32(rgb[1]) << 16) | (u32(rgb[2]) << 8) | u32(std::clamp(alpha, 0.f, 255.f));
        if (alpha < 0.5f || size <= 0) continue;
        float c[3];
        if (l.type == Layer::Type::Streaks) {
            // in from r0, faster and faster (all the way in at the end of its life); Outward: out to r0, fast then slowing
            // (sparks), the tail behind it nearer the spot
            const double tf = std::max(0.0, f - l.length);
            const double head = l.outward ? d.r0 * (1.0 - (1.0 - f) * (1.0 - f)) : d.r0 * (1.0 - f * f);
            const double tail = l.outward ? d.r0 * (1.0 - (1.0 - tf) * (1.0 - tf)) : d.r0 * (1.0 - tf * tf);
            double wh[3], wt[3];
            const double tailAt = l.outward ? std::min(tail, head - 1e-3) : std::max(tail, head + 1e-3);
            for (int k = 0; k < 3; k++) wh[k] = d.pos[k] + d.dir[k] * head, wt[k] = d.pos[k] + d.dir[k] * tailAt;
            float ch[3], ct[3];
            cam(wh, ch), cam(wt, ct);
            if (ch[2] > -1.f || ct[2] > -1.f) continue;  // (behind the camera: it looks down -z)
            streak(ch, ct, size, col, col & 0xFFFFFF00u, l.cell);
            continue;
        }
        const double fr = l.easeOut ? 1.0 - (1.0 - f) * (1.0 - f) : f;  // (Radius .. EndRadius)
        const double radiusNow = l.radius + (l.endRadius - l.radius) * fr;
        if (l.type == Layer::Type::Ring && l.flat) {  // (before the centre test: the camera may be inside it)
            const float r = float(radiusNow * d.scale);
            const int n = std::max(3, l.count);
            const double* nn = d.dir;
            const double ref[3] = {std::fabs(nn[1]) < 0.9 ? 0.0 : 1.0, std::fabs(nn[1]) < 0.9 ? 1.0 : 0.0, 0.0};
            double u[3] = {ref[1] * nn[2] - ref[2] * nn[1], ref[2] * nn[0] - ref[0] * nn[2], ref[0] * nn[1] - ref[1] * nn[0]};
            const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
            if (ul < 1e-9) continue;
            for (double& v : u) v /= ul;
            const double w[3] = {nn[1] * u[2] - nn[2] * u[1], nn[2] * u[0] - nn[0] * u[2], nn[0] * u[1] - nn[1] * u[0]};
            for (int i = 0; i < n; i++) {
                const double a = 6.283185307 * double(i) / double(n), ca = std::cos(a) * r, sa = std::sin(a) * r;
                const double at[3] = {d.pos[0] + u[0] * ca + w[0] * sa, d.pos[1] + u[1] * ca + w[1] * sa, d.pos[2] + u[2] * ca + w[2] * sa};
                float q[3];
                cam(at, q);
                if (q[2] < -1.f) sprite(q, size, col, l.cell);
            }
            continue;
        }
        cam(d.pos, c);
        if (c[2] > -1.f) continue;
        if (l.type == Layer::Type::Sprite) {
            FlipBook* book = d.texture ? flipBook(*d.texture, l.frames, l.columns) : nullptr;
            const int ready = book ? book->state.load() : 2;
            if (ready == 0 && book->own) continue;  // (being read: a few frames at most)
            if (ready != 1) {
                sprite(c, size, col, l.cell);
                continue;
            }
            u32 tc = col;
            if (d.pick >= 0) {  // (ColourPick random: one step of 16, its colour and alpha all its life)
                const double t = d.pick / 15.0;
                u32 v = 0;
                for (int k = 0; k < 3; k++) v = (v << 8) | u32(std::clamp(std::lround(l.rgb[k] + (l.endRgb[k] - l.rgb[k]) * t), 0L, 255L));
                tc = (v << 8) | u32(std::clamp(std::lround(l.alpha + (l.endAlpha - l.alpha) * t), 0L, 255L));
            }
            // RS 7F57BD7C: big on screen, it fades (half-size / depth x the projection, 0.5 .. 1.5; the projection's
            // scale taken as 1.3 here, a guess for the game's ~75 deg view)
            const float ratio = size * 1.3f / -c[2];
            if (ratio >= 1.5f) continue;
            if (ratio > 0.5f) tc = (tc & 0xFFFFFF00u) | u32(float(tc & 0xFF) * (1.5f - ratio));
            if ((tc & 0xFF) == 0) continue;
            const double at = l.frameEase == 1 ? f : 1.0 - std::pow(1.0 - f, l.frameEase);
            const int fi = std::clamp(int(at * book->frames), 0, book->frames - 1);  // (RS: int(frame), 0 .. frames - 1)
            if (l.align) {  // (its top toward Out as the camera sees it, its root on the spot)
                const double tip[3] = {d.pos[0] + d.dir[0], d.pos[1] + d.dir[1], d.pos[2] + d.dir[2]};
                float o[3];
                cam(tip, o);
                float ux = o[0] - c[0], uy = o[1] - c[1];
                const float seen = std::min(std::sqrt(ux * ux + uy * uy), 1.f);
                if (seen < 1e-3f) ux = 0.f, uy = 1.f;
                else ux /= seen, uy /= seen;
                // (Flat: it lies on the hull instead, seen from the side it is squeezed)
                const float tall = l.flat ? std::max(0.35f, std::sqrt(1.f - seen * seen)) : std::max(seen, 0.6f), lean = float(d.angle), cl = std::cos(lean), sl = std::sin(lean);
                const float vx = ux * cl - uy * sl, vy = ux * sl + uy * cl;
                // nearer the camera by half its size, and as much smaller: looks the same, but the hull doesn't cut it
                const float up = l.flat ? 0.f : size * tall * float(l.root) * seen, k = 1.f - std::min(0.5f, 0.5f * size / -c[2]);
                const float at0[3] = {(c[0] + vx * up) * k, (c[1] + vy * up) * k, c[2] * k};
                bookQuad(books[book], *book, fi, at0, size * k, vy, -vx, d.flip, tc, tall);
                continue;
            }
            bookQuad(books[book], *book, fi, c, size, float(std::cos(d.angle)), float(std::sin(d.angle)), d.flip, tc);
            continue;
        }
        // ring: Count sprites on a circle round the spot, facing the camera (round on screen wherever it is seen from)
        const float r = float(radiusNow * d.scale);
        const int n = std::max(3, l.count);
        for (int i = 0; i < n; i++) {
            const float a = 6.2831853f * float(i) / float(n);
            const float q[3] = {c[0] + r * std::cos(a), c[1] + r * std::sin(a), c[2]};
            sprite(q, size, col, l.cell);
        }
    }
    gfx::warp::set(std::move(warps));
    const auto send = [](gfx::ParticleBatch& b) {
        if (b.rgba.empty()) return;
        const u32 n = gfx::particleQueue(std::move(b));
        wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
        wr32(0xCC008000, 0x7E000000u | gfx::kParticleMagic | n);
    };
    send(batches[0]);
    sendBooks(books, 1);
    send(batches[1]);  // (what is added goes on top of the textured sprites: sparks and glows over a blast's smoke)
}

// The game's explosion fireballs (every ship's death, the probe droids', the bolts' puffs...): sprites of one pool, 52
// bytes each, that all play the same 39 pictures (pack file "explo"). Sprite: +0 position, +0xC half size, +0x14 its
// frame (0 .. 39, under 0: not showing yet), +0x18 / +0x1C sin / cos of its random turn, kept all its life.
namespace {
constexpr gaddr::GameAddr kExplosionList{0x7FDF2B9Cu}, kExplosionSprites{0x7FDF2BA0u};  // live index list, sprite array
constexpr u32 kExplosionBytes = 52, kExplosionFrames = 39;
ExplosionLooks s_looks;
// which look this sprite has (0 .. textures - 1; -1 the game's own): from the bits of its random turn, so it needs no
// memory of its own and stays the same in every view and after a savestate
int explosionLook(u32 sprite, bool& flip) {
    if (s_looks.textures.empty()) return -1;
    u32 h = peekGuest32(sprite + 0x18) * 0x9E3779B1u ^ peekGuest32(sprite + 0x1C) * 0x85EBCA77u;
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du, h = (h ^ (h >> 12)) * 0x297A2D39u, h ^= h >> 15;
    flip = h & 1;
    if (double((h >> 1) & 0xFFF) < s_looks.original * 4096.0) return -1;
    return int((h >> 13) % u32(s_looks.textures.size()));
}
// its flipbook, once it is read (until then, and when its file can't be used, the game's own pictures play)
FlipBook* explosionBook(u32 sprite, bool& flip) {
    const int look = explosionLook(sprite, flip);
    if (look < 0) return nullptr;
    FlipBook* book = flipBook(s_looks.textures[size_t(look)], s_looks.frames, s_looks.columns);
    return book->state.load() == 1 ? book : nullptr;
}
}  // namespace

std::string setExplosionLooks(const ExplosionLooks& looks) {
    for (const std::string& t : looks.textures)
        if (!s_textures.count(t)) return "no picture objects\\textures\\" + t + ".png";
    s_looks = looks;
    for (const std::string& t : s_looks.textures) flipBook(t, s_looks.frames, s_looks.columns);  // (read now, not at the first bang)
    return "";
}

bool explosionIsOurs(u32 sprite) {
    bool flip;
    return explosionBook(sprite, flip) != nullptr;
}

void drawExplosions() {
    if (s_looks.textures.empty()) return;
    View view;
    const u32 list = peekGuest32(kExplosionList), sprites = peekGuest32(kExplosionSprites);
    if (!guestPtr(list) || !guestPtr(sprites) || !view.read()) return;
    const u32 links = peekGuest32(list);  // (4 bytes a slot, the next live one's index at +2; the first one's at list +4)
    if (!guestPtr(links)) return;
    std::map<FlipBook*, gfx::MeshBatch> books;
    u32 i = peekGuest32(list + 4) >> 16;
    for (int guard = 0; i != 0xFFFF && guard < 32768; guard++, i = peekGuest32(links + i * 4) & 0xFFFF) {
        const u32 s = sprites + i * kExplosionBytes;
        const float frame = bflt(peekGuest32(s + 0x14)), size = bflt(peekGuest32(s + 0xC));
        if (!(frame >= 0.f && frame < float(kExplosionFrames)) || !(size > 0.f)) continue;
        bool flip;
        FlipBook* book = explosionBook(s, flip);
        if (!book) continue;
        const double pos[3] = {bflt(peekGuest32(s)), bflt(peekGuest32(s + 4)), bflt(peekGuest32(s + 8))};
        if (!finitePos(pos)) continue;
        float c[3];
        view.to(pos, c);
        if (c[2] > -1.f) continue;
        // as the game: added on, one frame fading into the next
        const float at = frame / float(kExplosionFrames) * float(book->frames);
        const int f0 = std::min(int(at), book->frames - 1);
        const u32 a1 = u32((at - float(f0)) * 255.f + 0.5f);
        const float sn = bflt(peekGuest32(s + 0x18)), cs = bflt(peekGuest32(s + 0x1C));
        gfx::MeshBatch& mb = books[book];
        if (a1 < 255) bookQuad(mb, *book, f0, c, size, cs, sn, flip, 0xFFFFFF00u | (255 - a1));
        if (a1 > 0 && f0 + 1 < book->frames) bookQuad(mb, *book, f0 + 1, c, size, cs, sn, flip, 0xFFFFFF00u | a1);
    }
    sendBooks(books, 2);
}

void puffNow(Ctx& c, const double pos[3], double size, bool sound, int kind) {
    if (!finitePos(pos)) return;
    Scratch g(c);
    if (sound) g.call(gfn::ExplosionSmallSound, {g.vec(pos), u32(kind), 0}, {size, 0.0, 1.0});
    else g.call(gfn::ExplosionSmall, {g.vec(pos), u32(kind)}, {size});
}

bool sparkNow(Ctx& c, const double pos[3], const double dir[3], double scale) {
    if (!finitePos(pos)) return true;
    Scratch g(c);
    // the matrix's up (the axis the game turns to the surface normal for a ground hit) = back along dir
    const double up[3] = {-dir[0], -dir[1], -dir[2]};
    return g.call(gfn::HitEffect, {g.matrix(pos, up), 0xFFFFFFFFu}, {kSpark[0], kSpark[1], kSpark[2] * scale, kSpark[3], kSpark[4]}) !=
           0xFFFFFFFFu;
}
}  // namespace rt::effects
