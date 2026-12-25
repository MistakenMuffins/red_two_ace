// Graphics settings file: gfx_settings.h has the overview.
#include "gfx_settings.h"

#include "ext.h"
#include "control.h"
#include "cutscene.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "gfx/gx_bridge.h"

#include "runtime.h"
#include "settings.h"
#include "terrain.h"
#include "tunables.h"
#include "trees.h"

#include <SDL3/SDL_filesystem.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace rt::gfxsettings {
namespace {
namespace fs = std::filesystem;

constexpr double kMin = 0.25, kMax = 50.0;

Values s_values;
bool s_loaded = false;
fs::file_time_type s_stamp{};
bool s_hadFile = false;
std::chrono::steady_clock::time_point s_nextCheck{};

const char* kDefaultFile =
    "// Red Two graphics settings (src/runtime/gfx_settings.h). Saved changes apply within a second.\n"
    "// Each value multiplies the game's own distance: 1 = original, 2 = twice as far (0.25 to 50),\n"
    "// or \"off\" = never switch to lower detail. Delete this file to get these defaults back.\n"
    "{\n"
    "    // ships, buildings, walkers, troopers: when they switch to their lower detail (and\n"
    "    // unanimated) models, and when they stop drawing\n"
    "    \"model_lod_distance\": 2.0,\n"
    "\n"
    "    // trees, rocks and other ground decoration: how far out they draw\n"
    "    \"ground_prop_distance\": 2.0,\n"
    "\n"
    "    // trees: how far they keep their full model before switching to simpler ones\n"
    "    \"tree_detail_distance\": 3.0,\n"
    "\n"
    "    // AT-ST, AT-PT and AT-AT walk cycles: past this distance the game steps them in\n"
    "    // jerky chunks (up to 2 a second) instead of every frame\n"
    "    \"animation_distance\": 2.0,\n"
    "\n"
    "    // glow masks (<texture>_glow.png next to a texture pack's textures, or in a mod's\n"
    "    // assets\\glow folder): on or off, and a multiplier for every mask's strength (0 to 8)\n"
    "    \"glow_masks\": true,\n"
    "    \"glow_gain\": 1.0,\n"
    "\n"
    "    // bloom: a soft halo round glowing spots (needs MSAA off); its brightness (0 to 8)\n"
    "    \"bloom\": true,\n"
    "    \"bloom_strength\": 0.6,\n"
    "\n"
    "    // the lighting engine, custom levels only: laser bolts and explosions light what is near\n"
    "    // them, sun rays through the sky, sun shadows of models (shadow_size 1024, 2048 or 4096).\n"
    "    // lighting_debug: 0 off, 1 depth, 2 normals, 3 light only, 4 shadows\n"
    "    \"lighting\": true,\n"
    "    \"light_strength\": 1.0,\n"
    "    \"god_rays\": true,\n"
    "    \"god_rays_strength\": 1.0,\n"
    "    \"max_lights\": 64,\n"
    "    \"shadows\": true,\n"
    "    \"shadow_strength\": 0.8,\n"
    "    \"shadow_distance\": 3000,\n"
    "    \"shadow_size\": 2048,\n"
    "    \"lighting_debug\": 0\n"
    "}\n";

fs::path filePath() {
    const char* base = SDL_GetBasePath();
    if (!base || !*base) return {};
    const std::string s(base);
    return fs::path(std::u8string(s.begin(), s.end())) / "graphics.json";
}

std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// ---- writing graphics.json (the launcher's rows) ----
std::mutex s_saveLock;
bool s_pending = false;
std::chrono::steady_clock::time_point s_saveAt{};

std::string distText(double v) {
    if (v == 0) return "\"off\"";
    char b[32];
    snprintf(b, sizeof b, "%g", v);
    return b;
}
std::string num(double v) {
    char b[32];
    snprintf(b, sizeof b, "%g", v);
    return b;
}
const char* const kFogNames[] = {"off", "low", "medium", "high"};

// the whole file, with the same notes as the first-run file
std::string fileText(const Values& v) {
    const auto b = [](bool x) { return std::string(x ? "true" : "false"); };
    std::string t;
    t += "// Red Two graphics settings (src/runtime/gfx_settings.h). Saved changes apply within a second.\n";
    t += "// Also in the launcher: DISPLAY page, GRAPHICS / GLOW AND BLOOM / LIGHTING / FOG (it rewrites this file).\n";
    t += "// Each distance multiplies the game's own: 1 = original, 2 = twice as far (0.25 to 50),\n";
    t += "// or \"off\" = never switch to lower detail. Delete this file to get the defaults back.\n{\n";
    t += "    // ships, buildings, walkers, troopers: when they switch to their lower detail (and\n";
    t += "    // unanimated) models, and when they stop drawing\n";
    t += "    \"model_lod_distance\": " + distText(v.modelLod) + ",\n\n";
    t += "    // trees, rocks and other ground decoration: how far out they draw\n";
    t += "    \"ground_prop_distance\": " + distText(v.groundProps) + ",\n\n";
    t += "    // trees: how far they keep their full model before switching to simpler ones\n";
    t += "    \"tree_detail_distance\": " + distText(v.treeDetail) + ",\n\n";
    t += "    // AT-ST, AT-PT and AT-AT walk cycles: past this distance the game steps them in\n";
    t += "    // jerky chunks (up to 2 a second) instead of every frame\n";
    t += "    \"animation_distance\": " + distText(v.animation) + ",\n\n";
    t += "    // glow masks (<texture>_glow.png next to a texture pack's textures, or in a mod's\n";
    t += "    // assets\\glow folder): on or off, and a multiplier for every mask's strength (0 to 8)\n";
    t += "    \"glow_masks\": " + b(v.glowMasks) + ",\n";
    t += "    \"glow_gain\": " + num(v.glowGain) + ",\n\n";
    t += "    // bloom: a soft halo round glowing spots (needs MSAA off); its brightness (0 to 8)\n";
    t += "    \"bloom\": " + b(v.bloom) + ",\n";
    t += "    \"bloom_strength\": " + num(v.bloomStrength) + ",\n\n";
    t += "    // the lighting engine, custom levels only: laser bolts and explosions light what is near\n";
    t += "    // them, sun rays through the sky, sun shadows of models (shadow_size 1024, 2048 or 4096).\n";
    t += "    // lighting_debug: 0 off, 1 depth, 2 normals, 3 light only, 4 shadows\n";
    t += "    \"lighting\": " + b(v.lighting) + ",\n";
    t += "    \"light_strength\": " + num(v.lightStrength) + ",\n";
    t += "    \"god_rays\": " + b(v.godRays) + ",\n";
    t += "    \"god_rays_strength\": " + num(v.godRaysStrength) + ",\n";
    t += "    \"max_lights\": " + std::to_string(v.maxLights) + ",\n";
    t += "    \"shadows\": " + b(v.shadows) + ",\n";
    t += "    \"shadow_strength\": " + num(v.shadowStrength) + ",\n";
    t += "    \"shadow_distance\": " + num(v.shadowDistance) + ",\n";
    t += "    \"shadow_size\": " + std::to_string(v.shadowSize) + ",\n";
    t += "    \"lighting_debug\": " + std::to_string(v.lightingDebug) + ",\n\n";
    t += "    // fog: \"off\" / \"low\" the game's own fog, \"medium\" / \"high\" volumetric fog in custom\n";
    t += "    // levels (needs lighting). volumetric_debug: 0 off, 1 thickness, 2 the fog's light, 3 the clouds only\n";
    t += "    \"fog_quality\": \"" + std::string(kFogNames[std::clamp(v.fogQuality, 0, 3)]) + "\",\n";
    t += "    // the cloud layer as 3D clouds (fog medium / high); false: a flat cloud deck, faster\n";
    t += "    \"volume_clouds\": " + b(v.volumeClouds) + ",\n";
    t += "    \"volumetric_debug\": " + std::to_string(v.volumetricDebug) + ",\n\n";
    t += "    // the heat haze over lava (custom levels that ask for it); false: never drawn, for slower PCs\n";
    t += "    \"heat_haze\": " + b(v.heatHaze) + ",\n\n";
    t += "    // the space debris field: culled for a wide PC screen (false: the GameCube's 4:3 cull, pieces pop at the sides)\n";
    t += "    \"debris_field_wide\": " + b(v.debrisWide) + ",\n";
    t += "    // how far the debris field reaches: 1 = the game's own (made for 480p), 2, 3 or 4 times (next level load;\n";
    t += "    // past 2 the field gets thinner: the game caps the pieces in a cell)\n";
    t += "    \"debris_field_range\": " + num(v.debrisRange) + ",\n\n";
    t += "    // effect pools (fireballs, flames, smoke, sparks, debris) and effect caps: 1 = the game's own, 2, 4 or 8 times\n";
    t += "    // (from the next level load; a full pool drops effects)\n";
    t += "    \"effect_limits\": " + num(v.effectLimits) + "\n}\n";
    return t;
}

// a value: a number (clamped), "off" (0), or the game's own (1) when missing or not understood
double readValue(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end()) return 1.0;
    if (it->is_string()) {
        std::string s = it->get<std::string>();
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        if (s == "off") return 0.0;
        logf("gfx", "%s: \"%s\" is not a number or \"off\", 1 (the game's own) used", key, s.c_str());
        return 1.0;
    }
    if (it->is_number()) {
        const double v = it->get<double>();
        if (!(v > 0)) {
            logf("gfx", "%s: %g, 1 (the game's own) used", key, v);
            return 1.0;
        }
        return std::clamp(v, kMin, kMax);
    }
    logf("gfx", "%s: not a number or \"off\", 1 (the game's own) used", key);
    return 1.0;
}

