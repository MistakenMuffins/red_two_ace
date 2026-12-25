// Custom levels: level packs in mods, loaded into the empty host stage l13 (custom_level.h).
#include "custom_level.h"
#include "control.h"
#include "coop.h"
#include "custom_level_def.h"

#include "award_screen.h"

#include "camera_rig.h"
#include "craft_swap.h"
#include "craft_variant.h"
#include "custom_mission.h"
#include "cutscene.h"
#include "effects.h"
#include "lang.h"
#include "flight_ceiling.h"
#include "placed_models.h"
#include "trees.h"
#include "camera_api.h"
#include "environment.h"
#include "ext.h"
#include "play_mode.h"
#include "player_team.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "gfx_settings.h"
#include "lighting.h"
#include "mission_select.h"
#include "lua_menu.h"
#include "lua_pause.h"
#include "mod_list.h"
#include "mod_package.h"
#include "update.h"
#include "nav.h"
#include "runtime.h"
#include "sky.h"
#include "game_sky.h"
#include "skybox_files.h"
#include "sky_objects.h"
#include "spline_path.h"
#include "terrain.h"
#include "trigger_zones.h"
#include "weather.h"
#include "weapon_models.h"
#include "group_ctrl.h"
#include "wingmen_ext.h"
#include "tunables.h"
#include "world_spawn.h"
#include "hook_chain.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace rt::level {
namespace fs = std::filesystem;

namespace {

constexpr gaddr::GameAddr kMainMode = gaddr::kMainMode;          // 3 = in a mission, 6/7 = front end
constexpr gaddr::GameAddr kMission = gaddr::kMission;            // the level being played (as lua_play.cpp reads it)
constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;              // [kPlayer] = the player's craft
constexpr gaddr::GameAddr kCameraPtr = gaddr::kCameraPtr;        // the game camera
constexpr gaddr::GameAddr kCameraBlend = gaddr::kSwapCameraBlend;
constexpr int kMaxLevel = 16;
// The ship-select hangars (l18 Hoth, l19 Home One, l20 Yavin, l21 Imperial; mission select thread, unverified) can be
// hosts too: the ship editor's stage (thread "Plan a ship editor for anchor points", 2026-12-03). They load
// through LevelRun like a mission (main mode 3, PlayerCreate runs), so the custom level code needs nothing else.
constexpr int kFirstHangar = 18, kLastHangar = 21;
bool hostAllowed(int h) { return (h >= 0 && h <= kMaxLevel) || (h >= kFirstHangar && h <= kLastHangar); }
constexpr int kStartAfterFrames = 15;                // flying this many frames before the level starts
constexpr int kLaunchTimeoutFrames = 60 * 60;        // a launch that never reached the host is dropped
// The level's flight ceiling: the float MaxAltitude (7FC40344) returns, also the level box's max y (CHEATS.md, OBJECT-JSON.md 12)
constexpr gaddr::GameAddr kLevelCeiling{0x7FDEFF1Cu};
constexpr double kDefaultCeiling = 20000.0;          // custom levels: high enough for a space zone far above the clouds

// ---- guest memory --------------------------------------------------------------------------------

// ---- a level pack (custom_level_def.h) ----------------------------------------------------------
}  // namespace
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
namespace {

Def readDef(const std::string& mod, const fs::path& dir) {
    Def d;
    d.mod = mod;
    d.folder = utf8Of(dir.filename());
    d.id = mod + "/" + d.folder;
    d.dir = utf8Of(dir);
    d.thumbnail = utf8Of(dir / "thumbnail.png");
    d.name = d.folder;
    std::ifstream f(dir / "level.json", std::ios::binary);
    if (!f) return d.error = "no level.json", d;
    std::ostringstream ss;
    ss << f.rdbuf();
    nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return d.error = "level.json is not a JSON object", d;
    auto str = [](const nlohmann::json& o, const char* k, const std::string& def) {
        return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : def;
    };
    auto num = [](const nlohmann::json& o, const char* k, double& out) {
        if (o.contains(k) && o[k].is_number()) return out = o[k].get<double>(), true;
        return false;
    };
    d.name = str(j, "name", d.folder);
    d.description = str(j, "description", "");
    d.author = str(j, "author", "");
    d.sky = str(j, "sky", "default");
    if (j.contains("env") && j["env"].is_object()) d.env = j["env"];
    if (j.contains("planet") && j["planet"].is_object()) d.planet = j["planet"];
    if (j.contains("water") && (j["water"].is_object() || j["water"].is_boolean())) d.water = j["water"];
    if (j.contains("empty") && j["empty"].is_boolean()) d.empty = j["empty"].get<bool>();
    if (j.contains("debris_field") && j["debris_field"].is_boolean()) d.debris = j["debris_field"].get<bool>();
    if (j.contains("debris_ground") && j["debris_ground"].is_boolean()) d.debrisGround = j["debris_ground"].get<bool>();
    if (j.contains("sky_objects") && j["sky_objects"].is_array()) d.skyObjects = j["sky_objects"];
    if (j.contains("bounds")) {
        const nlohmann::json& b = j["bounds"];
        const auto vec3 = [](const nlohmann::json& a, double out[3]) {
            if (!a.is_array() || a.size() != 3) return false;
            for (size_t i = 0; i < 3; i++)
                if (!a[i].is_number()) return false;
            for (size_t i = 0; i < 3; i++) out[i] = a[i].get<double>();
            return true;
        };
        if (b.is_boolean() && !b.get<bool>()) d.bounds = 0;
        else if (b.is_object() && b.contains("min") && b.contains("max") && vec3(b["min"], d.boundsMin) &&
                 vec3(b["max"], d.boundsMax))
            d.bounds = 1;
    }
    if (j.contains("editor_data") && j["editor_data"].is_object()) d.editorData = j["editor_data"];
    if (j.contains("flat_ground") && j["flat_ground"].is_boolean() && j["flat_ground"].get<bool>()) d.heights = terrain::kHeightsFlat;
    if (j.contains("ground") && j["ground"].is_object()) {
        const nlohmann::json& g = j["ground"];
        if (g.contains("heights")) {
            const nlohmann::json& h = g["heights"];
            if (h.is_string() && h.get<std::string>() == "flat") d.heights = terrain::kHeightsFlat;
            else if (h.is_string() && h.get<std::string>() == "own") d.heights = terrain::kHeightsOwn;
            else if (h.is_number_integer()) d.heights = h.get<int>();
        }
        if (g.contains("map") && g["map"].is_number_integer()) d.map = g["map"].get<int>();
        if (g.contains("painted") && g["painted"].is_string()) {
            const std::string f = g["painted"].get<std::string>();
            // (a plain file name in the level's own folder)
            if (!f.empty() && f.find_first_of("/\\:") == std::string::npos && f != "." && f != "..") d.painted = f;
        }
        if (g.contains("tint") && g["tint"].is_array() && g["tint"].size() == 3)
            for (int i = 0; i < 3; i++)
                if (g["tint"][i].is_number()) d.tint[i] = std::clamp(g["tint"][i].get<float>(), 0.f, 2.f);
        if (g.contains("patches_near") && g["patches_near"].is_boolean()) d.patchesNear = g["patches_near"].get<bool>();
        if (g.contains("forest_tint") && g["forest_tint"].is_number()) d.forestTint = std::clamp(g["forest_tint"].get<float>(), 0.f, 1.f);
        if (g.contains("outer") && g["outer"].is_object()) {
            const nlohmann::json& o = g["outer"];
            const auto num = [&](const char* k, float& v) { if (o.contains(k) && o[k].is_number()) v = o[k].get<float>(); };
            d.outer.on = !(o.contains("on") && o["on"].is_boolean() && !o["on"].get<bool>());
            num("distance", d.outer.distance), num("height", d.outer.height), num("rise", d.outer.rise);
            num("size", d.outer.size), num("roughness", d.outer.roughness);
        }
    }
    if (j.contains("editor") && j["editor"].is_boolean()) d.editor = j["editor"].get<bool>();
    if (j.contains("mode")) {
        const std::string m = j["mode"].is_string() ? j["mode"].get<std::string>() : std::string();
        if (m != "edit" && m != "play") return d.error = "\"mode\" must be \"edit\" or \"play\"", d;
        d.edit = m == "edit";
    }
    // ("return" is no longer read: a level goes back where it was opened from, nav.h. Older saves still have it)
    if (j.contains("stage")) {
        d.stage = j["stage"].is_string() ? j["stage"].get<std::string>() : std::string();
        if (d.stage != "hangar" && d.stage != "mission") return d.error = "\"stage\" must be \"hangar\" or \"mission\"", d;
    }
    if (num(j, "ceiling", d.ceiling) && d.ceiling <= 0) return d.error = "\"ceiling\" must be a height above 0", d;
    if (num(j, "view_distance", d.view) && (d.view < kViewMin || d.view > kViewMax))
        return d.error = "\"view_distance\" must be 2000-40000", d;
    if (j.contains("host")) {
        if (!j["host"].is_number_integer() || !hostAllowed(j["host"].get<int>()))
            return d.error = "\"host\" must be a level number 0-16, or a hangar 18-21", d;
        d.host = j["host"].get<int>();
    }
    if (j.contains("player") && j["player"].is_object()) {
        const nlohmann::json& p = j["player"];
        d.craftName = str(p, "craft", "");
        if (!d.craftName.empty()) {
            d.craft = craftswap::indexOf(d.craftName.c_str());
            if (const int v = variants::find(d.craftName); v >= 0)  // (a craft variant: its base craft, then its model)
                d.craft = variants::get(v)->base, d.variant = variants::get(v)->id;
            std::error_code ec;
            if (d.craft < 0 && fs::is_directory(dir / "mods", ec))  // (a craft of its own mods: resolveCraft, once they run)
                logf("level", "%s: player.craft \"%s\" is not known yet", d.id.c_str(), d.craftName.c_str());
            else if (d.craft < 0 || !craftswap::swappable(d.craft))
                return d.error = "player.craft \"" + d.craftName + "\" is not a flyable craft (crafts.list() has them)", d;
        }
        if (p.contains("wingmen") && p["wingmen"].is_boolean()) d.wingmen = p["wingmen"].get<bool>();
        if (p.contains("side")) {
            const std::string side = p["side"].is_string() ? p["side"].get<std::string>() : "";
            if (side != "rebel" && side != "imperial") return d.error = "player.side must be \"rebel\" or \"imperial\"", d;
            d.side = side == "imperial" ? 2 : 1;
        }
        if (p.contains("crafts") && p["crafts"].is_array())
            for (const nlohmann::json& c : p["crafts"]) {
                const int i = c.is_string() ? craftswap::indexOf(c.get<std::string>().c_str()) : -1;
                if (i >= 0 && craftswap::swappable(i) && std::find(d.crafts.begin(), d.crafts.end(), i) == d.crafts.end())
                    d.crafts.push_back(i);
            }
        if (p.contains("start") && p["start"].is_object()) {
            const nlohmann::json& s = p["start"];
            const bool x = num(s, "x", d.start.x), y = num(s, "y", d.start.y), z = num(s, "z", d.start.z);
            d.start.hasPos = x && y && z;
            if ((x || y || z) && !d.start.hasPos) return d.error = "player.start needs all of x, y and z", d;
            d.start.hasYaw = num(s, "yaw", d.start.yaw);
            num(s, "pitch", d.start.pitch);
        }
    }
    if (j.contains("mods") && j["mods"].is_array())
        for (const nlohmann::json& m : j["mods"])
            if (m.is_string() && modlist::validName(m.get<std::string>()) && d.mods.size() < 64) d.mods.push_back(m.get<std::string>());
    if (j.contains("listed")) {
        d.listed = j["listed"].is_string() ? j["listed"].get<std::string>() : std::string();
        if (d.listed != "custom" && d.listed != "official" && d.listed != "hidden")
            return d.error = "\"listed\" must be \"custom\", \"official\" or \"hidden\"", d;
    } else if (d.stage == "hangar") {
        d.listed = "hidden";  // (a hangar, the Ship Gallery or the Ship Editor, is no mission: never in the Custom Missions list; 2026-12-11)
    }
    if (j.contains("type")) {  // (2026-12-12: challenge or regular map)
        d.type = j["type"].is_string() ? j["type"].get<std::string>() : std::string();
        if (d.type != "regular" && d.type != "challenge") return d.error = "\"type\" must be \"regular\" or \"challenge\"", d;
    }
    // "grid": {"below": "l02" | 2}: the mission select grid shows it under that original mission (2026-12-11: only
    // flagged missions sit above / below the originals, e.g. an Ison Corridor part 2); left out: left of l00 Training
    if (j.contains("grid") && j["grid"].is_object() && j["grid"].contains("below")) {
        const nlohmann::json& b = j["grid"]["below"];
        int n = -1;
        if (b.is_number_integer()) n = b.get<int>();
        else if (b.is_string()) {
            const std::string v = b.get<std::string>();
            if (v.size() == 3 && (v[0] == 'l' || v[0] == 'L') && std::isdigit(u8(v[1])) && std::isdigit(u8(v[2])))
                n = (v[1] - '0') * 10 + (v[2] - '0');
        }
        if (n < 0 || n > 17) return d.error = "\"grid\".\"below\" must be an original mission, \"l00\" to \"l17\"", d;
        d.gridBelow = n;
    }
    // "hangar" (2026-12-11): where the player picks the craft when the level starts from the mission select grid:
    // "regular" (the host mission's own, the default), "yavin", "hoth", "mon_cal", "vader", "none" (straight in) or
    // "custom" (a mod's own hangar room: not there yet, goes straight in)
    if (j.contains("hangar")) {
        const std::string h = j["hangar"].is_string() ? j["hangar"].get<std::string>() : std::string();
        if (h == "regular") d.hangar = kHangarRegular;
        else if (h == "yavin") d.hangar = 20;
        else if (h == "hoth") d.hangar = 18;
        else if (h == "mon_cal") d.hangar = 19;
        else if (h == "vader") d.hangar = 21;
        else if (h == "none") d.hangar = kHangarNone;
        else if (h == "custom") d.hangar = kHangarCustom;
        else return d.error = "\"hangar\" must be \"regular\", \"yavin\", \"hoth\", \"mon_cal\", \"vader\", \"none\" or \"custom\"", d;
    }
    // "objects": [ { "id", "class", "pos", "rot", ... }, ... ] (world_spawn.cpp loadPlaced checks each)
    if (j.contains("objects") && j["objects"].is_array()) d.objects = j["objects"];
    if (j.contains("triggers") && j["triggers"].is_array()) d.triggers = j["triggers"];
    if (j.contains("groups") && j["groups"].is_array()) d.groups = j["groups"];
    if (j.contains("emitters") && j["emitters"].is_array()) d.emitters = j["emitters"];
    if (j.contains("models") && j["models"].is_array()) d.models = j["models"];
    if (j.contains("trees") && j["trees"].is_array()) d.trees = j["trees"];
    // "paths": { "<name>": { "group": "level", "closed": false, "next": "<path>", "points": [[x, y, z], ...] }, ... } (spline_path.cpp; bad points skipped)
    if (j.contains("paths") && j["paths"].is_object())
        for (const auto& [name, pj] : j["paths"].items()) {
            if (!pj.is_object() || name.empty() || name.size() > 64) continue;
            ::rt::splinepath::PathData pd;
            pd.name = name;
            if (pj.contains("closed") && pj["closed"].is_boolean()) pd.closed = pj["closed"].get<bool>();
            if (pj.contains("group") && pj["group"].is_string()) pd.group = pj["group"].get<std::string>();
            if (pj.contains("next") && pj["next"].is_string()) pd.next = pj["next"].get<std::string>();  // (NEXT PATH)
            if (pj.contains("points") && pj["points"].is_array())
                for (const nlohmann::json& q : pj["points"])
                    if (q.is_array() && q.size() == 3 && q[0].is_number() && q[1].is_number() && q[2].is_number())
                        pd.pts.push_back({q[0].get<double>(), q[1].get<double>(), q[2].get<double>()});
            // "actions": [[node, "roll" | "speed" | "hyperspace" | "wait", value], ...] (path.set_action; 2026-12-07)
            if (pj.contains("actions") && pj["actions"].is_array())
                for (const nlohmann::json& a : pj["actions"])
                    if (a.is_array() && a.size() == 3 && a[0].is_number_integer() && a[1].is_string() && a[2].is_number())
                        pd.acts.push_back({a[0].get<int>(), a[1].get<std::string>(), a[2].get<double>()});
            d.paths.push_back(std::move(pd));
        }
    if (!sky::exists(d.sky) && d.sky != "default")
        logf("level", "%s: sky \"%s\" is not added (yet): the host's own sky shows until it is", d.id.c_str(), d.sky.c_str());
    return d;
}

// Every level pack in the built-in tools (leveleditor\) and the installed, switched-on mods, in the loader's order.
// Each level.json is read once and kept until its time or size changes (2026-12-17, BUGS-AND-FIXES 2.157: every
// level.list(), level.load() and "level:<id>" picture read and parsed every mission's level.json again, ~90 ms with a
// 4 MB one of 23k placed trees, and LOAD MISSION resolved one picture per mission on each click). A craft variant
// added since (crafts.add_variant) reads them all again: player.craft may name it.
struct CachedDef {
    fs::file_time_type when{};
    std::uintmax_t size = 0;
    size_t variants = 0;
    std::shared_ptr<const Def> def;
};
std::mutex s_defMu;
std::unordered_map<std::string, CachedDef> s_defCache;  // key: mod folder + "|" + the level's folder (UTF-8)

std::shared_ptr<const Def> cachedDef(const std::string& mod, bool core, const fs::path& dir, std::unordered_map<std::string, CachedDef>& kept) {
    std::error_code ec;
    const fs::path file = dir / "level.json";
    const fs::file_time_type when = fs::last_write_time(file, ec);
    const std::uintmax_t size = ec ? 0 : fs::file_size(file, ec);
    const size_t vars = variants::all().size();
    const std::string key = mod + "|" + utf8Of(dir);
    if (const auto it = s_defCache.find(key);
        !ec && it != s_defCache.end() && it->second.when == when && it->second.size == size && it->second.variants == vars)
        return kept[key] = it->second, kept[key].def;
    CachedDef c;
    c.when = when, c.size = size, c.variants = vars;
    Def d = readDef(mod, dir);
    d.core = core;
    c.def = std::make_shared<const Def>(std::move(d));
    if (!ec) kept[key] = c;
    return c.def;
}

std::vector<std::shared_ptr<const Def>> scanLevels() {
    std::lock_guard<std::mutex> lk(s_defMu);
    std::vector<std::shared_ptr<const Def>> out;
    std::unordered_map<std::string, CachedDef> kept;  // (levels gone since drop out of the cache)
    for (const modlist::ModInfo& m : modlist::scanAll()) {
        if (!m.enabled) continue;
        std::error_code ec;
        const fs::path levels = pathOf(m.dir) / "levels";
        if (!fs::is_directory(levels, ec)) continue;
        std::vector<fs::path> dirs;
        for (const auto& e : fs::directory_iterator(levels, ec))
            if (e.is_directory(ec) && fs::is_regular_file(e.path() / "level.json", ec)) {
                const std::string n = utf8Of(e.path().filename());
                if (!n.empty() && n[0] != '_' && n[0] != '.') dirs.push_back(e.path());
            }
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path& d : dirs) out.push_back(cachedDef(m.folder, m.core, d, kept));
    }
    s_defCache.swap(kept);
    return out;
}

