// The environment of a custom level: the fog, the sky tint and the light filter (environment.h).
#include "environment.h"

#include "custom_mission.h"
#include "game_addrs.h"
#include "gfx/fog_volume.h"
#include "gfx/gx_bridge.h"
#include "runtime.h"
#include "sky.h"
#include "game_sky.h"
#include "skybox_files.h"
#include "weather.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace rt::env {
namespace {

constexpr int kRecords = 4;            // fog records per level (one per part)
constexpr double kFarAway = 200000.0;  // fading the fog in / out: it starts or ends out here
constexpr double kMaxDistance = 200000.0;

u32 entryOf(int level) { return gaddr::kRenderTable + u32(level) * 128u; }
u32 recordOf(int level, int part) { return entryOf(level) + 0x10u + u32(part) * 16u; }

Fog readRecord(u32 a) {
    Fog f;
    const u32 type = rd32(a);
    f.on = type != 0;
    f.type = type != 0 ? int(type) : 4;
    f.r = u8(rd8(a + 4)), f.g = u8(rd8(a + 5)), f.b = u8(rd8(a + 6));
    f.start = bflt(rd32(a + 8));
    f.finish = bflt(rd32(a + 12));
    return f;
}
void writeRecord(u32 a, const Fog& f) {
    wr32(a, f.on ? u32(f.type) : 0u);
    wr8(a + 4, f.r), wr8(a + 5, f.g), wr8(a + 6, f.b), wr8(a + 7, 0xFF);
    wr32(a + 8, fbits(float(f.start)));
    wr32(a + 12, fbits(float(f.finish)));
}

bool sameFog(const Fog& a, const Fog& b) {
    if (a.on != b.on) return false;
    if (!a.on) return true;
    return a.type == b.type && a.r == b.r && a.g == b.g && a.b == b.b && std::fabs(a.start - b.start) < 0.5 &&
           std::fabs(a.finish - b.finish) < 0.5;
}

// The state (game thread)
bool s_active = false;
int s_host = -1;
u8 s_saved[kRecords * 16] = {};  // the host's own fog records, put back at the end
Fog s_level;                     // the host's own fog (the part the level started in)
Fog s_from, s_to;                // a fade: from -> to
Fog s_shown;                     // the fog shown in the last frame()
using Clock = std::chrono::steady_clock;

struct Fade {
    double seconds = 0;
    Clock::time_point start;
    void begin(double s) { seconds = std::clamp(s, 0.0, 600.0), start = Clock::now(); }
    // where the fade is now (0..1 done)
    double done() const {
        if (seconds <= 0) return 1.0;
        return std::clamp(std::chrono::duration<double>(Clock::now() - start).count() / seconds, 0.0, 1.0);
    }
};
Fade s_fogFade;
SkyTint s_tintFrom, s_tintTo;  // the sky tint: a fade from -> to
Fade s_tintFade;
Light s_lightFrom, s_lightTo;  // the light filter: a fade from -> to
Fade s_lightFade;
bool s_lightSent = false;
Horizon s_horFrom, s_horTo;    // the horizon blend: a fade from -> to
bool s_heatShimmer = false;    // the Tatooine sky's heat shimmer (sky.cpp; off in custom levels unless asked for)
Fade s_horFade;      // a filter other than the map's own was sent to the bridge

// The sun position (2026-12-10). The game rebuilds the level's light directions every frame:
// SceneLightsSetup? 7FD29D58 -> LevelLightDirs? 7FC07E54 (X / Y angles from table 0x7FDB8D40 by level and part ->
// world directions at 0x7FDE9828, 12 bytes each; returns how many) -> LightListAddDirectional? 7FD2EBE4 ->
// LightsToView? 7FD2DD94 -> the sun records (kSunPtr). sunLevelLights() turns those directions right after they
// are built (hooks.txt wrap of 7FC07E54), all by the one rotation that takes the first to the asked direction, so
// twin suns and fill lights keep their places round it. The table itself is never written: nothing to put back.
constexpr gaddr::GameAddr kSunPtr{0x800961A0u};      // (r13 - 0x4C00) the sun record in use: +0x10 its world direction
constexpr gaddr::GameAddr kSunDirty{0x80096190u};    // (r13 - 0x4C10) LightsFrameUpdate? 7FD2D7BC re-reads the sun while set
constexpr gaddr::GameAddr kLevelLightDirs{0x7FDE9828u};
SunPosition s_sunPos;
struct SunSeen {
    bool have = false;
    float own[3] = {}, wrote[3] = {};
};
SunSeen s_sunSeen[4];  // (a direction left as it was last frame is the one we wrote: its own is kept)
float rdF(u32 a) { return bflt(rd32(a)); }
// towards the sun from a direction (as terrain.cpp reads a record's +0x10: the one above the ground)
bool towardsOf(const float d[3], double out[3]) {
    const double l = std::sqrt(double(d[0]) * d[0] + double(d[1]) * d[1] + double(d[2]) * d[2]);
    if (!std::isfinite(l) || l < 1e-6) return false;
    const double s = d[1] < 0 ? -1.0 : 1.0;
    for (int i = 0; i < 3; i++) out[i] = s * d[i] / l;
    return true;
}
// the rotation taking unit a to unit b (row-major 3x3)
void rotationBetween(const double a[3], const double b[3], double m[9]) {
    const double v[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const double c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (c < -0.99999) {  // (opposite: half a turn round any axis across a)
        double ax[3] = {0, 1, 0};
        if (std::fabs(a[1]) > 0.9) ax[0] = 1, ax[1] = 0;
        double k[3] = {a[1] * ax[2] - a[2] * ax[1], a[2] * ax[0] - a[0] * ax[2], a[0] * ax[1] - a[1] * ax[0]};
        const double kl = std::sqrt(k[0] * k[0] + k[1] * k[1] + k[2] * k[2]);
        for (double& x : k) x /= kl;
        for (int r = 0; r < 3; r++)
            for (int q = 0; q < 3; q++) m[r * 3 + q] = 2 * k[r] * k[q] - (r == q ? 1 : 0);
        return;
    }
    const double f = 1.0 / (1.0 + c);
    const double vx[9] = {0, -v[2], v[1], v[2], 0, -v[0], -v[1], v[0], 0};
    for (int r = 0; r < 3; r++)
        for (int q = 0; q < 3; q++) {
            double vv = 0;
            for (int t = 0; t < 3; t++) vv += vx[r * 3 + t] * vx[t * 3 + q];
            m[r * 3 + q] = (r == q ? 1 : 0) + vx[r * 3 + q] + vv * f;
        }
}

Light lightAt(double t) {
    const Light &a = s_lightFrom, &b = s_lightTo;
    const auto m = [t](double x, double y) { return x + (y - x) * t; };
    const auto mc = [&](u8 x, u8 y) { return u8(std::lround(m(x, y))); };
    Light l;
    l.sunR = mc(a.sunR, b.sunR), l.sunG = mc(a.sunG, b.sunG), l.sunB = mc(a.sunB, b.sunB);
    l.ambR = mc(a.ambR, b.ambR), l.ambG = mc(a.ambG, b.ambG), l.ambB = mc(a.ambB, b.ambB);
    l.sun = m(a.sun, b.sun), l.ambient = m(a.ambient, b.ambient);
    return l;
}
bool sameLight(const Light& a, const Light& b) {
    return a.sunR == b.sunR && a.sunG == b.sunG && a.sunB == b.sunB && a.ambR == b.ambR && a.ambG == b.ambG &&
           a.ambB == b.ambB && std::fabs(a.sun - b.sun) < 0.005 && std::fabs(a.ambient - b.ambient) < 0.005;
}
// How far the camera is into the space zone: 0 under the cloud layer's base .. 1 at its top (3000 without a layer,
// as terrain.cpp's orbit look). The light filter (night, dusk) fades out on the way up: space keeps the map's own
// light, so ships up there aren't black (2026-12-04). The view ModelDraw uses ([0x7FDE9AD0 + 0x3418] + 0x74)
double spaceShare() {
    const u32 view = rd32(GA(0x7FDE9AD0u) + 0x3418u);
    if ((view & 3) || view < 0x7E000000u || view >= kGuestRamEnd) return 0;
    float m[12];
    for (int i = 0; i < 12; i++) m[i] = bflt(rd32(view + 0x74 + 4 * i));
    const double eyeY = -(double(m[1]) * m[3] + double(m[5]) * m[7] + double(m[9]) * m[11]);
    if (!std::isfinite(eyeY)) return 0;
    const weather::Clouds cl = weather::clouds();
    const double base = cl.top > cl.base ? cl.base : 3000.0, top = cl.top > cl.base ? cl.top : 3000.0;
    const double t = std::clamp((eyeY - (base - (top - base < 200 ? 200 : 0))) / std::max(top - base, 200.0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}
Light mixLight(const Light& a, const Light& b, double t) {
    const auto m = [t](double x, double y) { return x + (y - x) * t; };
    const auto mc = [&](u8 x, u8 y) { return u8(std::lround(m(x, y))); };
    Light l;
    l.sunR = mc(a.sunR, b.sunR), l.sunG = mc(a.sunG, b.sunG), l.sunB = mc(a.sunB, b.sunB);
    l.ambR = mc(a.ambR, b.ambR), l.ambG = mc(a.ambG, b.ambG), l.ambB = mc(a.ambB, b.ambB);
    l.sun = m(a.sun, b.sun), l.ambient = m(a.ambient, b.ambient);
    return l;
}

// the filter per channel (1 = the map's own)
void lightRgb(const Light& l, float sun[3], float amb[3]) {
    const u8 s[3] = {l.sunR, l.sunG, l.sunB}, a[3] = {l.ambR, l.ambG, l.ambB};
    for (int c = 0; c < 3; c++) sun[c] = float(s[c] / 255.0 * l.sun), amb[c] = float(a[c] / 255.0 * l.ambient);
}
// to the bridge, in order with the game's commands (as sky.cpp's tint markers)
void sendLight(const Light& l) {
    float sun[3], amb[3];
    lightRgb(l, sun, amb);
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kLightMagic | gfx::lightQueue(sun, amb));
}

// The fog shown at fade point t. Turning fog on or off fades its distances from / to far away.
Fog blend(const Fog& a0, const Fog& b0, double t) {
    if (t >= 1.0) return b0;
    Fog a = a0, b = b0;
    if (!a.on && !b.on) return b;
    if (!a.on) a = b, a.on = true, a.start = kFarAway, a.finish = kFarAway;
    if (!b.on) b = a, b.start = kFarAway, b.finish = kFarAway;
    Fog f = b;
    f.on = true;
    const auto mix = [t](double x, double y) { return x + (y - x) * t; };
    const auto mixc = [&](u8 x, u8 y) { return u8(std::lround(mix(x, y))); };
    f.r = mixc(a.r, b.r), f.g = mixc(a.g, b.g), f.b = mixc(a.b, b.b);
    f.start = mix(a.start, b.start);
    f.finish = mix(a.finish, b.finish);
    return f;
}

// The tint at fade point t, its colour resolved (the fog's when it follows the fog)
SkyTint tintAt(double t, const Fog& fogNow) {
    const auto colourOf = [&](const SkyTint& x, double c[3]) {
        c[0] = x.followFog ? fogNow.r : x.r, c[1] = x.followFog ? fogNow.g : x.g, c[2] = x.followFog ? fogNow.b : x.b;
    };
    double a[3], b[3];
    colourOf(s_tintFrom, a);
    colourOf(s_tintTo, b);
    // (a tint fading in from none takes its colour from where it is going)
    if (s_tintFrom.amount <= 0) a[0] = b[0], a[1] = b[1], a[2] = b[2];
    if (s_tintTo.amount <= 0) b[0] = a[0], b[1] = a[1], b[2] = a[2];
    SkyTint out;
    out.followFog = false;
    out.amount = s_tintFrom.amount + (s_tintTo.amount - s_tintFrom.amount) * t;
    out.r = u8(std::lround(a[0] + (b[0] - a[0]) * t));
    out.g = u8(std::lround(a[1] + (b[1] - a[1]) * t));
    out.b = u8(std::lround(a[2] + (b[2] - a[2]) * t));
    return out;
}

// Heavy rain / snow (d = weather::visibility(), 0 - ~0.85): the fog comes in closer and turns the weather's grey
// (rain: to 20 % of its distance; snow: to kBlizzardFar at full, a white-out).
// No fog at all: one comes in from far away.
constexpr double kBlizzardFar = 1800.0;  // the fog's far end in full snow (world units)
Fog weatherFog(Fog f, double d) {
    if (d <= 0) return f;
    if (!f.on) f.on = true, f.type = 4, f.start = kFarAway * 0.1, f.finish = kFarAway, f.r = f.g = f.b = 128;
    const bool snow = weather::precip().type == 2;
    double g = 0.5 * d;
    if (snow) {  // a blizzard at full: the view closes in to kBlizzardFar and goes snow-white (d / 0.85: 0 - 1)
        const double t = std::clamp(d / 0.85, 0.0, 1.0);
        f.start += (0.0 - f.start) * t;
        f.finish = std::min(f.finish, f.finish + (kBlizzardFar - f.finish) * t);
        g = 0.85 * t;
    } else {
        const double k = 1.0 - 0.8 * d;
        f.start *= k, f.finish *= k;
    }
    const double to[3] = {snow ? 222.0 : 106.0, snow ? 226.0 : 112.0, snow ? 232.0 : 120.0};
    const auto mix = [&](u8 c, double t) { return u8(std::lround(c + (t - c) * g)); };
    f.r = mix(f.r, to[0]), f.g = mix(f.g, to[1]), f.b = mix(f.b, to[2]);
    return f;
}

// Inside the cloud layer (weather.h layerHaze, h 0 - 1): the fog closes in to kLayerHazeFar in the cloud colour.
Fog layerHazeFog(Fog f, double h) {
    if (h <= 0) return f;
    if (!f.on) f.on = true, f.type = 4, f.start = kFarAway * 0.1, f.finish = kFarAway, f.r = f.g = f.b = 128;
    u8 c[3];
    weather::layerHazeColour(c[0], c[1], c[2]);
    f.start += (0.0 - f.start) * h;
    f.finish += (weather::kLayerHazeFar - f.finish) * h;
    const auto mix = [&](u8 x, u8 to) { return u8(std::lround(x + (double(to) - x) * h)); };
    f.r = mix(f.r, c[0]), f.g = mix(f.g, c[1]), f.b = mix(f.b, c[2]);
    return f;
}

void writeAll(const Fog& f) {
    for (int p = 0; p < kRecords; ++p) writeRecord(recordOf(s_host, p), f);
}

void restore() {
    if (!s_active) return;
    const u32 base = recordOf(s_host, 0);
    for (int i = 0; i < kRecords * 16; ++i) wr8(base + u32(i), s_saved[i]);
    logf("env", "l%02d: the level's own fog put back", s_host);
    rt::sky::setTint(0, 0, 0, 0.f);
    s_tintFrom = s_tintTo = SkyTint{};
    if (s_lightSent) sendLight(Light{}), s_lightSent = false;  // (the map's own light)
    s_lightFrom = s_lightTo = Light{};
    rt::sky::setHorizon(0, 0, 0, 0.f, 6.f);
    s_horFrom = s_horTo = Horizon{};
    s_sunPos = SunPosition{};
    weather::levelEnd();
    fogvol::levelEnd();
    s_active = false;
    s_host = -1;
}

std::string check(const Fog& f) {
    if (f.type != 2 && f.type != 4 && f.type != 5) return "type must be \"linear\", \"exp\" or \"exp2\"";
    if (!(f.start >= 0) || f.start > kMaxDistance) return "start must be 0 - 200000";
    if (!(f.finish > f.start) || f.finish > kMaxDistance) return "finish must be more than start (up to 200000)";
    return "";
}

// level.json "fog" over a base fog (fields left out stay)
std::string fogFromJson(const nlohmann::json& j, Fog& f) {
    if (!j.is_object()) return "\"fog\" must be an object";
    if (j.contains("on") && j["on"].is_boolean()) f.on = j["on"].get<bool>();
    if (j.contains("type")) {
        if (!j["type"].is_string() || !parseType(j["type"].get<std::string>(), f.type)) return "fog \"type\" must be \"linear\", \"exp\" or \"exp2\"";
    }
    for (const char* k : {"colour", "color"})
        if (j.contains(k)) {
            if (!j[k].is_string() || !parseColour(j[k].get<std::string>(), f.r, f.g, f.b)) return "fog \"colour\" must be like \"#8aaaba\"";
        }
    if (j.contains("start") && j["start"].is_number()) f.start = j["start"].get<double>();
    if (j.contains("finish") && j["finish"].is_number()) f.finish = j["finish"].get<double>();
    return check(f);
}

// level.json "sky_tint"
std::string tintFromJson(const nlohmann::json& j, SkyTint& t) {
    if (!j.is_object()) return "\"sky_tint\" must be an object";
    if (j.contains("amount")) {
        if (!j["amount"].is_number()) return "sky_tint \"amount\" must be a number 0 - 1";
        t.amount = std::clamp(j["amount"].get<double>(), 0.0, 1.0);
    }
    for (const char* k : {"colour", "color"})
        if (j.contains(k)) {
            const std::string c = j[k].is_string() ? j[k].get<std::string>() : "";
            if (c == "fog") t.followFog = true;
            else if (parseColour(c, t.r, t.g, t.b)) t.followFog = false;
            else return "sky_tint \"colour\" must be \"fog\" or like \"#0f1216\"";
        }
    return "";
}

bool sameHorizon(const Horizon& a, const Horizon& b) {
    return std::fabs(a.amount - b.amount) < 0.005 && std::fabs(a.height - b.height) < 0.05 && a.followFog == b.followFog &&
           (a.followFog || (a.r == b.r && a.g == b.g && a.b == b.b));
}

// level.json "horizon"
std::string horizonFromJson(const nlohmann::json& j, Horizon& h) {
    if (!j.is_object()) return "\"horizon\" must be an object";
    if (j.contains("amount") && j["amount"].is_number()) h.amount = std::clamp(j["amount"].get<double>(), 0.0, 1.0);
    if (j.contains("height") && j["height"].is_number()) h.height = std::clamp(j["height"].get<double>(), 0.5, 60.0);
    for (const char* k : {"colour", "color"})
        if (j.contains(k)) {
            const std::string c = j[k].is_string() ? j[k].get<std::string>() : "";
            if (c == "fog") h.followFog = true;
            else if (parseColour(c, h.r, h.g, h.b)) h.followFog = false;
            else return "horizon \"colour\" must be \"fog\" or like \"#8aaaba\"";
        }
    return "";
}

// level.json "light"
std::string lightFromJson(const nlohmann::json& j, Light& l) {
    if (!j.is_object()) return "\"light\" must be an object";
    const auto colour = [&](const char* k, u8& r, u8& g, u8& b) -> bool {
        if (!j.contains(k)) return true;
        return j[k].is_string() && parseColour(j[k].get<std::string>(), r, g, b);
    };
    if (!colour("sun", l.sunR, l.sunG, l.sunB)) return "light \"sun\" must be like \"#ffe0b0\"";
    if (!colour("ambient", l.ambR, l.ambG, l.ambB)) return "light \"ambient\" must be like \"#a0b0ff\"";
    if (j.contains("sun_brightness") && j["sun_brightness"].is_number()) l.sun = std::clamp(j["sun_brightness"].get<double>(), 0.0, 3.0);
    if (j.contains("ambient_brightness") && j["ambient_brightness"].is_number())
        l.ambient = std::clamp(j["ambient_brightness"].get<double>(), 0.0, 3.0);
    return "";
}

}  // namespace

bool parseColour(const std::string& in, u8& r, u8& g, u8& b) {
    std::string s = in;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6) return false;
    unsigned v = 0;
    for (char ch : s) {
        v <<= 4;
        if (ch >= '0' && ch <= '9') v |= unsigned(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v |= unsigned(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v |= unsigned(ch - 'A' + 10);
        else return false;
    }
    r = u8(v >> 16), g = u8(v >> 8), b = u8(v);
    return true;
}
std::string colourText(u8 r, u8 g, u8 b) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", r, g, b);
    return buf;
}
bool parseType(const std::string& s, int& type) {
    if (s == "linear") return type = 2, true;
    if (s == "exp") return type = 4, true;
    if (s == "exp2") return type = 5, true;
    return false;
}
const char* typeText(int type) { return type == 2 ? "linear" : type == 5 ? "exp2" : "exp"; }

void levelStart(const nlohmann::json& env, int host) {
    restore();  // (a level that never ended: its host's fog back first)
    if (host < 0 || host > 25) return;
    s_host = host;
    const u32 base = recordOf(host, 0);
    for (int i = 0; i < kRecords * 16; ++i) s_saved[i] = u8(rd8(base + u32(i)));
    int part = int(rd32(gaddr::kCurrentPart));
    if (part < 0 || part >= kRecords) part = 0;
    s_level = readRecord(recordOf(host, part));
    s_active = true;
    s_heatShimmer = env.is_object() && env.contains("heat_shimmer") && env["heat_shimmer"].is_boolean() &&
                    env["heat_shimmer"].get<bool>();
    Fog f = s_level;
    if (env.is_object() && env.contains("fog")) {
        const std::string why = fogFromJson(env["fog"], f);
        if (!why.empty()) {
            logf("env", "level.json env.fog: %s (the level's own fog is used)", why.c_str());
            f = s_level;
        }
    }
    s_from = s_to = f;
    s_fogFade = Fade{};
    SkyTint t;
    if (env.is_object() && env.contains("sky_tint")) {
        const std::string why = tintFromJson(env["sky_tint"], t);
        if (!why.empty()) logf("env", "level.json env.sky_tint: %s (no tint)", why.c_str()), t = SkyTint{};
    }
    s_tintFrom = s_tintTo = t;
    s_tintFade = Fade{};
    Light l;
    if (env.is_object() && env.contains("light")) {
        const std::string why = lightFromJson(env["light"], l);
        if (!why.empty()) logf("env", "level.json env.light: %s (the map's own light)", why.c_str()), l = Light{};
    }
    s_lightFrom = s_lightTo = l;
    s_lightFade = Fade{};
    Horizon h;
    if (env.is_object() && env.contains("horizon")) {
        const std::string why = horizonFromJson(env["horizon"], h);
        if (!why.empty()) logf("env", "level.json env.horizon: %s (the default blend)", why.c_str()), h = Horizon{};
    }
    s_horFrom = s_horTo = h;
    s_horFade = Fade{};
    s_sunPos = SunPosition{};
    for (SunSeen& e : s_sunSeen) e = SunSeen{};
    if (env.is_object() && env.contains("sun_position") && env["sun_position"].is_object()) {
        const auto& sp = env["sun_position"];
        s_sunPos.moved = true;
        if (sp.contains("angle") && sp["angle"].is_number()) s_sunPos.angle = std::clamp(sp["angle"].get<double>(), -180.0, 180.0);
        if (sp.contains("height") && sp["height"].is_number()) s_sunPos.height = std::clamp(sp["height"].get<double>(), -90.0, 90.0);
    }
    weather::levelStart(env);
    fogvol::levelStart(env);
    s_shown = f;
    writeAll(f);
    logf("env", "l%02d part %d: own fog %s %s %.0f-%.0f; the custom level's: %s %s %.0f-%.0f", host, part,
         s_level.on ? typeText(s_level.type) : "off", colourText(s_level.r, s_level.g, s_level.b).c_str(), s_level.start, s_level.finish,
         f.on ? typeText(f.type) : "off", colourText(f.r, f.g, f.b).c_str(), f.start, f.finish);
}

void levelEnd() { restore(); }

void frame() {
    if (!s_active) return;
    if (cmission::gameLevel() != s_host) return restore();  // (left the host some other way)
    const double d = weather::visibility();  // rain / snow: a shorter, greyer, dimmer view (only what is shown, not saved)
    const double haze = weather::layerHaze();  // (inside the cloud layer: only what is shown, not saved)
    const Fog f = layerHazeFog(weatherFog(blend(s_from, s_to, s_fogFade.done()), d), haze);
    s_shown = f;
    if (fogvol::takesOver()) {  // the volumetric fog draws it (gfx/fog_volume.h): the game's own fog off
        Fog off = f;
        off.on = false;
        writeAll(off);
    } else {
        writeAll(f);
    }
    SkyTint t = tintAt(s_tintFade.done(), f);
    const double over = weather::precip().type == 2 ? 0.95 * std::clamp(d / 0.85, 0.0, 1.0) : 0.6 * d;
    if (d > 0 && t.amount < over) {  // the sky greys over too (toward the fog; snow: white)
        if (t.amount <= 0) t.r = f.r, t.g = f.g, t.b = f.b;
        t.amount = over;
    }
    if (haze > 0 && t.amount < 0.9 * haze) {  // (in the cloud layer the sky goes to the cloud colour too)
        weather::layerHazeColour(t.r, t.g, t.b);
        t.amount = 0.9 * haze;
    }
    rt::sky::setTint(t.r, t.g, t.b, float(t.amount));
    // the light filter: sent every frame while it is not the map's own (the bridge skips a repeat; a save state load
    // puts the bridge back to the game's own light)
    {  // the horizon blend (colour: the fog's as it fades, or its own)
        const double t = s_horFade.done();
        const Horizon &a = s_horFrom, &b = s_horTo;
        const auto c = [&](const Horizon& h, int i) { return double(h.followFog ? (i == 0 ? f.r : i == 1 ? f.g : f.b) : (i == 0 ? h.r : i == 1 ? h.g : h.b)); };
        const auto ch = [&](int i) { return u8(std::lround(c(a, i) + (c(b, i) - c(a, i)) * t)); };
        rt::sky::setHorizon(ch(0), ch(1), ch(2), float(a.amount + (b.amount - a.amount) * t), float(a.height + (b.height - a.height) * t));
    }
    weather::setFogColour(f.r, f.g, f.b);
    Light l = lightAt(s_lightFade.done());
    if (d > 0) l.sun *= 1.0 - (weather::precip().type == 2 ? 0.2 : 0.4) * d, l.ambient *= 1.0 - 0.1 * d;
    if (const double k = spaceShare(); k > 0) l = mixLight(l, Light{}, k);  // (space: the map's own light)
    {
        float sun[3], amb[3];
        lightRgb(l, sun, amb);
        weather::setLight(sun, amb);  // (rain, snow and clouds lit the same way)
    }
    if (!sameLight(l, Light{})) sendLight(l), s_lightSent = true;
    else if (s_lightSent) sendLight(Light{}), s_lightSent = false;
}

bool active() { return s_active; }
bool heatShimmer() { return s_heatShimmer; }
void setHeatShimmer(bool on) { s_heatShimmer = on; }
Fog fog() { return s_to; }
Fog levelFog() { return s_level; }
Fog shownFog() { return s_shown; }

std::string setFog(const Fog& f, double seconds) {
    if (!s_active) return "no custom level is running";
    if (f.on) {
        const std::string why = check(f);
        if (!why.empty()) return why;
    }
    s_from = blend(s_from, s_to, s_fogFade.done());  // (from wherever a fade has got to)
    s_to = f;
    s_fogFade.begin(seconds);
    return "";
}

SkyTint skyTint() { return s_tintTo; }

Light light() { return s_lightTo; }

Horizon horizon() { return s_horTo; }

std::string setHorizon(const Horizon& h, double seconds) {
    if (!s_active) return "no custom level is running";
    if (!(h.amount >= 0 && h.amount <= 1)) return "amount must be 0 - 1";
    if (!(h.height >= 0.5 && h.height <= 60)) return "height must be 0.5 - 60 degrees";
    // from where it has got to (a fixed colour for the fade start, the fog's now when it followed the fog)
    const double t = s_horFade.done();
    Horizon from = s_horTo;
    from.amount = s_horFrom.amount + (s_horTo.amount - s_horFrom.amount) * t;
    from.height = s_horFrom.height + (s_horTo.height - s_horFrom.height) * t;
    s_horFrom = from;
    s_horTo = h;
    s_horFade.begin(seconds);
    return "";
}

std::string setLight(const Light& l, double seconds) {
    if (!s_active) return "no custom level is running";
    if (!(l.sun >= 0 && l.sun <= 3) || !(l.ambient >= 0 && l.ambient <= 3)) return "brightness must be 0 - 3";
    s_lightFrom = lightAt(s_lightFade.done());
    s_lightTo = l;
    s_lightFade.begin(seconds);
    return "";
}

SunPosition sunPosition() {
    if (s_sunPos.moved || !s_active) return s_sunPos;
    SunPosition p;  // the map's own, from its sun record now
    const u32 rec = rd32(kSunPtr);
    float d[3] = {0, 0, 0};
    if (s_sunSeen[0].have) {
        for (int i = 0; i < 3; i++) d[i] = s_sunSeen[0].own[i];
    } else {
        if (!((rec & 3) == 0 && rec >= 0x7E000000u && rec + 0x1C < kGuestRamEnd)) return p;
        for (int i = 0; i < 3; i++) d[i] = rdF(rec + 0x10 + 4 * i);
    }
    double t[3];
    if (!towardsOf(d, t)) return p;
    p.angle = std::atan2(t[0], t[2]) * 57.29578, p.height = std::asin(std::clamp(t[1], -1.0, 1.0)) * 57.29578;
    return p;
}

std::string setSunPosition(const SunPosition& s) {
    if (!s_active) return "no custom level is running";
    if (!(s.angle >= -180 && s.angle <= 180) || !(s.height >= -90 && s.height <= 90)) return "angle -180 - 180, height -90 - 90";
    s_sunPos = s;
    return "";
}

double sunTurn() {
    if (!s_active || !s_sunPos.moved || !s_sunSeen[0].have) return 0.0;
    double own[3];
    if (!towardsOf(s_sunSeen[0].own, own) || (std::fabs(own[0]) < 1e-6 && std::fabs(own[2]) < 1e-6)) return 0.0;
    return s_sunPos.angle * 0.017453293 - std::atan2(own[0], own[2]);
}

void sunLevelLights(u32 count) {
    if (!s_active || !s_sunPos.moved) return;
    count = std::min<u32>(count, 4);
    if (!count) return;
    for (u32 i = 0; i < count; i++) {
        SunSeen& e = s_sunSeen[i];
        float now[3];
        for (int k = 0; k < 3; k++) now[k] = rdF(kLevelLightDirs + i * 12 + 4 * k);
        if (!(e.have && now[0] == e.wrote[0] && now[1] == e.wrote[1] && now[2] == e.wrote[2])) {
            for (int k = 0; k < 3; k++) e.own[k] = now[k];
            if (!e.have) logf("env", "sun: level light %u own direction %.3f %.3f %.3f", i, now[0], now[1], now[2]);
            e.have = true;
        }
    }
    double own[3];
    if (!towardsOf(s_sunSeen[0].own, own)) return;
    const double yaw = s_sunPos.angle * 0.017453293, pitch = s_sunPos.height * 0.017453293;
    const double to[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    double m[9];
    rotationBetween(own, to, m);
    for (u32 i = 0; i < count; i++) {
        SunSeen& e = s_sunSeen[i];
        for (int r = 0; r < 3; r++) {
            e.wrote[r] = float(m[r * 3] * e.own[0] + m[r * 3 + 1] * e.own[1] + m[r * 3 + 2] * e.own[2]);
            wrf(kLevelLightDirs + i * 12 + 4 * r, e.wrote[r]);
        }
    }
    wr8(kSunDirty, 1);
}

std::string setSkyTint(const SkyTint& t, double seconds) {
    if (!s_active) return "no custom level is running";
    if (!(t.amount >= 0 && t.amount <= 1)) return "amount must be 0 - 1";
    s_tintFrom = tintAt(s_tintFade.done(), blend(s_from, s_to, s_fogFade.done()));  // (from wherever it has got to)
    s_tintTo = t;
    s_tintFade.begin(seconds);
    return "";
}

std::string reset(double seconds) { return setFog(s_level, seconds); }

bool changed() {
    return s_active && (s_heatShimmer || s_sunPos.moved || weather::changed() || !sameFog(s_to, s_level) || s_tintTo.amount > 0 || !sameLight(s_lightTo, Light{}) || !sameHorizon(s_horTo, Horizon{}));
}

nlohmann::ordered_json toJson() {
    if (!changed() && !fogvol::changed()) return nullptr;
    nlohmann::ordered_json env = nlohmann::ordered_json::object();
    if (!sameFog(s_to, s_level)) {
        nlohmann::ordered_json fog = nlohmann::ordered_json::object();
        fog["on"] = s_to.on;
        if (s_to.on) {
            fog["type"] = typeText(s_to.type);
            fog["colour"] = colourText(s_to.r, s_to.g, s_to.b);
            fog["start"] = std::round(s_to.start);
            fog["finish"] = std::round(s_to.finish);
        }
        env["fog"] = fog;
    }
    if (s_tintTo.amount > 0) {
        nlohmann::ordered_json tint = nlohmann::ordered_json::object();
        tint["amount"] = std::round(s_tintTo.amount * 100.0) / 100.0;
        tint["colour"] = s_tintTo.followFog ? std::string("fog") : colourText(s_tintTo.r, s_tintTo.g, s_tintTo.b);
        env["sky_tint"] = tint;
    }
    if (!sameLight(s_lightTo, Light{})) {
        nlohmann::ordered_json light = nlohmann::ordered_json::object();
        light["sun"] = colourText(s_lightTo.sunR, s_lightTo.sunG, s_lightTo.sunB);
        light["sun_brightness"] = std::round(s_lightTo.sun * 100.0) / 100.0;
        light["ambient"] = colourText(s_lightTo.ambR, s_lightTo.ambG, s_lightTo.ambB);
        light["ambient_brightness"] = std::round(s_lightTo.ambient * 100.0) / 100.0;
        env["light"] = light;
    }
    if (s_sunPos.moved)
        env["sun_position"] = {{"angle", std::round(s_sunPos.angle)}, {"height", std::round(s_sunPos.height)}};
    if (!sameHorizon(s_horTo, Horizon{})) {
        nlohmann::ordered_json hor = nlohmann::ordered_json::object();
        hor["amount"] = std::round(s_horTo.amount * 100.0) / 100.0;
        hor["height"] = std::round(s_horTo.height * 10.0) / 10.0;
        hor["colour"] = s_horTo.followFog ? std::string("fog") : colourText(s_horTo.r, s_horTo.g, s_horTo.b);
        env["horizon"] = hor;
    }
    if (s_heatShimmer) env["heat_shimmer"] = true;
    weather::toJson(env);
    fogvol::toJson(env);
    return env;
}

// The fog colour that matches a sky: a game sky's level fog colour (game_sky.h), a mod skybox's "below_horizon" (sky.json). "default" = the level's own fog colour. "" + colour, or why not.
std::string skyColour(const std::string& name, u8& r, u8& g, u8& b) {
    if (name == "default") return r = s_level.r, g = s_level.g, b = s_level.b, "";
    if (name == "none") return "no sky is shown";
    if (gamesky::fogColour(name, r, g, b)) return "";  // (the game's own: its level's fog colour)
    for (const skybox::Entry& e : skybox::entries()) {
        if (e.id != name) continue;
        const std::filesystem::path file = std::filesystem::path(std::u8string(e.folder.begin(), e.folder.end())) / "sky.json";
        std::ifstream in(file, std::ios::binary);
        if (!in) return "the sky has no sky.json";
        std::ostringstream ss;
        ss << in.rdbuf();
        const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
        if (j.is_discarded() || !j.contains("below_horizon") || !j["below_horizon"].is_string())
            return "the sky's sky.json has no below_horizon colour";
        if (!parseColour(j["below_horizon"].get<std::string>(), r, g, b)) return "the sky's below_horizon is not a colour";
        return "";
    }
    return "that sky is not a skybox from files";
}

}  // namespace rt::env

namespace rt::fogvol {
void bindLua(sol::table& env);  // gfx/fog_volume.cpp: env.volume / env.set_volume / env.volume_reset
}

// ---- Lua: env.* ---------------------------------------------------------------------------------------------------
namespace rt::lua::env {
namespace ev = rt::env;
namespace {

sol::table fogTable(sol::state_view lua, const ev::Fog& f) {
    sol::table t = lua.create_table();
    t["on"] = f.on;
    t["type"] = ev::typeText(f.type);
    t["colour"] = ev::colourText(f.r, f.g, f.b);
    t["start"] = f.start;
    t["finish"] = f.finish;
    return t;
}

std::tuple<bool, sol::object> result(sol::this_state ts, const std::string& why, const char* what) {
    if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
    log("%s: %s", what, why.c_str());
    return {false, sol::make_object(ts, why)};
}

}  // namespace

void bind(sol::state& lua) {
    sol::table env = lua.create_named_table("env");
    env["active"] = [] { return ev::active(); };
    env["changed"] = [] { return ev::changed(); };
    env["get_fog"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        return fogTable(ts, ev::fog());
    };
    env["level_fog"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        return fogTable(ts, ev::levelFog());
    };
    // env.set_fog{ on, type, colour, start, finish } (any left out: as now), seconds to fade (default 0)
    env["set_fog"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        ev::Fog f = ev::fog();
        if (sol::optional<bool> on = t["on"]) f.on = *on;
        if (sol::optional<std::string> type = t["type"]) {
            if (!ev::parseType(*type, f.type)) return result(ts, "type must be \"linear\", \"exp\" or \"exp2\"", "env.set_fog");
        }
        sol::object c = t["colour"];
        if (!c.valid() || c.is<sol::lua_nil_t>()) c = t["color"];
        if (c.is<std::string>()) {
            if (!ev::parseColour(c.as<std::string>(), f.r, f.g, f.b)) return result(ts, "colour must be like \"#8aaaba\"", "env.set_fog");
        } else if (c.is<sol::table>()) {
            sol::table ct = c.as<sol::table>();
            const auto ch = [](sol::optional<double> v) { return u8(std::clamp(std::lround(v.value_or(0)), 0L, 255L)); };
            f.r = ch(ct[1]), f.g = ch(ct[2]), f.b = ch(ct[3]);
        }
        if (sol::optional<double> v = t["start"]) f.start = *v;
        if (sol::optional<double> v = t["finish"]) f.finish = *v;
        if (t["start"].valid() || t["finish"].valid() || t["colour"].valid() || t["color"].valid() || t["type"].valid())
            if (!t["on"].valid()) f.on = true;  // (setting the fog's look turns it on)
        return result(ts, ev::setFog(f, seconds.value_or(0)), "env.set_fog");
    };
    env["reset"] = [](sol::optional<double> seconds, sol::this_state ts) { return result(ts, ev::reset(seconds.value_or(0)), "env.reset"); };
    // env.get_light() -> { sun = "#rrggbb", sun_brightness, ambient = "#rrggbb", ambient_brightness } (nil outside a custom level)
    env["get_light"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const ev::Light l = ev::light();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["sun"] = ev::colourText(l.sunR, l.sunG, l.sunB);
        out["sun_brightness"] = l.sun;
        out["ambient"] = ev::colourText(l.ambR, l.ambG, l.ambB);
        out["ambient_brightness"] = l.ambient;
        return out;
    };
    // env.set_light{ sun, sun_brightness, ambient, ambient_brightness } (any left out: as now), seconds to fade
    env["set_light"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        ev::Light l = ev::light();
        const auto colour = [&](const char* k, u8& r, u8& g, u8& b) -> bool {
            sol::object c = t[k];
            if (c.is<std::string>()) return ev::parseColour(c.as<std::string>(), r, g, b);
            if (c.is<sol::table>()) {
                sol::table ct = c.as<sol::table>();
                const auto ch = [](sol::optional<double> v) { return u8(std::clamp(std::lround(v.value_or(0)), 0L, 255L)); };
                r = ch(ct[1]), g = ch(ct[2]), b = ch(ct[3]);
            }
            return true;
        };
        if (!colour("sun", l.sunR, l.sunG, l.sunB)) return result(ts, "sun must be like \"#ffe0b0\"", "env.set_light");
        if (!colour("ambient", l.ambR, l.ambG, l.ambB)) return result(ts, "ambient must be like \"#a0b0ff\"", "env.set_light");
        if (sol::optional<double> v = t["sun_brightness"]) l.sun = *v;
        if (sol::optional<double> v = t["ambient_brightness"]) l.ambient = *v;
        return result(ts, ev::setLight(l, seconds.value_or(0)), "env.set_light");
    };
    // env.get_sun_position() -> { moved, angle, height } (degrees; not moved: the map's own sun's) (nil outside a custom level)
    env["get_sun_position"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const ev::SunPosition p = ev::sunPosition();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["moved"] = p.moved, out["angle"] = p.angle, out["height"] = p.height;
        return out;
    };
    // env.set_sun_position{ angle, height } moves the sun (left out: as now); env.set_sun_position(false): the map's own
    env["set_sun_position"] = [](sol::object a, sol::this_state ts) -> std::tuple<bool, sol::object> {
        ev::SunPosition p = ev::sunPosition();
        if (a.is<bool>() && !a.as<bool>()) {
            p.moved = false;
        } else if (a.is<sol::table>()) {
            sol::table t = a.as<sol::table>();
            p.moved = true;
            if (sol::optional<double> v = t["angle"]) p.angle = *v;
            if (sol::optional<double> v = t["height"]) p.height = *v;
        } else {
            return result(ts, "give { angle, height } or false", "env.set_sun_position");
        }
        return result(ts, ev::setSunPosition(p), "env.set_sun_position");
    };
    // env.get_horizon() -> { amount, height, colour = "fog" or "#rrggbb" } (nil outside a custom level)
    env["get_horizon"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const ev::Horizon h = ev::horizon();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["amount"] = h.amount;
        out["height"] = h.height;
        out["colour"] = h.followFog ? std::string("fog") : ev::colourText(h.r, h.g, h.b);
        return out;
    };
    // env.get_heat_shimmer() -> true / false: the Tatooine sky's heat shimmer far off (custom levels; off by default)
    env["get_heat_shimmer"] = [] { return ev::heatShimmer(); };
    // env.set_heat_shimmer(on): turns it on / off (level.json env.heat_shimmer; SAVE keeps it)
    env["set_heat_shimmer"] = [](bool on, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!ev::active()) return result(ts, "no custom level is running", "env.set_heat_shimmer");
        ev::setHeatShimmer(on);
        return result(ts, "", "env.set_heat_shimmer");
    };
    // env.set_horizon{ amount, height, colour } (any left out: as now), seconds to fade
    env["set_horizon"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        ev::Horizon h = ev::horizon();
        if (sol::optional<double> v = t["amount"]) h.amount = *v;
        if (sol::optional<double> v = t["height"]) h.height = *v;
        sol::object c = t["colour"];
        if (!c.valid() || c.is<sol::lua_nil_t>()) c = t["color"];
        if (c.is<std::string>()) {
            const std::string text = c.as<std::string>();
            if (text == "fog") h.followFog = true;
            else if (ev::parseColour(text, h.r, h.g, h.b)) h.followFog = false;
            else return result(ts, "colour must be \"fog\" or like \"#8aaaba\"", "env.set_horizon");
        }
        return result(ts, ev::setHorizon(h, seconds.value_or(0)), "env.set_horizon");
    };
    // env.get_weather() -> { type, amount, wind = {x, z}, colour } (colour "default" = the type's own); nil outside a custom level
    env["get_weather"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const rt::weather::Precip p = rt::weather::precip();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["type"] = rt::weather::typeText(rt::weather::fadingOut() ? 0 : p.type);  // (asked for none: none, while it fades)
        out["amount"] = p.amount;
        out["wind"] = lua.create_table_with(1, p.windX, 2, p.windZ);
        out["colour"] = p.ownColour ? ev::colourText(p.r, p.g, p.b) : std::string("default");
        return out;
    };
    // env.set_weather{ type = "rain" / "snow" / "none", amount = 0..1, wind = {x, z}, colour } (left out: as now), seconds
    env["set_weather"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Precip p = rt::weather::precip();
        if (sol::optional<std::string> type = t["type"]) {
            if (!rt::weather::parseType(*type, p.type)) return result(ts, "type must be \"none\", \"rain\" or \"snow\"", "env.set_weather");
            if (p.type && !t["amount"].valid() && p.amount <= 0) p.amount = 0.6;  // (rain asked for: some rain)
        }
        if (sol::optional<double> a = t["amount"]) p.amount = *a;
        if (sol::optional<sol::table> w = t["wind"]) p.windX = w->get_or(1, 0.0), p.windZ = w->get_or(2, 0.0);
        sol::object c = t["colour"];
        if (!c.valid() || c.is<sol::lua_nil_t>()) c = t["color"];
        if (c.is<std::string>()) {
            const std::string text = c.as<std::string>();
            if (text == "default") p.ownColour = false;
            else if (ev::parseColour(text, p.r, p.g, p.b)) p.ownColour = true;
            else return result(ts, "colour must be \"default\" or like \"#b0b8c8\"", "env.set_weather");
        }
        return result(ts, rt::weather::setPrecip(p, seconds.value_or(0)), "env.set_weather");
    };
    // env.get_fog_banks() -> { amount, bottom, top, colour = "fog" or "#rrggbb" }; nil outside a custom level
    env["get_fog_banks"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const rt::weather::Banks b = rt::weather::banks();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["amount"] = b.amount;
        out["bottom"] = b.bottom;
        out["top"] = b.top;
        out["colour"] = b.followFog ? std::string("fog") : ev::colourText(b.r, b.g, b.b);
        return out;
    };
    // env.set_fog_banks{ amount, bottom, top, colour } (left out: as now), seconds
    env["set_fog_banks"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Banks b = rt::weather::banks();
        if (sol::optional<double> v = t["amount"]) b.amount = *v;
        if (sol::optional<double> v = t["bottom"]) b.bottom = *v;
        if (sol::optional<double> v = t["top"]) b.top = *v;
        sol::object c = t["colour"];
        if (!c.valid() || c.is<sol::lua_nil_t>()) c = t["color"];
        if (c.is<std::string>()) {
            const std::string text = c.as<std::string>();
            if (text == "fog") b.followFog = true;
            else if (ev::parseColour(text, b.r, b.g, b.b)) b.followFog = false;
            else return result(ts, "colour must be \"fog\" or like \"#8aaaba\"", "env.set_fog_banks");
        }
        return result(ts, rt::weather::setBanks(b, seconds.value_or(0)), "env.set_fog_banks");
    };
    // env.get_clouds() -> { amount, base, top, scale, colour = "default" or "#rrggbb" }; nil outside a custom level
    env["get_clouds"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const rt::weather::Clouds c = rt::weather::clouds();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["amount"] = c.amount;
        out["base"] = c.base;
        out["top"] = c.top;
        out["scale"] = c.scale;
        out["colour"] = c.ownColour ? ev::colourText(c.r, c.g, c.b) : std::string("default");
        return out;
    };
    // env.set_clouds{ amount, base, top, scale, colour } (left out: as now), seconds (the amount fades)
    env["set_clouds"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Clouds c = rt::weather::clouds();
        if (sol::optional<double> v = t["amount"]) c.amount = *v;
        if (sol::optional<double> v = t["base"]) c.base = *v;
        if (sol::optional<double> v = t["top"]) c.top = *v;
        if (sol::optional<double> v = t["scale"]) c.scale = *v;
        sol::object col = t["colour"];
        if (!col.valid() || col.is<sol::lua_nil_t>()) col = t["color"];
        if (col.is<std::string>()) {
            const std::string text = col.as<std::string>();
            if (text == "default") c.ownColour = false;
            else if (ev::parseColour(text, c.r, c.g, c.b)) c.ownColour = true;
            else return result(ts, "colour must be \"default\" or like \"#e8eaee\"", "env.set_clouds");
        }
        return result(ts, rt::weather::setClouds(c, seconds.value_or(0)), "env.set_clouds");
    };
    // env.get_trails() -> the wingtip trails' numbers (weather.h Trails): { on, test, width, grow, life, alpha, spacing };
    // env.set_trails{ any of those } live, not saved
    env["get_trails"] = [](sol::this_state ts) -> sol::object {
        const rt::weather::Trails t = rt::weather::trails();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["on"] = t.on, out["test"] = t.test, out["width"] = t.width, out["grow"] = t.grow, out["life"] = t.life;
        out["alpha"] = t.alpha, out["spacing"] = t.spacing;
        return out;
    };
    env["set_trails"] = [](sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Trails r = rt::weather::trails();
        if (sol::optional<bool> v = t["on"]) r.on = *v;
        if (sol::optional<bool> v = t["test"]) r.test = *v;
        if (sol::optional<double> v = t["width"]) r.width = *v;
        if (sol::optional<double> v = t["grow"]) r.grow = *v;
        if (sol::optional<double> v = t["life"]) r.life = *v;
        if (sol::optional<double> v = t["alpha"]) r.alpha = *v;
        if (sol::optional<double> v = t["spacing"]) r.spacing = *v;
        return result(ts, rt::weather::setTrails(r), "env.set_trails");
    };
    env["trails_reset"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        return result(ts, rt::weather::setTrails(rt::weather::Trails{}), "env.trails_reset");
    };
    // env.get_space() -> { dust_size, dust_brightness, stars_size, stars_brightness, stars_amount, glow_size, glow_brightness,
    // glare, galaxy, sun_size, sun2 (times the defaults, 1 = default; sun2 0 = none), galaxy_tilt / sun2_angle (degrees),
    // galaxy_colour / sun2_colour "#rrggbb" }; nil
    // outside a custom level
    env["get_space"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const rt::weather::Space s = rt::weather::space();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["dust_size"] = s.dustSize, out["dust_brightness"] = s.dustBrightness;
        out["stars_size"] = s.starsSize, out["stars_brightness"] = s.starsBrightness, out["stars_amount"] = s.starsAmount;
        out["glow_size"] = s.glowSize, out["glow_brightness"] = s.glowBrightness;
        out["sun_size"] = s.sunSize, out["sun2"] = s.sun2, out["sun2_angle"] = s.sun2Angle;
        out["sun2_colour"] = ev::colourText(s.sun2R, s.sun2G, s.sun2B);
        out["glare"] = s.glare, out["galaxy"] = s.galaxy, out["galaxy_tilt"] = s.galaxyTilt;
        out["galaxy_colour"] = ev::colourText(s.galaxyR, s.galaxyG, s.galaxyB);
        out["nebula"] = s.nebula, out["nebula_size"] = s.nebulaSize, out["nebula_angle"] = s.nebulaAngle;
        out["nebula_height"] = s.nebulaHeight, out["nebula_hole"] = s.nebulaHole, out["nebula_swirl"] = s.nebulaSwirl;
        out["nebula_seed"] = s.nebulaSeed, out["nebula_motion"] = s.nebulaMotion;
        out["nebula_colour"] = ev::colourText(s.nebulaR, s.nebulaG, s.nebulaB);
        out["nebula_colour2"] = ev::colourText(s.nebula2R, s.nebula2G, s.nebula2B);
        return out;
    };
    // env.set_space{ dust_size, ..., glare, galaxy, sun_size, sun2 (0 - 4), galaxy_tilt (0 - 180), sun2_angle (-180 - 180),
    // galaxy_colour / sun2_colour ("default" or "#rrggbb") } (left out: as now), at once
    env["set_space"] = [](sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Space s = rt::weather::space();
        const auto num = [&](const char* key, double& out) {
            if (sol::optional<double> v = t[key]) out = *v;
        };
        num("dust_size", s.dustSize), num("dust_brightness", s.dustBrightness);
        num("stars_size", s.starsSize), num("stars_brightness", s.starsBrightness), num("stars_amount", s.starsAmount);
        num("glow_size", s.glowSize), num("glow_brightness", s.glowBrightness);
        num("sun_size", s.sunSize), num("sun2", s.sun2), num("sun2_angle", s.sun2Angle);
        num("glare", s.glare), num("galaxy", s.galaxy), num("galaxy_tilt", s.galaxyTilt);
        num("nebula", s.nebula), num("nebula_size", s.nebulaSize), num("nebula_angle", s.nebulaAngle);
        num("nebula_height", s.nebulaHeight), num("nebula_hole", s.nebulaHole), num("nebula_swirl", s.nebulaSwirl);
        num("nebula_seed", s.nebulaSeed), num("nebula_motion", s.nebulaMotion);
        // the nebula's colours (Ison remake 2026-12-09): "default" or "#rrggbb"
        const auto colourKey = [&](const char* key, u8& r, u8& g, u8& b, u8 dr, u8 dg, u8 db) -> bool {
            sol::object o = t[key];
            if (!o.is<std::string>()) return true;
            const std::string text = o.as<std::string>();
            if (text == "default") {
                r = dr, g = dg, b = db;
                return true;
            }
            return ev::parseColour(text, r, g, b);
        };
        {
            const rt::weather::Space d;
            if (!colourKey("nebula_colour", s.nebulaR, s.nebulaG, s.nebulaB, d.nebulaR, d.nebulaG, d.nebulaB) ||
                !colourKey("nebula_colour2", s.nebula2R, s.nebula2G, s.nebula2B, d.nebula2R, d.nebula2G, d.nebula2B))
                return result(ts, "nebula_colour / nebula_colour2 must be \"default\" or like \"#4fa060\"", "env.set_space");
        }
        sol::object col2 = t["sun2_colour"];
        if (!col2.valid() || col2.is<sol::lua_nil_t>()) col2 = t["sun2_color"];
        if (col2.is<std::string>()) {
            const std::string text = col2.as<std::string>();
            if (text == "default") {
                const rt::weather::Space d;
                s.sun2R = d.sun2R, s.sun2G = d.sun2G, s.sun2B = d.sun2B;
            } else if (!ev::parseColour(text, s.sun2R, s.sun2G, s.sun2B))
                return result(ts, "sun2_colour must be \"default\" or like \"#ffc890\"", "env.set_space");
        }
        sol::object col = t["galaxy_colour"];
        if (!col.valid() || col.is<sol::lua_nil_t>()) col = t["galaxy_color"];
        if (col.is<std::string>()) {
            const std::string text = col.as<std::string>();
            if (text == "default") {
                const rt::weather::Space d;
                s.galaxyR = d.galaxyR, s.galaxyG = d.galaxyG, s.galaxyB = d.galaxyB;
            } else if (!ev::parseColour(text, s.galaxyR, s.galaxyG, s.galaxyB))
                return result(ts, "galaxy_colour must be \"default\" or like \"#b4bcff\"", "env.set_space");
        }
        return result(ts, rt::weather::setSpace(s), "env.set_space");
    };
    // env.get_flat() -> { deck, deck_opacity, deck_softness, distance, drift, cirrus, cirrus_height, cirrus_size, cirrus_streaks,
    // cirrus_softness, cirrus_opacity, cirrus_colour ("default" or "#rrggbb"), white_out, white_out_strength }: the flat (no
    // volume) clouds' look (weather.h Flat); nil outside a custom level
    env["get_flat"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const rt::weather::Flat f = rt::weather::flat();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["deck"] = f.deck, out["deck_opacity"] = f.deckOpacity, out["deck_softness"] = f.deckSoftness;
        out["distance"] = f.distance, out["drift"] = f.drift;
        out["cirrus"] = f.cirrus, out["cirrus_height"] = f.cirrusHeight, out["cirrus_size"] = f.cirrusSize;
        out["cirrus_streaks"] = f.cirrusStreaks, out["cirrus_softness"] = f.cirrusSoftness, out["cirrus_opacity"] = f.cirrusOpacity;
        out["cirrus_colour"] = f.cirrusOwnColour ? ev::colourText(f.cirrusR, f.cirrusG, f.cirrusB) : std::string("default");
        out["white_out"] = f.whiteOut, out["white_out_strength"] = f.whiteOutStrength;
        return out;
    };
    // env.set_flat{ any of the env.get_flat() keys } (left out: as now), at once; level.save keeps it (level.json env.flat)
    env["set_flat"] = [](sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::weather::Flat f = rt::weather::flat();
        const auto num = [&](const char* key, double& out) {
            if (sol::optional<double> v = t[key]) out = *v;
        };
        if (sol::optional<bool> v = t["deck"]) f.deck = *v;
        num("deck_opacity", f.deckOpacity), num("deck_softness", f.deckSoftness), num("distance", f.distance);
        num("drift", f.drift), num("cirrus", f.cirrus), num("cirrus_height", f.cirrusHeight), num("cirrus_size", f.cirrusSize);
        num("cirrus_streaks", f.cirrusStreaks), num("cirrus_softness", f.cirrusSoftness), num("cirrus_opacity", f.cirrusOpacity);
        num("white_out", f.whiteOut), num("white_out_strength", f.whiteOutStrength);
        sol::object col = t["cirrus_colour"];
        if (!col.valid() || col.is<sol::lua_nil_t>()) col = t["cirrus_color"];
        if (col.is<std::string>()) {
            const std::string text = col.as<std::string>();
            if (text == "default") f.cirrusOwnColour = false;
            else if (ev::parseColour(text, f.cirrusR, f.cirrusG, f.cirrusB)) f.cirrusOwnColour = true;
            else return result(ts, "cirrus_colour must be \"default\" or like \"#dfe6f0\"", "env.set_flat");
        }
        return result(ts, rt::weather::setFlat(f), "env.set_flat");
    };
    // env.reset_light([seconds]): the map's own light
    env["reset_light"] = [](sol::optional<double> seconds, sol::this_state ts) {
        return result(ts, ev::setLight(ev::Light{}, seconds.value_or(0)), "env.reset_light");
    };
    // env.get_sky_tint() -> { amount = 0..1, colour = "fog" or "#rrggbb" } (nil outside a custom level)
    env["get_sky_tint"] = [](sol::this_state ts) -> sol::object {
        if (!ev::active()) return sol::make_object(ts, sol::lua_nil);
        const ev::SkyTint t = ev::skyTint();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        out["amount"] = t.amount;
        out["colour"] = t.followFog ? std::string("fog") : ev::colourText(t.r, t.g, t.b);
        return out;
    };
    // env.set_sky_tint{ amount, colour } (any left out: as now; colour "fog" follows the fog), seconds to fade
    env["set_sky_tint"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        ev::SkyTint s = ev::skyTint();
        if (sol::optional<double> a = t["amount"]) s.amount = *a;
        sol::object c = t["colour"];
        if (!c.valid() || c.is<sol::lua_nil_t>()) c = t["color"];
        if (c.is<std::string>()) {
            const std::string text = c.as<std::string>();
            if (text == "fog") s.followFog = true;
            else if (ev::parseColour(text, s.r, s.g, s.b)) s.followFog = false;
            else return result(ts, "colour must be \"fog\" or like \"#0f1216\"", "env.set_sky_tint");
        } else if (c.is<sol::table>()) {
            sol::table ct = c.as<sol::table>();
            const auto ch = [](sol::optional<double> v) { return u8(std::clamp(std::lround(v.value_or(0)), 0L, 255L)); };
            s.r = ch(ct[1]), s.g = ch(ct[2]), s.b = ch(ct[3]);
            s.followFog = false;
        }
        return result(ts, ev::setSkyTint(s, seconds.value_or(0)), "env.set_sky_tint");
    };
    // the fog colour of the sky shown now (its sky.json below_horizon; the level's own sky: the level's own fog colour)
    env["match_sky"] = [](sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!ev::active()) return result(ts, "no custom level is running", "env.match_sky");
        ev::Fog f = ev::fog();
        const std::string why = ev::skyColour(rt::sky::selected(), f.r, f.g, f.b);
        if (!why.empty()) return result(ts, why, "env.match_sky");
        f.on = true;
        if (!(f.finish > f.start)) f.start = ev::levelFog().start, f.finish = ev::levelFog().finish;
        const std::string w2 = ev::setFog(f, seconds.value_or(0));
        if (!w2.empty()) return result(ts, w2, "env.match_sky");
        return {true, sol::make_object(ts, ev::colourText(f.r, f.g, f.b))};
    };
    rt::fogvol::bindLua(env);  // env.volume / env.set_volume / env.volume_reset (gfx/fog_volume.cpp)
}

}  // namespace rt::lua::env