void load(const fs::path& file) {
    s_values = Values{};
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        logf("gfx", "%s: cannot be read, the game's own distances used", utf8Of(file).c_str());
        return;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false, true);  // comments allowed
    if (j.is_discarded() || !j.is_object()) {
        logf("gfx", "%s: not valid JSON, the game's own distances used", utf8Of(file).c_str());
        return;
    }
    s_values.modelLod = readValue(j, "model_lod_distance");
    s_values.groundProps = readValue(j, "ground_prop_distance");
    s_values.animation = readValue(j, "animation_distance");
    s_values.treeDetail = j.contains("tree_detail_distance") ? readValue(j, "tree_detail_distance") : Values{}.treeDetail;
    if (const auto g = j.find("glow_masks"); g != j.end() && g->is_boolean()) s_values.glowMasks = g->get<bool>();
    if (const auto g = j.find("glow_gain"); g != j.end() && g->is_number())
        s_values.glowGain = std::clamp(g->get<double>(), 0.0, 8.0);
    if (const auto g = j.find("bloom"); g != j.end() && g->is_boolean()) s_values.bloom = g->get<bool>();
    if (const auto g = j.find("bloom_strength"); g != j.end() && g->is_number())
        s_values.bloomStrength = std::clamp(g->get<double>(), 0.0, 8.0);
    if (const auto g = j.find("lighting"); g != j.end() && g->is_boolean()) s_values.lighting = g->get<bool>();
    if (const auto g = j.find("light_strength"); g != j.end() && g->is_number())
        s_values.lightStrength = std::clamp(g->get<double>(), 0.0, 4.0);
    if (const auto g = j.find("god_rays"); g != j.end() && g->is_boolean()) s_values.godRays = g->get<bool>();
    if (const auto g = j.find("god_rays_strength"); g != j.end() && g->is_number())
        s_values.godRaysStrength = std::clamp(g->get<double>(), 0.0, 4.0);
    if (const auto g = j.find("max_lights"); g != j.end() && g->is_number())
        s_values.maxLights = std::clamp(g->get<int>(), 1, 256);
    if (const auto g = j.find("lighting_debug"); g != j.end() && g->is_number())
        s_values.lightingDebug = std::clamp(g->get<int>(), 0, 4);
    if (const auto g = j.find("shadows"); g != j.end() && g->is_boolean()) s_values.shadows = g->get<bool>();
    if (const auto g = j.find("shadow_strength"); g != j.end() && g->is_number())
        s_values.shadowStrength = std::clamp(g->get<double>(), 0.0, 1.0);
    if (const auto g = j.find("shadow_distance"); g != j.end() && g->is_number())
        s_values.shadowDistance = std::clamp(g->get<double>(), 500.0, 10000.0);
    if (const auto g = j.find("shadow_size"); g != j.end() && g->is_number()) {
        const int v = g->get<int>();
        s_values.shadowSize = v <= 1024 ? 1024 : v <= 2048 ? 2048 : 4096;
    }
    if (const auto g = j.find("fog_quality"); g != j.end()) {
        if (g->is_string()) {
            const std::string q = g->get<std::string>();
            s_values.fogQuality = q == "off" ? 0 : q == "low" ? 1 : q == "medium" ? 2 : q == "high" ? 3 : s_values.fogQuality;
        } else if (g->is_number()) {
            s_values.fogQuality = std::clamp(g->get<int>(), 0, 3);
        }
    }
    if (const auto g = j.find("volume_clouds"); g != j.end() && g->is_boolean()) s_values.volumeClouds = g->get<bool>();
    if (const auto g = j.find("volumetric_debug"); g != j.end() && g->is_number())
        s_values.volumetricDebug = std::clamp(g->get<int>(), 0, 3);
    if (const auto g = j.find("heat_haze"); g != j.end() && g->is_boolean()) s_values.heatHaze = g->get<bool>();
    if (const auto g = j.find("debris_field_wide"); g != j.end() && g->is_boolean()) s_values.debrisWide = g->get<bool>();
    if (const auto g = j.find("debris_field_range"); g != j.end() && g->is_number())
        s_values.debrisRange = std::clamp(std::round(g->get<double>()), 1.0, 4.0);
    if (const auto g = j.find("effect_limits"); g != j.end() && g->is_number())
        s_values.effectLimits = std::clamp(g->get<double>(), 1.0, 8.0);
    auto txt = [](double v) {
        char b[32];
        if (v == 0) return std::string("off");
        snprintf(b, sizeof b, "%gx", v);
        return std::string(b);
    };
    logf("gfx", "graphics.json: model LOD %s, ground props %s, walker animation %s", txt(s_values.modelLod).c_str(),
         txt(s_values.groundProps).c_str(), txt(s_values.animation).c_str());
}