// ---- the running level ---------------------------------------------------------------------------
enum class Stage { None, Launching, Starting, Running };
Stage s_stage = Stage::None;
// when the running level was asked for (detail::load): a thumbnail.png written since is this visit's own (saveAs keeps it)
fs::file_time_type s_loadedAt{};
Def s_def;
int s_launch = -1;          // for lua_menu.cpp (takeLaunch)
int s_frames = 0;
bool s_emptyLogged = false;  // emptyHost said so in the log for this load
int s_wingWait = 0;        // frames until the played level gives the player its two wingmen (0 = not to come)
bool s_wingGiven = false;  // asked for once in this run of the level
u32 s_sideCraft = 0, s_sideConfig = 0;  // the player craft (and config) the level's side was last put on (new: again)
int s_sideSet = 0;                      // and the side it was (the level's side can change while it runs)
bool s_loadFromLevel = false;  // the pending load was asked inside a custom level (it keeps that level's way back, nav.h)
bool s_fromGrid = false;       // the running / pending level was picked on the game's mission select grid (loadFromGrid)
std::string s_pendingLoad;  // level.load from inside a custom level: this one starts once the main menu is up
bool s_pendingEditor = false;  // (with the level editor, as the level it was loaded from)

// a Lua-facing event queued by frame() for lua::level (the Lua side emits it)
struct Pending {
    bool start = false, end = false;
} s_events;

u32 playerCraftPtr() { return craftswap::currentIndex() >= 0 ? pk32(kPlayer) : 0; }

// the craft's rotation rows at +0x84 (right, up, forward)
struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 norm(V3 a) {
    const double l = std::sqrt(dot(a, a));
    return l > 1e-9 ? V3{a.x / l, a.y / l, a.z / l} : V3{0, 0, 1};
}
V3 row(u32 craft, int r) { return {pkf(craft + 0x84 + u32(r) * 12), pkf(craft + 0x88 + u32(r) * 12), pkf(craft + 0x8C + u32(r) * 12)}; }
void writeRow(u32 craft, int r, V3 v) {
    wrf(craft + 0x84 + u32(r) * 12, v.x);
    wrf(craft + 0x88 + u32(r) * 12, v.y);
    wrf(craft + 0x8C + u32(r) * 12, v.z);
}
constexpr double kDeg = 3.14159265358979323846 / 180.0;

}  // namespace

// ---- poses (also used by the Lua side) -------------------------------------------------------------
struct Pose {
    double x, y, z, yaw, pitch;
};
std::optional<Pose> playerPose() {
    const u32 craft = playerCraftPtr();
    if (!craft) return std::nullopt;
    const V3 f = norm(row(craft, 2));
    return Pose{pkf(craft + 0xA8), pkf(craft + 0xAC), pkf(craft + 0xB0), std::atan2(f.x, f.z) / kDeg,
                std::asin(std::clamp(f.y, -1.0, 1.0)) / kDeg};
}
// Moves the player's craft (position, and its heading when hasYaw). false: no craft flying.
bool setPlayerPose(double x, double y, double z, bool hasYaw, double yaw, double pitch) {
    return setCraftPose(playerCraftPtr(), x, y, z, hasYaw, yaw, pitch);
}
bool setCraftPose(u32 craft, double x, double y, double z, bool hasYaw, double yaw, double pitch) {
    if (!craft || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    wrf(craft + 0xA8, x);
    wrf(craft + 0xAC, y);
    wrf(craft + 0xB0, z);
    if (hasYaw) {
        // the same handedness as the craft's own matrix (its rows right, up, forward)
        const V3 r0 = row(craft, 0), u0 = row(craft, 1), f0 = row(craft, 2);
        const double hand = dot(cross(u0, f0), r0) < 0 ? -1.0 : 1.0;
        pitch = std::clamp(pitch, -89.0, 89.0);
        const V3 f{std::sin(yaw * kDeg) * std::cos(pitch * kDeg), std::sin(pitch * kDeg), std::cos(yaw * kDeg) * std::cos(pitch * kDeg)};
        V3 r = norm(cross(V3{0, 1, 0}, f));
        const V3 u = norm(cross(f, r));
        if ((dot(cross(u, f), r) < 0 ? -1.0 : 1.0) != hand) r = {-r.x, -r.y, -r.z};
        writeRow(craft, 0, r);
        writeRow(craft, 1, u);
        writeRow(craft, 2, f);
        // its velocity (+0xB4, forward x speed) turned with it: it kept the host start's direction, and the craft
        // flew off that way whatever its nose said (2026-12-05: FLY went another way than the camera faced)
        const double vx = pkf(craft + 0xB4), vy = pkf(craft + 0xB8), vz = pkf(craft + 0xBC);
        const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
        if (std::isfinite(speed)) {
            wrf(craft + 0xB4, f.x * speed);
            wrf(craft + 0xB8, f.y * speed);
            wrf(craft + 0xBC, f.z * speed);
        }
    }
    return true;
}

// The player's respawn point ([kPlayer] +0x70: rows right, up, forward, then the position), where the craft comes back
// after it is lost: an official mission moves it at its checkpoints (RestartPositionSet? 7FC450A8, from a class 0x08
// "RestartPosition" record). Its heading stays as it is without hasYaw. false: no craft (not in a mission).
static bool setRespawn(double x, double y, double z, bool hasYaw, double yaw, double pitch) {
    if (!playerCraftPtr() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    const u32 m = kPlayer + 0x70 - 0x84;  // (row() / writeRow() read a matrix at +0x84)
    if (hasYaw && std::isfinite(yaw) && std::isfinite(pitch)) {
        const V3 r0 = row(m, 0), u0 = row(m, 1), f0 = row(m, 2);
        const double hand = dot(cross(u0, f0), r0) < 0 ? -1.0 : 1.0;
        pitch = std::clamp(pitch, -89.0, 89.0);
        const V3 f{std::sin(yaw * kDeg) * std::cos(pitch * kDeg), std::sin(pitch * kDeg), std::cos(yaw * kDeg) * std::cos(pitch * kDeg)};
        V3 r = norm(cross(V3{0, 1, 0}, f));
        const V3 u = norm(cross(f, r));
        if ((dot(cross(u, f), r) < 0 ? -1.0 : 1.0) != hand) r = {-r.x, -r.y, -r.z};
        writeRow(m, 0, r);
        writeRow(m, 1, u);
        writeRow(m, 2, f);
    }
    wrf(kPlayer + 0x94, x);
    wrf(kPlayer + 0x98, y);
    wrf(kPlayer + 0x9C, z);
    wr32(kPlayer + 0xB4, 0);  // (no checkpoint object)
    return true;
}
static std::optional<Pose> respawnPose() {
    if (!playerCraftPtr()) return std::nullopt;
    const u32 m = kPlayer + 0x70 - 0x84;
    const V3 f = norm(row(m, 2));
    return Pose{pkf(kPlayer + 0x94), pkf(kPlayer + 0x98), pkf(kPlayer + 0x9C), std::atan2(f.x, f.z) / kDeg,
                std::asin(std::clamp(f.y, -1.0, 1.0)) / kDeg};
}

namespace {
// the camera follows the craft again (the host's opening cutscene held it; as craftswap's rebindCamera)
void rebindCamera(Ctx& c) {
    const u32 cam = pk32(kCameraPtr);
    if (!guestPtr(cam)) return;
    const u32 mode = pk32(cam + 0xE20);
    const double blend = pkf(kCameraBlend);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = cam, t.r[4] = mode, t.f[1] = t.ps1[1] = blend; }, gfn::CameraAttach);
}

void beginLevel(Ctx& c) {
    if (std::optional<Pose> p = playerPose())
        logf("level", "%s: the host put the player at x %.1f y %.1f z %.1f, yaw %.1f pitch %.1f (copy into level.json player.start)",
             s_def.id.c_str(), p->x, p->y, p->z, p->yaw, p->pitch);
    // The level starts before its first frame (CustomMissionRun's load), where an official level's craft is in its
    // start fly-in (state +0x370 = 8, PlayerCraftRespawnReset? 7FC3F938): the fly-in camera (kind 14) is the view and
    // ends it itself once the craft flies past it (CameraFlyInEnd? 7FC1B230: state 0, the camera back on the craft).
    // A camera attach now took that camera away and the craft stayed in state 8 for good (2026-12-10: "I
    // couldn't move"), so the camera is only re-attached for a craft already flying.
    const u32 craft = playerCraftPtr();
    const bool flyingIn = craft && rd32(craft + 0x370) == 8;
    if (!flyingIn) rebindCamera(c);
    if (s_def.start.hasPos || s_def.start.hasYaw) {
        const std::optional<Pose> now = playerPose();
        const double x = s_def.start.hasPos ? s_def.start.x : now->x, y = s_def.start.hasPos ? s_def.start.y : now->y,
                     z = s_def.start.hasPos ? s_def.start.z : now->z;
        setPlayerPose(x, y, z, s_def.start.hasYaw, s_def.start.yaw, s_def.start.pitch);
        // the start becomes the respawn point, whatever state the craft is in: a fly-in the game starts later (after the
        // entrance cutscenes) and a respawn after dying begin there. (2026-12-11: picked through the hangar, the
        // A that launched the craft had the fly-in skipped before the level started, and the game's own fly-in after
        // the cutscenes then put the craft back at the host's respawn point)
        if (craft) {
            for (u32 i = 0; i < 12; i++) wr32(kPlayer + 0x70 + i * 4, rd32(craft + 0x84 + i * 4));
            wr32(kPlayer + 0xB4, 0);  // (no checkpoint object)
        }
        if (flyingIn) {
            // the fly-in again from the level's start, as the game starts it (its camera placed ahead of the craft):
            // PlayerRespawn? 7FC45144 (r4 1) puts the craft at the respawn point in state 8
            ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = 1; }, gfn::PlayerRespawn);
        }
        logf("level", "%s: player moved to its start x %.1f y %.1f z %.1f%s%s", s_def.id.c_str(), x, y, z,
             s_def.start.hasYaw ? " with its heading" : "", flyingIn ? " (its fly-in starts there)" : "");
    }
    sky::select(s_def.sky, "level.json");
    skyobj::levelStart(s_def.skyObjects, s_def.dir);
    env::levelStart(s_def.env, s_def.host);
    variants::setLevel(s_def.variant);
    variants::levelStart();  // (its craft variant's model goes on once its base craft is in)
    if (s_def.craft >= 0 && s_def.craft != craftswap::currentIndex()) {
        const bool ok = craftswap::request(s_def.craft, false, craftswap::kWingMatch);
        logf("level", "%s: craft %s %s", s_def.id.c_str(), craftswap::displayName(s_def.craft), ok ? "asked for" : "could not be asked for");
    }
    s_events.start = true;
    logf("level", "custom level %s (%s) started in host l%02d", s_def.id.c_str(), s_def.name.c_str(), s_def.host);
}
}  // namespace

// edit mode (no craft): the level starts once the camera is up; the craft comes with level.play (play_mode.cpp)
void beginEditLevel() {
    sky::select(s_def.sky, "level.json");
    skyobj::levelStart(s_def.skyObjects, s_def.dir);
    env::levelStart(s_def.env, s_def.host);
    s_events.start = true;
    logf("level", "custom level %s (%s) started in host l%02d, edit mode: no player craft until level.play", s_def.id.c_str(),
         s_def.name.c_str(), s_def.host);
}

// The pause menu's QUIT (PauseMenuUpdate 0x7FCD9F60) and exitLevel set main mode 2 (the game's mission select) and
// +0x21A (leave the level). LevelRun 0x7FC002C0 then returns to MainLoop 0x7FC00030, which runs whatever mode is set:
//   2 MissionSelectMode 0x7FC007A8 (the briefing room). With the custom room armed (missionsel::armReturn) its
//     hooks build the Custom Missions room instead of the mission grid.
//   6 TitleMode 0x7FC00830, the front end. TitleObjectsCreate 0x7FD6942C opens the screen named by the screen
//     byte 0x800962EF (27 Select Mission would go on to save select 23); 4 = the main menu, as LevelRun sets it after
//     the attract demo (0x7FC0050C).
// Only a QUIT is redirected (mode 2): a level that ends by itself (mode 3 -> 7, the results) is left alone.
void applyReturn() {
    // (a custom mission's pause menu reads level 99, not Tatooine training's 0, so its QUIT is a mission's: main mode 2,
    //  +0x270 = 1. Training's own QUIT branch, which once had to be turned into this one here, no longer runs)
    const gaddr::GameAddr g = gaddr::kGameObject;
    if (rd8(g + 0x21A) == 0 || rd32(kMainMode) != 2) return;
    const nav::Place& back = nav::levelReturn();
    if (!s_pendingLoad.empty()) {
        wr32(kMainMode, 6);  // (the editor's LOAD: through the main menu, then the next level starts)
        wr8(gaddr::kScreenByte, 4);
    } else if (back.kind == "missions") {
        missionsel::armReturn();
    } else if (back.kind == "menu") {
        wr32(kMainMode, 6);
        wr8(gaddr::kScreenByte, 4);
        nav::toMenu(back);
    } else {
        return;  // "mission_select": the game's own
    }
    logf("level", "%s: leaving to %s", s_def.id.c_str(), s_pendingLoad.empty() ? nav::placeName(back).c_str() : "main_menu (to load another)");
}

// ---- the level session's reset list (clean slate R1, 2026-12-05: opening the creator's template and loading a
// mission start from "100% a clean bare slate"; every custom level, "then the scripts/mod can add their own stuff").
// R0 showed the host missions leave no objects (only the camera and the sky are made), so what carried over was our
// own state. Already reset by their owners at a level's start / end: placed objects, holds, pins, flocks (world_spawn
// frame at mission end), fog, sky tint, light, horizon, weather, cloud layer, volumetric fog (env::levelStart /
// levelEnd), trigger zones and walkers (their frame at mission end), the camera rig and edit / play (playmode::leave).
// The rest goes here, at the load and at the end: the ground look (terrain.set_look: mods set theirs again at
// level_start), mods' lights (light.add) and the spline paths with their riders (the level's own load at level_start).
void sessionReset(const char* why) {
    ::rt::terrain::look() = ::rt::terrain::Look{};
    ::rt::lua::light::reset();
    ::rt::splinepath::loadPaths({});
    ::rt::cam::forgetPose();
    s_wingWait = 0, s_wingGiven = false, s_sideCraft = s_sideConfig = 0, s_sideSet = 0;
    clearObjectives();
    ::rt::lua::pause::clearTexts();
    logf("level", "session reset (%s): ground look, mod lights, paths, free camera spot, objectives and the pause menu's own texts back to their defaults", why);
}

// The game's space debris field (DebrisFieldInit? 7FC9FCE4, API\research\ison-remake\DEBRIS-FIELD.md): one object at
// [kDebrisField], built at the load from the level file's class 140 records (Ison's; on any other map
// custom_mission.cpp addDebrisField copies them into every custom level); its update and draw skip a null
// pointer. A custom level without "debris_field": true parks the pointer here (nothing drawn or moved) and puts it back
// when switched on, and at the level's end, so the game's own shutdown frees it. Live: level.set_debris_field.
constexpr gaddr::GameAddr kDebrisField{0x80095F68u};  // r13-0x4E38
u32 s_debrisHeld = 0;
u32 s_debrisFollowing = 0;  // the field whose zones debrisFollow already made into one round the camera
// On, the field fills every cell round you (2026-12-09: "keep the debris field on you at all times"; a script turns
// it off): the game only fills cells inside its zones (field +16: 60-byte {centre 0/4/8, half size 12/16/20, pieces
// +24, drift +28/+32, shape +56: 0 sphere, 1 box}, +36 zones; DebrisCellFill? 7FCA0B34). Zone 0 becomes a box 6 cells
// wide (1440 with the game's 240 cells; graphics.json debris_field_range scales the cells, gfxsettings::debrisCell)
// with its own density per cell, the others are dropped, and every frame it sits on the grid's centre cell
// (field +12 cells of 16 bytes, +32 the centre one; the grid follows the camera), so wrapped cells always fill.
void debrisFollow(u32 field) {
    const u32 zones = pk32(field + 16), cells = pk32(field + 12);
    if (!guestPtr(zones) || !guestPtr(cells) || int(pk32(field + 36)) <= 0) return;
    const double kCell = gfxsettings::debrisCell(), kHalf = 3.0 * kCell;
    if (s_debrisFollowing != field) {
        s_debrisFollowing = field;
        const double hx = std::max(1.0, double(pkf(zones + 12))), hy = std::max(1.0, double(pkf(zones + 16))), hz = std::max(1.0, double(pkf(zones + 20)));
        const double count = double(int(pk32(zones + 24)));
        const bool sphere = (pk32(zones + 56) >> 24) == 0;
        const double perCell = sphere ? count * 0.75 * std::pow(kCell / hx, 3) : count * kCell * kCell * kCell / (hx * hy * hz);
        const int now = std::max(1, int(std::lround(perCell * std::pow(kHalf / kCell, 3))));
        for (u32 o : {12u, 16u, 20u}) wrf(zones + o, kHalf);
        wr32(zones + 24, u32(now));
        wr8(zones + 56, 1);
        wr32(field + 36, 1);
        logf("level", "%s: debris field follows the camera (%.2f pieces a cell)", s_def.id.c_str(), perCell);
    }
    const int centre = int(int16_t(uint16_t(pk32(field + 32) >> 16)));
    if (centre < 0 || centre >= 125) return;
    for (u32 o : {0u, 4u, 8u}) wr32(zones + o, pk32(cells + u32(centre) * 16 + o));
}
bool debrisAvailable() { return s_debrisHeld != 0 || rd32(kDebrisField) != 0; }
void debrisRestore() {
    if (s_debrisHeld && rd32(kDebrisField) == 0) wr32(kDebrisField, s_debrisHeld);
    s_debrisHeld = 0;
}
// Only in space unless "debris_ground" (2026-12-10: "space debris off for ground", the same as the star dust):
// parked while the camera is under the cloud layer's top (weather::spaceNow, the space dust's test)
void debrisFrame() {
    if (s_stage != Stage::Starting && s_stage != Stage::Running) return;
    const u32 cur = rd32(kDebrisField);
    const bool show = s_def.debris && (s_def.debrisGround || weather::spaceNow() > 0.f);
    if (!show && cur) {
        s_debrisHeld = cur;
        wr32(kDebrisField, 0);
    } else if (show && !cur && s_debrisHeld) {
        wr32(kDebrisField, s_debrisHeld);
        s_debrisHeld = 0;
    }
    if (show && rd32(kDebrisField)) debrisFollow(rd32(kDebrisField));
}

void frame(Ctx& c) {
    debrisFrame();
    if (s_stage == Stage::Running) applyReturn();  // (a QUIT: where the level goes back to)
    playmode::frame(c);  // edit / play: no craft until level.play, level.stop parks it (play_mode.cpp)
    const u32 mode = rd32(kMainMode);
    const int lvl = int(rd32(kMission));
    switch (s_stage) {
    case Stage::None: break;
    case Stage::Launching:
        // (mode 3 and the level number still read the last level's after leaving it to the menus: wait for the host's
        // own PlayerCreate, play_mode.cpp hostLoaded)
        if (mode == 3 && lvl == s_def.host && playmode::hostLoaded()) {
            // the ground gets its shape the moment the host map is in, before its first frame is drawn (doing it at
            // the level start, 15 frames later, showed the host's hills for a moment)
            if (const std::string why = terrain::prepareGround(s_def.host, s_def.heights); !why.empty())
                logf("level", "%s: ground shape: %s", s_def.id.c_str(), why.c_str());
            s_def.heights = terrain::heights();  // (as it is: kept its own when the shape couldn't be made)
            if (s_def.map != terrain::kGroundMapOwn)  // (read now, so the first frame already wears it)
                if (const std::string why = terrain::setGroundMap(s_def.map, true); !why.empty()) {
                    logf("level", "%s: ground map l%02d: %s", s_def.id.c_str(), s_def.map, why.c_str());
                    s_def.map = terrain::kGroundMapOwn;
                }
            for (int i = 0; i < 3; i++) terrain::look().tint[i] = s_def.tint[i];
            terrain::look().patchesNear = s_def.patchesNear;
            terrain::setForestTint(s_def.forestTint);
            terrain::applyPlanetJson(s_def.planet);  // (WORLD > PLANET; null: the defaults the look reset gave)
            terrain::applyWaterJson(s_def.water);    // (WORLD > WATER; null: as the shape made it)
            if (!s_def.painted.empty() && !spaceHost(s_def.host)) {  // (the paint window's heights over the shape)
                std::vector<u8> bytes;
                if (std::ifstream f(pathOf(s_def.dir) / pathOf(s_def.painted), std::ios::binary); f)
                    bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                if (const std::string why = bytes.empty() ? "it can't be read" : terrain::loadPainted(bytes); !why.empty())
                    logf("level", "%s: painted heights %s: %s", s_def.id.c_str(), s_def.painted.c_str(), why.c_str());
            }
            if (s_def.outer.on && !spaceHost(s_def.host))  // (after the paint: its plain starts at the painted edge)
                if (const std::string why = terrain::setOuter(s_def.outer); !why.empty())
                    logf("level", "%s: outer mountains: %s", s_def.id.c_str(), why.c_str());
            // own ground textures (2026-12-08): textures\layer_N.png and texturepaint.r2t in the level's folder
            logf("level", "%s: ground textures: %s", s_def.id.c_str(), terrain::loadGroundTextures(s_def.dir).c_str());
            s_stage = Stage::Starting, s_frames = 0;
        } else if (mode == 1) {
            s_frames = 0;  // (picked on the grid: the craft select hangar runs first, LevelLoad, as long as the player likes)
        } else if (++s_frames > kLaunchTimeoutFrames) {
            logf("level", "%s: the host level never started; launch dropped", s_def.id.c_str());
            playmode::disarm("the launch was dropped");
            s_stage = Stage::None;
        }
        break;
    case Stage::Starting:
        if (mode != 3 || lvl != s_def.host) {
            logf("level", "%s: left the host before the player flew; not started", s_def.id.c_str());
            playmode::disarm("left before it started");
            s_stage = Stage::None;
            break;
        }
        if (playmode::craftless()) {  // edit mode: no craft, the camera rig shows the level (play_mode.cpp)
            s_frames = camrig::available() ? s_frames + 1 : 0;
            if (s_frames >= kStartAfterFrames) {
                beginEditLevel();
                s_stage = Stage::Running;
            }
            break;
        }
        // (inside CustomMissionRun's load the game state is the load's own 1 and the craft not flying yet: the level
        //  starts there, before its first frame, as every level start runs before an official level's first frame)
        s_frames = playerCraftPtr() && (craftswap::whyNot().empty() || (cmission::loading() && !craftswap::busy()))
                       ? s_frames + 1
                       : 0;
        if (s_frames >= kStartAfterFrames) {
            beginLevel(c);
            s_stage = Stage::Running;
        }
        break;
    case Stage::Running:
        // (its end comes after its last frame: CustomMissionRun calls missionOver once GameFrame returns, so the
        //  host's fade-out frames still show the level as it was)
        // a mission played from the menus and REAL PLAY in the editor (as a player gets it; 2026-12-10, never its
        // test flights) get the two wingmen: a mission starts craftless and plays itself (play_mode.cpp REAL PLAY).
        // STOP removes them with the rest of the test (world_spawn playEnd); the next REAL PLAY gets two again.
        if (s_def.edit && !playmode::realPlay()) s_wingWait = 0, s_wingGiven = false;
        // the level's side (level.json player.side): each new player craft (start, respawn, craft swap) is put on it
        // before its wingmen come (an imperial player gets TIE wingmen, wingmen_ext)
        // (the craft and its config: a swap may make a new config in the same craft)
        if (const u32 pc = playerCraftPtr();
            pc && (pc != s_sideCraft || rd32(pc + 0x37C) != s_sideConfig || s_sideSet != s_def.side) && !craftswap::busy()) {
            const u32 want = u32(s_def.side);
            if (::rt::lua::playerteam::team() == want) s_sideCraft = pc, s_sideConfig = rd32(pc + 0x37C), s_sideSet = s_def.side;
            else if (const std::string why = ::rt::lua::playerteam::setTeam(want); why.empty()) {
                s_sideCraft = pc, s_sideConfig = rd32(pc + 0x37C), s_sideSet = s_def.side;
                logf("level", "%s: the player is %s (level.json player.side)", s_def.id.c_str(), want == 2 ? "imperial" : "rebel");
            }
        }
        // They fly in with the player, as an
        // official mission's do: made when its fly-in begins (state 8), after the entrance cutscenes, beside its start
        // (2026-12-10: made at once during the cutscene, they were left behind where the craft waited then, far
        // from the start, and the fly-in had none). With no fly-in, once it flies (state 0).
        if (!s_wingGiven && s_wingWait == 0 && s_def.wingmen && playmode::realPlay() && playerCraftPtr() &&
            !cutscene::playing() && !playmode::flyInWanted()) {
            const u32 state = rd32(playerCraftPtr() + 0x370);
            if (state == 8) s_wingWait = 1;
            else if (state == 0) s_wingWait = 30;
        }
        if (s_wingWait > 0 && !craftswap::busy() && --s_wingWait == 0) {
            // the emptied host makes no wingmen: the two slots are filled from the level's wingman record (wingmen_ext)
            s_wingGiven = true;
            ::rt::wingext::giveGameSlots();
            logf("level", "%s: the player's two wingmen asked for (level.json player.wingmen)", s_def.id.c_str());
        }
        break;
    }
    // the flight ceiling, every frame (the host sets its own at its start): level.json's, else at least kDefaultCeiling
    if ((s_stage == Stage::Starting || s_stage == Stage::Running) && mode == 3 && lvl == s_def.host) {
        const double want = s_def.ceiling > 0 ? s_def.ceiling : std::max(double(pkf(kLevelCeiling)), kDefaultCeiling);
        if (pkf(kLevelCeiling) != want) wrf(kLevelCeiling, want);
    }
    // (the sky stays through the host's fade-out after the last frame: CustomMissionRun's end)
    const int shownLevel = mode == 3 || cmission::running() || cmission::ending() ? lvl : -1;
    sky::levelChanged(shownLevel);
    wmodels::levelChanged(shownLevel);
    env::frame();  // the custom level's fog into the host's render table (environment.cpp)
    luaFrame();  // (level_start / level_end to Lua, below)
}