// The walkers' far animation (static reads 2026-12-02). Their Update methods compare the camera
// distance obj+0xCC (ObjectCameraDistance? 0x7FC0E374) with a float the game reads only there:
//   OBJatst::Update 0x7FD165D0: past 800 (0x8009A6B0) it sets +0x1BC and steps the walk clip
//     (AnimAdvance? 0x7FC98468) only in chunks of 0.0333 + 0.4666 x clamp((d - 800) / 400) s
//     (400 at 0x8009A6B4), skipping the pose update (0x7FC11A28) between chunks: 2 a second at 1200+
//   OBJatpt (0x7FD048F0 / 0x7FD04A24 / 0x7FD04AA8): the same with 800 / 400 at 0x8009A170 / 0x8009A174
//   OBJatat::Update 0x7FD14230: past 2400 (0x8009A5E4) it sets +0x24C and steps in 0.5 s chunks
// Scaled here from their original values (so 1 puts them back). Written again every second: a
// state load brings back whatever the state held.
void applyAnimation() {
    const double s = s_values.animation == 0 ? 1e6 : s_values.animation;
    struct K { u32 addr; float orig; };
    const K kDist[] = {{GA(0x8009A6B0u), 800.f}, {GA(0x8009A6B4u), 400.f}, {GA(0x8009A170u), 800.f},
                                  {GA(0x8009A174u), 400.f}, {GA(0x8009A5E4u), 2400.f}};
    for (const K& k : kDist) wr32(k.addr, fbits(float(k.orig * s)));
}

// The space debris field's cull (DebrisFieldDraw? 0x7FCA15AC, static read 2026-12-09): a cell or piece is skipped when
// |x/z| > tan(0.5 x view+304) or |y/z| > tan(0.0087266 x view+308), the GameCube's 4:3 view, so on a wide screen the
// pieces at the sides vanish. The two factors (0x80098F10 / 0x80098F14, read only there) are widened 1.6x / 1.3x
// (21:9 covered; half angles stay under 90 degrees up to a 112 degree view). Written every second (a state load).
void applyDebrisView() {
    const bool w = s_values.debrisWide;
    wr32(GA(0x80098F10u), fbits(0.5f * (w ? 1.6f : 1.f)));
    wr32(GA(0x80098F14u), fbits(0.0087266462f * (w ? 1.3f : 1.f)));
}

// The space debris field's reach (graphics.json debris_field_range; 2026-12-10: "designed for a 4:3 480p screen; on
// big screens it pops in ~20 m ahead"). Static read 2026-12-10 (API\research\ison-remake\DEBRIS-FIELD.md "Range"):
// the field is a 5x5x5 grid of 240-unit cells round the camera; DebrisFieldDraw? 0x7FCA15AC draws a piece's MODEL only
// at view depth >= -300 (fading in over -300..-240) and everything past -240 as one white GX point each (alpha 0 at
// -600, full at -400): a pixel at 480p, nothing on a big screen, so pieces popped in as models 300 units ahead. Every
// size the field uses is a float in .sdata2 read only by the debris functions (checked over both DOLs):
//   240 cell (cell fill, the per-cell piece count / cap DebrisFieldAllocCells? 0x7FCA040C, the cull's cell margin,
//   recentre), 120 / -120 half cell (recentre step, random scatter in a cell), 480 two cells (rebuild), 115200 the
//   rebuild distance^2, and the draw's -300 / -240 / 60 (model fade) and -600 / -400 / 200 (dots).
// At a range k they all become 240k etc. (the models' own fade over 1x: hle_ModelMeshDrawMtx). The pieces a cell grow with its volume (the zones' density): the game caps a cell at 216, which
// thinned the field out round the player, so over 1x hle_DebrisFieldAllocCells lifts that to debris.json "cell_cap"
// (1728): Ison's thickest zone needs ~52 a cell at 1x, 416 at 2x, 1404 at 3x, 3328 at 4x (capped: about half).
// Ison at 144 fps, nobody flying (2026-12-13): game thread 2.6 ms at 1x, 4.4 at 2x, 5.7 at 3x and 4x. Written when a
// field is made (hle_DebrisFieldInit), so a field always keeps the sizes it was made with; 1 writes the game's own back.
struct DebrisConst {
    gaddr::GameAddr addr;
    float orig;
};
constexpr DebrisConst kDebrisCell{0x80098EC8u, 240.f}, kDebrisHalf{0x80098ECCu, 120.f}, kDebrisTwo{0x80098EE0u, 480.f},
    kDebrisHalfNeg{0x80098EE4u, -120.f}, kDebrisModelFar{0x80098F1Cu, -300.f}, kDebrisModelFull{0x80098F20u, -240.f},
    kDebrisModelFade{0x80098F28u, 60.f}, kDebrisDotFar{0x80098F2Cu, -600.f}, kDebrisDotFull{0x80098F30u, -400.f},
    kDebrisDotFade{0x80098F34u, 200.f}, kDebrisRebuild2{0x80098F38u, 115200.f};
void debrisWrite(const DebrisConst& k, float v) { wr32(k.addr, fbits(v)); }

// at most once a second: (re)load when the file appeared, changed or went away
void refreshFile();
void refresh() {
    const auto now = std::chrono::steady_clock::now();
    if (s_loaded && now < s_nextCheck) return;
    s_nextCheck = now + std::chrono::seconds(1);
    flush();
    refreshFile();
    applyAnimation();
    applyDebrisView();
}
void refreshFile() {
    const fs::path file = filePath();
    if (file.empty()) {
        s_loaded = true;
        return;
    }
    std::error_code ec;
    if (!s_loaded && !fs::exists(file, ec)) {  // first run: write the defaults
        std::ofstream out(file, std::ios::binary);
        if (out) {
            out << kDefaultFile;
            out.close();
            logf("gfx", "wrote %s with the defaults", utf8Of(file).c_str());
        }
    }
    s_loaded = true;
    const bool has = fs::is_regular_file(file, ec);
    if (!has) {
        if (s_hadFile) logf("gfx", "graphics.json gone: the game's own distances");
        s_hadFile = false;
        s_values = Values{};
        return;
    }
    const auto stamp = fs::last_write_time(file, ec);
    if (ec || (s_hadFile && stamp == s_stamp)) return;
    s_hadFile = true;
    s_stamp = stamp;
    load(file);
}

}  // namespace

double modelLod() {
    refresh();
    return s_values.modelLod;
}
double groundProps() {
    refresh();
    return s_values.groundProps;
}
double treeDetail() {
    refresh();
    return s_values.treeDetail;
}
bool glowMasks() { return s_values.glowMasks; }
double glowGain() { return s_values.glowGain; }
bool bloom() { return s_values.bloom; }
double bloomStrength() { return s_values.bloomStrength; }
bool lighting() { return s_values.lighting; }
double lightStrength() { return s_values.lightStrength; }
bool godRays() { return s_values.godRays; }
double godRaysStrength() { return s_values.godRaysStrength; }
int maxLights() { return s_values.maxLights; }
int lightingDebug() { return ext::developer() ? s_values.lightingDebug : 0; }  // (developer mode only)
bool shadows() { return s_values.shadows; }
double shadowStrength() { return s_values.shadowStrength; }
double shadowDistance() { return s_values.shadowDistance; }
int shadowSize() { return s_values.shadowSize; }
int fogQuality() { return s_values.fogQuality; }
bool volumeClouds() { return s_values.volumeClouds; }
bool heatHaze() { return s_values.heatHaze; }
int volumetricDebug() { return ext::developer() ? s_values.volumetricDebug : 0; }
double effectLimits() { return s_values.effectLimits; }
double debrisRange() { return s_values.debrisRange; }
void applyDebrisRange() {
    if (!s_loaded) refreshFile();
    const float k = float(std::clamp(s_values.debrisRange, 1.0, 4.0));
    for (const DebrisConst* c : {&kDebrisCell, &kDebrisHalf, &kDebrisTwo, &kDebrisHalfNeg}) debrisWrite(*c, c->orig * k);
    debrisWrite(kDebrisRebuild2, kDebrisRebuild2.orig * k * k);
    // the draw's depths scale too: models out to the game's own 1.25 cells (the grid refills a far slab 1.5 cells away
    // when it recentres: a reach past that showed pieces appearing, 2026-12-10), the far dots from 1 cell (alpha 0 at
    // 2.5 cells, full from 1.67). (2026-12-10 the dots were turned off over 1x: a freshly filled slab showed as a sheet
    // of white points. That was their alpha never reaching the screen, fixed in hle_GXBegin; the models' fade over 1x
    // is hle_ModelMeshDrawMtx's, times the game's)
    for (const DebrisConst* c : {&kDebrisModelFar, &kDebrisModelFull, &kDebrisModelFade, &kDebrisDotFar, &kDebrisDotFull,
                                 &kDebrisDotFade})
        debrisWrite(*c, c->orig * k);
    logf("gfx", "debris field range %gx: cells %g, models to %g", double(k), double(kDebrisCell.orig * k),
         300.0 * k);
}
float debrisCell() {
    const float c = bflt(rd32(kDebrisCell.addr));
    return std::isfinite(c) && c >= kDebrisCell.orig ? c : kDebrisCell.orig;
}

Values current() {
    if (!s_loaded) refreshFile();  // (the launcher, before the game has read it)
    return s_values;
}

void set(const Values& in) {
    Values v = in;
    const auto dist = [](double d) { return d == 0 ? 0.0 : std::clamp(d, kMin, kMax); };
    v.modelLod = dist(v.modelLod);
    v.groundProps = dist(v.groundProps);
    v.treeDetail = dist(v.treeDetail);
    v.animation = dist(v.animation);
    v.glowGain = std::clamp(v.glowGain, 0.0, 8.0);
    v.bloomStrength = std::clamp(v.bloomStrength, 0.0, 8.0);
    v.lightStrength = std::clamp(v.lightStrength, 0.0, 4.0);
    v.godRaysStrength = std::clamp(v.godRaysStrength, 0.0, 4.0);
    v.maxLights = std::clamp(v.maxLights, 1, 256);
    v.lightingDebug = std::clamp(v.lightingDebug, 0, 4);
    v.shadowStrength = std::clamp(v.shadowStrength, 0.0, 1.0);
    v.shadowDistance = std::clamp(v.shadowDistance, 500.0, 10000.0);
    v.shadowSize = v.shadowSize <= 1024 ? 1024 : v.shadowSize <= 2048 ? 2048 : 4096;
    v.fogQuality = std::clamp(v.fogQuality, 0, 3);
    v.volumetricDebug = std::clamp(v.volumetricDebug, 0, 3);
    v.effectLimits = std::clamp(v.effectLimits, 1.0, 8.0);
    v.debrisRange = std::clamp(std::round(v.debrisRange), 1.0, 4.0);
    std::lock_guard<std::mutex> lock(s_saveLock);
    s_values = v;
    s_pending = true;
    s_saveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
}

void flush() {
    std::lock_guard<std::mutex> lock(s_saveLock);
    if (!s_pending || std::chrono::steady_clock::now() < s_saveAt) return;
    s_pending = false;
    const fs::path file = filePath();
    if (file.empty()) return;
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out) {
            logf("gfx", "could not write %s", utf8Of(file).c_str());
            return;
        }
        out << fileText(s_values);
    }
    std::error_code ec;
    s_stamp = fs::last_write_time(file, ec);  // (our own write: not read back)
    s_hadFile = true;
    logf("gfx", "graphics.json saved from the launcher");
}

}  // namespace rt::gfxsettings