// CustomMissionRun (custom_mission.cpp), before the first frame: the level is all there. Loaded and started (level_start
// sent), every saved object made, and a level that plays itself is being played: its craft made and its entrance
// cutscene begun or, with none, the game's fly-in begun (play_mode.cpp, cutscene.cpp), as an official mission's opening
// is set up before its first frame
bool readyToShow() {
    if (s_stage != Stage::Running || worldspawn::spawnsPending()) return false;
    if (s_def.edit) return true;
    return playerCraftPtr() != 0 && playmode::playing() && (cutscene::playing() || !playmode::flyInWanted());
}

// CustomMissionRun, once GameFrame returned (the mission's last frame drawn), before LevelRunEnd / LevelUnload: the
// level ends as the frame did it before (its systems' own end follows: custom_mission.cpp)
void missionOver() {
    if (s_stage == Stage::None) return;
    logf("level", "custom level %s ended (after its last frame)", s_def.id.c_str());
    debrisRestore();  // (LevelUnload's DebrisFieldShutdown? frees it)
    if (s_stage == Stage::Running) {
        env::levelEnd();  // (the host's own fog back)
        sessionReset("the level ended");
        s_events.end = true;
    }
    playmode::disarm("the level ended");
    s_stage = Stage::None;
    luaFrame();  // (level_end to Lua now, while the level's objects are still there)
}

// The host's level records (LevelSpawnUpdate) and mission scripts (ScriptRun) are skipped while a custom
// level that wants it empty is loading or running in its host (hle_game.cpp, object_track.cpp). Only a hangar host
// still needs it: every other custom level's level file is emptied before the game reads it (bareLevel,
// custom_mission.cpp bareDat: its records, and the start record's scripts), so it has nothing to skip
bool emptyHost() {
    if ((s_stage == Stage::None && !cmission::ending()) || !s_def.empty) return false;
    if (s_def.host < kFirstHangar || s_def.host > kLastHangar) return false;  // (a bare level: nothing to skip)
    const int now = cmission::gameLevel();  // (99 in a custom mission: its host)
    if (now != s_def.host) return false;
    if (!s_emptyLogged) {  // (once per level.load)
        s_emptyLogged = true;
        logf("level", "%s: host l%02d emptied (its level objects and mission scripts are off)", s_def.id.c_str(), now);
    }
    return true;
}

// ---- a hangar as the host (the ship editor's stage) --------------------------------------------------
// While a custom level runs in a hangar host, the hangar's walking pilot (OBJhangarPilot 0x95, vt 0x7FDE0258) and its
// row of ships (OBJhangarCraft 0x96, vt 0x7FDDF514) are not made (hangarSkipRecord), and if one is made anyway it
// neither updates nor draws (hooks below): an empty hangar with the room and its decorations (OBJhangar 0x94,
// OBJhangarDecoration 0x97) left. OBJhangar's Update (launch) is skipped and the pilot's camera chooser
// (HangarCameraToggle? 7FD62C88) doesn't run. The ships' spots are kept
// for Lua (level.hangar_spots): where the game stood its ships, so a mod can put one in the same place.
namespace {
std::mutex s_spotsMu;
struct HangarSpot { u32 obj; double x, y, z; };
std::vector<HangarSpot> s_spots;
bool s_hangarLogged = false;
}  // namespace
bool hangarStage() {
    if (s_stage == Stage::None || s_def.host < kFirstHangar || s_def.host > kLastHangar) return false;
    if (rd32(kMainMode) != 3 || cmission::gameLevel() != s_def.host) return false;
    if (!s_hangarLogged) {
        s_hangarLogged = true;
        logf("level", "%s: hangar host l%02d: its pilot and ships not made (or hidden), no launch", s_def.id.c_str(), s_def.host);
    }
    return true;
}
// A ship's spot (key = the ship object, or its level record when the game was kept from making it)
void hangarSpotAt(u32 key, double x, double y, double z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    std::lock_guard<std::mutex> lk(s_spotsMu);
    for (HangarSpot& s : s_spots)
        if (s.obj == key) {
            s.x = x, s.y = y, s.z = z;
            return;
        }
    s_spots.push_back({key, x, y, z});
    logf("level", "hangar ship %08X stands at x %.1f y %.1f z %.1f (spot %zu)", key, x, y, z, s_spots.size());
}
void hangarSpotSeen(u32 obj) {
    if (!guestPtr(obj)) return;
    hangarSpotAt(obj, pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0));
}
// LevelObjectSpawn's say in a hangar stage (hle below): the hangar's pilot (class 0x95) and its ships (0x96) aren't made.
// Their setup reads animations ("PilotPlayer", the ships' hangar poses) from packs only the game's own trip to the
// hangar loads (main mode 1, play type 1); a custom level loads the hangar like a mission (mode 3, play type 0), so
// the pilot's setup (7FD62648) handed AnimBankAddClip? a missing animation and crashed (2026-12-09). A ship's
// record still gives its spot (record +0x10 place). true = don't make it.
bool hangarSkipRecord(u32 rec) {
    if (!guestPtr(rec)) return false;
    const u32 cls = rd16(rec);
    if (cls != 0x95 && cls != 0x96) return false;
    if (!hangarStage()) return false;
    if (cls == 0x96) hangarSpotAt(rec, pkf(rec + 0x10), pkf(rec + 0x14), pkf(rec + 0x18));
    logf("level", "%s: hangar %s (record %08X) not made", s_def.id.c_str(), cls == 0x95 ? "pilot" : "ship", rec);
    return true;
}
std::vector<std::array<double, 3>> hangarSpots() {
    std::vector<std::array<double, 3>> out;
    if (!hangarStage()) {
        std::lock_guard<std::mutex> lk(s_spotsMu);
        s_spots.clear();
        return out;
    }
    std::lock_guard<std::mutex> lk(s_spotsMu);
    for (const HangarSpot& s : s_spots) out.push_back({s.x, s.y, s.z});
    return out;
}

int takeLaunch() {
    // level.load from inside a custom level (the editor's LOAD): the old level was left for the main menu; the new
    // one starts from there
    if (!s_pendingLoad.empty() && (rd32(kMainMode) == 6 || rd32(kMainMode) == 7) && !loading()) {
        const std::string id = s_pendingLoad;
        s_pendingLoad.clear();
        if (const std::string why = detail::load(id, s_pendingEditor); !why.empty()) logf("level", "%s could not start after leaving: %s", id.c_str(), why.c_str());
    }
    const int l = s_launch;
    s_launch = -1;
    return l;
}
bool leavingHost() { return s_stage == Stage::None && cmission::ending(); }
std::string currentId() { return s_stage == Stage::Running ? s_def.id : std::string(); }
std::string loadingId() { return s_stage == Stage::Running || loading() ? s_def.id : std::string(); }
std::string currentDir() { return s_stage == Stage::Running ? s_def.dir : std::string(); }
std::string loadingDir() { return s_stage == Stage::Running || loading() ? s_def.dir : std::string(); }
void resolveCraft() {
    if (s_stage == Stage::None || s_def.craft >= 0 || s_def.craftName.empty()) return;
    const variants::Variant* v = variants::get(variants::find(s_def.craftName));
    if (!v) return logf("level", "%s: no craft \"%s\" in its mods: the map's own craft", s_def.id.c_str(), s_def.craftName.c_str());
    s_def.craft = v->base, s_def.variant = v->id;
    playmode::setCraft(s_def.craft);
    logf("level", "%s: craft %s, from its own mods", s_def.id.c_str(), v->id.c_str());
}
bool loading() { return s_stage == Stage::Launching || s_stage == Stage::Starting; }
int launchHost() { return s_stage == Stage::None ? -1 : s_def.host; }
bool spaceHost(int host) {
    return std::any_of(kSpaceMaps.begin(), kSpaceMaps.end(), [&](const GroundMap& m) { return m.host == host; });
}
bool spaceWorld() { return s_stage != Stage::None && spaceHost(s_def.host); }
namespace {
bool s_mapBoxKept = false;  // s_mapBox holds the load's box (applyBounds; reset at level.load)
u32 s_mapBox[13] = {};      // the 13 words from player +0xF4: flag (first byte), min, max, radar warning min, max
}  // namespace
// The player's out-of-bounds box (player struct 0x7FDEFE14: +0xF4 byte on, +0xF8 min, +0x104 max; set at the load by
// PlayerStartFind? 7FC43C28 from the template's start record; CraftAtEdge 7FC40BC8 turns the craft back outside
// it, CraftOutsideBox? 7FC40354 tests x and z only at level 99). PlayerStartFind? also sets a second box, +0x110 min /
// +0x11C max: HudUpdate? 7FCCB1FC (via 7FC46428 PlayerOutsideWarnBox?, craft vt +0x1B4 with no flag check) sets HUD
// +0xBB4 while the craft is outside it, which fades in RadarFrameDraw's red flashing (+0xBAC). Space has none: the
// template's box was its mission's, so the radar flashed all the time (2026-12-11, Endor remake): with no box
// it is made endless, with level.json's box it is that box. level.json "bounds" (Def.bounds): its own box, none,
// or left out: the map's own (a ground map's edges, as the template had them; space has none: the template's box
// was its mission's). CustomMissionRun calls it after the load's systems and again before the first frame
void applyBounds() {
    constexpr gaddr::GameAddr kBounds{gaddr::kPlayer.usa, 0xF4};
    if (s_stage == Stage::None) return;
    if (!s_mapBoxKept) {  // (the map's own, as the load left it: level.set_bounds(nil) puts it back)
        s_mapBoxKept = true;
        for (u32 i = 0; i < 13; i++) s_mapBox[i] = rd32(kBounds + i * 4);
    }
    if (s_def.bounds < 0 && !spaceHost(s_def.host)) {
        for (u32 i = 0; i < 13; i++) wr32(kBounds + i * 4, s_mapBox[i]);
        return;
    }
    if (s_def.bounds == 1) {
        for (u32 i = 0; i < 3; i++) {
            wrf(kBounds + 4 + i * 4, s_def.boundsMin[i]);
            wrf(kBounds + 16 + i * 4, s_def.boundsMax[i]);
            wrf(kBounds + 28 + i * 4, s_def.boundsMin[i]);  // (the radar's warning box: the same)
            wrf(kBounds + 40 + i * 4, s_def.boundsMax[i]);
        }
        wr8(kBounds, 1);
        return;
    }
    if (s_def.bounds == 0 || spaceHost(s_def.host)) {
        if (rd8(kBounds))
            logf("level", "%s: no out-of-bounds box (%s)", s_def.id.c_str(), s_def.bounds == 0 ? "level.json" : "space");
        wr8(kBounds, 0);
        for (u32 i = 0; i < 3; i++) {  // (the radar's warning box: endless, or the radar flashes outside the old one)
            wrf(kBounds + 28 + i * 4, -1.0e9);
            wrf(kBounds + 40 + i * 4, 1.0e9);
        }
    }
}
bool bareLevel() {
    // (a hangar host too: the hangar bay screen, hangar_bay.cpp, loads l19 with nothing of its own and draws its
    // copied room as a placed model; level.json "empty": false keeps a host's level file)
    return s_stage != Stage::None && s_def.empty;
}
bool debrisWanted() { return s_stage != Stage::None; }  // (every custom level: parked while off, debrisFrame)