namespace rt {

// ModelLodSelect (0x7FC13E18; hooks.txt; only caller ModelDraw? 0x7FC11DDC): (f1 the model's
// view depth (instance +0x214), f2 its radius (header +0x60)) -> r3 detail flags. With
// d = f1 - f2 and r = f2 clamped to 1..1500: T1 = max(35r, 10), T2 = max(75r, 20),
// T3 = max(150r, 150); d > 0.2 T1 sets 0x10, d > T1 0x04, d > T2 0x02, d > T3 0x09 (the last
// step: not drawn). Every threshold is a multiple of the same r, so dividing d by the setting
// moves all of them out together; "off" makes d 0 (no flags: the full model at any distance,
// up to the far clip). The radius stays the game's.
// While a cutscene plays and in a second view of the world (ext::secondView): always the full model (2026-12-07: low-poly
// ships in cutscenes; a scene camera with a narrow fov shows far models big, and the depth alone ignores that).
// The space debris field's pieces (DebrisFieldDraw? below, a range over 1x): never cut by the LOD's last step (
// 2026-12-10: pieces popped in at 4x: a small piece's last LOD step, 150 x its radius, cut it off while the field's
// fade still had it near full), but the lower detail steps do apply (perf 2026-12-11: every piece at full detail to
// 4x the reach was most of Ison Ambush Redux's 35-44k draws' vertex work): the depth stays under 0.9 x T3.
static bool s_debrisDrawing = false;  // a range over 1x: debrisDrawPieces below
static bool s_inDebrisField = false;  // any range: DebrisFieldDraw? is running
void hle_ModelLodSelect(Ctx& c) {
    const double scale = cutscene::playing() || ext::secondView() ? 0.0 : gfxsettings::modelLod();
    if (s_debrisDrawing) {
        const double r = c.f[2], rc = std::clamp(r, 1.0, 1500.0);
        double d = scale == 0 ? 0.0 : (c.f[1] - r) / scale;
        d = std::min(d, 0.9 * std::max(150.0 * rc, 150.0));
        c.f[1] = c.ps1[1] = rsingle(r + d);
        return gfn::ModelLodSelect_orig(c);
    }
    if (scale != 1.0) {
        const double r = c.f[2];
        const double d = c.f[1] - r;
        c.f[1] = c.ps1[1] = rsingle(scale == 0 ? r : r + d / scale);
    }
    gfn::ModelLodSelect_orig(c);
}

// EffectsSystemInit (0x7FC73908; hooks.txt hle + a custom-mission "wrap", so the level reads as the host's in here;
// from LevelInitSystems? 0x7FC0260C at each level load): sets up the level's effect pools from a budget row:
// [0x8005CC48 + 4 x level (0x7FDE822C)] -> 11 s16 counts (static read 2026-12-09, EFFECT-LIMITS.md):
//   0 fireball sprites (ExplosionTexturesLoad 0x7FC7C2C4, 52 B)   1 fire flames (FirePoolInit 0x7FC7CE00, 44 B)
//   2 smoke puffs (SmokePuffPoolInit 0x7FC82194, 80 B)            3 hit sparks (HitSparkPoolInit 0x7FC85158, 68 B)
//   4-6 hit debris pieces, 3 kinds (MiscDebrisInit 0x7FC77950)    7 shockwaves (ShockwavePoolInit 0x7FC81444)
//   8, 9 water splashes / ripples (WaterFxPoolsInit 0x7FC89864)  10 scorch marks (BurnMarkPoolInit 0x7FC80440)
// Levels 0-17: 200 / 1000 / 1000 / 256 / 64 / 600 / 64 / 16 / 64 / 64 / 512 (levels 1 and 6: 4000 smoke puffs, other
// debris splits); the front end rows are all 4. A full pool skips the effect. The row (game data, read only here) is
// multiplied by graphics.json effect_limits for the call and put back; pools are u16-indexed (0xFFFF = none), so a
// count stays under 0xFFFF. The heap extension (232 MiB) holds them easily (8x: about 3 MB).
void hle_EffectsSystemInit(Ctx& c) {
    const double k = gfxsettings::effectLimits();
    constexpr gaddr::GameAddr kRows{0x8005CC48u};
    constexpr u32 kLevelsInTable = 26, kCounts = 11;
    const u32 level = rd32(gaddr::kCurrentLevel);
    const u32 row = level < kLevelsInTable ? rd32(kRows + 4 * level) : 0;
    if (k <= 1.0 || row < GA(0x7FD9F000u) || row >= GA(0x7FDE8000u)) return gfn::EffectsSystemInit_orig(c);
    uint16_t was[kCounts];
    for (u32 i = 0; i < kCounts; i++) {
        was[i] = uint16_t(rd16(row + 2 * i));
        const long n = std::lround(double(int16_t(was[i])) * k);
        if (int16_t(was[i]) > 0) wr16(row + 2 * i, uint16_t(std::clamp(n, 1L, 32000L)));
    }
    logf("gfx", "level %u effect pools x%g: %d sprites, %d flames, %d smoke, %d sparks", level, k, int(int16_t(rd16(row))),
         int(int16_t(rd16(row + 2))), int(int16_t(rd16(row + 4))), int(int16_t(rd16(row + 6))));
    gfn::EffectsSystemInit_orig(c);
    for (u32 i = 0; i < kCounts; i++) wr16(row + 2 * i, was[i]);
}

// DebrisFieldInit (0x7FC9FCE4; hooks.txt; field r3, from DebrisFieldCreate? 0x7FC9FCB4 at a level's load): the space
// debris field's sizes for graphics.json debris_field_range go in first (gfxsettings::applyDebrisRange above).
void hle_DebrisFieldInit(Ctx& c) {
    gfxsettings::applyDebrisRange();
    gfn::DebrisFieldInit_orig(c);
}

// DebrisFieldAllocCells? (0x7FCA040C; hooks.txt; field r3, from DebrisFieldInit): the game's function in C++, with one
// change. It finds the most pieces any cell of the zones' box can need (each zone's density over a cell, capped by its
// own count), sizes every array from that (field +0x2C per cell, +0x28 = 125 cells' worth: +0x0 x 16, +0x4 x 44 bytes;
// the per-cell counts are u16) and builds the grid. The game caps the per-cell count at 216 (cmpwi 0xD8): fine for
// 240-unit cells, but at a range k a cell holds k^3 the volume, so the field thinned out round the player (2026-12-13:
// "very few debris", 4x kept a fifteenth of Ison's thickest zone). Over 1x the cap is debris.json "cell_cap" instead
// (every live piece spins and moves each frame: 27000 cost about 0.2 ms at 144 fps). At 1x it is the game's own.
// Everything else as the game: the float maths in single precision, an unknown zone shape keeps the last count, the
// failure paths free the field (DebrisFieldFree?, flag 1). The rebuild's start (three times the .sdata2 float at
// 0x80098ED4) is put in the port scratch (the game kept it in its own stack frame).
RT_TUNE(kDebrisCellCap, "debris", "cell_cap", 1728.f, 216.f, 8000.f, 1.f,
        "most debris pieces a field cell holds at a range over 1x (the game: 216; the cells are range^3 bigger)");
void hle_DebrisFieldAllocCells(Ctx& c) {
    const u32 field = c.r[3];
    const float cell = bflt(rd32(GA(0x80098EC8u))), half = bflt(rd32(GA(0x80098ECCu))), sphere = bflt(rd32(GA(0x80098ED0u)));
    const u32 zones = rd32(field + 0x10);
    const s32 count = s32(rd32(field + 0x24));
    wr32(field + 0x2C, 0);
    // the zones' box
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    for (s32 i = 0; i < count; i++) {
        const u32 z = zones + 60u * u32(i);
        for (u32 a = 0; a < 3; a++) {
            const float ctr = bflt(rd32(z + 4 * a)), h = bflt(rd32(z + 12 + 4 * a));
            if (i == 0 || ctr - h < lo[a]) lo[a] = ctr - h;
            if (i == 0 || ctr + h > hi[a]) hi[a] = ctr + h;
        }
    }
    for (u32 a = 0; a < 3; a++) {  // (snapped to whole cells, toward zero as the game's fctiwz)
        lo[a] = cell * float(s32(lo[a] / cell));
        hi[a] = cell * float(s32(hi[a] / cell));
    }
    const bool lifted = cell > 240.f;
    const s32 cap = lifted ? s32(kDebrisCellCap) : 216;
    s32 most = 0, n = 0;
    for (float x = lo[0]; x <= hi[0]; x += cell)
        for (float y = lo[1]; y <= hi[1]; y += cell)
            for (float zc = lo[2]; zc <= hi[2]; zc += cell) {
                const float p[3] = {x, y, zc};
                s32 sum = 0;
                for (s32 i = 0; i < count; i++) {
                    const u32 z = zones + 60u * u32(i);
                    bool in = true;
                    for (u32 a = 0; a < 3 && in; a++) {
                        const float ctr = bflt(rd32(z + 4 * a)), h = bflt(rd32(z + 12 + 4 * a));
                        in = !(ctr - h > p[a] + half) && !(ctr + h < p[a] - half);
                    }
                    if (!in) continue;
                    const s32 pieces = s32(rd32(z + 24));
                    const float hx = bflt(rd32(z + 12)), hy = bflt(rd32(z + 16)), hz = bflt(rd32(z + 20));
                    if (const u8 shape = rd8(z + 56); shape == 0) {
                        const float s = cell / hx;
                        n = s32(sphere * (s * (s * (s * float(pieces)))));
                    } else if (shape == 1) {
                        n = s32((cell / hz) * ((cell / hy) * (float(pieces) * (cell / hx))));
                    }
                    sum += std::min(n, pieces);
                }
                if (sum > most) most = std::min(sum, cap);
            }
    wr32(field + 0x2C, u32(most));
    const u32 total = u32(most) * 125u;
    wr32(field + 0x28, total);
    const auto alloc = [&](u32 size) { return control::guestCall(c, gfn::HeapAlloc, size, 0); };
    const auto fail = [&] { control::guestCall(c, gfn::DebrisFieldFree, field, 1); };
    if (!(wr32(field + 0x0, alloc(total << 4)), rd32(field + 0x0))) return fail();
    if (!(wr32(field + 0x4, alloc(total * 44u)), rd32(field + 0x4))) return fail();
    if (!(wr32(field + 0xC, alloc(2000)), rd32(field + 0xC))) return fail();
    constexpr u32 kStart = kPortScratch + 0xC40;  // (3 floats; free between the medal table and the award text)
    const u32 start = rd32(GA(0x80098ED4u));
    for (u32 a = 0; a < 3; a++) wr32(kStart + 4 * a, start);
    control::guestCall(c, gfn::DebrisFieldRebuild, field, kStart);
    wr32(field + 0x14, alloc(0xB220));  // (the far dots: 3800 x 12 bytes and 3800 bytes; the draw stops at 3800)
    wr32(field + 0x18, alloc(0xED8));
    if (lifted)
        logf("gfx", "debris field: %d pieces a cell (the game caps it at 216), %u kept", most, total);
}

// DebrisFieldDraw (0x7FCA15AC; hooks.txt; field r3, view r4): draws the debris field's piece models through
// 0x7FC12164, which asks ModelLodSelect for the detail step; with a range over 1x (debris_field_range) the pieces skip
// it (hle_ModelLodSelect above), so only the field's fade (applyDebrisRange) hides far ones.
static u32 s_debrisDrawField = 0;  // the field DebrisFieldDraw? is drawing (hle_GXBegin: its far dots)
static bool s_debrisDotTev = false;  // hle_GXBegin set the dots' TEV alpha (put back after the draw)
// The far dots over 1x (2026-12-13: "dots are invisible on any other setting"): the draw lists a dot for each piece
// past the models' full-size depth in view, and stops at 3800 (cmpwi 0xED8, 7FCA1C18). Over 1x the grid holds k^3 the
// pieces, so the list filled up with the first cells (cell order: one side of the screen) and the rest had none. So
// for the draw a cell past the game's own model reach (300) keeps a share of its pieces: g x (300 / its nearest
// distance)^2 (the models are not cut: debrisDrawPieces has its own loop), times g, which follows the list: down 3% a frame while the list is over 90% full, back up 1% under 70%. Its
// count (u16, cell entry +0xC) is cut and put back after the draw. The pieces kept are the cell's first (scattered at
// random in it), and the last fifth of them fade (hle_GXBegin) as the share moves.
namespace {
struct DebrisCut {
    u32 cell, count;  // (the game's count, put back after the draw)
    float keep;       // the share of the pieces kept, in pieces
};
std::vector<DebrisCut> s_debrisCuts;
float s_debrisDotBudget = 1.f;                // g above
u32 s_debrisLastDots = 0;                     // the list's length last draw (hle_GXBegin)
}  // namespace
// the eye at the last draw (view +0x24, DebrisFieldRecenter's), for the step and the collision below
static float s_debrisEye[3] = {0, 0, 0};
static bool s_debrisEyeSet = false;
// a cell's distance from the eye, less half its diagonal (its centre: the entry's position, +0x0)
static float debrisCellDistance(u32 entry) {
    float d2 = 0.f;
    for (u32 a = 0; a < 3; a++) {
        const float v = bflt(rd32(entry + 4 * a)) - s_debrisEye[a];
        d2 += v * v;
    }
    return std::sqrt(d2) - 0.87f * gfxsettings::debrisCell();
}
static void debrisThinFarCells(u32 field) {
    s_debrisCuts.clear();
    const u32 cells = rd32(field + 0xC), cap = rd32(field + 0x2C);
    if (!cap || !guestPtr(cells)) return;
    if (s_debrisLastDots >= 3420) s_debrisDotBudget = std::max(0.02f, s_debrisDotBudget * 0.97f);
    else if (s_debrisLastDots < 2660) s_debrisDotBudget = std::min(1.f, s_debrisDotBudget * 1.01f);
    s_debrisLastDots = 0;
    for (u32 i = 0; i < 125; i++) {
        const u32 entry = cells + 16 * i, count = rd16(entry + 0xC), n = std::min(count, cap);
        if (!n) continue;
        const float d = debrisCellDistance(entry);
        if (!std::isfinite(d) || d <= 300.f) continue;
        const float share = std::min(1.f, s_debrisDotBudget * (300.f / d) * (300.f / d));
        const float keep = float(n) * share;
        const u32 kept = std::min(n, u32(std::ceil(keep)));
        if (kept >= n) continue;
        s_debrisCuts.push_back({i, count, keep});
        wr16(entry + 0xC, kept);
    }
}

// The piece models over 1x (perf 2026-12-23: one of the largest costs of a 4x field was that each piece was drawn on its
// own, some ten small draws a piece, although a far piece was only drawn one time in (d / 300)^2). Now the pieces in view
// are gathered per model and each model is drawn once with all their matrices (gx_bridge.h kInstanceMagic), so every
// piece is there. The loop below is the game's (DebrisFieldDraw: the same cull, the same matrix, the same marks on the
// pieces for DebrisFieldStep), with our fade: a piece shrinks from full size at 40% of the reach to nothing at its end.
// Each model goes through the game's own draw with the detail step (ModelLodSelect) its pieces have. A piece a local
// light reaches is drawn alone: the game picks the lights per draw.
namespace {
struct DebrisGroup {
    std::vector<float> mtx;  // 12 a piece: model -> view
};
std::vector<DebrisGroup> s_debrisGroups;  // piece kind x 4 + detail step
std::vector<u32> s_debrisGroupsUsed;

void debrisMarker(u32 v) {
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | v);
}
// a point light (ModelLightsPick 0x7FD2F26C's test: its table, 0x50 bytes each) reaches a sphere in view space
struct DebrisLight {
    float at[3], reach;
};
void debrisLights(const Ctx& c, std::vector<DebrisLight>& out) {
    out.clear();
    const u32 table = GA(0x7FE05FE8u), mask = rd32(c.r[13] - 19460), count = rd32(c.r[13] - 19408);
    const float k = bflt(rd32(c.r[2] - 15612));
    for (u32 i = 0; i < count && i < 256; i++) {
        const u32 l = table + 80u * rd8(table + i + 20508) + 0x1C;
        const u32 kind = rd32(l);
        if (!(rd32(l + 8) & mask) || kind < 2 || kind > 3) continue;
        out.push_back({{bflt(rd32(l + 0x1C)), bflt(rd32(l + 0x20)), bflt(rd32(l + 0x24))}, k * bflt(rd32(l + 64))});
    }
}
void debrisDrawModel(Ctx& c, u32 mesh, const float* m) {
    const u32 at = control::guestScratch(c);
    for (u32 i = 0; i < 12; i++) wr32(at + 4 * i, fbits(m[i]));
    wr8(mesh + 0xF, 0xFF);  // (solid: the fade is its size)
    control::guestCall(c, gfn::ModelMeshDrawMtx_orig, {mesh, at, 0, 0x80});
}
void debrisDrawPieces(Ctx& c, u32 field, u32 view) {
    const u32 pieces = rd32(field + 0x0), records = rd32(field + 0x4), kinds = rd32(field + 0x8);
    const u32 cells = rd32(field + 0xC), cap = rd32(field + 0x2C);
    if (!cap || !guestPtr(pieces) || !guestPtr(records) || !guestPtr(kinds) || !guestPtr(cells)) return;
    float V[12];
    for (u32 i = 0; i < 12; i++) V[i] = bflt(rd32(view + 0x74 + 4 * i));
    const float tanX = std::tan(bflt(rd32(GA(0x80098F10u))) * bflt(rd32(view + 304)));
    const float tanY = std::tan(bflt(rd32(GA(0x80098F14u))) * bflt(rd32(view + 308)));
    const float reach = 300.f * gfxsettings::debrisCell() / 240.f, full = 0.4f * reach;
    const float lod = cutscene::playing() || ext::secondView() ? 0.f : float(gfxsettings::modelLod());
    struct Kind {
        u32 mesh = 0;
        float radius = 0.f, step[3] = {};  // (its size; the depths past which each detail step starts)
    };
    std::array<Kind, 256> kind{};
    static std::vector<DebrisLight> lights;
    debrisLights(c, lights);
    s_debrisGroups.resize(256 * 4);
    s_debrisGroupsUsed.clear();
    for (u32 cell = 0; cell < 125; cell++) {
        const u32 entry = cells + 16 * cell;
        if (!rd8(entry + 0xE) || debrisCellDistance(entry) > reach) continue;  // (the game's cull of the cell)
        const u32 n = std::min<u32>(rd16(entry + 0xC), cap);
        for (u32 i = cell * cap; i < cell * cap + n; i++) {
            const u32 at = pieces + 16 * i;
            u8* p = hpw(at);
            if (!p[0xC]) continue;
            const float x = bflt(rd32(at)), y = bflt(rd32(at + 4)), z = bflt(rd32(at + 8));
            Kind& k = kind[p[0xD]];
            if (!k.mesh) {
                k.mesh = rd32(kinds + 12u * p[0xD] + 4), k.radius = bflt(rd32(kinds + 12u * p[0xD] + 8));
                const float r = std::clamp(k.radius, 1.f, 1500.f);
                k.step[0] = 0.2f * std::max(35.f * r, 10.f), k.step[1] = std::max(35.f * r, 10.f), k.step[2] = std::max(75.f * r, 20.f);
            }
            p[0xE] = 0;
            const float vz = V[8] * x + V[9] * y + V[10] * z + V[11];
            if (vz >= k.radius) continue;
            const float vx = V[0] * x + V[1] * y + V[2] * z + V[3], vy = V[4] * x + V[5] * y + V[6] * z + V[7];
            if (std::max(std::fabs(vx) - k.radius, 0.f) > tanX * std::fabs(vz)) continue;
            if (std::max(std::fabs(vy) - k.radius, 0.f) > tanY * std::fabs(vz)) continue;
            p[0xE] = 1;
            const float d = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (!(d < reach)) {
                if (p[0xC] == 2) p[0xC] = 1;  // (a far one: it doesn't spin)
                continue;
            }
            p[0xC] = 2;
            float t = std::clamp((reach - d) / (reach - full), 0.f, 1.f);
            t = t * t * (3.f - 2.f * t);
            if (t < 0.01f) continue;
            const u32 q = records + 44 * i + 0xC;  // (its quaternion; MtxFromQuat's matrix)
            const float a = bflt(rd32(q)), b = bflt(rd32(q + 4)), e = bflt(rd32(q + 8)), w = bflt(rd32(q + 12));
            const float s = 2.f / std::max(a * a + b * b + e * e + w * w, 1e-20f);
            const float R[9] = {1.f - s * (b * b + e * e), s * (a * b - w * e), s * (a * e + w * b),
                                s * (a * b + w * e), 1.f - s * (a * a + e * e), s * (b * e - w * a),
                                s * (a * e - w * b), s * (b * e + w * a), 1.f - s * (a * a + b * b)};
            float m[12];
            for (u32 r = 0; r < 3; r++)
                for (u32 col = 0; col < 3; col++)
                    m[r * 4 + col] = t * (V[r * 4] * R[col] + V[r * 4 + 1] * R[3 + col] + V[r * 4 + 2] * R[6 + col]);
            m[3] = vx, m[7] = vy, m[11] = vz;
            const bool lit = std::any_of(lights.begin(), lights.end(), [&](const DebrisLight& l) {
                const float dx = vx - l.at[0], dy = vy - l.at[1], dz = vz - l.at[2], far = k.radius + l.reach;
                return dx * dx + dy * dy + dz * dz < far * far;
            });
            if (lit) {
                debrisDrawModel(c, k.mesh, m);
                continue;
            }
            const float depth = lod > 0.f ? (-vz - k.radius) / lod : 0.f;
            const u32 g = p[0xD] * 4u + (depth > k.step[2] ? 3 : depth > k.step[1] ? 2 : depth > k.step[0] ? 1 : 0);
            DebrisGroup& group = s_debrisGroups[g];
            if (group.mtx.empty()) s_debrisGroupsUsed.push_back(g);
            group.mtx.insert(group.mtx.end(), m, m + 12);
        }
    }
    for (const u32 g : s_debrisGroupsUsed) {
        std::vector<float>& m = s_debrisGroups[g].mtx;
        debrisMarker(gfx::kInstanceMagic | gfx::instanceQueue(m));
        debrisDrawModel(c, kind[g / 4].mesh, m.data());  // (any of the group's: the same detail step)
        debrisMarker(gfx::kInstanceEnd);
        m.clear();
    }
}
}  // namespace

void hle_DebrisFieldDraw(Ctx& c) {
    s_debrisDrawing = gfxsettings::debrisCell() > 240.f;
    s_inDebrisField = true;
    s_debrisDrawField = c.r[3];
    const u32 field = c.r[3], view = c.r[4], eye = view + 0x24;
    if (guestPtr(eye)) {
        for (u32 a = 0; a < 3; a++) s_debrisEye[a] = bflt(rd32(eye + 4 * a));
        s_debrisEyeSet = true;
    }
    if (s_debrisDrawing && s_debrisEyeSet) debrisThinFarCells(field);
    debrisMarker(gfx::kNoShadowMagic);  // (thousands of small pieces: shadows nobody sees)
    gfn::DebrisFieldDraw_orig(c);       // (over 1x only its cells' cull and the far dots)
    if (const u32 cells = rd32(field + 0xC); guestPtr(cells))
        for (const DebrisCut& k : s_debrisCuts) wr16(cells + 16 * k.cell + 0xC, k.count);
    s_debrisCuts.clear();
    if (s_debrisDotTev) control::guestCall(c, gfn::GXSetTevAlphaIn, 0, 7, 2, 6, 7);  // (the game's: ZERO, A1, KONST, ZERO)
    s_debrisDotTev = false;
    if (s_debrisDrawing && guestPtr(view)) debrisDrawPieces(c, field, view);
    debrisMarker(gfx::kNoShadowMagic | 1);
    s_debrisDrawing = s_inDebrisField = false;
    s_debrisDrawField = 0;
}