// The far clip while a custom level is loading or running in its host (FarPlane reads the same level number,
// kCurrentLevel), 0 otherwise (the tail after it ended included: the host's own again)
double viewDistance() {
    if (s_stage == Stage::None || cmission::gameLevel() != s_def.host) return 0;
    return s_def.view > 0 ? s_def.view : kDefaultView;
}
std::string setViewDistance(double d) {
    if (s_stage != Stage::Running && s_stage != Stage::Starting) return "no custom level is running";
    if (!(d >= kViewMin && d <= kViewMax)) return "the view distance must be 2000-40000";
    if (s_def.view != d) logf("level", "%s: view distance %.0f", s_def.id.c_str(), d);
    s_def.view = d;
    return "";
}

// ---- for the Lua side ------------------------------------------------------------------------------
namespace detail {
std::vector<std::shared_ptr<const Def>> list() { return scanLevels(); }
// level.load: "" when started, else why not. editor: opened for editing (2026-12-03;
// only when an editor is built in, ext::editorPresent). Without it a level made in the editor ("mode": "edit", "editor" not false) is played: its
// craft spawns at the start as in "mode": "play", and the editor stays off. Levels with "editor": false (the Hangar)
// keep their mode.
std::string load(const std::string& id, bool editor, bool fromGrid) {
    const u32 mode = rd32(kMainMode);
    if (mode == 3 && s_stage == Stage::Running) {
        // inside a custom level (the editor's LOAD): leave it for the main menu, then start the new one from there
        for (const auto& dp : scanLevels()) {
            const Def& d = *dp;
            if (d.id != id) continue;
            if (!d.error.empty()) return d.id + ": " + d.error;
            s_pendingLoad = id;
            s_pendingEditor = s_def.editor;
            s_loadFromLevel = true;
            if (std::string why = exitLevel(); !why.empty()) return s_pendingLoad.clear(), s_loadFromLevel = false, why;
            logf("level", "%s: leaving to load %s", s_def.id.c_str(), id.c_str());
            return "";
        }
        return "no level \"" + id + "\" (level.list() has the ids: <mod>/<folder>)";
    }
    const bool room = missionsel::inRoom();  // (the Custom Missions room: it leaves into the host itself)
    const bool grid = fromGrid && mode == 2 && !room;  // (the game's mission select: its own launch goes into the host)
    if (mode != 6 && mode != 7 && !room && !grid) return "custom levels start from the menus (main menu or a mod's screen) or another custom level";
    if (loading()) return "a level is already loading";
    for (const auto& dp : scanLevels()) {
        const Def& d = *dp;
        if (d.id != id) continue;
        if (!d.error.empty()) return d.id + ": " + d.error;
        if (room)
            if (std::string why = missionsel::requestLaunch(d.host); !why.empty()) return why;
        s_def = d;
        s_def.editor = editor && d.editor && ext::editorPresent();  // (edit mode's tools only with an editor built in)
        if (!s_def.editor && d.editor && d.edit) s_def.edit = false;  // (an editor-made level, played)
        s_stage = Stage::Launching;
        s_debrisHeld = 0;  // (a field parked by the last level is the game's to free, gone with it)
        s_debrisFollowing = 0;
        s_loadedAt = fs::file_time_type::clock::now();
        s_frames = 0;
        s_emptyLogged = false;
        s_hangarLogged = false;
        s_mapBoxKept = false;
        sessionReset("a level loads");
        {
            std::lock_guard<std::mutex> lk(s_spotsMu);
            s_spots.clear();
        }
        // QUIT goes back where the level came from (nav.h): the Custom Missions room, or the menu page it was picked
        // on (EXTRAS, the main menu, a mod's page); level.set_return changes it
        nav::noteLevelStart(room, s_loadFromLevel);
        s_fromGrid = grid;
        if (grid) nav::setLevelReturn("mission_select");
        s_loadFromLevel = false;
        s_launch = room || grid ? -1 : d.host;
        {
            playmode::Start ps;
            ps.hasPos = d.start.hasPos, ps.hasYaw = d.start.hasYaw;
            ps.x = d.start.x, ps.y = d.start.y, ps.z = d.start.z, ps.yaw = d.start.yaw, ps.pitch = d.start.pitch;
            playmode::arm(d.host, s_def.edit, ps, d.craft, d.id);
        }
        logf("level", "loading custom level %s (%s) in host l%02d%s%s, %s%s", d.id.c_str(), d.name.c_str(), d.host,
             d.craft >= 0 ? ", craft " : "", d.craft >= 0 ? craftswap::displayName(d.craft) : "", s_def.edit ? "edit" : "play",
             s_def.editor ? " with the level editor" : "");
        return "";
    }
    return "no level \"" + id + "\" (level.list() has the ids: <mod>/<folder>)";
}
const Def* current() { return s_stage == Stage::Running ? &s_def : nullptr; }
Def* running() { return s_stage == Stage::Running ? &s_def : nullptr; }
fs::file_time_type loadedAt() { return s_loadedAt; }
double ceilingNow() { return rd32(kMainMode) == 3 ? pkf(kLevelCeiling) : -1.0; }  // any level's, -1 off a mission
Pending takeEvents() {
    const Pending p = s_events;
    s_events = {};
    return p;
}
const Def& lastDef() { return s_def; }
void setDebris(bool on) { s_def.debris = on; }  // (debrisFrame parks / puts back the game's field)
void setDebrisGround(bool on) { s_def.debrisGround = on; }
void setBounds(int mode, const double* mn, const double* mx) {  // (level.set_bounds: shown at once)
    s_def.bounds = mode;
    for (int i = 0; i < 3 && mode == 1; i++) {
        s_def.boundsMin[i] = std::min(mn[i], mx[i]);
        s_def.boundsMax[i] = std::max(mn[i], mx[i]);
    }
    applyBounds();
}
}  // namespace detail

std::string load(const std::string& id, bool editor) { return detail::load(id, editor); }  // (custom_level.h)
std::string loadFromGrid(const std::string& id) { return detail::load(id, false, true); }
void dropGridLaunch(const char* why) {
    if (s_stage != Stage::Launching || !s_fromGrid) return;
    logf("level", "%s: the mission select launch is dropped (%s)", s_def.id.c_str(), why);
    playmode::disarm(why);
    s_stage = Stage::None;
    s_fromGrid = false;
}
int gridHangar() { return s_stage == Stage::Launching && s_fromGrid && s_def.hangar >= kFirstHangar ? s_def.hangar : -1; }
std::vector<GridLevel> gridLevels() {
    std::vector<GridLevel> out;
    for (const auto& dp : scanLevels()) {
        const Def& d = *dp;
        if (!d.error.empty() || d.listed != "official" || d.stage == "hangar") continue;
        out.push_back({d.id, d.name.empty() ? d.folder : d.name, d.host, d.gridBelow, d.hangar, d.thumbnail});
    }
    return out;
}

// Leaves the running custom level the way the pause menu's QUIT does in a mission (PauseMenuUpdate 0x7FCD9F60, read
// 2026-12-02): main mode (+0x254) = 2 (mission select) and +0x270 = 1, then +0x21A = 1. GameFrame 0x7FC0099C sees
// +0x21A, fades out, stops the movie and sets +0x219 (leave the mission loop). (The QUIT's training branch, level 0,
// is not used: a custom mission is level 99.)
std::string exitLevel() {
    if (s_stage != Stage::Running && s_stage != Stage::Starting) return "no custom level is running";
    if (rd32(kMainMode) != 3) return "not in the level";
    const gaddr::GameAddr g = gaddr::kGameObject;
    wr32(g + 0x254, 2);
    wr8(g + 0x270, 1);
    wr8(g + 0x21A, 1);
    logf("level", "%s: level.exit (as the pause menu's QUIT)", s_def.id.c_str());
    applyReturn();
    return "";
}
// Won / lost (award_screen.h): left as exitLevel does, but with main mode 6 (the front end) and the screen byte 28
// instead of mode 2, so TitleObjectsCreate 0x7FD6942C opens screen 28 (TitleScreenChange) and the award screen takes
// it. +0x271 is LevelRun's result (1 complete, 0 failed: TitleObjectsCreate 0x7FD69E30 picks 28 / 29 by it after a
// natural end); +0x270 = left early (no next part, LevelRun 0x7FC00464). applyReturn leaves mode 6 alone.
std::string finish(bool won, const award::Info& info) {
    if (s_stage != Stage::Running && s_stage != Stage::Starting) return "no custom level is running";
    if (rd32(kMainMode) != 3) return "not in the level";
    const gaddr::GameAddr g = gaddr::kGameObject;
    if (rd8(g + 0x21A)) return "the level is already ending";
    wr8(g + 0x271, won ? 1 : 0);
    wr8(g + 0x270, 1);
    wr32(kMainMode, 6);
    wr8(gaddr::kScreenByte, u8(award::kScreen));
    wr8(g + 0x21A, 1);
    award::arm(won, nav::levelReturn(), s_def.id, info);
    logf("level", "%s: level.%s", s_def.id.c_str(), won ? "win" : "lose");
    return "";
}
std::string thumbnailPath(const std::string& id) {
    if (s_stage == Stage::Running && s_def.id == id) return s_def.thumbnail;
    {  // (the last scan's levels first: a "level:<id>" picture per mission in a list, right after its level.list)
        std::lock_guard<std::mutex> lk(s_defMu);
        for (const auto& [key, c] : s_defCache)
            if (c.def->id == id) return c.def->thumbnail;
    }
    for (const auto& d : scanLevels())
        if (d->id == id) return d->thumbnail;
    return "";
}
std::string returnTo() { return nav::placeName(nav::levelReturn()); }
std::string stageName() {
    if (s_stage == Stage::None) return "";
    return s_def.editor ? "editor" : s_def.stage == "hangar" ? "hangar" : "mission";
}

// ---- pause menu objectives (custom_level.h; the pause screen's part: hle_PauseObjectivesLoad below) ----------------
namespace {
std::array<Objective, kObjectives> s_objectives;
}  // namespace
std::string setObjective(int n, const std::string* text, int state) {
    if (n < 1 || n > kObjectives) return "objective " + std::to_string(n) + ": they are 1 - " + std::to_string(kObjectives);
    if (state < -1 || state > kObjHidden) return "state: shown, done or hidden";
    Objective& o = s_objectives[size_t(n - 1)];
    if (text) o.text = *text;
    if (state >= 0) o.state = state;
    logf("level", "objective %d: \"%s\" (%s)", n, o.text.c_str(), o.state == kObjDone ? "done" : o.state == kObjHidden ? "hidden" : "shown");
    return "";
}
Objective objective(int n) { return n >= 1 && n <= kObjectives ? s_objectives[size_t(n - 1)] : Objective{}; }
void clearObjectives() { s_objectives = {}; }
std::string setReturn(const std::string& where) {
    if (s_stage == Stage::None) return "no custom level is running";
    return nav::setLevelReturn(where);
}

}  // namespace rt::level

namespace rt {
// PauseObjectivesLoad 0x7FCDB0E0 (hle; r3 the level's name, "l02"), from PauseMenuOpen at every pause: for its 5 rows
// it looks up "PauseMenu/Objectives/<name>/<k>" (TextFind 7FD58D18: k counts the found ones from 1), shows the words
// (TextGet 7FD58DA4: the entry's UTF-16 at +0x94) in pale gold with a dot, or green with a tick (done) when the pause
// state's +0x130 bit is set, and leaves the row out when its +0x131 bit is set (ScriptObjectiveState? 7FCDA51C sets both) or there is no
// such text. In a custom level the game's text list is swapped for one holding the level's own 5 objectives while it
// runs (all 5 there, so k stays the objective's number; empty or hidden ones get the +0x131 bit). The same call then
// makes the heading: TextLookup("PauseMenu/" + item 0's key, "Main/Objectives"), which reads the list too, so the
// game's own heading entry goes in as a 6th (without it the lookup fell back to the table's default, "unknown")
void hle_PauseObjectivesLoad(Ctx& c) {
    if (level::currentId().empty()) return gfn::PauseObjectivesLoad_orig(c);
    constexpr gaddr::GameAddr kPauseState{0x7FDF7E98u};  // (PauseMenuOpen's; +0x130 / +0x131 a bit per objective)
    // our stand-in entries: port arena +0x7B000 .. +0x7C000 (lua_pause.cpp has +0x78000 .. +0x7B000), saved in states
    constexpr u32 kArena = kPortArena + 0x7B000u, kEntry = 0x300u, kWords = 0x94u, kChars = (kEntry - kWords) / 2u - 1u;
    static_assert(kArena + 0x20u + kEntry * level::kObjectives <= kPortArena + 0x7C000u && kPortArena + 0x7C000u <= kPortScratch);
    std::string name;
    for (u32 i = 0; i < 15 && rd8(c.r[3] + i); i++) name += char(rd8(c.r[3] + i));
    u8 hidden = 0, done = 0;
    for (int n = 1; n <= level::kObjectives; n++) {
        const level::Objective o = level::objective(n);
        const u32 e = kArena + 0x20u + kEntry * u32(n - 1);
        const std::string key = "PauseMenu/Objectives/" + name + "/" + std::to_string(n);
        for (u32 i = 0; i < kWords; i++) wr8(e + i, i < key.size() && i + 1 < kWords ? u8(key[i]) : u8(0));
        // UTF-8 -> UTF-16 (big-endian, as the game's): characters past the first 0xFFFF become '?'
        u32 at = 0;
        for (size_t i = 0; i < o.text.size() && at < kChars;) {
            const u8 b = u8(o.text[i]);
            const int len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
            u32 cp = len == 1 ? (b < 0x80 ? b : u32('?')) : len == 2 ? (b & 0x1Fu) : len == 3 ? (b & 0x0Fu) : (b & 0x07u);
            for (int k = 1; k < len; k++) cp = (cp << 6) | (i + size_t(k) < o.text.size() ? u8(o.text[i + size_t(k)]) & 0x3Fu : 0u);
            if (cp > 0xFFFF) cp = '?';
            wr8(e + kWords + at * 2, u8(cp >> 8)), wr8(e + kWords + at * 2 + 1, u8(cp));
            at++, i += size_t(len);
        }
        wr8(e + kWords + at * 2, 0), wr8(e + kWords + at * 2 + 1, 0);
        wr32(kArena + 4u * u32(n - 1), e);
        if (o.text.empty() || o.state == level::kObjHidden) hidden |= u8(1u << (n - 1));
        else if (o.state == level::kObjDone) done |= u8(1u << (n - 1));
    }
    wr8(kPauseState + 0x131, hidden), wr8(kPauseState + 0x130, done);
    // the heading's key, as the call reaches it from the pause data 0x7FDCC610: its +0x6F4 ("PauseMenu/") + the word at
    // +0x1E4 (item 0's key suffix, "Main/Objectives")
    constexpr gaddr::GameAddr kPausePrefix{0x7FDCC610u, 0x6F4u}, kItem0Key{0x7FDCC610u, 0x1E4u};
    std::string heading;
    for (const u32 s : {u32(kPausePrefix), rd32(kItem0Key)})
        for (u32 i = 0; i < 40 && pk8(s + i); i++) heading += char(pk8(s + i));
    const u32 headingEntry = lua::menu::findTextEntry(heading);
    u32 entries = u32(level::kObjectives);
    if (headingEntry) wr32(kArena + 4u * entries++, headingEntry);
    const u32 countAt = gaddr::textTableCount(), listAt = gaddr::textTableList();  // (the game's texts)
    const u32 count = rd32(countAt), list = rd32(listAt);
    wr32(countAt, entries), wr32(listAt, kArena);
    gfn::PauseObjectivesLoad_orig(c);
    wr32(countAt, count), wr32(listAt, list);
}
}  // namespace rt

// ---- Lua ---------------------------------------------------------------------------------------------
// level.list()                -> { {id, mod, folder, name, description, author, host, craft, sky, error}, ... }
// level.load(id)              -> true, or false and why (from the menus: starts the host level)
// level.get_mods([id])        -> the mods a level ships or names: { {folder, name, version, source, update}, ... }
// level.current()             -> the running level's table (as in level.list), or nil
// level.return_to()           -> where QUIT / level.exit go: "missions", "main_menu" or "mission_select"
// level.set_return(where)     -> true, or false and why (a custom level running)
// level.loading()             -> true while a level.load is on its way
// level.get_folder()          -> the running custom level's own folder ("" none)
// player.position()           -> {x, y, z, yaw, pitch} of your craft, nil outside a mission
// player.set_position(t)      moves your craft to t.x, t.y, t.z (and turns it to t.yaw / t.pitch if given)
// level.set_start(t)          -> true, or false and why: the player start (t.x, t.y, t.z, t.yaw, t.pitch), Play uses it
// level.save()                -> true, or false and why: writes level.json (sky, player start) in the level's folder
// sky.list()                  -> { {name, label, source, used_by, mod, preview}, ... } ("default", "none", then added skies)
// sky.set(name)               -> true, or false (no sky of that name yet: shown once it is added)
// sky.reset()                 the level's own sky again (= sky.set("default"))
// sky.get()               -> the sky asked for; sky.shown() what is drawn now
// events "level_start" (level table) and "level_end" (id)
namespace rt::lua::level {
namespace lv = rt::level;
namespace {
struct Ev {
    std::string name;
    Callback fn;
};
std::vector<Ev> s_events;
Callback s_roomFn;  // missions.open_room's function, run once the room is up
Callback s_namedRoomFn;  // the same for a room opened with a name: never run again for a custom level's QUIT
Callback s_onRoom;  // missions.on_room's: for a room that comes back after the mods were loaded again (open_room's is gone)

// a level's thumbnail.png there or not, asked of the disk at most once a second a path (2026-12-13 profile: a script
// calling level.current() every frame spent 2.3% of a level's game thread on this check)
bool thumbnailThere(const std::string& path) {
    struct Seen {
        bool there;
        std::chrono::steady_clock::time_point at;
    };
    static std::unordered_map<std::string, Seen> seen;
    const auto now = std::chrono::steady_clock::now();
    auto [it, fresh] = seen.try_emplace(path, Seen{false, now});
    if (fresh || now - it->second.at >= std::chrono::seconds(1)) {
        std::error_code ec;
        it->second = {std::filesystem::is_regular_file(lv::pathOf(path), ec), now};
    }
    return it->second.there;
}

sol::table defTable(sol::state_view lua, const lv::Def& d) {
    sol::table t = lua.create_table();
    t["id"] = d.id;
    t["mod"] = d.mod;
    t["folder"] = d.folder;
    t["name"] = d.name;
    t["description"] = d.description;
    t["author"] = d.author;
    t["host"] = d.host;
    if (d.craft >= 0) t["craft"] = d.variant.empty() ? std::string(craftswap::luaName(d.craft)) : d.variant;
    {
        sol::table cs = lua.create_table();
        int n = 1;
        for (const int i : d.crafts) cs[n++] = std::string(craftswap::luaName(i));
        t["crafts"] = cs;  // (empty: every craft)
    }
    t["listed"] = d.listed;
    t["core"] = d.core;
    t["type"] = d.type;
    t["wingmen"] = d.wingmen;
    t["side"] = d.side == 2 ? "imperial" : "rebel";
    t["sky"] = d.sky;
    t["flat_ground"] = d.heights == ::rt::terrain::kHeightsFlat;
    if (d.heights == ::rt::terrain::kHeightsFlat) t["heights"] = "flat";
    else if (d.heights >= 0) t["heights"] = d.heights;
    else t["heights"] = "own";
    if (d.map >= 0) t["map"] = d.map;
    else t["map"] = "own";
    t["mode"] = std::string(d.edit ? "edit" : "play");
    t["editor"] = d.editor;
    if (!d.stage.empty()) t["stage"] = d.stage;
    if (d.ceiling > 0) t["ceiling"] = d.ceiling;
    if (d.view > 0) t["view_distance"] = d.view;
    t["debris_field"] = d.debris;
    t["debris_ground"] = d.debrisGround;
    if (d.start.hasPos) {
        sol::table s = lua.create_table();
        s["x"] = d.start.x, s["y"] = d.start.y, s["z"] = d.start.z;
        if (d.start.hasYaw) s["yaw"] = d.start.yaw, s["pitch"] = d.start.pitch;
        t["start"] = s;
    }
    // its picture for a ui.window item (image = "level:<id>"), once level.thumbnail wrote one
    if (thumbnailThere(d.thumbnail)) t["thumbnail"] = "level:" + d.id;
    if (!d.error.empty()) t["error"] = d.error;
    return t;
}

}  // namespace
void emit(const char* name, const sol::object& arg) {
    for (size_t i = 0; i < s_events.size(); i++)
        if (s_events[i].name == name) {
            const Callback cb = s_events[i].fn;
            call(cb, arg);
        }
}
}  // namespace rt::lua::level

namespace rt::level {
// (after the Lua side's helpers: frame's events go out here, once a frame from hle_game.cpp)
void luaFrame() {
    const Pending p = detail::takeEvents();
    const playmode::Events pm = playmode::takeEvents();
    if (!p.start && !p.end && !pm.play && !pm.stop) return;
    rt::lua::ensureStarted();
    sol::state_view lua(rt::lua::state());
    if (p.start) ::rt::splinepath::loadPaths(detail::lastDef().paths);  // (the level's spline paths, before its scripts start)
    if (p.start) {  // (its placed objects, after the paths they ride and before its scripts start: their ids come first)
        if (const std::string why = ::rt::worldspawn::loadPlaced(detail::lastDef().objects, !detail::lastDef().edit); !why.empty())
            logf("level", "%s: objects: %s", detail::lastDef().id.c_str(), why.c_str());
        if (const nlohmann::json& tz = detail::lastDef().triggers; tz.is_array() && !tz.empty())
            logf("level", "%s: %d trigger zone(s) put in place", detail::lastDef().id.c_str(), ::rt::trigzone::loadZones(tz));
        // (its flight groups of placed objects: always, so a level without any clears the last one's)
        if (const int n = ::rt::groupctl::loadGroups(detail::lastDef().groups); n > 0)
            logf("level", "%s: %d flight group(s) of placed objects", detail::lastDef().id.c_str(), n);
        // (its placed fire / smoke emitters: always, so a level without any clears the last one's)
        std::string why;
        if (const int n = ::rt::effects::placedLoad(detail::lastDef().emitters, why); n > 0 || !why.empty())
            logf("level", "%s: %d emitter(s)%s%s", detail::lastDef().id.c_str(), n, why.empty() ? "" : ", ", why.c_str());
        // (its placed custom models: always, so a level without any clears the last one's)
        std::string mwhy;
        if (const int n = ::rt::pmodels::load(detail::lastDef().models, mwhy); n > 0 || !mwhy.empty())
            logf("level", "%s: %d custom model(s)%s%s", detail::lastDef().id.c_str(), n, mwhy.empty() ? "" : ", ", mwhy.c_str());
        // (its trees: built by trees::frame once the level runs)
        std::string twhy;
        if (const int n = ::rt::trees::load(detail::lastDef().trees, twhy); n > 0 || !twhy.empty())
            logf("level", "%s: %d tree(s)%s%s", detail::lastDef().id.c_str(), n, twhy.empty() ? "" : ", ", twhy.c_str());
    }
    if (p.start) ::rt::cutscene::load(detail::lastDef().dir);  // (its cutscenes, cutscenes\cutscene_NN.json, before its scripts start)
    if (p.start) rt::lua::level::emit("level_start", rt::lua::level::defTable(lua, detail::lastDef()));
    if (pm.play) rt::lua::level::emit("level_play", sol::make_object(lua, detail::lastDef().id));
    if (pm.stop) rt::lua::level::emit("level_stop", sol::make_object(lua, detail::lastDef().id));
    if (p.end) ::rt::cutscene::unload();
    if (p.end) ::rt::effects::placedClear();  // (the level's emitters go out with it)
    if (p.end) ::rt::pmodels::clear();        // (and its placed custom models)
    if (p.end) ::rt::trees::clear();          // (and its trees: the game frees its list at LevelUnload)
    if (p.end) rt::lua::level::emit("level_end", sol::make_object(lua, detail::lastDef().id));
}
}  // namespace rt::level