// The step over 1x (perf 2026-12-13, Ison Ambush Redux at 4x: collision ~14% of the game thread against ~4% at 1x, the
// step ~4%). DebrisFieldStep? (0x7FCA10FC; hooks.txt; field r3, dt f1) spins every piece of each visible cell (entry
// byte +0xE): a cell wholly past the model reach shows only dots, which don't turn, so it is left out of the step (its
// byte cleared for the call and put back). DebrisPieceCollide? (0x7FCA12CC; hooks.txt; field r3, piece index r4, dt
// f1) sweeps each piece of the centre cell along its velocity: the centre cell is range^3 the volume, so only pieces
// within 240 of the eye on each axis (all a 1x field's centre cell can hold) are swept.
void hle_DebrisFieldStep(Ctx& c) {
    const u32 field = c.r[3], cells = rd32(field + 0xC);
    if (!s_debrisEyeSet || gfxsettings::debrisCell() <= 240.f || !guestPtr(cells)) return gfn::DebrisFieldStep_orig(c);
    const float reach = 300.f * gfxsettings::debrisCell() / 240.f;
    std::array<u8, 125> was{};
    for (u32 i = 0; i < 125; i++) {
        const u32 entry = cells + 16 * i;
        was[i] = u8(rd8(entry + 0xE));
        if (was[i] && debrisCellDistance(entry) > reach) wr8(entry + 0xE, 0);
    }
    gfn::DebrisFieldStep_orig(c);
    for (u32 i = 0; i < 125; i++) wr8(cells + 16 * i + 0xE, was[i]);
}
void hle_DebrisPieceCollide(Ctx& c) {
    if (s_debrisEyeSet && gfxsettings::debrisCell() > 240.f) {
        const u32 pieces = rd32(c.r[3] + 0x0), p = pieces + 16 * c.r[4];
        if (guestPtr(pieces))
            for (u32 a = 0; a < 3; a++)
                if (std::fabs(bflt(rd32(p + 4 * a)) - s_debrisEye[a]) > 240.f) return;
    }
    gfn::DebrisPieceCollide_orig(c);
}
// The far dots' fade-in (2026-12-13: "the little white specks are the issue for the popin"; keep the game's look). Past
// the model reach every piece is one white GX point (alpha 0 at depth 600, full from 400). The grid follows the eye: a
// cell's crossing wraps the far slab round to 360-600 ahead with new pieces (DebrisCellFill?), so their dots appeared
// at once, half to fully bright. Now a wrapped cell's pieces fade in over debris.json "dot_fade" seconds; every other
// dot is the game's (turning wraps nothing, so it shows at once). The draw copies each piece's position (field +0x0,
// 16 bytes a piece) bit for bit into the dots (+0x14, 12 bytes; alpha bytes +0x18) and then sends them after GXBegin
// (points 0xB8, count r5): at that GXBegin the new pieces' current positions find their dots, and their alpha drops.
RT_TUNE(kDebrisDotFade, "debris", "dot_fade", 0.35f, 0.f, 3.f, 0.05f,
        "seconds a new debris cell's far dots take to fade in (0: at once, as the game)");