namespace rt::lua::level {

bool isEvent(const std::string& name) {
    return name == "level_start" || name == "level_end" || name == "level_play" || name == "level_stop" ||
           name == "level_thumbnail" || name == "level_preview";
}
void addEvent(const std::string& name, const Callback& fn) { s_events.push_back({name, fn}); }
void reset() {
    s_events.clear();
    s_roomFn = Callback{};
    s_namedRoomFn = Callback{};
    s_onRoom = Callback{};
}
// The Custom Missions room just opened (lua_play.cpp, once per game frame there): open_room's function runs
void roomFrame() {
    if (!rt::missionsel::takeRoomReady()) return;
    const Callback cb = !rt::missionsel::roomName().empty() ? s_namedRoomFn : s_roomFn ? s_roomFn : s_onRoom;  // (kept: a custom level's QUIT comes back to the room, mission_select.h armReturn)
    if (cb) call(cb);
    else log("the custom missions room is open, but no function came with missions.open_room (after a reload?)");
}

void bind(sol::state& lua) {
    // missions: the Custom Missions room (mission_select.h)
    sol::table missions = lua.create_named_table("missions");
    missions["open_room"] = [](sol::protected_function fn, sol::optional<std::string> name, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = rt::missionsel::requestRoom(name.value_or(""));
        if (!why.empty()) {
            log("missions.open_room(): %s", why.c_str());
            return {false, sol::make_object(ts, why)};
        }
        (name && !name->empty() ? s_namedRoomFn : s_roomFn) = makeCallback(fn);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // missions.on_room(fn): the function that fills the Custom Missions room when it comes back by itself and
    // open_room's is gone (QUIT from a level with mods of its own: every mod was loaded again). The last one given
    missions["on_room"] = [](sol::protected_function fn) { s_onRoom = makeCallback(fn); };
    missions["in_room"] = [] { return rt::missionsel::inRoom(); };
    missions["leave"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = rt::missionsel::requestLeave();
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("missions.leave(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };

    sol::table level = lua.create_named_table("level");
    // level.hangar_spots() -> { {x, y, z}, ... }: in a custom level hosted by a hangar (l18-l21), where the hangar's
    // own (hidden) ships stand, in the order the game updated them; {} anywhere else (the ship editor's stage)
    level["hangar_spots"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const auto& p : lv::hangarSpots()) {
            sol::table t = lua.create_table();
            t["x"] = p[0], t["y"] = p[1], t["z"] = p[2];
            out[i++] = t;
        }
        return out;
    };
    level["list"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const auto& d : lv::detail::list()) out[i++] = defTable(lua, *d);
        return out;
    };
    // level.get_mods([id]) -> { {folder, name, version, source, player_version, update}, ... }: the mods a custom level uses
    // (the running one without an id): source "map" it ships them (<level>\mods), "player" / "off" / "missing" it names
    // them (level.json "mods") and the player's mods folder has them, has them switched off, or hasn't got them.
    // update: the player's copy is newer than the one the level ships
    level["get_mods"] = [](sol::optional<std::string> id, sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        std::shared_ptr<const lv::Def> found;
        const lv::Def* d = id ? nullptr : lv::detail::current();
        if (id)
            for (const auto& l : lv::detail::list())
                if (l->id == *id) found = l, d = l.get();
        if (!d) return out;
        int i = 1;
        for (const ::rt::modlist::MapMod& m : ::rt::modlist::mapMods(lv::pathOf(d->dir), d->mods)) {
            sol::table t = lua.create_table();
            t["folder"] = m.folder, t["name"] = m.name, t["version"] = m.version;
            t["source"] = std::array{"map", "player", "off", "missing"}[size_t(m.source)];
            if (m.playerHas) t["player_version"] = m.playerVersion;
            t["update"] = m.source == ::rt::modlist::MapMod::Map && m.playerHas &&
                          ::rt::modpkg::compareVersions(m.playerVersion, m.version) > 0;
            out[i++] = t;
        }
        return out;
    };
    // level.export(id [, { id, name, version, author, description, include_mods }]) -> path, notes  /  nil, why
    // One mission as a missions pack .r2mod in <user folder>\exports (mod_package.h exportMission): its folder, plus
    // the placed models it uses from elsewhere (objects\models next to the exe, other mods) and the mods it only names
    // (level.json "mods"; include_mods = false: not those). notes: what was left out.
    level["export"] = [](const std::string& id, sol::optional<sol::table> opts, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        std::shared_ptr<const lv::Def> def;
        for (const auto& d : lv::detail::list())
            if (d->id == id) def = d;
        if (!def) return {sol::make_object(lua, sol::lua_nil), sol::make_object(lua, "no custom mission " + id)};
        ::rt::modpkg::ExportRequest rq;
        rq.levelDir = def->dir, rq.folder = def->folder;
        rq.name = def->name, rq.author = def->author, rq.description = def->description;
        rq.gameVersion = ::rt::update::version(), rq.apiVersion = "2";
        if (opts) {
            rq.id = opts->get_or("id", std::string());
            rq.name = opts->get_or("name", rq.name);
            rq.version = opts->get_or("version", std::string());
            rq.author = opts->get_or("author", rq.author);
            rq.description = opts->get_or("description", rq.description);
        }
        // the models it places, from outside its own folder; Rebel Strike names make the pack need that disc
        const std::filesystem::path dir = lv::pathOf(def->dir);
        std::string objectsName = "objects";
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            std::string n = lv::utf8Of(e.path().filename());
            std::string l = n;
            for (char& c : l) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (l == "objects" && e.is_directory(ec)) objectsName = n;
        }
        std::string text;
        if (std::ifstream f(dir / "level.json", std::ios::binary); f) {
            std::ostringstream ss;
            ss << f.rdbuf();
            text = ss.str();
        }
        if (text.find("\"rs:") != std::string::npos) rq.needs.push_back("rebel_strike");
        const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        std::set<std::string> models;
        if (j.is_object() && j.contains("models") && j["models"].is_array())
            for (const auto& m : j["models"])
                if (m.is_object() && m.contains("model") && m["model"].is_string()) models.insert(m["model"].get<std::string>());
        const std::string dirText = lv::utf8Of(dir);
        for (const std::string& name : models) {
            if (name.find(':') != std::string::npos) continue;  // ("rl:" / "rs:": made on each player's PC)
            const std::filesystem::path glb = ::rt::wmodels::fileOf(name);
            if (glb.empty()) continue;
            if (lv::utf8Of(glb).rfind(dirText, 0) == 0) continue;  // (in its own folder already)
            for (const auto& e : std::filesystem::directory_iterator(glb.parent_path(), ec)) {
                const std::string stem = lv::utf8Of(e.path().stem());
                if (!e.is_regular_file(ec) || (stem != name && stem.rfind(name + "_", 0) != 0)) continue;
                rq.extra.push_back({objectsName + "/models/" + lv::utf8Of(e.path().filename()), lv::utf8Of(e.path())});
            }
        }
        // the mods it names and doesn't ship: the player's copies go in its mods\ folder, so the one file is enough
        std::vector<std::string> absent;
        if (!opts || opts->get_or("include_mods", true))
            for (const ::rt::modlist::MapMod& m : ::rt::modlist::mapMods(dir, def->mods)) {
                if (m.source == ::rt::modlist::MapMod::Missing) absent.push_back("mods/" + m.folder + ": not in your mods folder");
                if (m.source == ::rt::modlist::MapMod::Map || m.dir.empty()) continue;
                for (auto it = std::filesystem::recursive_directory_iterator(m.dir, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                    const std::string leaf = lv::utf8Of(it->path().filename());
                    const bool hidden = leaf.empty() || leaf[0] == '.';
                    if (it->is_directory(ec)) {
                        if (hidden || leaf[0] == '_') it.disable_recursion_pending();
                    } else if (!hidden && it->is_regular_file(ec)) {
                        std::string rel = lv::utf8Of(it->path().lexically_relative(m.dir));
                        std::replace(rel.begin(), rel.end(), '\\', '/');
                        rq.extra.push_back({"mods/" + m.folder + "/" + rel, lv::utf8Of(it->path())});
                    }
                }
            }
        ::rt::modpkg::ExportResult res;
        std::string why;
        if (!::rt::modpkg::exportMission(rq, res, why)) {
            log("level.export(\"%s\"): %s", id.c_str(), why.c_str());
            return {sol::make_object(lua, sol::lua_nil), sol::make_object(lua, why)};
        }
        sol::table notes = lua.create_table();
        res.notes.insert(res.notes.end(), absent.begin(), absent.end());
        int n = 1;
        for (const std::string& s : res.notes) notes[n++] = s;
        log("level.export(\"%s\"): %s (%zu files, %zu left out)", id.c_str(), res.path.c_str(), res.files, res.notes.size());
        return {sol::make_object(lua, res.path), sol::make_object(lua, notes)};
    };
    // level.load(id [, { editor = true }]): editor = open it for editing (only with the level editor built in)
    // level.load(id or n [, {editor}]): a custom level by its id, or an original level by its number (l00-l16, from the
    // menus; API 2.0: was game.load_level; missions.launch(id) is now level.load(id) too).
    level["load"] = [](sol::object which, sol::optional<sol::table> opts, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (which.is<double>()) {
            const double n = which.as<double>();
            const std::string why = n == std::floor(n) ? ::rt::lua::menu::launchLevel(int(n)) : std::string("a level number is whole");
            if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
            log("level.load(%g): %s", n, why.c_str());
            return {false, sol::make_object(ts, why)};
        }
        if (!which.is<std::string>()) return {false, sol::make_object(ts, "level.load: an id (text) or a level number")};
        const std::string id = which.as<std::string>();
        const bool editor = opts && opts->get_or("editor", false);
        const std::string why = lv::detail::load(id, editor);
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.load(\"%s\"): %s", id.c_str(), why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    level["current"] = [](sol::this_state ts) -> sol::object {
        const lv::Def* d = lv::detail::current();
        if (!d) return sol::make_object(ts, sol::lua_nil);
        return defTable(sol::state_view(ts), *d);
    };
    // the flight ceiling now (any mission; custom levels raise it, level.json "ceiling"), nil off a mission
    level["ceiling"] = [](sol::this_state ts) -> sol::object {
        const double h = lv::detail::ceilingNow();
        return h < 0 ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, h);
    };
    level["loading"] = [] { return lv::loading(); };
    // level.get_folder() -> the running custom level's own folder ("" none): its objects\ and nodes\ files win
    level["get_folder"] = [] { return lv::currentDir(); };
    // the view distance (far clip) of the running custom level, nil when none; set: 2000-40000, shows at once,
    // level.save writes it (level.json "view_distance")
    level["get_view_distance"] = [](sol::this_state ts) -> sol::object {
        const double d = lv::viewDistance();
        return d > 0 && !lv::currentId().empty() ? sol::make_object(ts, d) : sol::make_object(ts, sol::lua_nil);
    };
    // level.get_debris_field() -> on, available (the field was made at the load: every custom level has it, parked
    // while off);
    // level.set_debris_field(on) -> true, or false and why: live, level.save writes it ("debris_field", off by default)
    level["get_debris_field"] = [](sol::this_state ts) -> std::tuple<bool, bool> {
        const lv::Def* cur = lv::detail::current();
        return {cur && cur->debris, cur && lv::debrisAvailable()};
    };
    level["set_debris_field"] = [](bool on, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!lv::detail::current()) return {false, sol::make_object(ts, "no custom level is running")};
        lv::detail::setDebris(on);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // level.get_debris_ground() -> on (the field also under the cloud layer; off by default: space only, as the space dust);
    // level.set_debris_ground(on) -> true, or false and why: live, level.save writes it ("debris_ground")
    level["get_debris_ground"] = [](sol::this_state ts) -> bool {
        const lv::Def* cur = lv::detail::current();
        return cur && cur->debrisGround;
    };
    level["set_debris_ground"] = [](bool on, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!lv::detail::current()) return {false, sol::make_object(ts, "no custom level is running")};
        lv::detail::setDebrisGround(on);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // level.get_bounds() -> nil (the map's own box: a ground map's edges, none in space), false (none) or {min = {x, y, z},
    // max = {x, y, z}}; level.set_bounds(nil | false | {min = {...}, max = {...}}) -> true, or false and why: live,
    // level.save writes it (level.json "bounds"). The game turns the craft back at the box's x / z sides
    level["get_bounds"] = [](sol::this_state ts) -> sol::object {
        const lv::Def* cur = lv::detail::current();
        if (!cur || cur->bounds < 0) return sol::make_object(ts, sol::lua_nil);
        if (cur->bounds == 0) return sol::make_object(ts, false);
        sol::state_view lua(ts);
        sol::table t = lua.create_table(), mn = lua.create_table(), mx = lua.create_table();
        for (int i = 0; i < 3; i++) mn[i + 1] = cur->boundsMin[i], mx[i + 1] = cur->boundsMax[i];
        t["min"] = mn, t["max"] = mx;
        return sol::make_object(ts, t);
    };
    level["set_bounds"] = [](sol::object b, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!lv::detail::current()) return {false, sol::make_object(ts, "no custom level is running")};
        if (!b.valid() || b.get_type() == sol::type::lua_nil) {
            lv::detail::setBounds(-1, nullptr, nullptr);
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        if (b.is<bool>()) {
            if (b.as<bool>())
                return {false, sol::make_object(ts, "true isn't a box: nil, false or {min = {x, y, z}, max = {x, y, z}}")};
            lv::detail::setBounds(0, nullptr, nullptr);
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        double mn[3], mx[3];
        const auto vec3 = [](sol::object o, double out[3]) {
            if (!o.is<sol::table>()) return false;
            sol::table t = o.as<sol::table>();
            for (int i = 0; i < 3; i++) {
                sol::optional<double> v = t[i + 1];
                if (!v || !std::isfinite(*v)) return false;
                out[i] = *v;
            }
            return true;
        };
        if (!b.is<sol::table>() || !vec3(b.as<sol::table>().get<sol::object>("min"), mn) ||
            !vec3(b.as<sol::table>().get<sol::object>("max"), mx))
            return {false, sol::make_object(ts, "the box is {min = {x, y, z}, max = {x, y, z}}")};
        lv::detail::setBounds(1, mn, mx);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // level.get_editor_data(key) -> the string kept under key in this level (level.json "editor_data": the options a
    // level was made with, e.g. a challenge map's), or nil
    level["get_editor_data"] = [](const std::string& key, sol::this_state ts) -> sol::object {
        const lv::Def* cur = lv::detail::current();
        if (!cur || !cur->editorData.is_object() || !cur->editorData.contains(key) || !cur->editorData[key].is_string())
            return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, cur->editorData[key].get<std::string>());
    };
    level["set_view_distance"] = [](double d, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = lv::setViewDistance(d);
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.set_view_distance(%g): %s", d, why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    // edit / play (play_mode.cpp): a custom level loads with no player craft; play makes it at the player start,
    // stop parks it. Both act on the next frame (events level_play / level_stop).
    // level.play([{ x, y, z, yaw, pitch, real }]): with a table the test starts there instead of the player start (the
    // level editor's FLY: the camera); x / y / z all or none, yaw / pitch degrees. real = true: REAL PLAY (the level as
    // a player gets it: its PLAY AT LEVEL START cutscenes, then the game's fly-in; play_mode.h)
    level["play"] = [](sol::optional<sol::table> at, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::playmode::Start st;
        const bool real = at && (*at)["real"].get_or(false);
        if (at) {
            const sol::optional<double> x = (*at)["x"], y = (*at)["y"], z = (*at)["z"], yaw = (*at)["yaw"], pitch = (*at)["pitch"];
            if (x && y && z && std::isfinite(*x) && std::isfinite(*y) && std::isfinite(*z)) st.hasPos = true, st.x = *x, st.y = *y, st.z = *z;
            if (yaw && std::isfinite(*yaw)) st.hasYaw = true, st.yaw = *yaw, st.pitch = std::clamp(pitch.value_or(0.0), -89.0, 89.0);
        }
        const std::string why = rt::playmode::requestPlay(at && (st.hasPos || st.hasYaw) ? &st : nullptr, real);
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.play(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    level["stop"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = rt::playmode::requestStop();
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.stop(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    // leaves the level as the pause menu's QUIT does (level_end follows)
    level["exit"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = lv::exitLevel();
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.exit(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    // won / lost: the level ends and the custom award screen shows (award_screen.h)
    // the screen's texts: { title = "..", lines = { "a line", { "LABEL", value }, { label = .., value = .. } } }
    const auto awardInfo = [](const sol::object& o, const char* fn) {
        rt::award::Info info;
        if (!o.valid() || o == sol::lua_nil || !o.is<sol::table>()) return info;
        const sol::table t = o.as<sol::table>();
        const auto str = [](const sol::object& v) -> std::string {
            if (v.is<std::string>()) return v.as<std::string>();
            if (v.get_type() == sol::type::number) {
                const double d = v.as<double>();
                char b[32];
                if (d == std::floor(d) && std::fabs(d) < 1e15) snprintf(b, sizeof b, "%.0f", d);
                else snprintf(b, sizeof b, "%g", d);
                return b;
            }
            if (v.is<bool>()) return ::rt::lang::text(v.as<bool>() ? "LEVEL_YES" : "LEVEL_NO");
            return "";
        };
        info.title = str(t["title"].get<sol::object>());
        if (const sol::object lines = t["lines"]; lines.is<sol::table>()) {
            const sol::table lt = lines.as<sol::table>();
            for (size_t i = 1; i <= lt.size(); i++) {
                const sol::object l = lt[i];
                rt::award::Line line;
                if (l.is<sol::table>()) {
                    const sol::table p = l.as<sol::table>();
                    const sol::object a = p["label"], b = p["value"];
                    line.left = str(a.valid() && a != sol::lua_nil ? a : p[1].get<sol::object>());
                    line.right = str(b.valid() && b != sol::lua_nil ? b : p[2].get<sol::object>());
                } else {
                    line.left = str(l);
                }
                if (int(info.lines.size()) >= rt::award::kMaxLines) {
                    log("%s: %d lines at most, the rest left out", fn, rt::award::kMaxLines);
                    break;
                }
                info.lines.push_back(line);
            }
        }
        // the richer panel (2026-12-18, medal system M4): reason, next, medal (0-4 or "bronze".."ace"; nil none),
        // new_best, goals = { {text, state = "done" | "failed" | "missed" | "open", bonus}, .. },
        // stats = { {label, value, tier = 0-4 or a medal name}, .. }
        const auto tierOf = [](const sol::object& v) -> int {
            if (v.get_type() == sol::type::number) return std::clamp(int(v.as<double>()), 0, 4);
            if (v.is<std::string>()) {
                const std::string n = v.as<std::string>();
                if (n == "bronze") return 1;
                if (n == "silver") return 2;
                if (n == "gold") return 3;
                if (n == "ace") return 4;
            }
            return 0;
        };
        info.reason = str(t["reason"].get<sol::object>());
        info.next = str(t["next"].get<sol::object>());
        if (const sol::object md = t["medal"]; md.valid() && md != sol::lua_nil) info.medal = tierOf(md);
        if (const sol::object nb = t["new_best"]; nb.is<bool>()) info.newBest = nb.as<bool>();
        if (const sol::object goals = t["goals"]; goals.is<sol::table>()) {
            const sol::table gt = goals.as<sol::table>();
            for (size_t i = 1; i <= gt.size() && info.goals.size() < 12; i++) {
                const sol::object g = gt[i];
                if (!g.is<sol::table>()) continue;
                const sol::table p = g.as<sol::table>();
                rt::award::Goal goal;
                const sol::object tx = p["text"];
                goal.text = str(tx.valid() && tx != sol::lua_nil ? tx : p[1].get<sol::object>());
                const std::string st = str(p["state"].get<sol::object>());
                goal.state = st == "done" ? 1 : st == "failed" ? 2 : 0;
                if (const sol::object b = p["bonus"]; b.is<bool>()) goal.bonus = b.as<bool>();
                info.goals.push_back(goal);
            }
        }
        if (const sol::object stats = t["stats"]; stats.is<sol::table>()) {
            const sol::table stt = stats.as<sol::table>();
            for (size_t i = 1; i <= stt.size() && info.stats.size() < 8; i++) {
                const sol::object x = stt[i];
                if (!x.is<sol::table>()) continue;
                const sol::table p = x.as<sol::table>();
                rt::award::Stat stat;
                const sol::object a = p["label"], b = p["value"];
                stat.label = str(a.valid() && a != sol::lua_nil ? a : p[1].get<sol::object>());
                stat.value = str(b.valid() && b != sol::lua_nil ? b : p[2].get<sol::object>());
                const sol::object tr = p["tier"];
                stat.tier = tierOf(tr.valid() && tr != sol::lua_nil ? tr : p[3].get<sol::object>());  // ({label, value, tier} too)
                info.stats.push_back(stat);
            }
        }
        return info;
    };
    level["win"] = [awardInfo](sol::object info, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = lv::finish(true, awardInfo(info, "level.win"));
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.win(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    level["lose"] = [awardInfo](sol::object info, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = lv::finish(false, awardInfo(info, "level.lose"));
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.lose(): %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    // where the pause menu's QUIT and level.exit go (nav.h): "missions", "mission_select", "main_menu" or a menu screen
    // ("extras")
    // the pause screen's objectives (2026-12-11): level.set_objective(n, "words") or (n, {text = "words", state =
    // "shown" | "done" | "hidden"}) -> true, or false and why; level.get_objective(n) -> {text, state}; level.clear_objectives()
    level["set_objective"] = [](int n, const sol::object& v, sol::this_state ts) -> std::tuple<bool, sol::object> {
        std::string text;
        const std::string* words = nullptr;
        int state = -1;
        std::string why;
        if (v.is<std::string>()) {
            text = v.as<std::string>(), words = &text, state = lv::kObjShown;
        } else if (v.is<sol::table>()) {
            const sol::table t = v.as<sol::table>();
            if (const sol::object w = t["text"]; w.valid() && w.get_type() != sol::type::lua_nil) {
                if (!w.is<std::string>()) why = "text is a string";
                else text = w.as<std::string>(), words = &text;
            }
            if (const sol::object st = t["state"]; why.empty() && st.valid() && st.get_type() != sol::type::lua_nil) {
                const std::string k = st.is<std::string>() ? st.as<std::string>() : "";
                state = k == "shown" ? lv::kObjShown : k == "done" ? lv::kObjDone : k == "hidden" ? lv::kObjHidden : -2;
                if (state == -2) why = "state is \"shown\", \"done\" or \"hidden\"";
            }
        } else {
            why = "the words, or {text, state}";
        }
        if (why.empty()) why = lv::setObjective(n, words, state);
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        log("level.set_objective(%d): %s", n, why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    level["get_objective"] = [](int n, sol::this_state ts) -> sol::object {
        if (n < 1 || n > lv::kObjectives) return sol::make_object(ts, sol::lua_nil);
        const lv::Objective o = lv::objective(n);
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        t["text"] = o.text;
        t["state"] = o.state == lv::kObjDone ? "done" : o.state == lv::kObjHidden ? "hidden" : "shown";
        return t;
    };
    level["clear_objectives"] = [] { lv::clearObjectives(); };
    // level.ground_maps() -> { { host = 0, name = "Tatooine" }, ... }: the maps level.set_terrain can switch to
    level["ground_maps"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const lv::GroundMap& m : lv::kGroundMaps) out[i++] = lua.create_table_with("host", m.host, "name", m.name);
        return out;
    };
    // level.space_maps() -> { { host = 15, name = "Endurance" }, ... }: the space maps level.set_terrain can switch to
    // (WORLD: SPACE: no ground, no cloud layer, no planet, the map's own sky); level.space_world() -> true on one now
    level["space_maps"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const lv::GroundMap& m : lv::kSpaceMaps) out[i++] = lua.create_table_with("host", m.host, "name", m.name);
        return out;
    };
    level["space_world"] = [] { return lv::spaceWorld(); };
    // level.height_maps() -> { { level = 3, name = "Hoth" }, ... }: the mission maps whose hills level.set_ground can copy
    level["height_maps"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const ::rt::terrain::HeightSource& m : ::rt::terrain::heightSources())
            out[i++] = lua.create_table_with("level", m.level, "name", m.name);
        return out;
    };
    level["get_ground"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        const int h = ::rt::terrain::heights();
        if (h == ::rt::terrain::kHeightsFlat) out["heights"] = "flat";
        else if (h >= 0) out["heights"] = h;
        else out["heights"] = "own";
        const ::rt::terrain::Look& lk = ::rt::terrain::look();
        out["tint"] = lua.create_table_with(1, lk.tint[0], 2, lk.tint[1], 3, lk.tint[2]);
        const int m = ::rt::terrain::groundMap();
        if (m >= 0) out["map"] = m;
        else out["map"] = "own";
        return out;
    };
    level["playing"] = [] { return rt::playmode::playing(); };
    level["mode"] = [](sol::this_state ts) -> sol::object {
        const std::string m = rt::playmode::modeName();
        if (m.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, m);
    };

    // player.position / player.set_position (the player table is lua_play.cpp's)
    sol::object po = lua["player"];
    sol::table player = po.is<sol::table>() ? po.as<sol::table>() : lua.create_named_table("player");
    player["position"] = [](sol::this_state ts) -> sol::object {
        const std::optional<lv::Pose> p = lv::playerPose();
        if (!p) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        t["x"] = p->x, t["y"] = p->y, t["z"] = p->z, t["yaw"] = p->yaw, t["pitch"] = p->pitch;
        return t;
    };
    // player.exists() -> the player has a craft now (false in a custom level's edit mode before level.play)
    player["exists"] = [] {
        const u32 c = peekGuest32(gaddr::kPlayer);
        return (c & 3) == 0 && c >= 0x80000000u && c < kGuestRamEnd;
    };
    // player.set_respawn{ x, y, z [, yaw, pitch] } -> true: where the craft comes back after it is lost (the heading
    // stays as it is without yaw); player.get_respawn() -> { x, y, z, yaw, pitch } or nil
    player["set_respawn"] = [](const sol::table& t) {
        const sol::optional<double> x = t["x"], y = t["y"], z = t["z"], yaw = t["yaw"], pitch = t["pitch"];
        if (!x || !y || !z) return false;
        return lv::setRespawn(*x, *y, *z, yaw.has_value(), yaw.value_or(0), pitch.value_or(0));
    };
    // player.set_ceiling(height or nil): an extra flight ceiling for the player's craft, held as the game holds its
    // level's own (flight_ceiling.cpp); nil takes it off. player.get_ceiling() -> that height or nil
    player["set_ceiling"] = [](sol::optional<double> h) {
        rt::flightceil::set(h ? std::optional<double>(*h) : std::nullopt);
        return true;
    };
    player["get_ceiling"] = [](sol::this_state ts) -> sol::object {
        const std::optional<double> h = rt::flightceil::get();
        return h ? sol::make_object(ts, *h) : sol::make_object(ts, sol::lua_nil);
    };
    player["get_respawn"] = [](sol::this_state ts) -> sol::object {
        const std::optional<lv::Pose> p = lv::respawnPose();
        if (!p) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, sol::state_view(ts).create_table_with("x", p->x, "y", p->y, "z", p->z, "yaw", p->yaw, "pitch", p->pitch));
    };
    player["set_position"] = [](const sol::table& t) {
        const std::optional<lv::Pose> now = lv::playerPose();
        if (!now) return false;
        const sol::optional<double> yaw = t["yaw"], pitch = t["pitch"];
        return lv::setPlayerPose(t.get_or("x", now->x), t.get_or("y", now->y), t.get_or("z", now->z), yaw.has_value() || pitch.has_value(),
                                 yaw.value_or(now->yaw), pitch.value_or(now->pitch));
    };

    rt::gamesky::registerAll();  // the game's own skies (from the disc: game_sky.h)
    rt::skybox::scan();          // then the mods' skyboxes join the list
    sol::table sky = lua.create_named_table("sky");
    sky["list"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        const std::vector<rt::skybox::Entry> files = rt::skybox::entries();
        for (const rt::sky::Info& s : rt::sky::list()) {
            sol::table e = lua.create_table();
            e["name"] = s.name, e["label"] = s.label, e["source"] = s.source;
            // a mod's skybox: who uses it; and whether it has a picture (image = "sky:<name>"; a game sky's: game_sky.h)
            e["mod"] = false;
            if (!rt::gamesky::preview(s.name).empty()) e["preview"] = true;
            for (const rt::skybox::Entry& f : files)
                if (f.id == s.name) {
                    if (!f.usedBy.empty()) e["used_by"] = f.usedBy;
                    e["mod"] = true;
                    e["preview"] = !f.preview.empty();
                }
            out[i++] = e;
        }
        return out;
    };
    sky["set"] = [](const std::string& name) { return rt::sky::select(rt::skybox::nameOf(name), modName(currentMod())); };
    sky["reset"] = [] { return rt::sky::select("default", modName(currentMod())); };
    sky["get"] = [] { return rt::sky::selected(); };
    sky["shown"] = [] { return rt::sky::shown(); };
    rt::skyobj::bind(sky);  // add_object, set_object, remove_object, clear_objects, get_objects, get_view, get_pictures
}

}  // namespace rt::lua::level

// ---- hooks (hooks.txt): the hangar host's pilot and ships (see hangarStage) -----------------------------------
namespace rt {
// OBJhangarPilot::Update 7FD634C8 / ::Draw 7FD62BE8 (object r3, pass r4: 0 the shadows on itself, 1 the pilot); online,
// the partner's pilot is drawn with it (coop.cpp)
void hle_HangarPilotUpdate(Ctx& c) {
    if (level::hangarStage()) return;
    gfn::HangarPilotUpdate_orig(c);
}
void hle_HangarPilotDraw(Ctx& c) {
    if (level::hangarStage()) return;
    const u32 pilot = c.r[3], pass = c.r[4];
    gfn::HangarPilotDraw_orig(c);
    coop::hangarPilotDrawn(c, pilot, pass);
}
// OBJhangarCraft::Update 7FD600BC / ::Draw 7FD60328 (object r3)
void hle_HangarCraftUpdate(Ctx& c) {
    if (level::hangarStage()) return level::hangarSpotSeen(c.r[3]);
    gfn::HangarCraftUpdate_orig(c);
}
void hle_HangarCraftDraw(Ctx& c) {
    if (level::hangarStage()) return;
    gfn::HangarCraftDraw_orig(c);
}
// OBJhangar::Update 7FD5F160 (object r3): a button launches the craft the pilot picked (HangarLaunch? 7FD60AF4); the
// stage has no pilot, so nothing to launch; online, the launch waits until both players have a craft (coop.cpp)
void hle_HangarUpdate(Ctx& c) {
    if (level::hangarStage() || coop::holdLaunch(c)) return;
    gfn::HangarUpdate_orig(c);
}
// LevelObjectSpawn 7FC2030C (level record r3) -> handle r3, -1 when nothing was made (the game's own "no object")
void chain::levelObjectSpawn(Ctx& c) {
    if (level::hangarSkipRecord(c.r[3]) || worldspawn::partWaits(c.r[3])) {
        c.r[3] = 0xFFFFFFFFu;
        return;
    }
    gfn::LevelObjectSpawn_orig(c);
}
}  // namespace rt

// ---- hook (hooks.txt) ------------------------------------------------------------------------------------------
namespace rt {
// ObjectRegister? 7FC0D53C (object r3): every object constructor registers its object in the object table here
void hle_ObjectRegister(Ctx& c) {
    const u32 obj = c.r[3];
    gfn::ObjectRegister_orig(c);
    worldspawn::noteMade(obj);  // (play test leftovers, world_spawn.cpp)
}
}  // namespace rt