namespace {
struct DebrisFill {
    u32 field, cell;
    std::chrono::steady_clock::time_point at;
};
std::vector<DebrisFill> s_debrisFills;
}  // namespace

// DebrisCellFill? (0x7FCA0B34; hooks.txt; field r3, cell r4, cell position r5): the cell's new pieces fade in from now
void hle_DebrisCellFill(Ctx& c) {
    const u32 field = c.r[3], cell = c.r[4];
    gfn::DebrisCellFill_orig(c);
    if (kDebrisDotFade <= 0.f || cell >= 125) return;
    std::erase_if(s_debrisFills, [&](const DebrisFill& f) { return f.field == field && f.cell == cell; });
    s_debrisFills.push_back({field, cell, std::chrono::steady_clock::now()});
}

// The far dots' alpha (2026-12-13: "dots still pop in on 1x"): the draw sends each dot's alpha with its vertex, but
// the TEV stage it leaves set takes its alpha from A1 x K0 (aurora's state at the points draw: alpha in ZERO, A1,
// KONST, ZERO; colour RASC x C1), so the dots' fade (and ours above) never showed: a dot came in at full strength at
// depth 600. While the dots draw, stage 0's alpha is the dot's own times A1 (ZERO, RASA, A1, ZERO); hle_DebrisFieldDraw
// puts the game's back after.
// (the new cells' dots and the thinned cells' last kept ones get a share of their alpha: above). The list follows the
// pieces' order (cells 0-124, each cell's pieces in order, only those in view and far enough), so one walk along the
// pieces finds each dot's cell and piece (its position is the piece's, bit for bit).
static void debrisFadeDots(u32 field, u32 count) {
    const u32 pieces = rd32(field + 0x0), cells = rd32(field + 0xC), cap = rd32(field + 0x2C);
    const u32 dots = rd32(field + 0x14), alphas = rd32(field + 0x18);
    const float span = kDebrisDotFade;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(s_debrisFills, [&](const DebrisFill& f) {
        return f.field != field || span <= 0.f || std::chrono::duration<float>(now - f.at).count() >= span;
    });
    if ((s_debrisFills.empty() && s_debrisCuts.empty()) || !cap || !guestPtr(pieces) || !guestPtr(cells) ||
        !guestPtr(dots) || !guestPtr(alphas) || count > 3800)
        return;
    std::array<float, 125> fill, keep;  // a cell's fade-in share (1: none) and kept pieces (-1: not cut)
    fill.fill(1.f), keep.fill(-1.f);
    for (const DebrisFill& f : s_debrisFills) {
        const float t = std::clamp(std::chrono::duration<float>(now - f.at).count() / span, 0.f, 1.f);
        fill[f.cell] = std::min(fill[f.cell], t * t * (3.f - 2.f * t));
    }
    for (const DebrisCut& k : s_debrisCuts) keep[k.cell] = k.keep;
    u32 cell = 0, j = 0, n = std::min<u32>(rd16(cells + 0xC), cap);
    for (u32 i = 0; i < count; i++) {
        const u32 dot = dots + 12 * i, x = rd32(dot), y = rd32(dot + 4), z = rd32(dot + 8);
        for (;;) {  // (the next piece at this dot's position)
            while (j >= n && ++cell < 125) j = 0, n = std::min<u32>(rd16(cells + 16 * cell + 0xC), cap);
            if (cell >= 125) return;  // (not the pieces' order after all: leave the rest)
            const u32 p = pieces + 16 * (cell * cap + j++);
            if (rd32(p) == x && rd32(p + 4) == y && rd32(p + 8) == z) break;
        }
        float t = fill[cell];
        if (const float k = keep[cell]; k >= 0.f) {
            const float band = std::max(1.f, 0.2f * k);
            t *= std::clamp((k - float(j - 1)) / band, 0.f, 1.f);
        }
        if (t < 1.f) wr8(alphas + i, u8(float(rd8(alphas + i)) * t + 0.5f));
    }
}

// GXBegin (0x80033130; hooks.txt; primitive r3, format r4, count r5): only the debris field's far dots are touched
void hle_GXBegin(Ctx& c) {
    if (!s_inDebrisField || c.r[3] != 0xB8) return gfn::GXBegin_orig(c);
    const u32 count = c.r[5] & 0xFFFF;
    s_debrisLastDots = count;
    debrisFadeDots(s_debrisDrawField, count);
    control::guestCall(c, gfn::GXSetTevAlphaIn, 0, 7, 5, 2, 7);  // (stage 0: ZERO, RASA, A1, ZERO)
    s_debrisDotTev = true;
    gfn::GXBegin_orig(c);
}

// ModelMeshDrawMtx (0x7FC12164; hooks.txt; mesh r3, 3x4 view matrix r4, r5 0/1, flags r6): the debris field draws each
// piece model through it. Over 1x debrisDrawPieces draws them all, after the game's loop.
void hle_ModelMeshDrawMtx(Ctx& c) {
    if (!s_debrisDrawing) gfn::ModelMeshDrawMtx_orig(c);
}

// GroundPropsDrawItems (0x7FCA3DC4; hooks.txt; system r3, view r4): draws the ground decoration
// items. An item is skipped at view depth <= -1000 (item byte +0x18 bit 0: the kind that fades
// out, alpha from 230 / 200 down to 0 over that range) or <= -4000 (the rest, fading over its
// last 600). Those two limits are the floats at 0x80098F78 / 0x80098F7C (r2-0x5AA8 / -0x5AA4),
// read only here (checked over the whole DOL): scaled for the call, then put back. The trees' LOD step (full model
// under 600, then "_1", then "_2": 0x80098F88, also read only here) the same way by tree_detail_distance. Custom
// levels' shader planet view (terrain.h planetView): not drawn.
void hle_GroundPropsDrawItems(Ctx& c) {
    if (terrain::planetView()) return;  // (the shader planet's view: no ground drawn, so none of its decorations)
    double scale = gfxsettings::groundProps(), lod = gfxsettings::treeDetail();
    trees::depthWindow(true);  // (a custom level's trees write depth: gx_bridge.h kDepthWriteMagic)
    if (scale == 1.0 && lod == 1.0) {
        trees::canopyDraw(true);
        gfn::GroundPropsDrawItems_orig(c);
        trees::canopyDraw(false);
        return trees::depthWindow(false);
    }
    if (scale == 0) scale = gfxsettings::kMax;
    if (lod == 0) lod = gfxsettings::kMax;
    constexpr gaddr::GameAddr kNear{0x80098F78u}, kFar{0x80098F7Cu}, kLodStep{0x80098F88u};
    const u32 nearWas = rd32(kNear), farWas = rd32(kFar), stepWas = rd32(kLodStep);
    wr32(kNear, fbits(float(-1000.0 * scale)));
    wr32(kFar, fbits(float(-4000.0 * scale)));
    wr32(kLodStep, fbits(float(600.0 * lod)));
    trees::canopyDraw(true);
    gfn::GroundPropsDrawItems_orig(c);
    trees::canopyDraw(false);
    wr32(kNear, nearWas);
    wr32(kFar, farWas);
    wr32(kLodStep, stepWas);
    trees::depthWindow(false);
}

}  // namespace rt
