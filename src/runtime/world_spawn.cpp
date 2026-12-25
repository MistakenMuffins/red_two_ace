// world.spawn: see world_spawn.h (and API\research\spawning\ANY-LEVEL-ASSETS.md, LUA-API.md "Spawning objects").
#include "world_spawn.h"
#include "entity_skins.h"
#include "lua_core.h"
#include "lua_player.h"
#include "bolt_pool.h"
#include "camera_rig.h"
#include "play_mode.h"

#include "object_track.h"
#include "camera_api.h"
#include "guns.h"
#include "hardpoints.h"
#include "level_assets.h"
#include "custom_mission.h"
#include "mod_config.h"  // (nlohmann/json)
#include "mods.h"
#include "objects.h"
#include "pickup.h"
#include "turret.h"
#include "model_bounds.h"
#include "model_collision.h"
#include "control.h"
#include "cutscene.h"
#include "spline_path.h"
#include "shuttle.h"
#include "attach.h"
#include "group_ctrl.h"

#include "custom_mission.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hi_detail.h"
#include "runtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <map>
#include <set>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace rt::cutscene {
bool playing();  // (cutscene.h)
bool recording();
}
namespace rt::worldspawn {
namespace {

constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;            // [kPlayer] = the player's craft
constexpr gaddr::GameAddr kLevelTables = gaddr::kLevelTables;  // [kLevelTables] + 0x50 count, + 0x54 the record table
constexpr auto& ClassPreload = gfn::LevelClassPreload;         // (record) the per-class setup a level does for each class it has (once a class)
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr double kResolveTimeout = 60.0;           // seconds a spawn may wait (the disc index, a donor pack)
constexpr int kMaxQueued = 32;
constexpr u32 kMaxRecord = 0x2000;
constexpr gaddr::GameAddr kFlockVtable{0x7FDCE3E4u};           // OBJflock's vtable (a flight group, class 0x87)            // OBJatat's vtable (Update 7FD14230 at +0x0C)

}  // namespace
std::string guestStr(u32 a, size_t max) {
    std::string s;
    for (size_t i = 0; i < max && guestPtr(a & ~3u); i++) {
        const char ch = char(rd8(a + u32(i)));
        if (!ch) break;
        s += ch;
    }
    return s;
}
namespace {

bool sameName(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower(u8(a[i])) != std::tolower(u8(b[i]))) return false;
    return true;
}

// The classes the factory (LevelObjectSpawn's jump table) constructs
const u8 kConstructible[] = {0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x19, 0x23, 0x24,
                             0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35,
                             0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
                             0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
                             0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
                             0x69, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
                             0x7A, 0x7B, 0x7C, 0x7D, 0x7E, 0x7F, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x8B, 0x8E, 0x94,
                             0x95, 0x96, 0x97, 0x99, 0x9B, 0x9C, 0x9D, 0x9E, 0x9F, 0xA0, 0xA1, 0xA2, 0xA7, 0xA8, 0xA9};
// Models a class's own code asks for by name (ModelCreate with a string, not the record's +0x4C), found in
// main.dol by following each LevelObjectSpawn case 3 calls deep (tools: scratchpad classmodels.py, 2026-12-01). A record
// from another level brings these along: the TIE bomber's record names no model, its code makes "tieBomber".
struct ClassModels {
    u8 cls;
    const char* models[6];
};
const ClassModels kClassModels[] = {
    {0x10, {"tieAI"}},        {0x25, {"tieInter"}},
    {0x26, {"tieBomber"}},    {0x27, {"tieVader"}},
    // the Death Star turrets pick their model by the record's variant (+0xA8, 0..2; table 0x7FDCEAB0 / 0x7FDCEB88:
    // model, destroyed model, nodes): a record of variant 1 made "dsTurretM", which wasn't brought over (FATAL in the
    // pose code, Hangar 2026-12-02). All three come along, wrecks too
    {0x30, {"dsTurret", "dsTurretM", "dsTurretL", "dsTurDest", "dsTurMDest", "dsTurLDest"}},
    {0x34, {"ds2Turret01", "ds2Turret02", "ds2Turret03", "gfxDS2Turret01Destroyed01", "gfxDS2Turret02Destroyed01",
            "gfxDS2Turret03Destroyed01"}},
    {0x36, {"gfxds2coreinteriorcore"}}, {0x37, {"gfxds2coreinteriorcore"}},
    {0x38, {"gfxTurboLaser"}}, {0x54, {"gfxRefinerytop"}},
    {0x55, {"gfxMawTrainengine"}}, {0x59, {"gfxAcademyHangar", "gfxAcademyTower"}},
    {0x6C, {"awing_wm"}},     {0x6D, {"bwing_wm"}},
    {0x6E, {"xwing_wm"}},     {0x6F, {"ywing_wm"}},
    {0x71, {"millenniumfalcon_hangar", "millenniumfalcon_wm"}},
    {0x73, {"skyhopper_wm"}}, {0x75, {"imperialshuttle_wm"}},
    {0x77, {"xwing_wm"}},     {0x78, {"awing_wm"}},
    {0x7A, {"ywing_wm"}},     {0x95, {"anim_luke_setup"}},
    {0x28, {"sdIonCannon"}},  // (its ion cannons, lent by class: lendParts kFoundByClass)
    {0x0A, {"cSelCone"}},  // the pickup cone (OBJcraftSelect::Create 7FD900FC; see recordModelUnused)
    {0xA2, {"gfxImperialLoaderBox"}},
};
// Models a class's create asked for by name that weren't loaded, learned by the model guard (hle ModelCreate) and
// kept in <user>\debug\class_models.txt ("0x26 tieBomber"): the next spawn of the class brings them along first.
std::vector<std::pair<u32, std::string>> s_learned;
bool s_learnedRead = false;
std::filesystem::path learnedPath() {
    std::string dir = mods::userDir();
    if (dir.empty()) dir = "./";
    const std::string p = dir + "debug/class_models.txt";
    return std::filesystem::path(std::u8string(p.begin(), p.end()));
}
void readLearned() {
    if (s_learnedRead) return;
    s_learnedRead = true;
    std::ifstream f(learnedPath(), std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        s_learned.emplace_back(u32(std::strtoul(line.c_str(), nullptr, 16)), line.substr(sp + 1));
    }
}
void learn(u32 cls, const std::string& name) {
    readLearned();
    for (const auto& [c, n] : s_learned)
        if (c == cls && sameName(n, name)) return;
    s_learned.emplace_back(cls, name);
    std::error_code ec;
    std::filesystem::create_directories(learnedPath().parent_path(), ec);
    std::ofstream f(learnedPath(), std::ios::binary | std::ios::trunc);
    f << "# Models an object class's own code asks for by name (learned by world.spawn's model guard; the class's next\n"
         "# spawn brings them along from the level that has them). class model\n";
    for (const auto& [c, n] : s_learned) {
        char b[8];
        snprintf(b, sizeof b, "0x%02X", c);
        f << b << ' ' << n << '\n';
    }
}
std::vector<std::string> classModels(u32 cls) {
    std::vector<std::string> v;
    for (const ClassModels& m : kClassModels)  // (the ones found statically: a first spawn needs no retry)
        if (m.cls == cls)
            for (const char* n : m.models)
                if (n) v.push_back(n);
    readLearned();
    for (const auto& [c, n] : s_learned)
        if (c == cls && std::none_of(v.begin(), v.end(), [&](const std::string& x) { return sameName(x, n); })) v.push_back(n);
    return v;
}
// The record's path: a u16 index into the level's record table (RecordPath 7FC21208: +0x84 for most classes).
// An index from another level means another record here (or none: the AT-AT read garbage), so a record from the
// disc gets no path (0 = none).
u32 pathOffset(u32 cls) {
    switch (cls) {
    case 0x19: case 0x6B: return 0x7C;
    case 0x28: return 0xA8;
    case 0x9B: return 0x88;
    case 0x06: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x37: case 0x42: case 0x4A: case 0x4C: case 0x4E:
    case 0x4F: case 0x50: case 0x51: case 0x52: case 0x53: case 0x55: case 0x64: case 0x65: case 0x66: case 0x67: case 0x68:
    case 0x69: case 0x6A: case 0x6C: case 0x6D: case 0x6E: case 0x6F: case 0x70: case 0x71: case 0x73: case 0x75: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: case 0x80: case 0x81: case 0x82:
    case 0x83: case 0x84: case 0x85: case 0x86: case 0x87: case 0x99: case 0x9C: case 0x9D: case 0x9F: case 0xA1: case 0xA2:
        return 0x84;
    default: return 0;
    }
}
// Links to other records: the same u16 index into the level's record table (a word whose byte 1 is 0), read by
// the class's preload / create code (found by the record-ref idiom: lwz, clrlwi. 16, rlwinm. 16,24,31). Another
// level's index names some other record here, or garbage: the Imperial loader (0xA2) crashed reading
// [table + 4*idx] (2026-12-01, AT-ST landing shuttle). A record from the disc gets none (0).
struct ClassLinks { u32 cls; u32 offs[4]; };
constexpr ClassLinks kClassLinks[] = {
    {0x3A, {0x88}},                    // preload 7FD97B58: sets +0x3C |= 4 on the linked record
    {0x42, {0xBC}}, {0x4A, {0xBC}}, {0x4C, {0xBC}},  // preloads 7FD9AEC0 / 7FD9B070 / 7FD9B1A4
    {0x76, {0xE0}},                    // create 7FD99A98
    {0x87, {0x120, 0xE0}},             // create 7FD8D18C
    {0xA2, {0xCC, 0xD0, 0xD4, 0xD8}},  // preload 7FD9C95C (the Imperial loader's cargo: an AT-ST, boxes)
};
// Player crafts as AI ships (thread "Spawn player craft models as AI ships", 2026-12-02; API\research\player-craft-models\
// PLAYER-CRAFT-MODELS.md). Every player craft has an AI model "<craft>_wm" (the wingman model, which AI fighters and
// the craft swap spots use), the bonus crafts too. An AI fighter takes its model from its record's name (+0x4C,
// WObjectInit? 7FCE0448 -> ModelCreate), so world.spawn skin = <model> points our record copy's name at another one:
// an AI Y-wing wearing the Naboo starfighter, with none of the player code. Only spawns that ask for it.
//   host: the AI class it flies as (Y-wing for the three bonus crafts: no wing animation, like their models).
//   engineSfx: the craft's own engine sound (the hum of its craft swap spot, table 0x8005D248 by craft index;
//   2026-12-02: the Naboo fighter and Rudi's car have their own sounds), -1 = the host's.
struct CraftSkin {
    const char* name;
    const char* model;  // "" = the host class's own model
    u8 host;
    int engineSfx;
};
constexpr CraftSkin kCraftSkins[] = {
    {"naboo", "NabooStarFighter_wm", 0x6F, 0x74}, {"rudi", "RudolfCar_wm", 0x6F, 0x7A}, {"slave1", "Slave1_wm", 0x6F, 0x6A},
    {"xwing", "", 0x6E, -1},  {"ywing", "", 0x6F, -1},       {"awing", "", 0x6C, -1},   {"bwing", "", 0x6D, -1},
    {"snowspeeder", "", 0x70, -1}, {"falcon", "", 0x71, -1}, {"skyhopper", "", 0x73, -1}, {"cloudcar", "", 0x74, -1},
    {"shuttle", "", 0x75, -1}, {"tie", "", 0x23, -1},
};
const CraftSkin* craftSkin(const std::string& name) {
    for (const CraftSkin& k : kCraftSkins)
        if (sameName(name, k.name)) return &k;
    return nullptr;
}
// An AI fighter's engine sound: an emitter inside the object, started by its init with SoundEmitterSet? 7FD4EFD4
// (emitter, sfx, second sfx, volume 0x7F, 0, f1, f2). Where it is, per class (the init's own offset; 0 = not known).
u32 engineEmitter(u32 cls) {
    switch (cls) {
    case 0x6C: case 0x78: case 0x6F: case 0x7A: case 0x70: case 0x7B: case 0x71: case 0x72: case 0x73: case 0x74:
        return 0x1DC;  // A-wing, Y-wing, snowspeeder, Falcon, skyhopper, cloud car
    case 0x6D: case 0x79: case 0x6E: case 0x77: case 0x75:
        return 0x1F4;  // B-wing, X-wing, Imperial shuttle
    default: return 0;
    }
}
void setEngineSound(Ctx& c, u32 obj, u32 cls, u32 sfx) {
    const u32 off = engineEmitter(cls);
    if (!off) {
        logf("spawn", "world.spawn class 0x%02X: engine sound not changed (where its engine sound is isn't known)", cls);
        return;
    }
    const u32 em = obj + off;
    const u32 was = pk32(em + 0x50), second = pk32(em + 0x74);
    const double f1 = pkf(em + 0x68), f2 = pkf(em + 0x6C);
    ::rt::control::guestCall(c, gfn::SoundEmitterStop, em);  // SoundEmitterStop? (keys the voice off, clears it)
    ::rt::control::guestCall(c, gfn::SoundEmitterSet, {em, sfx, second, 0x7F, 0}, {f1, f2});
    logf("spawn", "world.spawn class 0x%02X: engine sound %u -> %u (now %u)", cls, was, sfx, pk32(em + 0x50));
}

// A skinned AI Y-wing's engine glow: its two FX (plasma obj+0x370, glow obj+0x5C8; EngineFxSetup? 7FC76410) draw at
// model nodes from the list 0x8005D488 + variant * 8: variant 0 = nodes 9 and 10 (the Y-wing's engines), variant 1 =
// node 0 twice (the root, which every model has). The variant is the FX's byte +0x254 / +0x30 (AiYwingInit? sets it
// from its model name). Another model may have fewer nodes: Rudi's car crashed reading node 9 (ModelNodeMatrix
// 7FC1171C from the glow draw 7FC7618C, 2026-12-02). So a skinned Y-wing draws them at the root.
void skinFxSafe(u32 obj, u32 cls) {
    if (cls == 0x6F || cls == 0x7A) {
        wr8(obj + 0x370 + 0x254, 1);
        wr8(obj + 0x5C8 + 0x30, 1);
        return;
    }
    logf("spawn", "world.spawn class 0x%02X: skinned, its engine FX still use its own model's nodes (may crash with a smaller model)", cls);
}

// Classes whose create doesn't use the record's model name: the pickup cone's records (0x0A, Tatooine's course and the
// craft swap points) name the folder gfxSFXLandingCone, which holds no model of that name, but OBJcraftSelect::Create
// makes "cSelCone" (kClassModels). Their record's name is not asked for (the spawn audit refused 0x0A for it).
bool recordModelUnused(u32 cls) { return cls == 0x0A; }

bool constructible(u32 cls) { return std::find(std::begin(kConstructible), std::end(kConstructible), cls) != std::end(kConstructible); }

// a level record's model name (relocated record in memory: +0x4C is a pointer, unless bit 2 of +0x3C)
std::string memRecordModel(u32 rec) {
    if (pk32(rec + 0x3C) & 2) return "";
    const u32 p = pk32(rec + 0x4C);
    return p && guestPtr(p & ~3u) ? guestStr(p) : "";
}
// the level's own first record of the class (0: none)
u32 levelRecord(u32 cls) {
    const u32 tables = pk32(kLevelTables);
    if (!guestPtr(tables)) return 0;
    const u32 n = pk32(tables + 0x50), table = pk32(tables + 0x54);
    if (!guestPtr(table) || n > 8192) return 0;
    for (u32 i = 0; i < n; i++) {
        const u32 rec = pk32(table + i * 4);
        if (guestPtr(rec) && (pk32(rec) >> 16) == cls) return rec;
    }
    return 0;
}
// a flock's members are made from a "template" record of their class (flock record +0xE0). Always one the game's own
// missions use as a flock template (an air TIE, not Tatooine's parked one, 2026-12-03: its members sat on the sand
// and died), read from the disc: level, part, record number (scan of every flock's +0xE0, FLIGHT-PATHS.md).
struct FlockTemplate {
    u32 cls;
    int level, part;
    u32 index;
};
constexpr FlockTemplate kFlockTemplates[] = {
    {0x23, 1, 2, 2},   {0x25, 2, 2, 37}, {0x26, 3, 1, 25},  {0x27, 1, 3, 224}, {0x6C, 5, 1, 66},  {0x6D, 9, 1, 19}, {0x6E, 1, 1, 44},
    {0x6F, 1, 1, 70},  {0x70, 6, 1, 115}, {0x71, 1, 3, 261}, {0x75, 4, 1, 47},  {0x9D, 4, 2, 3},   {0x9F, 3, 1, 93},
};
const FlockTemplate* flockTemplateOf(u32 cls) {
    for (const FlockTemplate& t : kFlockTemplates)
        if (t.cls == cls) return &t;
    return nullptr;
}

// ---- _custom copies (plan phase 5, 2026-12-02: a true dumb object Lua fully controls) ------------------------
// A copy is the game's own object with a function table of ours: a clone of its vtable (in the level's memory, made
// once a level) where only the slots that make it act on its own point at the game's empty functions. Its model,
// draw and damage stay the game's. world.spawn custom = true makes it.
struct CustomCopy {
    u32 cls;
    const char* id;                                    // its object id ("<name>_custom")
    std::initializer_list<std::pair<gaddr::GameAddr, u32>> vts;  // the class's vtables it is made from, and their size
    std::initializer_list<std::pair<u32, gaddr::GameAddr>> slots;  // vtable offset -> the game function put there
    const char* why;
};
constexpr gaddr::GameAddr kEmptyUpdate{0x7FC0E074u};         // WObject+::Update: blr
constexpr gaddr::GameAddr kEmptyCutsceneUpdate{0x7FC0E078u}; // WObject+::CutsceneUpdate?: blr
const CustomCopy kCustomCopies[] = {
    // the asteroid chase's rocks (l04, l12: gfxasteroidsrock03..09; 2026-12-03 for the spline path test). Their
    // update (OBJspaceDebris+::Update 7FD05304) runs their guns, walks their path (AiMoveStep 7FCE54F8) and tumbles
    // them (+0x128 / +0x12C angles by rates +0x130 / +0x134 into the matrix): the copy has none of it, so it stays as
    // Lua puts and turns it.
    {0x8C, "asteroid_rock_custom", {{0x7FDD2450u, 0xA0}, {0x7FDD23E8u, 0x68}},
     {{0x0C, kEmptyUpdate}, {0x10, kEmptyCutsceneUpdate}}, "no path, no tumbling, no guns"},
    // the Imperial landers (thread "Decode the shuttle and its cargo drop", 2026-12-06; SHUTTLE.md): their Update keeps
    // running (mover, gear, hum, dust, the AT-ST lander's hover and box carry), but shuttle::madeCustom (below) turns
    // their landing script off for good (state +0x1FC = -1), so they never fly their path, land or drop on their own:
    // Lua flies them (ai.control) and works their gear and box (lander.*, shuttle.cpp)
    {0xA1, "lander_custom", {{0x7FDD81D8u, 0xB4}}, {}, "no landing script: Lua flies it"},
    {0xA2, "atst_lander_custom", {{0x7FDD800Cu, 0xB4}}, {}, "no landing script or drop: Lua flies it and drops its box"},
};
const CustomCopy* customCopy(u32 cls) {
    for (const CustomCopy& k : kCustomCopies)
        if (k.cls == cls) return &k;
    return nullptr;
}
std::vector<std::pair<u32, u32>> s_customVts;  // the game's vtable -> our clone (this mission; level memory)

// A fog volume's own numbers (OBJVolFog, class 0x9E: thread "Add clouds to the level editor" 2026-12-10, VOL-FOG.md):
// written into its record copy before it is made. size = record +0x28/+0x2C/+0x30 (<= 0: the record's), colour R, G, B,
// A = +0x88/+0x8C/+0x90/+0x94, one byte each (-1: the record's). world.spawn fog = {...}, level.json objects "fog"
struct FogVol {
    bool on = false;
    double size[3] = {0, 0, 0};
    int rgba[4] = {-1, -1, -1, -1};
};
// "#rrggbb" -> its R, G, B (false: not a colour)
bool fogColour(const std::string& c, FogVol& f) {
    if (c.size() != 7 || c[0] != '#') return false;
    for (size_t i = 1; i < 7; i++)
        if (!std::isxdigit(u8(c[i]))) return false;
    const unsigned long v = std::strtoul(c.c_str() + 1, nullptr, 16);
    f.rgba[0] = int((v >> 16) & 0xFF), f.rgba[1] = int((v >> 8) & 0xFF), f.rgba[2] = int(v & 0xFF);
    return true;
}
struct Req {
    u32 cls = 0;
    bool hasPos = false, hasYaw = false;
    double pos[3] = {}, yaw = 0, pitch = 0, roll = 0, distance = 300;
    int from = -1;      // the level to take it from, when it has the class
    std::string model;  // the record with this model (a class with several: buildings, debris), "" any
    bool frozen = false;  // made asleep: its Update skipped (flag +0 & 0x10) until world.set_asleep(h, false)
    bool act = false;     // world.spawn act = true: the game runs it as in a mission (not held: see hold())
    int retried = 0;      // made again once after its create asked for models that weren't loaded (the model guard)
    bool free = false;    // a copy of the level's own record without its path and links (world.spawn free = true)
    bool keepId = false;  // keeps the record's script id (world.spawn keep_id = true): the AT-AT only walks with one
    bool custom = false;  // its _custom copy (world.spawn custom = true, kCustomCopies)
    std::string followPath;  // world.spawn follow_path: the spline path it rides (the editor: drop it on a path start)
    double followSpeed = 0;  // world.spawn follow_speed: its speed on it (0: its own, objects::cruiseSpeed)
    std::string skin;     // the model it wears instead of its record's (world.spawn skin / craft), "" its own
    std::string entity;   // a custom entity model it is the host of (world.spawn entity; entity_skins.h), "" none
    std::string pickupColor;  // a pickup cone's colour (pickup.cpp: "red", "green", "blue"), "" as made (red)
    bool landed = false;      // its landing pose (world.set_landed: the editor's LANDED; Lua puts the pose on)
    std::string scripts;      // its object scripts (world.set_scripts: the editor's ADD SCRIPTS), compact JSON, "" none
    FogVol fog;               // a fog volume's size and colour (class 0x9E; world.spawn fog = {...})
    int engineSfx = -1;   // its engine sound instead of the class's (world.spawn engine_sound / craft), -1 the class's
    int variant = -1;     // the Death Star turrets' size (world.spawn variant 0..2), -1 the record's
    bool ground = false;     // stood on the ground below its spot (world.spawn ground = true; heightmap levels)
    bool atPointer = false;  // where the free camera's mouse pointer meets the ground (world.spawn at_pointer = true)
    bool rayKept = false;    // the pointer's ray when world.spawn was called (a drop / paste lands where the mouse was
    double rayEye[3] = {}, rayDir[3] = {};  // then, not where it is when the spawn is made, frames later)
    int skinTicket = 0;   // the donor pack bringing the skin
    bool skinReady = false;
    bool hasRot = false;  // its turn exactly (+0x84, nine floats, scale included), written once it is made (play test Stop)
    float rot[9] = {};
    // a flight group (world.spawn class 0x87 + flock = {...}): the game's own OBJflock, made from our numbers. Its
    // members are made by its Init (FlockSpawnMembers? 7FCF0094) from a record of the member class in this level's
    // record table (+0xE0 = a record number: ours is lent a table slot while the flock is made, see spawnRecord)
    struct Flock {
        bool on = false;
        u32 craft = 0x23;     // member class (TIE fighter)
        u32 count = 3;        // +0xE4
        u32 formation = 0;    // +0xE8: 0 V, 1 trail, 2 V up, 3 rows, 4 box, 5 swarm, 6 finger four, 7 wedge
        u32 row = 0;          // +0xEC members per wing / row (0: the count)
        u32 spacing = 20;     // +0xF0 world units
        double speed = 0;     // +0xAC cruise speed (0: the record's)
        // its member template from the disc (kFlockTemplates), fetched before the flock is made
        bool tplReady = false;
        assets::RecordRef tplRef;
        std::shared_ptr<std::vector<u8>> tplBytes;
        std::shared_ptr<std::atomic<int>> tplState;  // 0 reading, 1 read, 2 failed
        std::vector<std::string> tplNeed;
        int tplTicket = 0;
    } flock;
    objects::StatsCopy stats;  // EDIT STATS changes put on it once made (the object it is made again for)
    u32 uid = 0;  // its placed-object id (0: a new one at queue; the same when it is made again: Stop, a retry)
    lua::Callback done;
    std::function<void(const Req&, u32, const std::string&)> cdone;  // C++ callers (spawnFrozen), after done
    std::string mod;
    double waited = 0;
    std::string madeModel, madeFrom;  // the model its record named and where the record came from (set at LevelObjectSpawn)
    // on its way
    bool resolved = false;
    assets::RecordRef ref;
    std::shared_ptr<std::vector<u8>> bytes;
    std::shared_ptr<std::atomic<int>> bytesState;  // 0 reading, 1 read, 2 failed
    std::vector<std::string> need;  // models a donor pack brings
    int ticket = 0;
};
std::vector<Req> s_reqs;
// the level's saved objects (level.json entries by placed id) and the ones that could not be made: SAVE writes those back
// as they were (a level start that ran out of donor packs lost 112 of 242 objects at the next SAVE, stress test 2026-12-17)
std::map<u32, nlohmann::json> s_savedRaw, s_unmade;
// Sequences (2026-12-19, dark UI plan step 6): placed objects put away (world.stash) because they belong to another
// sequence than the one shown. s_stash: while the level is edited, each one as a save writes it (SAVE keeps them in
// level.json "objects", world.unstash makes them again). s_away: the ids put away while it plays (a test, PLAY SCENE or
// a real play): only removed; unstash makes them again from s_stash, the test's layout or the level's saved entry, and
// Stop / the level's end forget them (Stop makes the layout again as it was)
std::map<u32, nlohmann::json> s_stash;
std::set<u32> s_away;
std::vector<u32> s_despawns;
// Effects a play test leaves (2026-12-06: a Hoth turret shot down in a test kept smoking after Stop): every object
// made while a test runs is noted (hle ObjectRegister); Stop removes the ones of these effect classes still alive.
// OBJhothTurret::Killed? 7FD1BE60 makes a smoke emitter (vt 7FDC9864, via 7FC82BA4) and burning particles (vt 7FDC9FD4,
// via 7FC8280C) that live on in object group 10.
constexpr gaddr::GameAddr kTestEffectVts[] = {0x7FDC9864u, 0x7FDC9FD4u};
// Stop with shots in the air (2026-12-23): about 155 laser bolts flew on over the Hoth map after a Stop and one hit an
// observation tower (10 health) just made again; the next SAVE lost it. The bolts, and the missiles, torpedoes and
// bombs (game_constants.h: homing cluster, cluster, homing concussion, concussion, homing torpedo, torpedo, bomb), go
// before the layout is made again.
constexpr gaddr::GameAddr kShotVts[] = {0x7FDC8DA0u, 0x7FDC8E10u, 0x7FDC8EB8u, 0x7FDC8F20u, 0x7FDC8FE4u, 0x7FDC904Cu, 0x7FDC9170u};
bool s_clearShots = false;
void clearShots(Ctx& c);  // (below the queues of weapon.fire / launch / shoot)
bool s_testOn = false;
std::vector<u32> s_testMade;  // objects made during the test (their vtable isn't set yet when noted)
std::vector<u32> s_testLeft;  // Stop: the effects to remove (frame, with the game's calls)
std::vector<std::pair<u32, bool>> s_freezes;  // world.set_asleep: handle, on
struct Spawned {
    u32 handle, cls;
    std::string mod, from;
    bool frozen = false;
    u32 obj = 0;  // the object (weapon.guns / set_gun take it, as camera.get_selected gives it)
    std::vector<std::string> models;  // its model and the ones its class asks for (donor packs stay while used)
    int fromLevel = -1;  // what world.spawn asked for (from, model, free, keep_id): the play test's Stop makes it again
    std::string model;
    bool free = false, keepId = false;
    std::string skin;
    int engineSfx = -1;
    bool act = false;  // world.spawn act = true (not held)
    bool custom = false;  // its _custom copy
    std::string followPath;  // the spline path it rides (spline_path.cpp; edit mode: from Play on), "" none
    double followSpeed = 0;  // its speed there, 0 = its own
    Req::Flock flock;        // a flight group's numbers and member template (made again the same at Stop)
    u32 uid = 0;             // its placed-object id: the same object through Play / Stop, PLAY SCENE / STOP and
                             // START reset (cutscene puppets name it so: cutscene.cpp). From 1 each mission, in placing order.
    bool landed = false;     // world.set_landed (2026-12-08: a shuttle placed wings folded on its platform): kept
                             // through Play / Stop and in level.json "landed"; the level editor's Lua puts the pose on
    std::string scripts;     // world.set_scripts (2026-12-09: the editor's ADD SCRIPTS, e.g. Land / take off): the
                             // object scripts it carries and their settings, compact JSON ("" none). Kept through Play /
                             // Stop and in level.json "scripts"; leveleditor\scripts run them
    FogVol fog;              // a fog volume's size and colour (class 0x9E): kept through Play / Stop and in level.json "fog"
    std::string entity;      // world.spawn entity: the custom entity model it hosts (made again with it; level.json "entity")
};
// the layout when a custom level's play test started (playBegin): Stop makes it again (playEnd)
struct Placed {
    Spawned s;
    float pos[3], rot[9];
    bool asleep;
    objects::StatsCopy stats;  // its EDIT STATS changes: Stop makes it again with them
    std::string pickupColor;   // a pickup cone's colour (2026-12-08: saved, and kept through Play / Stop)
};
std::vector<Placed> s_layout;
bool s_scene = false;  // PLAY SCENE: the layout is kept and the placed objects run, with no craft (editor.play_scene)
// placed AI craft let go for PLAY SCENE / FLY, told to engage on the next frame (frame): let go alone, a placed TIE /
// X-wing kept its idle order and never moved (Dec 5 test 2026-12-05)
std::vector<u32> s_engage;
// (placed flight groups with no path fly a circle in a play test: the default AI controller,
//  leveleditor\scripts\default_ai.lua, sets them riding a hidden circle path; 2026-12-05)
struct GunSwap {
    u32 obj;
    int index;
    u32 fire;
};
std::vector<GunSwap> s_gunSwaps;  // weapon.set_gun: applied on the game thread (frame)
std::vector<u32> s_fires;          // weapon.fire: objects whose guns fire once on the game thread (frame)
struct LaunchReq {
    u32 obj = 0;
    objects::Fires kind = objects::Fires::Proton;
    s32 damage = 0;
    double ahead = 0;
    u32 sound = 0xFFFFFFFFu;
    bool homing = false;  // ("homing": a TIE fighter's homing missile, hardpoints::launchHoming)
};
std::vector<LaunchReq> s_launches;  // weapon.launch: one torpedo / missile / bomb / ion bolt each, on the game thread
struct ShotReq {
    u32 id = 0;  // a world.spawn handle, an object or a game handle (resolved on the game thread)
    double from[3] = {}, dir[3] = {};
    int look = 1;
    s32 damage = 0;
    double speed = 0, width = 0, length = 0;
    u32 sound = 0xFFFFFFFFu;
    std::vector<u32> ignore;  // more objects (handles) its bolts pass through, as the shooter itself
};
std::vector<ShotReq> s_shots;  // weapon.shoot: one game laser bolt each, on the game thread
void clearShots(Ctx& c) {
    // (what a script asked for in the last frame of the play would leave after this one)
    s_fires.clear(), s_launches.clear(), s_shots.clear();
    int bolts = 0, shots = 0;
    boltpool::forEach([&](u32) { bolts++; });
    ::rt::control::guestCall(c, gfn::LaserBoltsClear, 0u);
    const u32 objs = pk32(gaddr::kObjectTable + 0x274), gens = pk32(gaddr::kObjectTable + 0x27C);
    if (guestPtr(objs) && gens > objs)
        for (u32 i = 0, n = std::min((gens - objs) / 4, 0x4000u); i < n; i++) {
            const u32 obj = pk32(objs + i * 4);
            if (!liveObject(obj) || std::find(std::begin(kShotVts), std::end(kShotVts), pk32(obj + 0x80)) == std::end(kShotVts)) continue;
            ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
            shots++;
        }
    logf("spawn", "play test over: %d laser bolt(s), %d missile(s) / bomb(s) in flight removed", bolts, shots);
}
std::vector<u32> s_poses;          // world.pose: AT-ATs that strike their end-of-route pose (frame)
std::vector<u32> s_propsSaid;  // surfaceHeight's props over a spot (logged once each)
struct TeamSet {
    u32 obj;
    u32 vt;    // (its vtable when asked: the object is still that one)
    u32 team;  // 1 rebel, 2 imperial, 3 neutral?
};
std::vector<TeamSet> s_teams;      // world.set_team: team changes (frame)
// setRadarHidden: the objects asked for, and every blip taken off for them (theirs and their parts') with what it was
struct RadarOff {
    u32 obj, handle;
    u32 kind = 0, team = 0;  // (its ObjectSetRadarKind? kind and its team when the blip was taken off)
};
std::vector<RadarOff> s_radarAsked, s_radarOff;
// after a side change: what its guns aim at, logged every 2 s for 10 s (Dec 5 bug 10: "changing side didn't seem to
// work"; shows whether the guns pick the new side's enemies while the AI pilot keeps flying with its old squadron)
struct TeamWatch {
    u32 obj, vt;
    double t = 0, next = 0;
};
std::vector<TeamWatch> s_teamWatch;
std::vector<Spawned> s_spawned;
// our record copies (recordAlloc; dropped when the game frees the block)
std::unordered_set<u32> s_recCopies;
// A removed level object's record goes into the game's dormant list (ObjectRemoveFromRecord? 7FD8B464 ->
// LevelRecordSetDormant? 7FC1FC1C), and the game makes the object again from it when the camera comes near. A
// world.spawn object's record is our copy, so each one we removed came back where it was (2026-12-12: an extra
// Hoth ion cannon in the ground after every FLY / Stop). Called before we remove one: record +0x3C bit 0x00200000
// makes SetDormant skip the record (as it does +2 set or +0x3C & 4).
void offDormant(u32 obj) {
    const u32 rec = guestPtr(obj) ? pk32(obj + 0xEC) : 0;
    if (s_recCopies.count(rec)) wr32(rec + 0x3C, pk32(rec + 0x3C) | 0x00200000u);
}
// asleep objects (world.set_asleep, world.spawn frozen, the editor's Frozen): kept here and the flag (+0 & 0x10) put back
// every frame, since the game may clear it (2026-12-01: an asleep TIE bomber kept firing). vt: the object's
// vtable when it went to sleep (another vtable there: the object is gone and the memory reused).
struct Asleep {
    u32 obj, vt;
    bool told = false;  // logged that the game cleared its flag
};
std::vector<Asleep> s_asleep;
// Tumbling space debris and asteroids (OBJspaceDebris+::Update 7FD05304 turns +0x128 / +0x12C by the rates +0x130 /
// +0x134 into its matrix every frame it is awake): their angles as made, so a real play's start can turn them back
// (restartTumbles)
struct Tumble {
    u32 obj, vt;
    float a, b;
};
std::vector<Tumble> s_tumbles;
constexpr gaddr::GameAddr kSpaceDebrisUpdate{0x7FD05304u};
std::vector<Asleep> s_hidden;  // setHidden (cutscene HIDE events): not drawn; vt as above
std::vector<Asleep> s_noDraw;  // setDrawSkipped (a custom model skin over it, weapon_models.h): not drawn, sounds kept
std::vector<Asleep> s_muted;  // setMuted (a skin's host with Quiet: its own sounds): silent, nothing else
std::vector<Asleep> s_unpowered;  // setPowered(false) (world.set_power): silent, no engine glows; vt as above
// pinned objects (world.pin): awake (updated and animating), but put back on their spot every frame, and their guns
// hold fire (AiGunFire only: AI fighters' own lasers still fire, 2026-12-02). The Hangar pins its walkers and
// capital ships so they keep animating. y = false leaves the height to the object (walkers follow the ground).
struct Pinned {
    u32 obj, vt;
    float pos[3];
    float rot[9];  // its turn, unscaled
    bool keepY = true, keepRot = true;
    float scale = 1.f;  // world.scale: drawn this size (its rotation's rows x scale; looks only)
    bool fire = false;  // world.pin fire = true: its AI guns fire as in a mission (the default AI's standing walkers)
};
std::vector<Pinned> s_pinned;

// ---- held objects (2026-12-03: an object does nothing until a Lua script gives it something to do) ----------
// Everything world.spawn makes is held unless act = true: pinned to its spot and turn (world.pin), its AI guns and
// its AI lasers silent (hle AiGunFire, hle AiLaserBoltFire), a turret aiming nowhere at its level rest angles
// (turret.cpp). weapon.fire / world.turret / world.set_position / world.turn work on held objects; world.set_held(h, false)
// lets the game run it as in a mission.
struct Held {
    u32 obj, vt;
    bool ownPin = true;  // the pin is the hold's own; false: a mod pinned it (world.pin: the Hangar), it stays when let go
};
std::vector<Held> s_held;
int s_onPurpose = 0;  // > 0: weapon.fire / weapon.auto shots, which held objects (and world.set_weapons_on) let through
struct OnPurpose {
    OnPurpose() { s_onPurpose++; }
    ~OnPurpose() { s_onPurpose--; }
};
std::vector<std::pair<u32, bool>> s_holds;  // world.set_held: handle, on (frame)
std::vector<u32> s_updateOnce;               // updateOnce (frame)
// world.set_puppet (any object, level objects too): the game's cutscene flag (+0 & 0x20, ObjectSetCutsceneFlag 7FC0D7B8)
// makes ObjectListUpdate run its CutsceneUpdate (vt +0x10) instead of its AI Update, as the original scenes bind their
// actors (SceneActorsBind 7FD54DF4, API\research\cutscenes\ORIGINAL-CUTSCENES.md). Set / cleared on the game thread
// (frame); every puppet is let go at a cutscene's end (releasePuppets) and the mission's.
struct Puppet {
    u32 obj, vt;
    double scale = 1;  // world.scale: how big it is drawn while it is a puppet
};
std::vector<Puppet> s_puppets;
std::vector<std::pair<u32, bool>> s_puppetReqs;  // object, on (frame)
u32 s_nextUid = 0;  // the last placed-object id given (Req::uid)

// the game's code at a guest address (an object's vtable slot)
u32 s_callAddr = 0;
void callAddr(Ctx& c) { dispatch(c, s_callAddr); }


double s_pruneTimer = 0;
}  // namespace

// ---- moved objects: the game's own copies of their place follow (thread "Fix editor objects that won't move",
// 2026-12-03). Only an object's own moving update tells the game it moved; asleep / held objects don't run it, so after
// the editor (G / R / S), a spline path or Lua (world.set_position / turn / scale) moved one:
// 1. static props draw from a copy of their pose made once (MtxScaledCopy? of +0x84 at create): the OBJsimpleAI family
//    (bespin balloons / engines / bridge / gas container / power generator, Maw shield gate projectors, academy and Death
//    Star buildings, Hoth crates / generator / ion cannon, Yavin temple door, ...) at +0x10C, OBJsimple / dsObstacle
//    (Yavin temple, Bespin gas platform, parked crafts 0x0B-0x17, Hoth indestructibles) at +0xE4. Their moving update
//    (vt +0x10: 7FCE9978 / 7FCE95E0, or a class's own that calls it) rebuilds it; static props never run it, so the model
//    stayed put while the selection box (+0xA8) and effects made from +0xA8 (balloon engine fire) moved. A class with
//    its own vt +0x10 is known by its draw too (vt +0x14): every one drawn by the OBJsimpleAI draw 7FCE99F8 reads +0x10C
//    (2026-12-17: class 0x59 "Building Under Gun base", the OBJacademy family, vt 0x7FDD10FC, vt +0x10 7FCFF5E0, would
//    select but not move or turn).
// 2. the collision tree entry (+0xF4; dsObstacle family +0x114; entry +0xC = the object) and the model's world bound
//    sphere (instance +0x1B8 / +0x1C4, valid flag +0x211: ModelInstBoundSphere? 7FC12734) stay at the old spot; the
//    model is culled by that sphere, so a moved asleep object (a path rider, a placed Imperial gas ship) vanished
//    whenever its old spot was off screen. ObjectSpatialUpdate 7FCA7684 moves the entry and clears +0x211.
// Done at the draw (hle ObjectListDraw), for every object world.spawn made or something moved (repin), when its pose
// (+0x84 rotation, +0xA8 place, +0xC4 scale) changed since the last draw.
struct DrawCopy {
    gaddr::GameAddr fn;  // the class's moving update (vt +0x10) or its draw (vt +0x14)
    u32 slot;            // which: 0x10 or 0x14
    u32 mtx;             // where its draw reads its pose
};
const DrawCopy kDrawCopies[] = {{0x7FCE9978u, 0x10, 0x10Cu}, {0x7FD00024u, 0x10, 0x10Cu}, {0x7FD0045Cu, 0x10, 0x10Cu},
                                {0x7FD01940u, 0x10, 0x10Cu}, {0x7FCE95E0u, 0x10, 0xE4u},  {0x7FD0EBECu, 0x10, 0xE4u},
                                {0x7FCE99F8u, 0x14, 0x10Cu}};
struct Watched {
    u32 obj, vt;
    u32 pose[13];  // +0x84 .. +0xC4 as last seen, 0 = never
    bool seen = false;
};
std::vector<Watched> s_watched;
void watchPose(u32 obj) {
    if (!guestPtr(obj) || std::any_of(s_watched.begin(), s_watched.end(), [&](const Watched& w) { return w.obj == obj; })) return;
    s_watched.push_back({obj, pk32(obj + 0x80), {}, false});
}
// the game's copies of where obj is: its draw pose, its collision entry, its model's bound sphere
void poseFollow(Ctx& c, u32 obj) {
    const u32 vt = pk32(obj + 0x80);
    for (const DrawCopy& d : kDrawCopies)
        if (guestPtr(vt) && d.fn == pk32(vt + d.slot)) {  // MtxScaledCopy? 7FC0A8B4: row r = rotation column r x scale (+0xC4), then place r
            const double s = pkf(obj + 0xC4);
            for (u32 r = 0; r < 3; r++) {
                for (u32 k = 0; k < 3; k++) wrf(obj + d.mtx + 16 * r + 4 * k, pkf(obj + 0x84 + 4 * (3 * k + r)) * s);
                wrf(obj + d.mtx + 16 * r + 12, pkf(obj + 0xA8 + 4 * r));
            }
            break;
        }
    for (const u32 off : {0xF4u, 0x114u}) {
        const u32 e = pk32(obj + off);
        if (guestPtr(e) && pk32(e + 0xC) == obj) {
            ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, obj, e);  // (clears the bound sphere's valid flag too: 7FC12B20)
            return;
        }
    }
    // no collision entry: the model's bound sphere is worked out again at least
    constexpr gaddr::GameAddr kModelInsts{0x7FDE9AD0u};
    const u32 h = pk32(obj + 0xC8), serials = pk32(kModelInsts + 0x3428), ptrs = pk32(kModelInsts + 0x3424), idx = (h & 0xFFFu) * 4u;
    if (h && guestPtr(serials) && guestPtr(ptrs) && pk32(serials + idx) == (h >> 12))
        if (const u32 inst = pk32(ptrs + idx); guestPtr(inst)) wr8(inst + 0x211, 0);
}
void followPoses(Ctx& c) {
    // only living ones: a shot-down object stays in s_spawned, and watched again (unseen) its freed collision entry
    // went back into the tree (ObjectSpatialUpdate), which the next sweep read (FATAL in CollisionNodeSweep?
    // 2026-12-05: a placed transport / blockade runner shot down while flying). Its handle (+0x14) no longer gives it.
    {
        for (const Spawned& sp : s_spawned)
            if (guestPtr(sp.obj) && ::rt::control::guestCall(c, gfn::HandleToObject, sp.handle) == sp.obj) watchPose(sp.obj);
        std::erase_if(s_watched, [&](const Watched& w) {
            return !guestPtr(w.obj) || pk32(w.obj + 0x80) != w.vt || (pk32(w.obj) & 2u) ||
                   ::rt::control::guestCall(c, gfn::HandleToObject, pk32(w.obj + 0x14)) != w.obj;
        });
    }
    for (Watched& w : s_watched) {
        u32 now[13];
        for (u32 i = 0; i < 13; i++) now[i] = pk32(w.obj + 0x84 + 4 * i);
        if (w.seen && std::equal(now, now + 13, w.pose)) continue;
        std::copy(now, now + 13, w.pose);
        w.seen = true;
        poseFollow(c, w.obj);
    }
}

void setPinned(u32 obj, bool on, bool keepY, bool keepRot, bool fire = false) {
    if (!guestPtr(obj)) return;
    float scale = 1.f;
    for (const Pinned& z : s_pinned)
        if (z.obj == obj) scale = z.scale;
    std::erase_if(s_pinned, [&](const Pinned& z) { return z.obj == obj; });
    if (!on) {
        logf("spawn", "object %08X unpinned", obj);
        return;
    }
    Pinned z{obj, pk32(obj + 0x80), {}, {}, keepY, keepRot, scale, fire};
    for (int i = 0; i < 3; i++) z.pos[i] = float(pkf(obj + 0xA8 + 4 * u32(i)));
    for (int i = 0; i < 9; i++) z.rot[i] = float(pkf(obj + 0x84 + 4 * u32(i)) / scale);
    s_pinned.push_back(z);
    logf("spawn", "object %08X (vt %08X) pinned at %.1f %.1f %.1f%s%s%s", obj, z.vt, z.pos[0], z.pos[1], z.pos[2],
         keepY ? "" : " (height free)", keepRot ? "" : " (turning free)", fire ? " (guns fire)" : "");
}
bool pinned(u32 obj) {
    return obj && std::any_of(s_pinned.begin(), s_pinned.end(), [&](const Pinned& z) { return z.obj == obj; });
}
// pinned and its AI guns hold fire (world.pin without fire = true)
bool pinnedSilent(u32 obj) {
    return obj && std::any_of(s_pinned.begin(), s_pinned.end(), [&](const Pinned& z) { return z.obj == obj && !z.fire; });
}
// a pinned object's spot and turn = where it is now (the free camera moved / turned / scaled it)
void repin(u32 obj) {
    watchPose(obj);  // (the game's caches follow it: poseFollow)
    for (Pinned& z : s_pinned)
        if (z.obj == obj) {
            for (int i = 0; i < 3; i++) z.pos[i] = float(pkf(obj + 0xA8 + 4 * u32(i)));
            for (int i = 0; i < 9; i++) z.rot[i] = float(pkf(obj + 0x84 + 4 * u32(i)) / z.scale);
        }
}
// moves a pinned object's spot (world.set_position on a pinned object)
void movePin(u32 obj, const double* xyz) {
    for (Pinned& z : s_pinned)
        if (z.obj == obj)
            for (int i = 0; i < 3; i++)
                if (std::isfinite(xyz[i])) z.pos[i] = float(xyz[i]);
}
// turns an object (world.turn): rows of +0x84 are right, up, nose (+0x9C, as player.position). Yaw turns every row
// round the world's up (the heading, atan2(nose x, nose z), grows by yaw); pitch then tips the nose towards its own up.
// Rotations only, so the matrix keeps its handedness; re-orthonormalised so many small turns don't drift. A pinned
// object is pinned at the new turn.
void turnObject(u32 obj, double yaw, double pitch) {
    double m[9];
    for (int i = 0; i < 9; i++) m[i] = pkf(obj + 0x84 + 4 * u32(i));
    const double cy = std::cos(yaw * kDeg), sy = std::sin(yaw * kDeg);
    for (int r = 0; r < 3; r++) {
        const double x = m[3 * r], z = m[3 * r + 2];
        m[3 * r] = x * cy + z * sy, m[3 * r + 2] = -x * sy + z * cy;
    }
    const double cp = std::cos(pitch * kDeg), sp = std::sin(pitch * kDeg);
    for (int i = 0; i < 3; i++) {
        const double f = m[6 + i], u = m[3 + i];
        m[6 + i] = f * cp + u * sp, m[3 + i] = u * cp - f * sp;
    }
    auto dot = [&](int a, int b) { return m[3 * a] * m[3 * b] + m[3 * a + 1] * m[3 * b + 1] + m[3 * a + 2] * m[3 * b + 2]; };
    auto norm = [&](int a) {
        const double l = std::sqrt(dot(a, a));
        if (l > 1e-6) for (int i = 0; i < 3; i++) m[3 * a + i] /= l;
    };
    auto sub = [&](int a, int b) {  // a -= (a.b) b
        const double d = dot(a, b);
        for (int i = 0; i < 3; i++) m[3 * a + i] -= d * m[3 * b + i];
    };
    norm(2), sub(1, 2), norm(1), sub(0, 2), sub(0, 1), norm(0);
    float scale = 1.f;
    for (Pinned& z : s_pinned)
        if (z.obj == obj) {
            scale = z.scale;
            for (int i = 0; i < 9; i++) z.rot[i] = float(m[i]);
        }
    for (int i = 0; i < 9; i++) wrf(obj + 0x84 + 4 * u32(i), float(m[i] * scale));
}
// world.set_rotation (API 2.5): the rows right / up / nose (+0x84 / +0x90 / +0x9C) made square, at the size it is
// drawn at (a pinned object: its pin's scale and turn too; else the rows' own length)
void setRotation(u32 obj, double m[9]) {
    auto dot = [&](int a, int b) { return m[3 * a] * m[3 * b] + m[3 * a + 1] * m[3 * b + 1] + m[3 * a + 2] * m[3 * b + 2]; };
    auto norm = [&](int a) {
        const double l = std::sqrt(dot(a, a));
        if (l > 1e-6) for (int i = 0; i < 3; i++) m[3 * a + i] /= l;
    };
    auto sub = [&](int a, int b) {  // a -= (a.b) b
        const double d = dot(a, b);
        for (int i = 0; i < 3; i++) m[3 * a + i] -= d * m[3 * b + i];
    };
    norm(2), sub(1, 2), norm(1), sub(0, 2), sub(0, 1), norm(0);
    double scale = std::sqrt(pkf(obj + 0x84) * pkf(obj + 0x84) + pkf(obj + 0x88) * pkf(obj + 0x88) + pkf(obj + 0x8C) * pkf(obj + 0x8C));
    if (!(scale > 0.01 && scale < 100)) scale = 1;
    for (Pinned& z : s_pinned)
        if (z.obj == obj) {
            scale = z.scale;
            for (int i = 0; i < 9; i++) z.rot[i] = float(m[i]);
        }
    for (int i = 0; i < 9; i++) wrf(obj + 0x84 + 4 * u32(i), float(m[i] * scale));
}
// world.explode / world.remove (API 2.5): handles, done in frame() on the game thread
struct EndReq { u32 handle; bool remove; };
std::vector<EndReq> s_ends;
Ctx* s_luaCtx = nullptr;  // (lua_update.cpp frame: the game thread's registers while Lua runs: terrain.get_height)
// ---- any object (world.set_puppet, world.set_position / world.turn on level objects) ----------------------------------
// handle -> object, read from the game's tables the way ObjectFromHandle? 7FC0DC60 does (as wingman_cmd.cpp): a handle
// is generation << 16 | slot; the object table 0x7FDE9840 (+0x284 u16 generation per slot, +0x280 8-byte slots, +4 =
// object index | its generation << 14, +0x274 objects, +0x27C u16 generation per object). 0: gone / not a handle.
u32 objectFromHandle(u32 h) {
    constexpr gaddr::GameAddr kObjTable{0x7FDE9840u};
    const u32 slot = h & 0xFFFFu;
    if (h == 0xFFFFFFFFu || slot == 0xFFFFu) return 0;
    const u32 gens = pk32(kObjTable + 0x284), slots = pk32(kObjTable + 0x280);
    const u32 objs = pk32(kObjTable + 0x274), objGens = pk32(kObjTable + 0x27C);
    if (!guestPtr(gens) || !guestPtr(slots) || !guestPtr(objs) || !guestPtr(objGens)) return 0;
    const auto pk16 = [](u32 a) { return (pk32(a & ~3u) >> ((a & 2u) ? 0 : 16)) & 0xFFFFu; };
    if ((h >> 16) != pk16(gens + slot * 2)) return 0;
    const u32 w = pk32(slots + slot * 8 + 4);
    const u32 index = w & 0x3FFFu;
    const u32 obj = pk32(objs + index * 4);
    if (!guestPtr(obj) || (w >> 14) != pk16(objGens + index * 2)) return 0;
    return obj;
}
bool liveObject(u32 obj) {
    return guestPtr(obj) && guestPtr(pk32(obj + 0x80)) && !(pk32(obj) & 2u) && objectFromHandle(pk32(obj + 0x14)) == obj;
}
// (hle_HeapFree, game thread) see world_spawn.h. Entries are marked (obj 0), not erased: a loop over a list may be
// running when the game frees a block (its own guest calls), and every list already drops entries whose object isn't
// a guest pointer. Blocks too small to be an object (+0x80 vtable) are skipped quickly.
void blockFreed(u32 block) {
    if (!guestPtr(block)) return;
    s_recCopies.erase(block);
    const u32 cellSize = pk32(block - 0x20 + 8);  // (the heap cell's header {prev, next, size}, size with the header)
    if (cellSize < 0x20 + 0x84 || cellSize > 0x01000000u) return;
    const u32 lo = block, hi = block - 0x20 + cellSize;
    const auto in = [&](u32 obj) { return obj >= lo && obj < hi; };
    std::string what;
    const auto note = [&](const char* name) {
        if (what.find(name) == std::string::npos) what += what.empty() ? name : std::string(", ") + name;
    };
    for (Spawned& sp : s_spawned)
        if (in(sp.obj)) {  // (a shot-down spawn stays listed until the prune: only a path ride is news)
            sp.obj = 0;
            if (!sp.followPath.empty()) note("riding a path");
        }
    for (Pinned& z : s_pinned)
        if (in(z.obj)) z.obj = 0, note("pinned");
    for (Held& z : s_held)
        if (in(z.obj)) z.obj = 0, note("held");
    for (Asleep& z : s_asleep)
        if (in(z.obj)) z.obj = 0, note("asleep");
    for (Asleep& z : s_hidden)
        if (in(z.obj)) z.obj = 0, note("hidden");
    for (Asleep& z : s_noDraw)
        if (in(z.obj)) z.obj = 0;
    for (Asleep& z : s_muted)
        if (in(z.obj)) z.obj = 0;
    for (Asleep& z : s_unpowered)
        if (in(z.obj)) z.obj = 0, note("powered down");
    for (Watched& w : s_watched)
        if (in(w.obj)) w.obj = 0, note("pose watched");
    for (Puppet& z : s_puppets)
        if (in(z.obj)) z.obj = 0, note("puppet");
    for (Tumble& t : s_tumbles)
        if (in(t.obj)) t.obj = 0;
    for (TeamSet& t : s_teams)
        if (in(t.obj)) t.obj = 0;
    for (std::vector<RadarOff>* v : {&s_radarAsked, &s_radarOff})
        for (RadarOff& r : *v)
            if (in(r.obj)) r.obj = 0;
    for (TeamWatch& t : s_teamWatch)
        if (in(t.obj)) t.obj = 0;
    for (std::vector<u32>* v : {&s_engage, &s_fires, &s_poses, &s_updateOnce})
        for (u32& obj : *v)
            if (in(obj)) obj = 0;
    for (LaunchReq& l : s_launches)
        if (in(l.obj)) l.obj = 0;
    for (auto& pr : s_puppetReqs)
        if (in(pr.first)) pr.first = 0;
    if (groupctl::objectFreed(lo, hi)) note("moved by a flight group");
    if (!what.empty()) {
        static int s_said = 0;  // (a busy battle: the first 200, then quiet)
        if (s_said < 200 && ++s_said)
            logf("spawn", "object %08X (vt %08X) freed while still %s: dropped (its memory was being written after it died)",
                 block, pk32(block + 0x80), what.c_str());
    }
}
// (hle_game.cpp hleAfterLoad, game thread) see world_spawn.h. As blockFreed: marked (obj 0), not erased.
void stateLoaded() {
    int n = 0;
    const auto gone = [&](u32& obj) {
        if (obj && !liveObject(obj)) obj = 0, n++;
    };
    for (Spawned& sp : s_spawned) gone(sp.obj);
    for (Pinned& z : s_pinned) gone(z.obj);
    for (Held& z : s_held) gone(z.obj);
    for (Asleep& z : s_asleep) gone(z.obj);
    for (Asleep& z : s_hidden) gone(z.obj);
    for (Asleep& z : s_noDraw) gone(z.obj);
    for (Asleep& z : s_muted) gone(z.obj);
    for (Asleep& z : s_unpowered) gone(z.obj);
    for (Watched& w : s_watched) gone(w.obj);
    for (Puppet& z : s_puppets) gone(z.obj);
    for (Tumble& t : s_tumbles) gone(t.obj);
    for (TeamSet& t : s_teams) gone(t.obj);
    for (std::vector<RadarOff>* v : {&s_radarAsked, &s_radarOff})
        for (RadarOff& r : *v) gone(r.obj);
    for (TeamWatch& t : s_teamWatch) gone(t.obj);
    for (std::vector<u32>* v : {&s_engage, &s_fires, &s_poses, &s_updateOnce})
        for (u32& obj : *v) gone(obj);
    for (LaunchReq& l : s_launches) gone(l.obj);
    for (auto& pr : s_puppetReqs) gone(pr.first);
    n += groupctl::objectFreed(0, 0xFFFFFFFFu);  // (flight groups' held / paced objects: all let go, they take them again)
    logf("spawn", "save state loaded: %d list entries let go (objects that are not in the loaded game)", n);
}
// a live object from a world.spawn handle, any game handle (world.pick / world.info / trigger zones) or its address
// (camera.get_selected); 0 none
u32 anyObject(double hd) {
    if (!std::isfinite(hd) || hd < 0 || hd > 4294967295.0) return 0;
    const u32 v = u32(int64_t(hd));
    u32 obj = 0;
    for (const Spawned& s : s_spawned)
        if (s.handle == v || s.obj == v) obj = s.obj;
    if (!obj) obj = objectFromHandle(v);
    if (!obj && guestPtr(v) && guestPtr(pk32(v + 0x80)) && objectFromHandle(pk32(v + 0x14)) == v) obj = v;
    return guestPtr(obj) && guestPtr(pk32(obj + 0x80)) && !(pk32(obj) & 2u) ? obj : 0;
}
bool puppet(u32 obj) {
    return std::any_of(s_puppets.begin(), s_puppets.end(), [&](const Puppet& p) { return p.obj == obj; });
}
// an object's rotation rows (+0x84), each made `size` long: how big it is drawn
void sizeRows(u32 obj, double size) {
    for (u32 r = 0; r < 3; r++) {
        const u32 row = obj + 0x84 + 12 * r;
        const double x = pkf(row), y = pkf(row + 4), z = pkf(row + 8), len = std::sqrt(x * x + y * y + z * z);
        if (!std::isfinite(len) || len < 1e-6) continue;
        wrf(row, x / len * size), wrf(row + 4, y / len * size), wrf(row + 8, z / len * size);
    }
}
// draws a cutscene's puppet at `scale` times its size (world.scale; 2026-12-22: a lone fighter is a flight group's
// member in a play test, not in s_spawned and never pinned). setPose keeps it as the scene flies it; it goes back to
// its own size when it is let go. false: not a puppet.
bool scalePuppet(u32 obj, double scale) {
    for (Puppet& p : s_puppets)
        if (p.obj == obj) {
            p.scale = scale;
            sizeRows(obj, scale);
            logf("spawn", "object %08X (puppet) drawn at x%.3f", obj, scale);
            return true;
        }
    return false;
}
double puppetScale(u32 obj) {  // (1: not a puppet, or its own size)
    for (const Puppet& p : s_puppets)
        if (p.obj == obj) return p.scale;
    return 1;
}
// sets / clears the cutscene flag and tells the object (vt +0x44 OnScene?, as SceneActorsBind / SceneActorsRelease:
// (obj, 1, 1, class, id) bound, (obj, 0, 0) let go; most classes just return, AI craft tell their brain). Game thread.
void setPuppet(Ctx& c, u32 obj, bool on) {
    const u32 vt = pk32(obj + 0x80);
    const u32 onScene = guestPtr(vt) ? pk32(vt + 0x44) : 0;
    if (on == puppet(obj) || !guestPtr(onScene)) return;
    if (on && vt == kFlockVtable) {
        // (a flight group's own object has no model: with the cutscene flag ObjectListUpdate ran its CutsceneUpdate?,
        //  which draws a model, FATAL read of FFC00000 in ModelPoseEvaluate?, 2026-12-07 PLAY THIS with a TIE;
        //  its members are the ones to hold)
        logf("spawn", "object %08X is a flight group (no model): not made a puppet", obj);
        return;
    }
    const u32 f = pk32(obj);
    wr32(obj, on ? (f | 0x20u) : (f & ~0x20u));  // (ObjectSetCutsceneFlag 7FC0D7B8 does just this)
    {
        s_callAddr = onScene;
        if (on) ::rt::control::guestCall(c, callAddr, {obj, 1u, 1u, u32(track::objectClass(obj)), 0xFFFFFFFFu});
        else ::rt::control::guestCall(c, callAddr, {obj, 0u, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu});
    }
    if (!on && puppetScale(obj) != 1) sizeRows(obj, 1);
    if (on) s_puppets.push_back({obj, vt});
    else std::erase_if(s_puppets, [&](const Puppet& p) { return p.obj == obj; });
    watchPose(obj);  // (its draw pose, collision entry and bound sphere follow where Lua puts it)
    logf("spawn", "object %08X (vt %08X, class %02X) %s", obj, vt, track::objectClass(obj), on ? "is a puppet (cutscene flag 0x20)" : "let go (puppet)");
}
void keepPuppets(Ctx& c) {
    std::erase_if(s_puppets, [](const Puppet& p) { return !guestPtr(p.obj) || pk32(p.obj + 0x80) != p.vt || (pk32(p.obj) & 2u); });
    if (s_puppetReqs.empty()) return;
    std::vector<std::pair<u32, bool>> d;
    d.swap(s_puppetReqs);
    for (const auto& [obj, on] : d)
        if (guestPtr(obj) && guestPtr(pk32(obj + 0x80)) && !(pk32(obj) & 2u)) setPuppet(c, obj, on);
}

// draws a pinned object at `scale` times its size (world.scale; as the editor's S: the rotation's rows scaled, looks
// only: its collision and bound sphere keep their size). false: not pinned.
bool scalePinned(u32 obj, double scale) {
    for (Pinned& z : s_pinned)
        if (z.obj == obj) {
            if (!z.keepRot)  // (turning free: its turn now, without the old scale)
                for (int i = 0; i < 9; i++) z.rot[i] = float(pkf(obj + 0x84 + 4 * u32(i)) / z.scale);
            z.scale = float(scale);
            for (int i = 0; i < 9; i++) wrf(obj + 0x84 + 4 * u32(i), z.rot[i] * z.scale);
            logf("spawn", "object %08X drawn at x%.3f", obj, scale);
            return true;
        }
    return false;
}
void keepPinned() {
    std::erase_if(s_held, [](const Held& z) { return !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt || (pk32(z.obj) & 2u); });
    std::erase_if(s_pinned, [](const Pinned& z) { return !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt || (pk32(z.obj) & 2u); });
    for (Pinned& z : s_pinned) {
        // driven (control.take: the editor's DRIVE in a play test, 2026-12-06: it walked on the spot): the pin
        // follows it instead, so it stays where it was left when control lets go
        if (control::holdsFire(z.obj)) {
            for (int i = 0; i < 3; i++) z.pos[i] = float(pkf(z.obj + 0xA8 + 4 * u32(i)));
            for (int i = 0; i < 9; i++) z.rot[i] = float(pkf(z.obj + 0x84 + 4 * u32(i)) / z.scale);
            continue;
        }
        wrf(z.obj + 0xA8, z.pos[0]);
        if (z.keepY) wrf(z.obj + 0xAC, z.pos[1]);
        wrf(z.obj + 0xB0, z.pos[2]);
        if (z.keepRot)
            for (int i = 0; i < 9; i++) wrf(z.obj + 0x84 + 4 * u32(i), z.rot[i] * z.scale);
    }
}

// held (see Held): pinned where it is, guns and lasers silent. A gun turret's own update runs once now (turret.cpp
// gives a held turret level rest angles and no target), so a frozen one doesn't show its model's rest pose (most
// point down) until it wakes.
bool held(u32 obj) {
    return obj && std::any_of(s_held.begin(), s_held.end(), [&](const Held& z) { return z.obj == obj; });
}
// the held object whose handle (+0x14: AiLaserBoltFire's owner r6) this is, 0 none
u32 heldByHandle(u32 handle) {
    for (const Held& z : s_held)
        if (guestPtr(z.obj) && pk32(z.obj + 0x80) == z.vt && pk32(z.obj + 0x14) == handle) return z.obj;
    return 0;
}
void letGo(u32 obj) {
    if (!held(obj)) return;
    const bool ownPin = std::any_of(s_held.begin(), s_held.end(), [&](const Held& z) { return z.obj == obj && z.ownPin; });
    std::erase_if(s_held, [&](const Held& z) { return z.obj == obj; });
    if (ownPin) setPinned(obj, false, true, true);  // (a mod's own pin stays: the Hangar's AT-PT walks on the spot)
    for (Spawned& sp : s_spawned)
        if (sp.obj == obj) sp.act = true;
    logf("spawn", "object %08X let go: the game runs it", obj);
}
void hold(Ctx& c, u32 obj, u32 cls) {
    if (!guestPtr(obj) || held(obj)) return;
    const bool modPin = pinned(obj);  // (a mod's pin, its y / rotation choice, stays as it is)
    s_held.push_back({obj, pk32(obj + 0x80), !modPin});
    if (!modPin) setPinned(obj, true, true, true);
    for (Spawned& sp : s_spawned)
        if (sp.obj == obj) sp.act = false;
    const u32 vt = pk32(obj + 0x80);
    const u32 update = guestPtr(vt) ? pk32(vt + 0x0C) : 0;
    if (objects::classGroup(cls) == "gunturret" && guestPtr(update)) {
        s_callAddr = update;
        ::rt::control::guestCall(c, callAddr, obj);
        keepPinned();
        logf("spawn", "held turret %08X posed (its update %08X once)", obj, update);
    }
}

void setAsleep(u32 obj, bool on) {
    if (!guestPtr(obj)) return;
    std::erase_if(s_asleep, [&](const Asleep& z) { return z.obj == obj; });
    const u32 f = pk32(obj);
    wr32(obj, on ? (f | 0x10u) : (f & ~0x10u));
    if (on) s_asleep.push_back({obj, pk32(obj + 0x80)});
    logf("spawn", "object %08X (vt %08X) %s", obj, pk32(obj + 0x80), on ? "asleep" : "awake");
}
void restartTumbles() {
    int n = 0;
    for (const Tumble& t : s_tumbles)
        if (guestPtr(t.obj) && pk32(t.obj + 0x80) == t.vt && !(pk32(t.obj) & 2u))
            wrf(t.obj + 0x128, t.a), wrf(t.obj + 0x12C, t.b), n++;
    if (n) logf("spawn", "%d tumbling debris object(s) turned back to how they were made", n);
}
bool asleep(u32 obj) {
    return obj && std::any_of(s_asleep.begin(), s_asleep.end(), [&](const Asleep& z) { return z.obj == obj; });
}
std::vector<u32> asleepObjects() {
    std::vector<u32> out;
    for (const Asleep& z : s_asleep)
        if (guestPtr(z.obj) && pk32(z.obj + 0x80) == z.vt) out.push_back(z.obj);
    return out;
}
void setHidden(u32 obj, bool on) {
    if (!guestPtr(obj)) return;
    std::erase_if(s_hidden, [&](const Asleep& z) { return z.obj == obj || !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt; });
    if (on) s_hidden.push_back({obj, pk32(obj + 0x80)});
}
bool hidden(u32 obj) {
    return obj && std::any_of(s_hidden.begin(), s_hidden.end(), [&](const Asleep& z) { return z.obj == obj; });
}
void setDrawSkipped(u32 obj, bool on) {
    std::erase_if(s_noDraw, [&](const Asleep& z) { return z.obj == obj || !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt; });
    if (on && guestPtr(obj)) s_noDraw.push_back({obj, pk32(obj + 0x80)});
}
bool drawSkipped(u32 obj) {
    return obj && std::any_of(s_noDraw.begin(), s_noDraw.end(), [&](const Asleep& z) { return z.obj == obj && pk32(obj + 0x80) == z.vt; });
}
void setMuted(u32 obj, bool on) {
    std::erase_if(s_muted, [&](const Asleep& z) { return z.obj == obj || !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt; });
    if (on && guestPtr(obj)) s_muted.push_back({obj, pk32(obj + 0x80)});
}
void setPowered(u32 obj, bool on) {
    if (!guestPtr(obj)) return;
    std::erase_if(s_unpowered, [&](const Asleep& z) { return z.obj == obj || !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt; });
    if (!on) s_unpowered.push_back({obj, pk32(obj + 0x80)});
}
bool unpowered(u32 obj) {
    return obj && std::any_of(s_unpowered.begin(), s_unpowered.end(),
                              [&](const Asleep& z) { return z.obj == obj && pk32(obj + 0x80) == z.vt; });
}
// The blockade runner (OBJblockadeRunner, class 0x66) is three objects: the ship and its two slave guns
// (OBJblockadeRunnerSlaveGun, handles at +0x454 / +0x458, -1 none). Its Update (7FD08294) copies its matrix and place
// (+0x84, 0x44 bytes) onto each gun every frame and runs them (7FD08584); its Destroy leaves them. So the guns go with
// it (despawn, destroy, death), follow it while it sleeps (the editor places it frozen: its Update doesn't run), and aren't
// picked on their own (2026-12-05: a placed runner took 3 destroys, and its box moved without the ship).
namespace {
constexpr gaddr::GameAddr kRunnerVt{0x7FDD3CACu}, kRunnerGunVt{0x7FDD3BDCu};
std::vector<u32> runnerGuns(Ctx& c, u32 obj) {
    std::vector<u32> v;
    if (!guestPtr(obj) || pk32(obj + 0x80) != kRunnerVt) return v;
    for (u32 i = 0; i < 2; i++)
        if (const u32 h = pk32(obj + 0x454 + 4 * i); h != 0xFFFFFFFFu)
            if (const u32 gun = ::rt::control::guestCall(c, gfn::HandleToObject, h); guestPtr(gun) && pk32(gun + 0x80) == kRunnerGunVt) v.push_back(gun);
    return v;
}
// the guns of each world.spawn runner (by the runner's handle), so they go when it dies however it dies: shot down,
// they stayed with a dangling model and closed the game about a second later in the player craft's glow sweep
// (FATAL read of 00000079 in WObject+::GetBoundSphere 7FC0E194 < CollisionSweep < GlowFxDraw, 2026-12-05)
std::vector<std::pair<u32, std::array<u32, 2>>> s_runnerGuns;
void keepRunnerGuns(Ctx& c) {
    bool any = !s_runnerGuns.empty();
    for (const Spawned& sp : s_spawned) any = any || sp.cls == 0x66;
    if (!any) return;
    for (size_t i = s_runnerGuns.size(); i-- > 0;) {  // dead (or gone) runners: their guns go too
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, s_runnerGuns[i].first);
        if (guestPtr(obj) && pk32(obj + 0x80) == kRunnerVt) continue;
        for (const u32 h : s_runnerGuns[i].second)
            if (h != 0xFFFFFFFFu) s_despawns.push_back(h);
        logf("spawn", "blockade runner %08X gone: its guns removed", s_runnerGuns[i].first);
        s_runnerGuns.erase(s_runnerGuns.begin() + std::ptrdiff_t(i));
    }
    for (const Spawned& sp : s_spawned) {
        if (sp.cls != 0x66 || !guestPtr(sp.obj) || pk32(sp.obj + 0x80) != kRunnerVt) continue;
        if (::rt::control::guestCall(c, gfn::HandleToObject, sp.handle) != sp.obj) continue;
        const std::array<u32, 2> guns{pk32(sp.obj + 0x454), pk32(sp.obj + 0x458)};
        auto it = std::find_if(s_runnerGuns.begin(), s_runnerGuns.end(), [&](const auto& e) { return e.first == sp.handle; });
        if (it == s_runnerGuns.end()) s_runnerGuns.emplace_back(sp.handle, guns);
        else it->second = guns;
        if (pk32(sp.obj) & 0x10u)  // (asleep: its Update, which places them, doesn't run)
            for (const u32 gun : runnerGuns(c, sp.obj))
                for (u32 o = 0; o < 0x44; o += 4) wr32(gun + 0x84 + o, pk32(sp.obj + 0x84 + o));
    }
}
}  // namespace
bool isPartObject(u32 obj) { return guestPtr(obj) && pk32(obj + 0x80) == kRunnerGunVt; }

// Parts an object's create makes as objects of their own (2026-12-06: a moved Star Destroyer left its guns, ion
// cannons and bridge where they were, and they fired in edit mode). AttachedPartCreate? 7FCDD40C /
// AttachedPartsCreateMany? 7FCDD260 put the part's record at the parent model node's world pose once (7FC1171C into
// record +0x10 place / +0x1C turn) and LevelObjectSpawn it: the part keeps no tie to its parent (a capital ship
// places its parts itself, in its own Update, so not while it sleeps). So each object registered while world.spawn makes one
// (hle ObjectRegister -> noteMade) is kept with its pose in the parent's frame: when an asleep parent's pose changes
// (the editor moves / turns it) the parts are put back on it; they sleep while the parent sleeps (in edit mode also
// while it is held), so they don't fire, and wake with it;
// they go when it goes. Not for flight groups (members: keepFlockMembers) or the blockade runner (keepRunnerGuns).
namespace {
struct Part {
    u32 handle, vt;
    double pos[3];  // its place in the parent's frame (along the parent's rows)
    double rot[9];  // its rows in the parent's (unit) rows
    bool slept = false;  // put to sleep here (woken here)
    u32 cls = 0;         // its class (world.parts: a Star Destroyer's guns 0x2E, ion cannons 0x2C, shield bubbles 0x2A)
    bool gone = false;   // taken off by an object script's "parts_gone" (world.parts still lists it)
    bool hid = false;    // gone, in level edit: only hidden (it comes back at once when the setting changes back)
    bool removed = false;  // gone, in play: removed for good (quietly, no explosion)
    bool wreck = false;    // gone, shown as its burnt husk instead (shield bubbles: huskPart)
    int husk = 0;          // its husk model: 0 not asked yet, 1 on its way (ticket), 2 none (hidden / removed instead)
    int ticket = 0;
};
struct PartsOf {
    u32 handle;          // the parent's world.spawn handle
    u32 pose[12] = {};   // the parent's +0x84 .. +0xB0 (turn, place) when the parts were last placed
    double placed = 1.0; // the parent's drawn size (world.scale) the parts were last placed for (awake: its own Update places them full size)
    std::vector<Part> parts;
};
std::vector<PartsOf> s_parts;
// rows of the parent's turn, unit length, and their lengths (a world.scale'd object has scaled rows)
void unitRows(u32 obj, double u[9], double len[3]) {
    for (u32 r = 0; r < 3; r++) {
        double l = 0;
        for (u32 k = 0; k < 3; k++) l += pkf(obj + 0x84 + 4 * (3 * r + k)) * pkf(obj + 0x84 + 4 * (3 * r + k));
        len[r] = std::sqrt(l) > 1e-6 ? std::sqrt(l) : 1.0;
        for (u32 k = 0; k < 3; k++) u[3 * r + k] = pkf(obj + 0x84 + 4 * (3 * r + k)) / len[r];
    }
}
// a part put on its parent as the parent stands now (u / len: unitRows of the parent)
void placePart(u32 obj, u32 p, const Part& pt, const double u[9], const double len[3]) {
    for (u32 k = 0; k < 3; k++) {
        double v = pkf(obj + 0xA8 + 4 * k);
        for (u32 r = 0; r < 3; r++) v += pt.pos[r] * pkf(obj + 0x84 + 4 * (3 * r + k));
        wrf(p + 0xA8 + 4 * k, v);
    }
    for (u32 r = 0; r < 3; r++)
        for (u32 k = 0; k < 3; k++)
            wrf(p + 0x84 + 4 * (3 * r + k), (pt.rot[3 * r] * u[k] + pt.rot[3 * r + 1] * u[3 + k] + pt.rot[3 * r + 2] * u[6 + k]) * len[0]);
    repin(p);  // (its draw pose, collision entry and bound sphere follow: watchPose; its pin, if any, moves too)
}
// Parts taken off a placed object (2026-12-10: "a half-alive Star Destroyer with most of its guns missing", the
// level editor's DAMAGED SHIP): any of its object scripts may carry "parts_gone" = { part numbers, from 1, in
// world.parts order }. In level edit those parts are only hidden (2026-12-10: dragging the slider rebuilt the
// ship each step when guns came back; hidden ones just show again). In play (FLY, PLAY SCENE, a custom mission) they
// are removed quietly (no explosion) by keepParts. The scripts go everywhere the object goes, so they stay gone
// through Play / Stop and loading. The game's parent holds their handles on: a gone handle gives no object
// (HandleToObject checks the handle's serial), which the Star Destroyer's own Update / Remove /
// AttachChildrenToNodes 7FCDD4F0 already allow for (parts shot off in Endor).
std::vector<int> partsGoneOf(const std::string& scripts) {
    std::vector<int> out;
    if (scripts.empty()) return out;
    const nlohmann::json sc = nlohmann::json::parse(scripts, nullptr, false);
    if (!sc.is_array()) return out;
    for (const nlohmann::json& e : sc) {
        if (!e.is_object() || !e.contains("parts_gone") || !e["parts_gone"].is_array()) continue;
        for (const nlohmann::json& n : e["parts_gone"])
            if (n.is_number_integer() && n.get<int>() >= 1 && n.get<int>() <= 4096) out.push_back(n.get<int>() - 1);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
// Parts the level editor's Delete took off a placed object (2026-12-18: "deleting guns off the SD (in edit mode)
// works, then the cutscene ends ... returning to edit mode with the guns attached again": Delete removed the part
// object only, and Stop makes the layout again from the placed objects, the parent making all its parts). Kept as
// the parent's object script "parts_deleted" { parts_gone = { part numbers } }, so they stay gone through Play / Stop
// and in level.json like DAMAGED SHIP's (partsGoneOf reads every entry). A deleted shield bubble goes with no husk
constexpr const char* kPartsDeleted = "parts_deleted";
bool partDeleted(const std::string& scripts, int index) {
    if (scripts.empty()) return false;
    const nlohmann::json sc = nlohmann::json::parse(scripts, nullptr, false);
    if (!sc.is_array()) return false;
    for (const nlohmann::json& e : sc)
        if (e.is_object() && e.value("name", std::string()) == kPartsDeleted && e.contains("parts_gone") && e["parts_gone"].is_array())
            for (const nlohmann::json& n : e["parts_gone"])
                if (n.is_number_integer() && n.get<int>() == index + 1) return true;
    return false;
}
// A gone shield bubble (class 0x2A) shows its burnt husk, as one shot off does (2026-12-10: "blowing it up leaves
// a husk with fire inside of it"; the fire isn't wanted): OBJsdShieldGen::Killed? 7FD0A320 swaps it to the wreck with
// ObjectSwapToWreck? 7FCE9BC0(obj, 0) ("<record model>dest", 50 %: "...dest02" if loaded) and keeps it. Here the
// same call without the sound, the fire or its death script (mission counters), health 0 so it can't die again
// (the shared Damage 7FCE9ACC skips ObjectDamage at 0). The husk model comes from the disc first if it isn't
// loaded (a donor pack, kept while the ship is here). true: still waiting for it (keep the part hidden).
constexpr u32 kShieldGenClass = 0x2A;
bool huskPart(Ctx& c, u32 parentHandle, u32 p, Part& pt) {
    if (pt.cls != kShieldGenClass || pt.wreck || pt.husk == 2) return false;
    const std::string m = memRecordModel(pk32(p + 0xEC));
    const std::string dest = m.empty() ? std::string() : m + "dest";
    auto keep = [&](const std::vector<std::string>& names) {  // (its donor pack stays while the ship is here)
        for (Spawned& sp : s_spawned)
            if (sp.handle == parentHandle)
                for (const std::string& n : names)
                    if (std::none_of(sp.models.begin(), sp.models.end(), [&](const std::string& x) { return sameName(x, n); }))
                        sp.models.push_back(n);
    };
    if (dest.empty()) {
        pt.husk = 2;
        return false;
    }
    if (!assets::modelLoaded(dest)) {
        if (pt.husk == 0) {
            if (!assets::indexReady()) {
                if (assets::indexError().empty()) return true;
                pt.husk = 2;
                return false;
            }
            std::vector<std::string> names;
            for (const char* suf : {"dest", "dest02"})
                if (!assets::models(m + suf).empty()) names.push_back(m + suf);
            if (assets::models(dest).empty()) {
                logf("spawn", "part %08X (%s): no husk model \"%s\" on the disc: hidden / removed instead", p, m.c_str(), dest.c_str());
                pt.husk = 2;
                return false;
            }
            pt.ticket = assets::requestModels(names, -1);
            pt.husk = 1;
            keep(names);
            logf("spawn", "part %08X (%s): its husk model %s asked for", p, m.c_str(), dest.c_str());
            return true;
        }
        std::string why;
        const assets::Ticket t = assets::ticket(pt.ticket, &why);
        if (t == assets::Ticket::Pending) return true;
        if (t != assets::Ticket::Ready || !assets::modelLoaded(dest)) {
            logf("spawn", "part %08X (%s): its husk model could not be brought over (%s): hidden / removed instead", p, m.c_str(), why.c_str());
            pt.husk = 2;
            return false;
        }
    }
    keep({dest});
    wr32(p + 0xE4, 0);  // (health)
    setHidden(p, false);
    const u32 ok = ::rt::control::guestCall(c, gfn::ObjectSwapToWreck, p, 0u);  // ObjectSwapToWreck?
    pt.wreck = true, pt.hid = false;
    logf("spawn", "part %08X (%s): shown as its husk%s", p, m.c_str(), ok ? "" : " (the swap failed)");
    return false;
}
}  // namespace
// created: the object's +0x84 .. +0xB0 (turn, place) as its create left it, when its parts were put on its nodes. The
// parts are kept in THAT frame (2026-12-15: a Star Destroyer placed with a tilt loaded with its guns and shield
// bubbles where an upright one has them: its saved turn is written after the create, so measured against the tilted
// ship the parts kept their upright places). po.pose is that pose too, so keepParts puts them on the ship as it
// stands now
static void noteParts(Ctx& c, u32 handle, u32 obj, u32 cls, const std::vector<u32>& made, const std::string& scripts,
                      const u32 (&created)[12]) {
    if (cls == 0x87 || cls == 0x66) return;
    PartsOf po{handle};
    double u[9], len[3];
    for (u32 r = 0; r < 3; r++) {  // (unitRows of the made pose)
        double l = 0;
        for (u32 k = 0; k < 3; k++) l += double(bflt(created[3 * r + k])) * double(bflt(created[3 * r + k]));
        len[r] = std::sqrt(l) > 1e-6 ? std::sqrt(l) : 1.0;
        for (u32 k = 0; k < 3; k++) u[3 * r + k] = double(bflt(created[3 * r + k])) / len[r];
    }
    for (const u32 p : made) {
        if (p == obj) continue;
        if (!guestPtr(p) || !guestPtr(pk32(p + 0x80)) || (pk32(p) & 2u) || ::rt::control::guestCall(c, gfn::HandleToObject, pk32(p + 0x14)) != p)
            continue;
        const u32 ph = pk32(p + 0x14);
        Part pt{ph, pk32(p + 0x80)};
        pt.cls = u32(track::objectClass(p));
        double d[3];
        for (u32 k = 0; k < 3; k++) d[k] = pkf(p + 0xA8 + 4 * k) - double(bflt(created[9 + k]));
        for (u32 r = 0; r < 3; r++) {  // d = sum pos[r] * row r (rows of length len[r])
            pt.pos[r] = (d[0] * u[3 * r] + d[1] * u[3 * r + 1] + d[2] * u[3 * r + 2]) / len[r];
            for (u32 q = 0; q < 3; q++)  // its row r = sum rot[3r+q] * unit parent row q
                pt.rot[3 * r + q] = pkf(p + 0x84 + 4 * (3 * r)) * u[3 * q] + pkf(p + 0x84 + 4 * (3 * r + 1)) * u[3 * q + 1] +
                                    pkf(p + 0x84 + 4 * (3 * r + 2)) * u[3 * q + 2];
        }
        po.parts.push_back(pt);
    }
    if (po.parts.empty()) return;
    for (u32 i = 0; i < 12; i++) po.pose[i] = created[i];
    // turned since the create (a saved turn, a mirrored spawn turned back): on the ship now, not a frame later
    bool turned = false;
    for (u32 i = 0; i < 12; i++) turned = turned || pk32(obj + 0x84 + 4 * i) != created[i];
    if (turned) {
        double nu[9], nlen[3];
        unitRows(obj, nu, nlen);
        for (const Part& pt : po.parts)
            if (const u32 p = ::rt::control::guestCall(c, gfn::HandleToObject, pt.handle); guestPtr(p)) placePart(obj, p, pt, nu, nlen);
        for (u32 i = 0; i < 12; i++) po.pose[i] = pk32(obj + 0x84 + 4 * i);
        po.placed = nlen[0];
    }
    logf("spawn", "world.spawn class 0x%02X: object %08X made %zu part(s) of its own: they follow it, sleep and go with it", cls, obj,
         po.parts.size());
    int took = 0;
    for (const int i : partsGoneOf(scripts))
        if (i < int(po.parts.size())) {
            Part& pt = po.parts[size_t(i)];
            pt.gone = pt.hid = true;
            if (partDeleted(scripts, i)) pt.husk = 2;  // (deleted: no husk)
            setHidden(::rt::control::guestCall(c, gfn::HandleToObject, pt.handle), true);  // (keepParts removes it if this isn't level edit)
            took++;
        }
    if (took) logf("spawn", "object %08X: %d of its part(s) taken off (its scripts' parts_gone)", obj, took);
    s_parts.push_back(std::move(po));
}
namespace {
void keepParts(Ctx& c) {
    if (s_parts.empty()) return;
    for (size_t i = s_parts.size(); i-- > 0;) {
        PartsOf& po = s_parts[i];
        const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, po.handle);
        auto partObj = [&](const Part& pt) -> u32 {
            const u32 p = ::rt::control::guestCall(c, gfn::HandleToObject, pt.handle);
            return guestPtr(p) && pk32(p + 0x80) == pt.vt && !(pk32(p) & 2u) ? p : 0;
        };
        if (!guestPtr(obj) || (pk32(obj) & 2u)) {  // the parent went (despawn, destroy, Stop): its parts go too
            for (const Part& pt : po.parts)
                if (const u32 p = partObj(pt); p && !rt::shuttle::ownsBox(p)) s_despawns.push_back(pt.handle);  // (a lander's box: shuttle.cpp)
            logf("spawn", "object %08X gone: its %zu part(s) removed", po.handle, po.parts.size());
            s_parts.erase(s_parts.begin() + std::ptrdiff_t(i));
            continue;
        }
        // (in play too: a cutscene's FREEZE, world.set_asleep. Not for a path rider, which only rides asleep
        //  (spline_path.cpp: a Star Destroyer on a path in a test flight kept its guns silent, 2026-12-06; awake, the
        //  parts aim and fire on their own), unless a FREEZE holds it)
        const bool editing = playmode::craftless() && !s_scene;
        const bool sleep = editing ? (pk32(obj) & 0x10u) || held(obj)
                                   : asleep(obj) && (!splinepath::rides(obj) || cutscene::froze(obj));
        u32 now[12];
        for (u32 k = 0; k < 12; k++) now[k] = pk32(obj + 0x84 + 4 * k);
        // (only while it sleeps: awake, a capital ship places its own parts as it flies, 2026-12-06: Endor's
        //  Star Destroyers fly in guns blazing, and a shot-off bridge sends one crashing down. Moved while awake, the
        //  new pose is taken as it is, so nothing jumps when it sleeps again)
        // (a world.scale'd parent: its parts are put at the scaled spots and drawn at its size too, 2026-12-11: the
        //  Ship Editor's shrunk Star Destroyer had its guns hanging in the air at their full-size spots. Only asleep:
        //  awake, its Update puts them back full size, so they count as placed for size 1 then)
        const bool still = pk32(obj) & 0x10u;
        double u[9], len[3];
        unitRows(obj, u, len);
        if (!still) po.placed = 1.0;
        const bool moved = still && (!std::equal(now, now + 12, po.pose) || std::abs(len[0] - po.placed) > 1e-4);
        for (Part& pt : po.parts) {
            const u32 p = partObj(pt);
            if (!p) continue;
            const bool waiting = pt.gone && huskPart(c, po.handle, p, pt);  // (a shield bubble: its husk instead)
            if (pt.gone && !pt.wreck && !waiting && !editing) {  // (taken off, in play: removed for good, see partsGoneOf)
                setHidden(p, false);
                if (asleep(p)) setAsleep(p, false);
                pt.hid = false, pt.removed = true;
                s_despawns.push_back(pt.handle);
                continue;
            }
            if (const bool hide = pt.gone && !pt.wreck; hide != pt.hid) {  // (level edit: hidden while taken off, shown again when back)
                setHidden(p, hide);
                pt.hid = hide;
            }
            if (sleep && !asleep(p) && (editing || !rt::shuttle::ownsBox(p))) {
                setAsleep(p, true);
                pt.slept = true;
            } else if (!sleep && pt.slept) {
                setAsleep(p, false);
                pt.slept = false;
            }
            if (moved && !rt::shuttle::ownsBox(p)) placePart(obj, p, pt, u, len);  // (a lander's box: shuttle.cpp carries it, 2026-12-16)
        }
        std::copy(now, now + 12, po.pose);
        if (moved) po.placed = len[0];
    }
}
}  // namespace

// Before a destroy (world.destroy, the editor's Destroy): an asleep object wakes, since its death (the explosion,
// the dive, the AT-ST's fall) runs in its own Update (2026-12-02: an asleep Y-wing burned in place for good on
// the blank level, could not be picked again and broke later spawns). A pinned AI fighter that is to crash is let go
// so it can fall; any other pinned object stays pinned and dies on its spot.
namespace {
using rt::track::DestroyMode;
constexpr gaddr::GameAddr kAiFighterDamage{0x7FCDF6B0u};  // AI fighter Damage (OBJxWing, OBJyWing, OBJtieFighter ...: vt +0x18)
constexpr gaddr::GameAddr kTieDamage{0x7FCF70A4u};         // OBJtie*::Damage: a TIE's
DestroyMode s_destroyMode = DestroyMode::Instant;
}  // namespace
int destroyMode() { return int(s_destroyMode); }
void setDestroyMode(int mode) { s_destroyMode = mode == 1 ? DestroyMode::Crash : DestroyMode::Instant; }
constexpr gaddr::GameAddr kSpaceDebrisDamage{0x7FD053D8u};  // OBJspaceDebris / OBJasteroid vt +0x18 Damage
void destroy(u32 obj, int mode) {
    const DestroyMode how = mode == 1 ? DestroyMode::Crash : DestroyMode::Instant;
    if (!guestPtr(obj)) return;
    // a flight group (the editor's Destroy, a BOOM event): every fighter in it, collected first (the group's own object
    // is no craft: hit, it lost only some of them, 2026-12-07: one TIE of three stayed floating)
    if (pk32(obj + 0x80) == kFlockVtable) {
        if (asleep(obj)) setAsleep(obj, false);  // (its fighters sleep while it does: keepFlockMembers)
        for (const u32 m : flockMembers(obj)) destroy(m, mode);
        return;
    }
    // hit points 999999 (+0xE4): a class no hit can kill (the Star Destroyer: its Damage OBJstarDestroyer::Damage
    // 7FD09B84 only makes sparks; in Endor a shot-off bridge sets its crash going through the mission script). Ours
    // are removed instead, their parts with them (keepParts); 2026-12-06: Destroy left a placed one standing.
    // The pickup cone (OBJcraftSelect) has no damage or death at all: removed too (2026-12-08: Destroy did nothing)
    // Space debris and asteroids (OBJspaceDebris 0x6B, OBJasteroid: Damage 7FD053D8): their Damage takes hit points
    // (shots bring them down: 2026-12-10, F3) but has no death of its own, only sparks (2026-12-10: "cant
    // destroy the debris objects"). Removed too.
    const bool pickupCone = ::rt::pickup::isPickup(obj);
    const bool debris = pk32(pk32(obj + 0x80) + 0x18) == kSpaceDebrisDamage;
    if (pk32(obj + 0xE4) == 999999u || pickupCone || debris)
        for (const Spawned& sp : s_spawned)
            if (sp.obj == obj && pk32(obj + 0x14) == sp.handle) {
                s_despawns.push_back(sp.handle);
                logf("spawn", "destroy %08X: %s: removed instead", obj,
                     pickupCone ? "a pickup cone has no death"
                     : debris     ? "space debris has no death of its own"
                                : "no hit can kill it (hit points 999999)");
                return;
            }
    if (asleep(obj) || (pk32(obj) & 0x10u)) setAsleep(obj, false);
    if (const u32 damage = pk32(pk32(obj + 0x80) + 0x18);
        how == DestroyMode::Crash && pinned(obj) && (damage == kAiFighterDamage || damage == kTieDamage))
        setPinned(obj, false, true, true);
    rt::track::destroyObject(obj, how);
    if (pk32(obj + 0x80) == kRunnerVt)  // (its slave guns go with it, next frame)
        for (u32 i = 0; i < 2; i++)
            if (const u32 h = pk32(obj + 0x454 + 4 * i); h != 0xFFFFFFFFu) s_despawns.push_back(h);
}
// level edit undo's notes (world_spawn.h EditNote; game thread). editingNow: a custom level edited, no test or PLAY SCENE
Placed placedNow(const Spawned& s);
namespace {
nlohmann::json placedOne(const Placed& p);
std::vector<EditNote> s_editNotes;
bool editingNow() { return playmode::craftless() && !s_scene && !s_testOn; }
void noteEdit(EditNote&& n) {
    if (s_editNotes.size() >= 256) s_editNotes.erase(s_editNotes.begin());
    s_editNotes.push_back(std::move(n));
}
}  // namespace
std::vector<EditNote> takeEditNotes() {
    std::vector<EditNote> out;
    out.swap(s_editNotes);
    return out;
}
// The editor's Delete (2026-12-12: Destroy left the death's debris chunk, e.g. a Death Star turret's, which
// could not be destroyed again): the placed object goes from the level outright, no death, nothing left. A placed
// object (or a fighter of a placed flight group): every object of its placed id, its parts with it, and it is no
// longer saved. Anything else (a wreck or debris piece a destroy left, a level object): removed as world.remove does.
// false: nothing there (or the player's craft).
std::string applyPartsGone(u32 handle);
bool deleteObject(u32 obj) {
    if (!guestPtr(obj) || obj == pk32(kPlayer)) return false;
    const Spawned* placed = nullptr;
    for (const Spawned& sp : s_spawned)
        if (sp.obj == obj) placed = &sp;
    if (!placed)  // (a fighter of a placed flight group: the group)
        for (const Spawned& sp : s_spawned)
            if (sp.cls == 0x87 && guestPtr(sp.obj) && pk32(sp.obj + 0x80) == kFlockVtable)
                for (const u32 m : flockMembers(sp.obj))
                    if (m == obj) placed = &sp;
    if (placed) {
        // (undo: the object as a save writes it, before it goes; 2026-12-19)
        if (placed->uid && placed->mod == "level_editor" && editingNow())
            noteEdit({"delete", placed->uid, placedOne(placedNow(*placed)).dump()});
        const u32 uid = placed->uid, handle = placed->handle, o = placed->obj;
        std::erase_if(s_asleep, [&](const Asleep& z) { return z.obj == o; });
        if (uid) {
            despawnId(uid);
        } else {
            s_despawns.push_back(handle);
            std::erase_if(s_spawned, [&](const Spawned& s) { return s.handle == handle; });
        }
        logf("spawn", "delete %08X (placed id %u): removed from the level", o, uid);
        return true;
    }
    // a part of a placed object (a Star Destroyer's gun, ion cannon, shield bubble, bridge) in level edit: taken off
    // for good, in its parent's "parts_deleted" (kPartsDeleted). In a test / PLAY SCENE: only for that play, as before
    if (const u32 ph = pk32(obj + 0x14); playmode::craftless() && !s_scene && !s_testOn)
        for (const PartsOf& po : s_parts)
            for (size_t i = 0; i < po.parts.size(); i++) {
                if (po.parts[i].handle != ph) continue;
                const u32 parent = po.handle;
                const bool wreck = po.parts[i].wreck;
                const auto sit = std::find_if(s_spawned.begin(), s_spawned.end(), [&](const Spawned& s) { return s.handle == parent; });
                if (sit == s_spawned.end()) break;
                nlohmann::json sc = sit->scripts.empty() ? nlohmann::json::array() : nlohmann::json::parse(sit->scripts, nullptr, false);
                if (!sc.is_array()) sc = nlohmann::json::array();
                nlohmann::json* e = nullptr;
                for (nlohmann::json& x : sc)
                    if (x.is_object() && x.value("name", std::string()) == kPartsDeleted) e = &x;
                if (!e) {
                    nlohmann::json add = nlohmann::json::object();
                    add["name"] = kPartsDeleted;
                    add["parts_gone"] = nlohmann::json::array();
                    sc.push_back(std::move(add));
                    e = &sc.back();
                }
                if (!(*e).contains("parts_gone") || !(*e)["parts_gone"].is_array()) (*e)["parts_gone"] = nlohmann::json::array();
                std::vector<int> list;
                for (const nlohmann::json& n : (*e)["parts_gone"])
                    if (n.is_number_integer()) list.push_back(n.get<int>());
                list.push_back(int(i) + 1);
                std::sort(list.begin(), list.end());
                list.erase(std::unique(list.begin(), list.end()), list.end());
                (*e)["parts_gone"] = list;
                sit->scripts = sc.dump();
                const u32 o = sit->obj;
                applyPartsGone(parent);  // (hidden now by keepParts; removed in play)
                if (wreck && s_ends.size() < 64) s_ends.push_back({ph, true});  // (a husk DAMAGED SHIP left: away now too)
                logf("spawn", "delete %08X: part %zu of placed object %08X taken off for good (its parts_deleted)", obj, i + 1, o);
                return true;
            }
    if (s_ends.size() >= 64) return false;
    s_ends.push_back({pk32(obj + 0x14), true});
    logf("spawn", "delete %08X (not a placed object: a wreck or a level object): removed", obj);
    return true;
}
// A flight group's members are objects of their own (OBJflock +0x130, count +0x128 & 0xFFFF): the flock asleep (the
// editor places flight groups frozen) doesn't stop them flying off and firing (2026-12-05, To DO item 10). So
// they sleep while their flock sleeps, and wake with it (PLAY SCENE, world.set_asleep(h, false)); only the ones put to
// sleep here are woken here.
namespace {
std::vector<u32> s_flockSlept;
void keepFlockMembers() {
    for (const Spawned& sp : s_spawned) {
        if (sp.cls != 0x87 || !guestPtr(sp.obj) || pk32(sp.obj + 0x80) != kFlockVtable) continue;
        const u32 arr = pk32(sp.obj + 0x130);
        if (!guestPtr(arr)) continue;
        const bool sleep = asleep(sp.obj);
        for (u32 i = 0, n = pk32(sp.obj + 0x128) & 0xFFFF; i < n && i < 32; i++) {
            const u32 m = pk32(arr + 4 * i);
            if (!guestPtr(m) || !pk32(m + 0x80) || (pk32(m) & 2u)) continue;
            const bool ours = std::find(s_flockSlept.begin(), s_flockSlept.end(), m) != s_flockSlept.end();
            if (sleep && !asleep(m)) {
                setAsleep(m, true);
                if (!ours) s_flockSlept.push_back(m);
            } else if (!sleep && ours) {
                setAsleep(m, false);
                std::erase(s_flockSlept, m);
            }
        }
    }
    std::erase_if(s_flockSlept, [](u32 m) { return !asleep(m); });  // (gone, or woken some other way)
}
}  // namespace
// ---- the sounds of asleep, hidden and removed objects (world_spawn.h quietSound) ----
namespace {
std::vector<u32> s_emitters;  // MusyX emitters started (SndEmitterAddEx), until they stop
bool emitterOn(u32 em) { return guestPtr(em) && (pk32(em + 0x10) & 0x10000u); }  // (as sndCheckEmitter? 0x80021F04)
// an object's bytes: its heap block's data size (HeapAlloc's 32-byte header, +0x10), else 0x800
u32 objectSize(u32 obj) {
    const u32 n = pk32(obj - 0x20 + 0x10);
    return n >= 0x100 && n <= 0x4000 ? n : 0x800u;
}
bool inside(u32 em, u32 obj) { return em >= obj && em - obj < objectSize(obj); }
bool insideAny(u32 em, const std::vector<Asleep>& v) {
    return std::any_of(v.begin(), v.end(), [&](const Asleep& z) { return inside(em, z.obj); });
}
// sndRemoveEmitter? 0x80022234 on each running emitter inside obj (0: inside any asleep object, which no longer updates
// it; a hidden one still does, at volume 0)
void stopSounds(Ctx& c, u32 obj) {
    for (u32& em : s_emitters)
        if (emitterOn(em) && (obj ? inside(em, obj) : insideAny(em, s_asleep))) {
            ::rt::control::guestCall(c, gfn::SndEmitterRemove, em);
            em = 0;
        }
    std::erase_if(s_emitters, [](u32 em) { return !emitterOn(em); });
}
}  // namespace
bool quietSound(u32 em) {
    return insideAny(em, s_asleep) || insideAny(em, s_hidden) || insideAny(em, s_unpowered) || insideAny(em, s_muted);
}
bool mutedAt(u32 at) { return !s_muted.empty() && insideAny(at, s_muted); }
void noteEmitter(u32 em) {
    if (guestPtr(em) && s_emitters.size() < 1024 && std::find(s_emitters.begin(), s_emitters.end(), em) == s_emitters.end())
        s_emitters.push_back(em);
}

void keepAsleep() {
    std::erase_if(s_asleep, [](const Asleep& z) { return !guestPtr(z.obj) || pk32(z.obj + 0x80) != z.vt || (pk32(z.obj) & 2u); });
    for (Asleep& z : s_asleep) {
        const u32 f = pk32(z.obj);
        if (f & 0x10u) continue;
        if (!z.told) {
            z.told = true;
            logf("spawn", "object %08X (vt %08X): the game cleared its asleep flag (+0 %08X); set again every frame", z.obj, z.vt, f);
        }
        wr32(z.obj, f | 0x10u);
    }
}

namespace {
double s_yawSign = -1.0;  // record yaw -> heading (learned from the first spawn's matrix)
bool s_inMission = false;

void finish(Req& r, u32 handle, const std::string& why) {
    if (!handle && why == "retried") return;  // (the model guard made it again: that request answers)
    if (handle) lua::log("world.spawn (%s): class 0x%02X -> %08X", r.mod.c_str(), r.cls, handle);
    else lua::log("world.spawn (%s): class 0x%02X: %s", r.mod.c_str(), r.cls, why.c_str());
    if (!handle && r.uid)
        if (const auto it = s_savedRaw.find(r.uid); it != s_savedRaw.end()) {
            s_unmade[r.uid] = it->second;
            logf("spawn", "saved object #%u (class 0x%02X) not made: kept in level.json as it was (%s)", r.uid, r.cls, why.c_str());
        }
    if (r.cdone) r.cdone(r, handle, why);
    if (!r.done) return;
    if (handle) lua::call(r.done, double(handle));
    else lua::call(r.done, sol::lua_nil, why);
}

u32 playerCraft() {
    const u32 craft = pk32(kPlayer);
    return guestPtr(craft) && pk32(craft + 0x370) == 0 ? craft : 0;  // (flying: state 0)
}

// ---- the model guard (hle ModelCreate) ----------------------------------------------------------------------------
// While one of our spawns is being made (ClassPreload + LevelObjectSpawn), a model its code asks for by name that isn't
// loaded is learned (class_models.txt) and the create gets a loaded model instead (the record's own, else the first
// registered one), never a missing one: that read garbage before (the Death Star turret's variants, FATAL). A part the
// create makes from another record isn't made at all while that record's model is missing (partWaits). The object
// made that way is removed and the spawn made again once, with the learned models brought over first.
struct Creating {
    int cls = -1;         // the class being made, -1 none
    u32 record = 0;       // its own record (any other one LevelObjectSpawn gets meanwhile is a part's)
    u32 fallback = 0;     // a loaded model's name (guest pointer)
    std::vector<std::string> missing;
    std::vector<u32> made;  // every object registered meanwhile (hle ObjectRegister): it and the parts its create made
} s_creating;
bool noteMissing(const std::string& name) {  // (true: the first time while this one is made)
    auto& v = s_creating.missing;
    if (std::find(v.begin(), v.end(), name) != v.end()) return false;
    learn(u32(s_creating.cls), name);
    v.push_back(name);
    return true;
}

void cutLevelTies(u32 copy, u32 size, u32 cls);
u32 discRecordCopy(Ctx& c, const std::vector<u8>& b, u32 cls, u32& size, std::string& why);

// an OBJflock's state in the log (phase 0 check: are its members made, where are they)
void logFlock(u32 obj, const char* when) {
    const u32 st = pk32(obj + 0x114);
    const u32 n = pk32(obj + 0x128) & 0xFFFF;  // (+0x12A: u16 count)
    const u32 alive = pk32(obj + 0x12C) >> 16;
    const u32 arr = pk32(obj + 0x130);
    logf("spawn", "flock %08X %s: anchor (%.0f, %.0f, %.0f), mover mode %d, state %u, members %u (alive %u), formation %u",
         obj, when, pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0), guestPtr(st) ? int(pk32(st + 0xC)) : -1,
         pk32(obj + 0x128) >> 24, n, alive, pk32(obj + 0x140) >> 24);
    if (!guestPtr(arr)) return;
    for (u32 i = 0; i < n && i < 32; i++) {
        const u32 m = pk32(arr + 4 * i);
        if (!guestPtr(m)) continue;
        logf("spawn", "  member %u: %08X vt %08X at (%.0f, %.0f, %.0f)%s", i, m, pk32(m + 0x80), pkf(m + 0xA8), pkf(m + 0xAC),
             pkf(m + 0xB0), pk32(m) & 0x10u ? " asleep" : "");
    }
}

// the last step: a private copy of the record with the place and heading asked for -> LevelObjectSpawn
u32 spawnRecord(Ctx& c, Req& r, u32 copy, u32 size, const std::string& from, std::string& why) {
    // the skin: its name in the 0x20 bytes after the record (ObjectNew gave them), the record's model name points there
    if (!r.skin.empty()) {
        const u32 name = copy + size;
        for (size_t i = 0; i < r.skin.size(); i++) wr8(name + u32(i), u8(r.skin[i]));
        wr8(name + u32(r.skin.size()), 0);
        wr32(copy + 0x3C, pk32(copy + 0x3C) & ~2u);  // (bit 2: the record names no model)
        wr32(copy + 0x4C, name);
    }
    // a fresh object, whole: the game marks a level object's record destroyed (+0x3C bit 0x80000) when it dies
    // (TurretSetDestroyed? 7FCF9774, OBJatst::Damage), and a record made with it set is made as its wreck. The Hoth
    // turret has no wreck model: TurretInit? 7FD8E1F0 then asks ModelCreate for name 0 and the game stops (
    // 2026-12-02: the 4th Hoth turret crashed, once one of the level's turrets had been destroyed and its record copied)
    wr32(copy + 0x3C, pk32(copy + 0x3C) & ~0x80000u);
    // the pickup cone (0x0A): no parked craft (+0x7C), no placement spots (+0x80..+0x90), no carrier (+0x94) and no
    // fly-through script (+0x98): a plain cone, whose fly-through only raises the Lua event "pickup" (pickup.cpp).
    // Always, a level record's too: the blank level's host (Tatooine) has the training course's ones.
    if (r.cls == 0x0A && size >= 0x9C)
        for (u32 o = 0x7C; o < 0x9C; o += 4) wr32(copy + o, 0);
    // no script id: no mission script knows it. keep_id leaves it: OBJatat's walk state (AtatWalkState? 7FD13AFC) only
    // steps along its path (AiMoveStep 7FCE54F8) when its record has a script id (2026-12-01: AT-AT stood still).
    // Only for emptied hosts (no mission scripts run there), else the level's scripts would order this copy about.
    if (!r.keepId) wr32(copy + 4, 0xFFFF0000u | (pk32(copy + 4) & 0xFFFF));
    if (const u32 info = ::rt::control::guestCall(c, gfn::RecordInfo, copy); guestPtr(info) && info >= copy && info + 0x24 <= copy + size) {
        wr32(info + 0x18, 0);  // no death script
        wr32(info + 0x20, 0);  // no hit script
    }
    // where: asked, or ahead of the free camera while it is on, else ahead of the player (its nose: row 2 of
    // +0x84, as player.position)
    const u32 craft = pk32(kPlayer);
    double at[3] = {r.pos[0], r.pos[1], r.pos[2]};
    double heading = r.yaw;
    if (cam::active()) {
        const cam::Pose v = cam::view();  // (yaw 0 looks along +z, 90 along +x; pitch up positive)
        const double y = v.yaw * kDeg, p = v.pitch * kDeg;
        const double f[3] = {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
        if (!r.hasPos)
            for (int i = 0; i < 3; i++) at[i] = v.pos[i] + f[i] * r.distance;
        if (!r.hasYaw) heading = r.hasPos ? v.yaw : v.yaw + 180.0;
    } else if (camrig::Pose v; !guestPtr(craft) && camrig::currentPose(v)) {
        // no craft (a custom level in edit mode): ahead of the camera (its forward +0x18, eye +0x24)
        const double f[3] = {v.m[6], v.m[7], v.m[8]};
        const double ph = std::atan2(f[0], f[2]) / kDeg;
        if (!r.hasPos)
            for (int i = 0; i < 3; i++) at[i] = v.m[9 + i] + f[i] * r.distance;
        if (!r.hasYaw) heading = r.hasPos ? ph : ph + 180.0;
    } else if (guestPtr(craft)) {
        const double f[3] = {pkf(craft + 0x9C), pkf(craft + 0xA0), pkf(craft + 0xA4)};
        const double ph = std::atan2(f[0], f[2]) / kDeg;
        if (!r.hasPos)
            for (int i = 0; i < 3; i++) at[i] = pkf(craft + 0xA8 + u32(i) * 4) + f[i] * r.distance;
        if (!r.hasYaw) heading = r.hasPos ? ph : ph + 180.0;  // (ahead of me: facing me)
    }
    auto groundAt = [&](double x, double z, double& y) { return groundHeight(c, x, z, y); };
    double eye[3], dir[3];
    if (r.rayKept) std::copy_n(r.rayEye, 3, eye), std::copy_n(r.rayDir, 3, dir);
    if (r.atPointer && (r.rayKept || cam::pointerRay(eye, dir))) {
        // along the pointer's ray until it is under the ground, then halved down to a unit (none within 20000:
        // r.distance along the ray)
        double hit = -1, y = 0;
        for (double t = 10.0, prev = 0.0; t <= 20000.0; prev = t, t += std::max(10.0, t * 0.02))
            if (groundAt(eye[0] + dir[0] * t, eye[2] + dir[2] * t, y) && eye[1] + dir[1] * t <= y) {
                double lo = prev, hi = t;
                for (int i = 0; i < 16 && hi - lo > 0.5; i++) {
                    const double m = (lo + hi) * 0.5;
                    (groundAt(eye[0] + dir[0] * m, eye[2] + dir[2] * m, y) && eye[1] + dir[1] * m <= y ? hi : lo) = m;
                }
                hit = hi;
                break;
            }
        const double t = hit > 0 ? hit : r.distance;
        for (int i = 0; i < 3; i++) at[i] = eye[i] + dir[i] * t;
        if (hit > 0) r.ground = true;
        else logf("spawn", "world.spawn class 0x%02X: at_pointer: no ground under the pointer, %.0f along it", r.cls, r.distance);
    }
    if (r.ground) {
        if (double y; groundAt(at[0], at[2], y)) at[1] = y;
        else logf("spawn", "world.spawn class 0x%02X: ground = true, but this level has no heightmap here", r.cls);
    }
    for (int i = 0; i < 3; i++) wrf(copy + 0x10 + u32(i) * 4, at[i]);
    if (r.cls == 0x9E && r.fog.on && size >= 0x98) {  // (a fog volume: OBJVolFog::Init? 7FC87144 reads these)
        for (int i = 0; i < 3; i++)
            if (r.fog.size[i] > 0) wrf(copy + 0x28 + u32(i) * 4, r.fog.size[i]);
        for (int i = 0; i < 4; i++)
            if (r.fog.rgba[i] >= 0) wr32(copy + 0x88 + u32(i) * 4, u32(std::clamp(r.fog.rgba[i], 0, 255)));
    }
    wrf(copy + 0x1C, r.pitch);
    wrf(copy + 0x20, heading * s_yawSign);
    wrf(copy + 0x24, r.roll);
    if (r.cls == 0x30 || r.cls == 0x34) {
        // the Death Star turrets: the variant asked for, else the record's; one whose model isn't here crashes in
        // ObjectAddModel (Hangar 2026-12-02), so it falls back to one that is
        const auto cm = classModels(r.cls);
        u32 v = r.variant >= 0 ? u32(r.variant) : pk32(copy + 0xA8);
        if (v > 2) v = 0;
        if (!assets::modelLoaded(cm[v]))
            for (u32 i = 0; i < 3; i++)
                if (assets::modelLoaded(cm[i])) {
                    logf("spawn", "world.spawn class 0x%02X: variant %u's model %s isn't here, variant %u", r.cls, v, cm[v].c_str(), i);
                    v = i;
                    break;
                }
        if (!assets::modelLoaded(cm[v])) {
            why = "its model \"" + cm[v] + "\" is not loaded";
            return 0;
        }
        wr32(copy + 0xA8, v);
    }
    u32 lentSlot = 0, lentWas = 0;  // (a flight group's template in table slot 1 while it is made)
    if (r.cls == 0x87 && r.flock.on) {
        // a flight group: our numbers in the OBJflock record (FLIGHT-PATHS.md section 2). No path (+0x84: the mover
        // idles, mode 5), no start flag (+0x88), no engage distance (+0x104: only orders start an attack), no anchor
        // link (+0x120). Its members come from the template below (+0xE0).
        if (size < 0x124) {
            why = "the flock record is too short";
            return 0;
        }
        // the members' template: our copy of a disc record, lent table slot 1 (ref 1) while LevelObjectSpawn makes the
        // flock (OBJflock::Init? makes the members then: FlockSpawnMembers? 7FCF0094 reads table[ref - 1]); the slot
        // gets its own record back right after
        u32 tsize = 0;
        const u32 tpl = discRecordCopy(c, *r.flock.tplBytes, r.flock.craft, tsize, why);
        if (!tpl) return 0;
        wr32(tpl + 4, 0xFFFF0000u | (pk32(tpl + 4) & 0xFFFF));  // (no script id)
        wr32(tpl + 0x3C, pk32(tpl + 0x3C) & ~0x80000u);
        // what the members shoot at: record +0xBC = target kind for AiTargetsFromConfig? (every flock template class
        // keeps it there, RecordTargetConfig? 7FC219E8). The X-wing template (l01/01 #44, Death Star Attack) has kind 8 =
        // only the enemy's size 1 and 2 ships (tags 0x1D / 0x1E, no fighters), so its X-wings never fired at TIEs (2026-12-05);
        // 32 of the game's 34 X-wing flock templates use kind 1 = every enemy (fighters 0x1C too), as every other here
        if (tsize >= 0xC0 && pk32(tpl + 0xBC) == 8) wr32(tpl + 0xBC, 1);
        if (const u32 info = ::rt::control::guestCall(c, gfn::RecordInfo, tpl); guestPtr(info) && info >= tpl && info + 0x24 <= tpl + tsize) {
            wr32(info + 0x18, 0);
            wr32(info + 0x20, 0);
        }
        const u32 tables = pk32(kLevelTables);
        const u32 table = guestPtr(tables) ? pk32(tables + 0x54) : 0;
        if (!guestPtr(table) || pk32(tables + 0x50) == 0) {
            why = "this level has no record table";
            return 0;
        }
        lentSlot = table;
        lentWas = pk32(table);
        wr32(table, tpl);
        const u32 ref = 1;
        wr32(copy + 0x84, 0);
        wr32(copy + 0x88, 0);
        wr32(copy + 0xE0, ref);
        wr32(copy + 0xE4, r.flock.count);
        wr32(copy + 0xE8, r.flock.formation);
        wr32(copy + 0xEC, r.flock.row ? r.flock.row : r.flock.count);
        wr32(copy + 0xF0, r.flock.spacing);
        if (r.flock.speed > 0) wrf(copy + 0xAC, r.flock.speed);
        wr32(copy + 0x104, 0);
        wr32(copy + 0x120, 0);
        // ground or air: record +0x110 non-zero makes a ground flock (FlockSpawnMembers? sets each member's move flag 4,
        // and OBJflock::Update then runs OBJflock::Simulate?, whose FlockBoidStep? puts the member on the terrain). The
        // game's flocks of walkers / probe droids have it, every flock of fighters doesn't. A copied ground flock (the
        // blank Tatooine level has only trooper flocks) put its TIEs on the sand (2026-12-03), so the air
        // numbers of a TIE flock (l02/01 #8) replace its movement block too.
        const bool ground = r.flock.craft == 0x9D || r.flock.craft == 0x9F;
        wr32(copy + 0x110, ground ? 1 : 0);
        if (!ground) {
            const std::pair<u32, float> air[] = {{0xA4, 90.f}, {0xA8, 45.f}, {0xAC, 105.f}, {0xB0, 90.f}, {0xB4, 120.f}, {0xB8, 15.f},
                                                 {0xC0, 180.f}, {0xC4, 4000.f}, {0xD4, 1.5f}, {0xD8, 1.5f}, {0xF4, 45.f}, {0xF8, 45.f},
                                                 {0xFC, 0.25f}, {0x148, 2.f}};
            for (const auto& [off, v] : air) wrf(copy + off, v);
            wr32(copy + 0xBC, 1);
            wr32(copy + 0x100, 0x40);
            if (r.flock.speed > 0) wrf(copy + 0xAC, r.flock.speed);
        }
        logf("spawn", "world.spawn flock: members class 0x%02X from l%02d/%02d #%u, count %u, formation %u, row %u, spacing %u, speed %.0f",
             r.flock.craft, r.flock.tplRef.level, r.flock.tplRef.part, r.flock.tplRef.index, r.flock.count, r.flock.formation,
             pk32(copy + 0xEC), r.flock.spacing, pkf(copy + 0xAC));
    }
    r.madeModel = (pk32(copy + 0x3C) & 2u) ? std::string() : guestStr(pk32(copy + 0x4C));
    r.madeFrom = from;
    s_creating = Creating{};
    s_creating.cls = int(r.cls);
    s_creating.record = copy;
    if (!r.madeModel.empty() && assets::modelLoaded(r.madeModel)) s_creating.fallback = pk32(copy + 0x4C);
    else if (const u32 first = pk32(GA(0x7FDE9AD0u) + 0x3400u); guestPtr(first)) s_creating.fallback = first;  // (registry: name first)
    ::rt::control::guestCall(c, ClassPreload, copy);
    if (lentSlot) ::rt::control::guestCall(c, ClassPreload, pk32(lentSlot));  // (the members' class, if the level has none of it)
    const u32 handle = ::rt::control::guestCall(c, gfn::LevelObjectSpawn, copy);
    if (lentSlot) wr32(lentSlot, lentWas);
    const std::vector<std::string> missing = std::move(s_creating.missing);
    const std::vector<u32> madeWith = std::move(s_creating.made);
    s_creating = Creating{};
    const u32 obj = (handle >> 16) != 0xFFFF ? ::rt::control::guestCall(c, gfn::HandleToObject, handle) : 0;
    u32 created[12] = {};  // (its turn and place as the create left them: its parts were put on it so; noteParts)
    if (guestPtr(obj))
        for (u32 i = 0; i < 12; i++) created[i] = pk32(obj + 0x84 + 4 * i);
    if (!guestPtr(obj)) {
        why = "the game made no object (LevelObjectSpawn gave " + std::to_string(handle) + ")";
        logf("spawn", "world.spawn class 0x%02X from %s: LevelObjectSpawn returned %08X, no object", r.cls, from.c_str(), handle);
        return 0;
    }
    // the heading the game gave it: mirrored -> the sign is the other one
    const double of[3] = {pkf(obj + 0x9C), pkf(obj + 0xA0), pkf(obj + 0xA4)};
    const double got = std::atan2(of[0], of[2]) / kDeg;
    auto diff = [](double a, double b) {
        double d = std::fmod(std::fabs(a - b), 360.0);
        return d > 180.0 ? 360.0 - d : d;
    };
    const bool mirrored = diff(got, heading) > 20.0 && diff(-got, heading) < diff(got, heading);
    if (mirrored) s_yawSign = -s_yawSign;
    if (!missing.empty()) {  // (the model guard gave it stand-ins: made again once with the real ones, see Creating)
        std::string names;
        for (const std::string& m : missing) names += (names.empty() ? "" : ", ") + m;
        if (r.retried) {  // (still not here: no level has them; kept with the stand-ins, it was made without a crash)
            logf("spawn", "world.spawn class 0x%02X: its create still asks for %s: kept with stand-ins", r.cls, names.c_str());
        } else {
            // (the parts it did make are objects of their own, not tied to it: they go too, see PartsOf)
            std::vector<u32> parts;
            if (r.cls != 0x87)
                for (const u32 p : madeWith)
                    if (p != obj && guestPtr(p) && !(pk32(p) & 2u) && ::rt::control::guestCall(c, gfn::HandleToObject, pk32(p + 0x14)) == p)
                        parts.push_back(pk32(p + 0x14));
            offDormant(obj), ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
            s_despawns.insert(s_despawns.end(), parts.begin(), parts.end());
            logf("spawn", "world.spawn class 0x%02X: its create asked for %s (not loaded): removed with %zu part(s), made again with them", r.cls,
                 names.c_str(), parts.size());
            Req again = r;
            again.retried = 1, again.resolved = false, again.ticket = 0, again.need.clear(), again.waited = 0;
            again.from = r.resolved ? r.ref.level : r.from;
            s_reqs.push_back(std::move(again));
            r.done = lua::Callback{}, r.cdone = nullptr;  // (the new request answers)
            why = "retried";
            return 0;
        }
    }
    logf("spawn", "world.spawn class 0x%02X from %s: object %08X handle %08X vt %08X at (%.0f, %.0f, %.0f) heading %.0f (asked %.0f), +0xE4 %08X",
         r.cls, from.c_str(), obj, handle, pk32(obj + 0x80), pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0), got, heading,
         pk32(obj + 0xE4));
    if (const u32 vt = pk32(obj + 0x80); guestPtr(vt) && pk32(vt + 0x0C) == kSpaceDebrisUpdate) {
        std::erase_if(s_tumbles, [](const Tumble& t) { return !guestPtr(t.obj) || pk32(t.obj + 0x80) != t.vt || (pk32(t.obj) & 2u); });
        s_tumbles.push_back({obj, vt, float(pkf(obj + 0x128)), float(pkf(obj + 0x12C))});
    }
    // a custom level's wingman (spawnWingman): the game's wingman setup puts it by the level's player_StartPosition
    // record (the host's start, kept in a bare level), far from where the player flies in (2026-12-10: "no
    // wingmen"). Put where it was asked, beside the player, turned and moving as the player is.
    if (r.mod == "wingmen" && r.hasPos) {
        const u32 craft = pk32(kPlayer);
        if (guestPtr(craft))
            for (u32 k = 0; k < 0x24; k += 4) wr32(obj + 0x84 + k, pk32(craft + 0x84 + k));  // (its rows: the player's)
        for (int i = 0; i < 3; i++) wrf(obj + 0xA8 + u32(i) * 4, r.pos[i]);
        if (guestPtr(craft))
            for (u32 k = 0xB4; k <= 0xC0; k += 4) wr32(obj + k, pk32(craft + k));  // (velocity and speed)
        logf("spawn", "world.spawn wingman %08X moved beside the player to (%.0f, %.0f, %.0f)", handle, r.pos[0], r.pos[1], r.pos[2]);
    }
    // asleep (2026-12-01: a spawned TIE bomber shouldn't start shooting; scripts wake it): the game's own flag,
    // ObjectListUpdate 7FC0C994 skips the Update (vt +0x0C) of objects with +0 & 0x10
    if (r.cls == 0x87 && r.flock.on) logFlock(obj, "made");
    objects::applyStats(obj, r.stats);  // (the EDIT STATS changes of the object it is made again for: Stop, a stand-in)
    if (!r.pickupColor.empty() && ::rt::pickup::isPickup(obj)) ::rt::pickup::setColor(obj, r.pickupColor);
    if (r.hasRot)
        for (int i = 0; i < 9; i++) wrf(obj + 0x84 + 4 * u32(i), r.rot[i]);
    if (mirrored) {
        // (the first spawn of a session learns the record's yaw sign: it came out mirrored. 2026-12-08: the
        // first saved flight group loaded with its fighters facing the other way. Turned to the heading asked: the
        // object itself unless its turn was written above, and a flight group's fighters round the leader)
        const double d = (heading - got) * kDeg, cd = std::cos(d), sd = std::sin(d);
        const auto turnRows = [&](u32 o) {
            for (u32 row = 0; row < 3; row++) {
                const u32 a = o + 0x84 + 12 * row;
                const double x = pkf(a), z = pkf(a + 8);
                wrf(a, x * cd + z * sd), wrf(a + 8, -x * sd + z * cd);
            }
        };
        if (!r.hasRot) turnRows(obj);
        if (r.cls == 0x87 && r.flock.on) {
            const double lx = pkf(obj + 0xA8), lz = pkf(obj + 0xB0);
            for (const u32 m : flockMembers(obj)) {
                if (!guestPtr(m)) continue;
                turnRows(m);
                const double x = pkf(m + 0xA8) - lx, z = pkf(m + 0xB0) - lz;
                wrf(m + 0xA8, lx + x * cd + z * sd), wrf(m + 0xB0, lz - x * sd + z * cd);
            }
        }
        logf("spawn", "world.spawn class 0x%02X: came out mirrored (heading %.0f, asked %.0f): turned to it", r.cls, got, heading);
    }
    if (r.custom) {  // (before anything keeps its vtable: pins, holds)
        const CustomCopy* k = customCopy(r.cls);
        const u32 vt = pk32(obj + 0x80);
        u32 size = 0;
        for (const auto& [v, n] : k->vts)
            if (v == vt) size = n;
        if (!size) {
            offDormant(obj), ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
            char vh[12];
            snprintf(vh, sizeof vh, "%08X", vt);
            why = std::string("its _custom copy is made from another kind of object (vtable ") + vh + ")";
            logf("spawn", "world.spawn class 0x%02X custom: vtable %08X is not one %s is made from: removed", r.cls, vt, k->id);
            return 0;
        }
        auto it = std::find_if(s_customVts.begin(), s_customVts.end(), [&](const auto& e) { return e.first == vt; });
        if (it == s_customVts.end()) {
            const u32 clone = ::rt::control::guestCall(c, gfn::ObjectNew, size);
            if (!guestPtr(clone)) {
                offDormant(obj), ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
                why = "no memory for its _custom copy";
                return 0;
            }
            for (u32 i = 0; i < size; i += 4) wr32(clone + i, pk32(vt + i));
            for (const auto& [off, fn] : k->slots) wr32(clone + off, fn);
            s_customVts.emplace_back(vt, clone);
            it = s_customVts.end() - 1;
            logf("spawn", "%s: vtable %08X cloned at %08X (%s)", k->id, vt, clone, k->why);
        }
        wr32(obj + 0x80, it->second);
        shuttle::madeCustom(obj, r.cls);  // (the landers: their landing script off)
    }
    if (!r.act) hold(c, obj, r.cls);
    if (r.frozen) setAsleep(obj, true);
    // (a flight group made to run at once, e.g. a HIDDEN FOR CUTSCENE one the graph calls: the game makes its fighters
    //  asleep (+0 & 0x10, waiting for the mission to switch them on), so the group's steering turned them on the spot
    //  and they never flew: "spinning around" behind the Star Destroyer, 2026-12-11. Placed ones are woken with
    //  their group by keepFlockMembers; these have no one else to wake them)
    if (r.act && !r.frozen && r.cls == 0x87 && r.flock.on)
        for (const u32 m : flockMembers(obj))
            if (guestPtr(m) && (pk32(m) & 0x10u)) setAsleep(m, false);
    if (!r.skin.empty()) skinFxSafe(obj, r.cls);
    if (r.engineSfx >= 0) setEngineSound(c, obj, r.cls, u32(r.engineSfx));
    rt::track::noteObject(obj, r.cls, "world.spawn");  // (the free camera picks it: not every class reaches StatsObjectAdded)
    std::vector<std::string> used = classModels(r.cls);
    if (!r.model.empty()) used.push_back(r.model);
    if (!r.skin.empty()) used.push_back(r.skin);
    if (r.flock.on) {  // (its members' models: the donor pack stays while the flight group is here)
        for (const std::string& m : classModels(r.flock.craft)) used.push_back(m);
        if (!r.flock.tplRef.model.empty()) used.push_back(r.flock.tplRef.model);
    }
    s_spawned.push_back({handle, r.cls, r.mod, from, r.frozen, obj, std::move(used), r.from, r.model, r.free, r.keepId, r.skin, r.engineSfx, r.act, r.custom, r.followPath, r.followSpeed, r.flock});
    s_spawned.back().uid = r.uid;
    s_spawned.back().landed = r.landed;
    s_spawned.back().scripts = r.scripts;
    s_spawned.back().fog = r.fog;
    s_spawned.back().entity = r.entity;
    if (!r.entity.empty()) skins::applyEntity(obj, r.cls, r.entity);
    noteParts(c, handle, obj, r.cls, madeWith, r.scripts, created);
    return handle;
}

// a record's ties to the rest of its level: the path it follows (+pathOffset), the links list (+0x34) and links to
// other records (kClassLinks). A disc record's ones name another level's things; a level record's ones are real
// (Hoth's walkers walk their mission path), cut when world.spawn asks for a free object (free = true).
void cutLevelTies(u32 copy, u32 size, u32 cls) {
    if (pk32(copy + 0x34)) {
        logf("spawn", "world.spawn class 0x%02X: record links list (+0x34) cleared", cls);
        wr32(copy + 0x34, 0);
    }
    if (const u32 po = pathOffset(cls); po && po + 4 <= size && pk32(copy + po)) {
        logf("spawn", "world.spawn class 0x%02X: path %08X (+0x%X) cleared", cls, pk32(copy + po), po);
        wr32(copy + po, 0);
    }
    for (const ClassLinks& l : kClassLinks) {
        if (l.cls != cls) continue;
        for (u32 off : l.offs) {
            if (!off || off + 4 > size || !pk32(copy + off)) continue;
            logf("spawn", "world.spawn class 0x%02X: link %u (+0x%X) cleared", cls, pk32(copy + off) & 0xFFFF, off);
            wr32(copy + off, 0);
        }
    }
}

// Records (our copies, lent parts, the lent table) come from the game's heap, the heap extension first, not from
// ObjectNew: ObjectNew also counts down the game's object slots ([0x7FDE984C] + 0x26E, ObjectDelete counts back up),
// and once they run out it removes a spare object, or with none left loops for ever (ObjectFreeSpare? 7FC0D2CC:
// 2026-12-05, MAKE PICTURES froze on the 63rd class: every spawn had kept 2-14 slots for records it never gave back).
u32 recordAlloc(Ctx& c, u32 size) {
    heapExtFirst(true);
    const u32 p = ::rt::control::guestCall(c, gfn::HeapAlloc, size, 0);
    heapExtFirst(false);
    if (guestPtr(p)) s_recCopies.insert(p);
    return p;
}
// the game's object slots left (ObjectNew hangs at 1; a spawn needs a few for the object and its parts)
constexpr gaddr::GameAddr kObjectSlots{0x7FDE9AB8u};  // u16 at 0x7FDE9ABA ([0x7FDE984C] + 0x26E)
constexpr u32 kSlotsNeeded = 24;
u32 objectSlotsLeft() { return pk32(kObjectSlots) & 0xFFFF; }

// a copy of one of the level's own records (relocated already: its pointers point into the original)
u32 spawnFromLevel(Ctx& c, Req& r, u32 rec, std::string& why) {
    if (objectSlotsLeft() < kSlotsNeeded) {  // (ObjectNew would hang the game)
        why = "the game has no object slots left (remove some objects)";
        logf("spawn", "world.spawn class 0x%02X: only %u object slots left, not made", r.cls, objectSlotsLeft());
        return 0;
    }
    const u32 s = pk32(rec + 8);
    const u32 size = s >= 0x40 && s <= kMaxRecord ? (s + 3) & ~3u : 0x100u;
    const u32 copy = recordAlloc(c, size + 0x20);
    if (!guestPtr(copy)) {
        why = "the game's heap gave no block";
        return 0;
    }
    for (u32 k = 0; k < size; k += 4) wr32(copy + k, pk32(rec + k));
    if (r.free || r.flock.on) cutLevelTies(copy, size, r.cls);
    return spawnRecord(c, r, copy, size, r.free ? "this level (free)" : "this level", why);
}

// a copy of a record read from another level's "dat", relocated as LevelSpawnSetup relocates its records
// a guest copy of a record read from a level's "dat" (0x20 bytes more for a skin's name), relocated as
// LevelSpawnSetup relocates its records, its ties to that level cut. 0 and why when it can't be made.
u32 discRecordCopy(Ctx& c, const std::vector<u8>& b, u32 cls, u32& size, std::string& why) {
    size = u32(std::min<size_t>(b.size(), kMaxRecord)) & ~3u;
    if (size < 0x50) {
        why = "the record on the disc is too short";
        return 0;
    }
    const u32 copy = recordAlloc(c, size + 0x20);
    if (!guestPtr(copy)) {
        why = "the game's heap gave no block";
        return 0;
    }
    for (u32 k = 0; k < size; k++) wr8(copy + k, b[k]);
    auto reloc = [&](u32 off) {
        const u32 v = pk32(copy + off);
        if (!v) return;
        if (v < size) wr32(copy + off, copy + v);
        else {
            wr32(copy + off, 0);  // (points outside the record: a path or list elsewhere in that level's dat)
            logf("spawn", "world.spawn class 0x%02X: record +0x%X (0x%X) points outside the record, cleared", cls, off, v);
        }
    };
    reloc(0x0C);
    // +0x34: a list of links to other records of that level (u16 indexes into its record table), walked every frame
    // by RecordLinksUpdate? 7FC23008 for moving objects (AiMoveStep? 7FCE54F8, mover +4 = the record): here they
    // name other records or garbage (2026-12-01: the blockade runner crashed reading 3E99999A). None.
    wr32(copy + 0x38, 0);
    if (!(pk32(copy + 0x3C) & 2)) reloc(0x4C);
    cutLevelTies(copy, size, cls);  // (always: they name that level's things)
    return copy;
}
// a lent part record's own death / hit scripts off (RecordInfo +0x18 / +0x20, as a spawned record's): they are the
// original mission's (Endor's shield generators: counter 08 += 1, then A24 on the bridge record 0x2C), and the
// records they name aren't in this level, so ScriptRun read a gone record (2026-12-10: crash shooting a Star
// Destroyer's shield bubble, 7FC1FF94 < A24 < ObjectDamage). A mission script watches the parts itself (world.parts)
void noRecordScripts(Ctx& c, u32 rec, u32 size) {
    if (const u32 info = ::rt::control::guestCall(c, gfn::RecordInfo, rec); guestPtr(info) && info >= rec && info + 0x24 <= rec + size) {
        wr32(info + 0x18, 0);  // no death script
        wr32(info + 0x20, 0);  // no hit script
    }
}

// A record's parts (2026-12-05: "the star destroyer is covered in buildings", a Bespin balloon had a building
// where its flames go, a many-part building came out as a Tatooine house): a record names other records of its own
// level part by number, a u16 index into that part's record table (index from 1; the part makers AttachedPartCreate?
// 7FCDD40C / AttachedPartsCreateMany? 7FCDD260 read [table + 4 * (ref - 1)] when the object is made). A record copied
// from the disc keeps those numbers, which name this level's records: the host's houses. So while it is made the game
// reads a table of its own: this level's records, with ours in the slots it names (copies of its own part's records,
// and theirs in turn). Which words are numbers isn't known per class: any word in 1..0xFFFE past the header that names
// a record with a model of that part counts (a count that looks like one only costs a copy). The guest table is
// put back right after; the copies stay (the parts' objects keep them).
struct LentTable {
    u32 tables = 0, table = 0, count = 0;  // what goes back: [kLevelTables] + 0x54 / + 0x50
    u32 ours = 0;                          // the guest table (freed once the object is made)
    int lent = 0;
};
LentTable lendParts(Ctx& c, const Req& r, u32 copy, u32 size) {
    LentTable lt;
    if (r.cls == 0x87 || r.ref.level < 0) return lt;  // (a flight group lends its template itself)
    std::map<u32, u32> lent;  // number -> our copy
    std::vector<std::pair<u32, u32>> todo{{copy, size}};
    std::string names;
    for (size_t i = 0; i < todo.size() && lent.size() < 64; i++) {
        const auto [rec, sz] = todo[i];
        for (u32 off = 0x50; off + 4 <= sz && lent.size() < 64; off += 4) {
            const u32 v = pk32(rec + off);
            if (v == 0 || v >= 0xFFFF || lent.count(v)) continue;
            assets::RecordRef rr;
            if (!assets::recordAt(r.ref.level, r.ref.part, v, rr) || rr.model.empty()) continue;
            const std::vector<u8> b = assets::recordBytes(rr);
            u32 psz = 0;
            std::string why;
            const u32 pc = b.empty() ? 0 : discRecordCopy(c, b, rr.cls, psz, why);
            if (!pc) continue;
            wr32(pc + 4, 0xFFFF0000u | (pk32(pc + 4) & 0xFFFF));  // (no script id)
            wr32(pc + 0x3C, pk32(pc + 0x3C) & ~0x80000u);        // (whole, not its wreck)
            noRecordScripts(c, pc, psz);
            // its class, if this level has none of it; not while its model isn't loaded: that preload finds none of its
            // clips / models, and as the game runs a class's preload once a level, its own spawn later skips it (
            // 2026-12-09: the Imperial radar 0x5C lent its AT-AT record before the AT-AT's pack came: AT-ATs slid)
            if (assets::modelLoaded(rr.model)) ::rt::control::guestCall(c, ClassPreload, pc);
            else logf("spawn", "world.spawn class 0x%02X: lent record #%u (class 0x%02X, %s) not preloaded: its model isn't loaded", r.cls, v, rr.cls, rr.model.c_str());
            lent[v] = pc;
            todo.push_back({pc, psz});
            char one[64];
            snprintf(one, sizeof one, "%s#%u 0x%02X %s", names.empty() ? "" : ", ", v, rr.cls, rr.model.c_str());
            names += one;
        }
    }
    const u32 tables = pk32(kLevelTables);
    if (!guestPtr(tables)) return lt;
    const u32 table = pk32(tables + 0x54), count = guestPtr(pk32(tables + 0x54)) ? pk32(tables + 0x50) : 0u;
    // records its init finds by class in the level (LevelRecordIndex? 7FC1EEA8: the first of that class in the table,
    // its number from its +4), not by a number in the record: the Star Destroyer's ion cannons (SD init 7FD96A14 makes
    // the level's first 0x2C record on 8 nodes; 2026-12-06: none on a Star Destroyer in a custom level).
    // Lent (when this level has none) from the same part, numbered after the table
    struct FoundByClass {
        u32 cls, part;
    };
    constexpr FoundByClass kFoundByClass[] = {{0x28, 0x2C}};
    std::vector<u32> found;
    for (const FoundByClass& f : kFoundByClass) {
        if (f.cls != r.cls) continue;
        bool here = false;
        for (u32 k = 0; k < count && !here; k++)
            if (const u32 e = pk32(table + 4 * k); guestPtr(e) && (pk32(e) >> 16) == f.part) here = true;
        if (here) continue;
        for (const assets::RecordRef& rr : assets::records(f.part)) {
            if (rr.level != r.ref.level || rr.part != r.ref.part) continue;
            const std::vector<u8> b = assets::recordBytes(rr);
            u32 psz = 0;
            std::string why;
            const u32 pc = b.empty() ? 0 : discRecordCopy(c, b, rr.cls, psz, why);
            if (!pc) break;
            wr32(pc + 0x3C, pk32(pc + 0x3C) & ~0x80000u);  // (whole, not its wreck)
            noRecordScripts(c, pc, psz);
            ::rt::control::guestCall(c, ClassPreload, pc);
            found.push_back(pc);
            char one[64];
            snprintf(one, sizeof one, "%s#%u 0x%02X %s (by class)", names.empty() ? "" : ", ", rr.index, rr.cls, rr.model.c_str());
            names += one;
            break;
        }
    }
    if (lent.empty() && found.empty()) return lt;
    u32 n = std::max(count, lent.empty() ? 0u : lent.rbegin()->first);
    for (const u32 pc : found) wr32(pc + 4, ((n + 1) << 16) | (pk32(pc + 4) & 0xFFFF)), n++;  // (its number: the slot)
    // (+8: a stand-in for the slots nobody fills, so a walk by class (LevelRecordIndex) reads a record, class 0xFFFF)
    const u32 ours = recordAlloc(c, n * 4 + 8);
    if (!guestPtr(ours)) return lt;
    const u32 blank = ours + n * 4;
    wr32(blank, 0xFFFF0000u), wr32(blank + 4, 0xFFFF0000u);
    for (u32 k = 0; k < n; k++) wr32(ours + 4 * k, k < count && guestPtr(pk32(table + 4 * k)) ? pk32(table + 4 * k) : blank);
    for (const auto& [v, pc] : lent) wr32(ours + 4 * (v - 1), pc);
    for (size_t i = 0; i < found.size(); i++) wr32(ours + 4 * (n - found.size() + i), found[i]);
    lt.tables = tables, lt.table = table, lt.count = pk32(tables + 0x50), lt.lent = int(lent.size() + found.size()), lt.ours = ours;
    wr32(tables + 0x54, ours);
    wr32(tables + 0x50, n);
    logf("spawn", "world.spawn class 0x%02X from l%02d/%02d: %d of its part's records lent while it is made: %s", r.cls,
         r.ref.level, r.ref.part, lt.lent, names.c_str());
    return lt;
}

u32 spawnFromDisc(Ctx& c, Req& r, std::string& why) {
    if (objectSlotsLeft() < kSlotsNeeded) {  // (ObjectNew would hang the game)
        why = "the game has no object slots left (remove some objects)";
        logf("spawn", "world.spawn class 0x%02X: only %u object slots left, not made", r.cls, objectSlotsLeft());
        return 0;
    }
    u32 size = 0;
    const u32 copy = discRecordCopy(c, *r.bytes, r.cls, size, why);
    if (!copy) return 0;
    char from[32];
    snprintf(from, sizeof from, "l%02d/%02d #%u", r.ref.level, r.ref.part, r.ref.index);
    const LentTable lt = lendParts(c, r, copy, size);
    const u32 h = spawnRecord(c, r, copy, size, from, why);
    if (lt.tables) {
        wr32(lt.tables + 0x54, lt.table), wr32(lt.tables + 0x50, lt.count);
        ::rt::control::guestCall(c, gfn::OperatorDelete, lt.ours);
    }
    return h;
}

// one step of a request: true = done (finished either way)
bool step(Ctx& c, Req& r, double dt) {
    r.waited += dt;
    if (r.waited > kResolveTimeout) {
        finish(r, 0, "timed out (the disc index or the object's assets took too long)");
        return true;
    }
    // (not while the player isn't flying: wait; a custom level in edit mode has no craft at all, so it spawns then:
    // the Hangar shows spawned ships with no craft, 2026-12-02. A custom mission's load (CustomMissionRun's
    // loading frames) makes its saved objects with the craft already made but in its start fly-in (state 8), as an
    // official mission's objects are all there before its first frame: waiting for state 0 there never ended, the
    // load waits for the spawns (level::readyToShow), 2026-12-10 "when I load ison through custom mission, it hangs")
    // A custom level's two wingmen are made in its fly-in (state 8) too, to fly in with the player (custom_level.cpp)
    const bool flyIn = guestPtr(pk32(kPlayer)) && pk32(pk32(kPlayer) + 0x370) == 8;
    if (!playerCraft() && !playmode::craftless() && !(cmission::loading() && guestPtr(pk32(kPlayer))) &&
        !(r.mod == "wingmen" && flyIn))
        return false;
    std::string why;
    // 0. the skin's model (a donor pack from the level that has it: l02/02 has the Naboo fighter, Slave I, Rudi's car)
    if (!r.skin.empty() && !r.skinReady) {
        if (assets::modelLoaded(r.skin)) {
            r.skinReady = true;
        } else if (!r.skinTicket) {
            if (!assets::indexReady()) {
                if (const std::string e = assets::indexError(); !e.empty()) {
                    finish(r, 0, "the disc index could not be built: " + e);
                    return true;
                }
                return false;
            }
            if (assets::models(r.skin).empty()) {
                finish(r, 0, "no level on the disc has the model \"" + r.skin + "\"");
                return true;
            }
            r.skinTicket = assets::requestModels({r.skin}, -1);
            logf("spawn", "world.spawn class 0x%02X: skin \"%s\" brought over", r.cls, r.skin.c_str());
            return false;
        } else {
            std::string tw;
            const assets::Ticket t = assets::ticket(r.skinTicket, &tw);
            if (t == assets::Ticket::Failed) {
                finish(r, 0, "its skin could not be brought over: " + tw);
                return true;
            }
            if (t != assets::Ticket::Ready) return false;
            if (!assets::modelLoaded(r.skin)) {
                finish(r, 0, "its skin \"" + r.skin + "\" is not loaded");
                return true;
            }
            r.skinReady = true;
        }
    }
    // 0b. a flight group's member template (kFlockTemplates): its record from the disc, its models from that level
    if (r.flock.on && !r.flock.tplReady) {
        if (!r.flock.tplBytes) {
            if (!assets::indexReady()) {
                if (const std::string e = assets::indexError(); !e.empty()) {
                    finish(r, 0, "the disc index could not be built: " + e);
                    return true;
                }
                return false;
            }
            const FlockTemplate* t = flockTemplateOf(r.flock.craft);
            const assets::RecordRef* pick = nullptr;
            const std::vector<assets::RecordRef> refs = t ? assets::records(r.flock.craft) : std::vector<assets::RecordRef>{};
            for (const auto& ref : refs)
                if (ref.level == t->level && ref.part == t->part && ref.index == t->index) pick = &ref;
            if (!pick) {
                std::string known;
                for (const FlockTemplate& k : kFlockTemplates) {
                    char h[8];
                    snprintf(h, sizeof h, "0x%02X", k.cls);
                    known += (known.empty() ? "" : " ") + std::string(h);
                }
                finish(r, 0, t ? "its member template isn't on this disc" : "no flight group template for that craft class (known: " + known + ")");
                return true;
            }
            r.flock.tplRef = *pick;
            r.flock.tplBytes = std::make_shared<std::vector<u8>>();
            r.flock.tplState = std::make_shared<std::atomic<int>>(0);
            std::thread([ref = r.flock.tplRef, out = r.flock.tplBytes, st = r.flock.tplState] {
                *out = assets::recordBytes(ref);
                *st = out->empty() ? 2 : 1;
            }).detach();
            std::vector<std::string> need;
            if (!pick->model.empty() && !assets::modelLoaded(pick->model)) need.push_back(pick->model);
            for (const std::string& m : classModels(r.flock.craft))
                if (!assets::modelLoaded(m) && !assets::models(m, pick->level).empty() &&
                    std::none_of(need.begin(), need.end(), [&](const std::string& n) { return sameName(n, m); }))
                    need.push_back(m);
            r.flock.tplNeed = need;
            if (!need.empty()) r.flock.tplTicket = assets::requestModels(need, pick->level);
            logf("spawn", "world.spawn flock: member template l%02d/%02d #%u, model \"%s\"", pick->level, pick->part, pick->index,
                 pick->model.c_str());
            return false;
        }
        if (*r.flock.tplState == 2) {
            finish(r, 0, "its member template could not be read from the disc");
            return true;
        }
        if (r.flock.tplTicket) {
            std::string tw;
            const assets::Ticket t = assets::ticket(r.flock.tplTicket, &tw);
            if (t == assets::Ticket::Failed) {
                finish(r, 0, "its members' model could not be brought over: " + tw);
                return true;
            }
            if (t != assets::Ticket::Ready) return false;
        }
        if (*r.flock.tplState != 1) return false;
        for (const std::string& m : r.flock.tplNeed)
            if (!assets::modelLoaded(m)) {
                finish(r, 0, "its members' model \"" + m + "\" is not loaded");
                return true;
            }
        r.flock.tplReady = true;
    }
    if (!r.resolved) {
        // 1. the level's own record, when its model is loaded
        if (r.from < 0 || r.from == cmission::gameLevel())
            if (const u32 rec = levelRecord(r.cls)) {
                const std::string m = recordModelUnused(r.cls) ? std::string() : memRecordModel(rec);
                const auto cm = classModels(r.cls);
                const bool codeModels = std::all_of(cm.begin(), cm.end(), [](const std::string& n) { return assets::modelLoaded(n); });
                if ((r.model.empty() || sameName(m, r.model)) && (m.empty() || assets::modelLoaded(m)) && codeModels) {
                    const u32 h = spawnFromLevel(c, r, rec, why);
                    finish(r, h, why);
                    return true;
                }
            }
        // 2. a record from the disc (and its model from that level)
        if (!assets::indexReady()) {
            if (const std::string e = assets::indexError(); !e.empty()) {
                finish(r, 0, "the disc index could not be built: " + e);
                return true;
            }
            return false;
        }
        std::vector<assets::RecordRef> refs = assets::records(r.cls);
        if (r.from >= 0) std::stable_sort(refs.begin(), refs.end(), [&](auto& a, auto& b) { return (a.level == r.from) > (b.level == r.from); });
        const assets::RecordRef* pick = nullptr;
        for (const auto& ref : refs)
            if ((r.model.empty() || sameName(ref.model, r.model)) &&
                (recordModelUnused(r.cls) || ref.model.empty() || !assets::models(ref.model, ref.level).empty())) {
                pick = &ref;
                break;
            }
        if (!pick) {
            finish(r, 0, refs.empty()         ? "no level on the disc has a record of this class"
                         : !r.model.empty() ? "no record of this class on the disc has the model \"" + r.model + "\""
                                            : "no level on the disc has this class's model");
            return true;
        }
        r.ref = *pick;
        r.model = recordModelUnused(r.cls) ? std::string() : pick->model;  // (the name as the record has it)
        r.resolved = true;
        r.bytes = std::make_shared<std::vector<u8>>();
        r.bytesState = std::make_shared<std::atomic<int>>(0);
        std::thread([ref = r.ref, out = r.bytes, st = r.bytesState] {
            *out = assets::recordBytes(ref);
            *st = out->empty() ? 2 : 1;
        }).detach();
        std::vector<std::string> need;
        if (!r.model.empty() && !assets::modelLoaded(r.model)) need.push_back(r.model);
        for (const std::string& m : classModels(r.cls))  // (the ones its code asks for by name)
            if (!assets::modelLoaded(m) && !assets::models(m, r.ref.level).empty() &&
                std::none_of(need.begin(), need.end(), [&](const std::string& n) { return sameName(n, m); }))
                need.push_back(m);
        r.need = need;
        if (!need.empty()) r.ticket = assets::requestModels(need, r.ref.level);
        std::string brought;
        for (const std::string& n : need) brought += (brought.empty() ? "" : ", ") + n;
        logf("spawn", "world.spawn class 0x%02X: record l%02d/%02d #%u, model \"%s\"%s%s", r.cls, r.ref.level, r.ref.part, r.ref.index,
             r.model.c_str(), brought.empty() ? "" : "; brought over: ", brought.c_str());
        return false;
    }
    // 3. waiting for the record's bytes and the donor pack
    if (*r.bytesState == 2) {
        finish(r, 0, "the record could not be read from the disc");
        return true;
    }
    if (r.ticket) {
        std::string tw;
        const assets::Ticket t = assets::ticket(r.ticket, &tw);
        if (t == assets::Ticket::Failed) {
            finish(r, 0, "its model could not be brought over: " + tw);
            return true;
        }
        if (t != assets::Ticket::Ready) return false;
    }
    if (*r.bytesState != 1) return false;
    for (const std::string& m : r.need)
        if (!assets::modelLoaded(m)) {
            finish(r, 0, "its model \"" + m + "\" is not loaded");
            return true;
        }
    const u32 h = spawnFromDisc(c, r, why);
    finish(r, h, why);
    return true;
}

}  // namespace

namespace detail {
bool inMission();
std::string queue(Req&& r);
}  // namespace detail
void parkWaiting();  // (HIDDEN FOR CUTSCENE, below callWaiting)
void forgetWaiting();

// ---- objects made for a tool (world_spawn.h spawnFrozen) -------------------------------------------------------
std::string spawnFrozen(u32 cls, const std::string& who, SpawnDone done) {
    Req r;
    r.cls = cls;
    r.frozen = true;
    r.mod = who;
    if (done)
        r.cdone = [done](const Req& q, u32 h, const std::string& why) { done(h, why, q.madeFrom, q.madeModel); };
    return detail::queue(std::move(r));
}
void despawn(u32 handle) { s_despawns.push_back(handle); }
bool canConstruct(u32 cls) { return constructible(cls); }
bool inMission() { return detail::inMission(); }

// level_assets.cpp asks before a donor pack makes room: is this model on an object world.spawn made, or wanted by a
// spawn still on its way?
bool modelInUse(const std::string& m) {
    for (const Spawned& sp : s_spawned)
        for (const std::string& n : sp.models)
            if (sameName(n, m)) return true;
    for (const Req& r : s_reqs) {
        if (!r.model.empty() && sameName(r.model, m)) return true;
        if (!r.skin.empty() && sameName(r.skin, m)) return true;
        for (const std::string& n : r.need)
            if (sameName(n, m)) return true;
        for (const std::string& n : classModels(r.cls))
            if (sameName(n, m)) return true;
    }
    return false;
}

// (below: a played level's saved objects, loadPlaced; letting placed objects go, as FLY does)
std::vector<u32> s_loadedPlay;  // a played level's saved objects (ids): let go once all of them are made (frame)
void letGoPlaced(const std::function<bool(const Spawned&)>& only = {});

// The radar draws the objects tagged 0x26 red, 0x25 green, 0x27 blue (RadarBlipsGather? 7FCD4A2C); 0x28, the game's own
// "not drawn" kind 3, keeps an object off it (ObjectSetRadarKind? 7FCDC6A0, the tag's entry at +0xF8). Looked at every
// frame: a part made later or a blip a mission script gives back goes too.
static void radarFrame(Ctx& c) {
    if (s_radarAsked.empty() && s_radarOff.empty()) return;
    const auto live = [](const RadarOff& r) { return r.obj && liveObject(r.obj) && pk32(r.obj + 0x14) == r.handle; };
    std::erase_if(s_radarAsked, [&](const RadarOff& r) { return !live(r); });
    std::erase_if(s_radarOff, [&](const RadarOff& r) { return !live(r); });
    std::vector<u32> want;
    for (const RadarOff& r : s_radarAsked) {
        want.push_back(r.obj);
        for (const PartsOf& po : s_parts)
            if (spawnedObject(po.handle) == r.obj)
                for (const Part& pt : po.parts)
                    if (const u32 p = objectFromHandle(pt.handle); p && liveObject(p) && pk32(p + 0x80) == pt.vt) want.push_back(p);
    }
    const auto setKind = [&](u32 obj, u32 kind) { ::rt::control::guestCall(c, gfn::ObjectSetRadarKind, obj, kind); };
    for (const u32 obj : want) {
        int kind = -1;  // (the blip it shows now; ObjectHasTag? 7FC0D7E0: tags at +0x48, count byte +0x79)
        for (u32 i = 0, n = pk32(obj + 0x78) >> 16 & 0xFF; i < n && i < 12; i++) {
            const u32 t = pk32(obj + 0x48 + 4 * i);
            if (t == 0x26u) kind = 0;
            else if (t == 0x25u) kind = 1;
            else if (t == 0x27u) kind = 2;
        }
        if (kind < 0) continue;
        std::erase_if(s_radarOff, [&](const RadarOff& r) { return r.obj == obj; });
        s_radarOff.push_back({obj, pk32(obj + 0x14), u32(kind), pk32(obj + 8)});
        setKind(obj, 3);
        logf("spawn", "object %08X (class %02X) hidden from the radar (its blip was kind %d)", obj, track::objectClass(obj), kind);
    }
    std::erase_if(s_radarOff, [&](const RadarOff& r) {
        if (std::find(want.begin(), want.end(), r.obj) != want.end()) return false;
        // (its own blip again, or its new side's when that changed meanwhile: the rule of world.set_team)
        const u32 team = pk32(r.obj + 8), level = pk32(gaddr::kCurrentLevel);
        const bool empireLevel = level == 16 || level == 17;
        setKind(r.obj, team == r.team || (team != 1 && team != 2) ? r.kind : (team == 2) != empireLevel ? 0u : 1u);
        logf("spawn", "object %08X back on the radar", r.obj);
        return true;
    });
}
void frame(Ctx& c, bool inMission, double dt) {
    guns::frame(dt, inMission);  // (learns the kinds of AI guns; mission end: forgets swaps)
    if (!inMission) {
        if (s_inMission) {
            s_destroyMode = DestroyMode::Instant;
            std::vector<Req> left;
            left.swap(s_reqs);
            for (Req& r : left) finish(r, 0, "the mission ended");
            s_despawns.clear();
            s_testOn = false, s_testMade.clear(), s_testLeft.clear(), s_clearShots = false;
            s_freezes.clear();
            s_spawned.clear();
            s_nextUid = 0;  // (a level's objects are numbered 1, 2, ... in the order it places them, each time)
            s_loadedPlay.clear();
            s_savedRaw.clear(), s_unmade.clear();  // (after the finish above: a level that ends is not saved again)
            s_stash.clear(), s_away.clear();
            s_layout.clear();
            s_scene = false;
            s_asleep.clear();
            s_tumbles.clear();
            s_hidden.clear();
            s_noDraw.clear();
            s_muted.clear();
            s_unpowered.clear();
            s_emitters.clear();
            s_pinned.clear();
            s_held.clear();
            s_holds.clear();
            s_updateOnce.clear();
            s_customVts.clear();
            s_gunSwaps.clear();
            s_fires.clear();
            s_ends.clear();
            s_launches.clear();
            s_shots.clear();
            hardpoints::clearShotGroups();
            s_poses.clear();
            s_propsSaid.clear();
            s_teams.clear();
            s_teamWatch.clear();
            s_radarAsked.clear();
            s_radarOff.clear();
            s_runnerGuns.clear();
            s_parts.clear();
            s_puppets.clear();
            s_puppetReqs.clear();
            forgetWaiting();
        }
        s_inMission = false;
        return;
    }
    if (!s_inMission) assets::startIndex();  // (built once per run, in the background, so the first spawn is quick)
    s_inMission = true;
    assets::frame(c);  // donor packs that finished building
    if (std::exchange(s_clearShots, false)) clearShots(c);
    if (!s_despawns.empty()) {
        // (the removal queue: world.despawn, a play test's Stop taking its world.spawn objects away before the placed ones
        //  are made again, a ship's parts going with it. Logged in the spawn log: "world.despawn" in the Lua log after a
        //  Stop read as the editor removing objects)
        std::vector<u32> d;
        d.swap(s_despawns);
        std::string gone;
        int removed = 0;
        for (const u32 h : d)
            if (const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, h); guestPtr(obj)) {
                // a flight group's members go with it (OBJflock::Destroy 7FCF0010 leaves them flying, pointing at it).
                // Only members still alive: their handle (+0x14) still gives the same object
                if (pk32(obj + 0x80) == kFlockVtable)
                    if (const u32 arr = pk32(obj + 0x130); guestPtr(arr))
                        for (u32 i = 0, n = pk32(obj + 0x128) & 0xFFFF; i < n && i < 32; i++)
                            if (const u32 m = pk32(arr + 4 * i); guestPtr(m) && ::rt::control::guestCall(c, gfn::HandleToObject, pk32(m + 0x14)) == m)
                                stopSounds(c, m), offDormant(m), ::rt::control::guestCall(c, gfn::ObjectRemove, m);
                for (const u32 gun : runnerGuns(c, obj)) offDormant(gun), ::rt::control::guestCall(c, gfn::ObjectRemove, gun);  // (a blockade runner's guns)
                // (a flight group whose last member went is gone already: its members' Remove took it along, and calling
                //  Remove on it again jumped to 0, FATAL in ObjectRemove? lr 7FC0D00C, 2026-12-06 log 05-35-27)
                if (::rt::control::guestCall(c, gfn::HandleToObject, h) == obj) stopSounds(c, obj), offDormant(obj), ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
                if (++removed <= 8) {
                    char one[12];
                    snprintf(one, sizeof one, "%s%08X", gone.empty() ? "" : " ", h);
                    gone += one;
                }
            }
        if (removed) logf("spawn", "removed %d object(s): %s%s", removed, gone.c_str(), removed > 8 ? " ..." : "");
    }
    if (!s_testLeft.empty()) {  // (Stop: the play test's leftover effects; only if a handle still gives the object)
        std::vector<u32> d;
        d.swap(s_testLeft);
        int removed = 0;
        for (const u32 obj : d) {
            if (!guestPtr(obj) || (pk32(obj) & 2u) || std::find(std::begin(kTestEffectVts), std::end(kTestEffectVts), pk32(obj + 0x80)) == std::end(kTestEffectVts))
                continue;
            for (const u32 off : {0x0Cu, 0x14u})
                if (const u32 h = pk32(obj + off); h && ::rt::control::guestCall(c, gfn::HandleToObject, h) == obj) {
                    ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
                    removed++;
                    break;
                }
        }
        if (removed) logf("spawn", "play test over: %d leftover effect(s) removed (smoke, fire)", removed);
    }
    if (!s_freezes.empty()) {
        std::vector<std::pair<u32, bool>> d;
        d.swap(s_freezes);
        for (const auto& [h, on] : d)
            if (const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, h); guestPtr(obj)) {
                setAsleep(obj, on);
                lua::log("world.set_asleep: %08X %s", h, on ? "asleep" : "awake");
            }
    }
    if (!s_holds.empty()) {
        std::vector<std::pair<u32, bool>> d;
        d.swap(s_holds);
        for (const auto& [h, on] : d)
            for (const Spawned& sp : s_spawned)
                if (sp.handle == h && guestPtr(sp.obj)) {
                    if (on) hold(c, sp.obj, sp.cls);
                    else letGo(sp.obj);
                    lua::log("world.set_held: %08X %s", h, on ? "held" : "let go");
                }
    }
    keepRunnerGuns(c);
    keepParts(c);
    parkWaiting();
    if (!s_updateOnce.empty()) {
        std::vector<u32> d;
        d.swap(s_updateOnce);
        for (const u32 obj : d) {
            const u32 vt = guestPtr(obj) ? pk32(obj + 0x80) : 0;
            const u32 update = guestPtr(vt) ? pk32(vt + 0x0C) : 0;
            if (!asleep(obj) || !guestPtr(update) || (pk32(obj) & 2u)) continue;
            s_callAddr = update;
            ::rt::control::guestCall(c, callAddr, obj);
        }
    }
    keepFlockMembers();
    keepAsleep();
    stopSounds(c, 0);
    keepPinned();
    keepPuppets(c);
    if (!s_ends.empty()) {  // world.explode / world.remove
        std::vector<EndReq> d;
        d.swap(s_ends);
        for (const EndReq& e : d) {
            const u32 obj = objectFromHandle(e.handle);
            // (remove only needs a live object: an explode just before it can leave flag 4 set, and skipping it left
            // the killed capital ship sitting in place forever, its fires burning; 2026-12-12)
            if (!guestPtr(obj) || obj == pk32(kPlayer) || (pk32(obj) & (e.remove ? 0u : 6u))) {
                logf("spawn", "world.%s: handle %08X skipped (gone or already ending, object %08X flags %X)",
                     e.remove ? "remove" : "explode", e.handle, obj, guestPtr(obj) ? pk32(obj) : 0u);
                continue;
            }
            if (e.remove) {
                offDormant(obj), ::rt::control::guestCall(c, gfn::ObjectRemove, obj);  // ObjectRemove? (its own Remove: engine sound, collision, the object list)
            } else {
                const u32 hit = (c.r[1] - 0x80u) & ~0xFu;  // (a blank hit: +0x18 = 0, the debris flies at the camera)
                for (u32 k = 0; k < 0x20; k += 4) wr32(hit + k, 0);
                ::rt::control::guestCall(c, gfn::OBJcapital_Explode, {obj, hit});  // OBJcapital::Explode? (vt +0xB0: fireball, cluster, debris)
            }
            logf("spawn", "world.%s: object %08X (class %02X)", e.remove ? "remove" : "explode", obj, track::objectClass(obj));
        }
    }
    if (!s_poses.empty()) {
        std::vector<u32> d;
        d.swap(s_poses);
        for (const u32 obj : d) {
            if (!guestPtr(obj) || pk32(obj + 0x80) != gaddr::kAtatVtable) continue;
            ::rt::control::guestCall(c, gfn::AtatSetPose, obj, 1);  // AtatSetPose? (this, 1): the end-of-route pose, then AtatPoseState? 7FD13CD8
            logf("spawn", "world.pose: AT-AT %08X strikes its pose", obj);
        }
    }
    if (!s_teams.empty()) {
        std::vector<TeamSet> d;
        d.swap(s_teams);
        for (const TeamSet& t : d) {
            if (!guestPtr(t.obj) || pk32(t.obj + 0x80) != t.vt || (pk32(t.obj) & 2u)) continue;
            // only what the game's own "change team" script action (7FC93204) changes: objects DynamicCast finds to be
            // its AI kind (the type pair at r13 -0x717C / -0x7184), the rest have no team tag or guns there
            if (!::rt::control::guestCall(c, gfn::DynamicCast, {t.obj, 0x80u, u32(c.r[13] - 0x717Cu), u32(c.r[13] - 0x7184u), 0u})) {
                logf("spawn", "world.set_team: object %08X (vt %08X) has no team to change", t.obj, t.vt);
                continue;
            }
            const u32 was = pk32(t.obj + 8);
            ::rt::control::guestCall(c, gfn::ObjectSetTeam, t.obj, t.team);  // ObjectSetTeam?: team +8, its team tag, every gun's targets
            // its radar blip with it: ObjectSetTeam? leaves the radar tag (+0xF8, AiTeamSetup? gives it from the level
            // record's kind) alone, so a Hoth turret made imperial still showed green (2026-12-17). ObjectSetRadarKind?
            // 7FCDC6A0: kind 0 red (tag 0x26), 1 green (0x25). Red is the level's enemy: the imperials, the rebels on
            // the Vader levels 16 / 17 (player_team.cpp swaps the colours for a player on the other side). Not for
            // objects with no blip (no tag, or 0x28: not drawn), nor neutral ones (their blip stays as it was).
            const u32 radar = pk32(t.obj + 0xF8), level = pk32(gaddr::kCurrentLevel);
            const bool empireLevel = level == 16 || level == 17;
            const char* blip = "";
            if (t.team != 3 && radar && !(::rt::control::guestCall(c, gfn::ObjectHasTag, t.obj, 0x28u) & 0xFF)) {
                ::rt::control::guestCall(c, gfn::ObjectSetRadarKind, t.obj, (t.team == 2) != empireLevel ? 0u : 1u);
                blip = (::rt::control::guestCall(c, gfn::ObjectHasTag, t.obj, 0x26u) & 0xFF)   ? ", radar kind 0 (red)"
                       : (::rt::control::guestCall(c, gfn::ObjectHasTag, t.obj, 0x25u) & 0xFF) ? ", radar kind 1 (green)"
                                                                                                 : ", radar blip lost?";
            }
            logf("spawn", "world.set_team: object %08X team %u -> %u%s", t.obj, was, t.team, blip);
            if (s_teamWatch.size() < 16) s_teamWatch.push_back({t.obj, t.vt});
        }
    }
    radarFrame(c);  // (after the team changes: they set the blip too)
    for (size_t i = s_teamWatch.size(); i-- > 0;) {
        TeamWatch& w = s_teamWatch[i];
        w.t += dt;
        if (!guestPtr(w.obj) || pk32(w.obj + 0x80) != w.vt || (pk32(w.obj) & 2u) || w.t > 10.5) {
            s_teamWatch.erase(s_teamWatch.begin() + std::ptrdiff_t(i));
            continue;
        }
        if (w.t < w.next) continue;
        w.next = w.t + 2.0;
        std::string aims;
        int n = 0;
        for (const guns::Gun& gun : guns::list(w.obj)) {
            if (n++ >= 3) break;
            const u32 h = pk32(gun.addr + 8);  // (the gun's current target, TargetSearch 7FCDE398)
            u32 tgt = 0;
            if (h != ~0u) {
                tgt = ::rt::control::guestCall(c, gfn::HandleToObject, h);  // HandleToObject
            }
            char b[96];
            if (tgt) snprintf(b, sizeof b, " gun %d -> %08X class %02X team %u;", n, tgt, track::objectClass(tgt), pk32(tgt + 8));
            else snprintf(b, sizeof b, " gun %d -> nothing;", n);
            aims += b;
        }
        logf("spawn", "world.set_team: object %08X (team %u) after %.0f s:%s", w.obj, pk32(w.obj + 8), w.t, aims.empty() ? " no guns" : aims.c_str());
    }
    if (!s_fires.empty()) {
        std::vector<u32> d;
        d.swap(s_fires);
        const OnPurpose shots;  // (a held object's lasers let these through, hle AiLaserBoltFire)
        for (const u32 obj : d) {
            if (!guestPtr(obj)) continue;
            int n = 0;
            for (const guns::Gun& gun : guns::list(obj)) {
                if (gun.ammo == 0) continue;
                ::rt::control::guestCall(c, gfn::AiGunFire_orig, gun.addr);  // (AiGunFire's own body: a pinned object's guns hold fire otherwise)
                n++;
            }
            static u32 s_lastFired = 0;
            if (obj != s_lastFired) {
                s_lastFired = obj;
                logf("spawn", "weapon.fire: object %08X (vt %08X) fired %d gun(s)", obj, pk32(obj + 0x80), n);
            }
        }
    }
    if (!s_launches.empty()) {
        std::vector<LaunchReq> d;
        d.swap(s_launches);
        for (const LaunchReq& l : d) {
            if (!guestPtr(l.obj) || (pk32(l.obj) & 2u)) continue;
            const u32 made = l.homing ? hardpoints::launchHoming(c, l.obj, l.damage, l.ahead, l.sound)
                                      : hardpoints::launchFrom(c, l.kind, l.obj, l.damage, l.ahead, l.sound);
            static int s_said = 0;  // (the first 20)
            if (s_said < 20 && ++s_said)
                logf("spawn", "weapon.launch: object %08X (vt %08X) kind %d -> %08X", l.obj, pk32(l.obj + 0x80), int(l.kind), made);
        }
    }
    if (!s_shots.empty()) {
        std::vector<ShotReq> d;
        d.swap(s_shots);
        for (const ShotReq& q : d) {
            if (q.id == 0) {  // (nobody's shot: no shooter to pass through)
                hardpoints::shootFrom(c, 0, q.from, q.dir, q.look, q.damage, q.speed, q.width, q.length, q.sound);
                continue;
            }
            u32 obj = spawnedObject(q.id);
            if (!obj) obj = guestPtr(q.id) ? q.id : ::rt::control::guestCall(c, gfn::HandleToObject, q.id);
            if (!guestPtr(obj) || !guestPtr(pk32(obj + 0x80)) || (pk32(obj) & 2u)) continue;
            // what its bolts pass through besides the shooter: a blockade runner's guns, a world.spawn ship's parts,
            // the mod's `ignore` list (2026-12-11: node gun bolts hit their own ship)
            const u32 h = pk32(obj + 0x14);
            std::vector<u32> group;
            {
                for (const u32 gun : runnerGuns(c, obj)) group.push_back(gun);
                for (const PartsOf& po : s_parts)
                    if (po.handle == h)
                        for (const Part& pt : po.parts)
                            if (const u32 p = ::rt::control::guestCall(c, gfn::HandleToObject, pt.handle); guestPtr(p)) group.push_back(p);
                for (const u32 i : q.ignore) {
                    u32 p = spawnedObject(i);
                    if (!p) p = guestPtr(i) ? i : ::rt::control::guestCall(c, gfn::HandleToObject, i);
                    if (guestPtr(p)) group.push_back(p);
                }
            }
            hardpoints::setShotGroup(h, group);
            hardpoints::shootFrom(c, obj, q.from, q.dir, q.look, q.damage, q.speed, q.width, q.length, q.sound);
        }
    }
    if (!s_gunSwaps.empty()) {
        std::vector<GunSwap> d;
        d.swap(s_gunSwaps);
        for (const GunSwap& w : d)
            if (!guns::setFire(w.obj, w.index, w.fire)) lua::log("weapon.set_gun: object %08X has no gun %d", w.obj, w.index);
    }
    if (!s_engage.empty()) {
        std::vector<u32> d;
        d.swap(s_engage);
        for (const u32 obj : d) {
            if (!guestPtr(obj) || (pk32(obj) & 2u)) continue;
            // an AI craft's mover [[obj+0x114]+4] (as wingman_cmd.cpp moverOf), known by its vtable's SetOrder (vt+0x14:
            // AiGenericMove::SetOrder? 7FCE263C or AiWingmanMove::SetOrder? 7FCE6E7C); others (turrets, props, walkers,
            // the flock leader) are left as they are
            const u32 ai = pk32(obj + 0x114);
            const u32 m = guestPtr(ai) ? pk32(ai + 4) : 0;
            const u32 vt = guestPtr(m) ? pk32(m + 0x74) : 0;
            if (!guestPtr(vt) || (pk32(vt + 0x14) != GA(0x7FCE263Cu) && pk32(vt + 0x14) != GA(0x7FCE6E7Cu))) {
                if (guestPtr(vt))  // (a mover of a kind not known yet: what it is)
                    logf("spawn", "object %08X (vt %08X): AI mover %08X of an unknown kind (vt %08X, SetOrder %08X), left as it is",
                         obj, pk32(obj + 0x80), m, vt, pk32(vt + 0x14));
                continue;
            }
            const int was = int(pk8(m + 0x78));
            GuestFn queue = lookupFn(pk32(vt + 0x18));
            if (!queue || was == 3) {
                logf("spawn", "object %08X (vt %08X): AI order already %d%s", obj, pk32(obj + 0x80), was, queue ? "" : ", no QueueOrder");
                continue;
            }
            ::rt::control::guestCall(c, queue, {m, 3u, 0u, 0u, 0u}, {0.0});  // QueueOrder(move, 3 = engage, 0, 0, 0; delay 0) as WingmenAttackTag?
            logf("spawn", "object %08X (vt %08X): AI order %d -> 3 (engage its enemies) for the play test", obj, pk32(obj + 0x80), was);
        }
    }
    // objects world.spawn made that are gone now (destroyed, removed by the game) drop out of world.spawned
    if ((s_pruneTimer += dt) >= 0.5 && !s_spawned.empty()) {
        s_pruneTimer = 0;
        std::erase_if(s_spawned, [&](const Spawned& s) { return !guestPtr(::rt::control::guestCall(c, gfn::HandleToObject, s.handle)); });
    }
    // (2026-12-18: placed B-wings flying a cutscene on their own, not puppets, showed the folded hi-detail hangar model
    //  with their glows off the ship: hi_detail swaps in the hangar model unless it knows the wings are open. Every
    //  placed winged craft, a flight group's members too, tells it where its wings are; puppets do in hle_game.cpp)
    {
        constexpr gaddr::GameAddr kWingsOpen{0x7FCE0804u}, kWingsClose{0x7FCE08D4u}, kBWingVt{0x7FDD2EC0u};  // vt +0x6C / +0x70
        const auto note = [&](u32 o) {
            if (!guestPtr(o) || (pk32(o) & 2u)) return;
            const u32 vt = pk32(o + 0x80);
            if (!guestPtr(vt) || pk32(vt + 0x6C) != kWingsOpen || pk32(vt + 0x70) != kWingsClose) return;
            const float now = pkf(o + 0x1EC);
            if (!std::isfinite(now)) return;
            ::rt::hidetail::noteWings(pk32(o + 0xC8), now);
            if (vt == kBWingVt) ::rt::hidetail::noteWings(pk32(o + 0x558), now);  // (the B-wing's alt model, drawn in its place)
        };
        for (const Spawned& s : s_spawned) {
            if (!guestPtr(s.obj) || (pk32(s.obj) & 2u)) continue;
            if (pk32(s.obj + 0x80) == kFlockVtable)
                for (const u32 m : flockMembers(s.obj)) note(m);
            else
                note(s.obj);
        }
    }
    if (!s_loadedPlay.empty() && std::none_of(s_reqs.begin(), s_reqs.end(), [](const Req& r) {
            return std::find(s_loadedPlay.begin(), s_loadedPlay.end(), r.uid) != s_loadedPlay.end();
        })) {
        // (a played level: its saved objects run as in FLY, lone fighters as flight groups of one)
        const std::vector<u32> ids = std::move(s_loadedPlay);
        s_loadedPlay.clear();
        letGoPlaced([&](const Spawned& s) { return std::find(ids.begin(), ids.end(), s.uid) != ids.end(); });
        logf("spawn", "played level: %zu saved object(s) let go", ids.size());
    }
    if (s_reqs.empty()) return;
    std::vector<Req> reqs;
    reqs.swap(s_reqs);  // (a done callback may queue more: they wait for the next frame)
    std::vector<Req> keep;
    for (Req& r : reqs)
        if (!step(c, r, dt)) keep.push_back(std::move(r));
    for (Req& r : s_reqs) keep.push_back(std::move(r));
    s_reqs.swap(keep);
}

// Play testing a custom level (play_mode.cpp, 2026-12-02). playBegin: world.spawn's objects as they are now are
// the layout; the asleep ones wake for the test. playEnd (Stop): every world.spawn object goes (the ones made or hurt
// during the test too) and the layout is made again: the same place and turn, asleep as before, full health. Their
// handles change.
// a placed object as it is now (its object alive): what Stop / a save / a remake makes again
Placed placedNow(const Spawned& s) {
    const u32 o = s.obj;
    // (asleep, or asleep before DRIVE woke it: made again asleep after, 2026-12-07)
    Placed p{s, {}, {}, asleep(o) || (pk32(o) & 0x10u) != 0 || control::wokeFromSleep(o), objects::statsOf(o)};
    if (::rt::pickup::isPickup(o)) p.pickupColor = ::rt::pickup::colorOf(o);
    for (int i = 0; i < 3; i++) p.pos[i] = float(pkf(o + 0xA8 + 4 * u32(i)));
    for (int i = 0; i < 9; i++) p.rot[i] = float(pkf(o + 0x84 + 4 * u32(i)));
    return p;
}
// the world.spawn request that makes p again: the same place and turn, asleep as it was, its placed id
Req reqFrom(const Placed& p) {
    Req r;
    r.cls = p.s.cls, r.mod = p.s.mod, r.from = p.s.fromLevel, r.model = p.s.model, r.free = p.s.free, r.keepId = p.s.keepId;
    r.skin = p.s.skin, r.engineSfx = p.s.engineSfx, r.act = p.s.act, r.custom = p.s.custom, r.followPath = p.s.followPath, r.followSpeed = p.s.followSpeed;
    r.flock = p.s.flock;
    r.uid = p.s.uid;
    r.landed = p.s.landed;
    r.scripts = p.s.scripts;
    r.fog = p.s.fog;
    r.entity = p.s.entity;
    r.hasPos = r.hasYaw = true;
    for (int i = 0; i < 3; i++) r.pos[i] = p.pos[i];
    r.yaw = std::atan2(double(p.rot[6]), double(p.rot[8])) / kDeg;  // (its nose, row 2: the record's heading)
    r.hasRot = true;
    std::copy(p.rot, p.rot + 9, r.rot);
    r.frozen = p.asleep;
    r.stats = p.stats;
    r.pickupColor = p.pickupColor;
    return r;
}
// the layout as it is now kept, the asleep ones woken (FLY and PLAY SCENE)
void layoutBegin() {
    s_testOn = true, s_testMade.clear(), s_testLeft.clear();
    s_layout.clear();
    for (const Spawned& s : s_spawned) {
        const u32 o = s.obj;
        if (!guestPtr(o) || (pk32(o) & 2u)) continue;
        Placed p = placedNow(s);
        if (p.asleep) setAsleep(o, false);
        s_layout.push_back(std::move(p));
    }
    logf("spawn", "play test: %zu placed object(s) kept, the asleep ones woken", s_layout.size());
}
// do any of its object scripts fly it? ("passive": true in an entry: that one leaves its flying to the game)
bool scriptFlies(const std::string& scripts) {
    if (scripts.empty()) return false;
    const nlohmann::json j = nlohmann::json::parse(scripts, nullptr, false);
    if (!j.is_array()) return true;
    return std::any_of(j.begin(), j.end(), [](const nlohmann::json& e) {
        if (!e.is_object()) return true;
        const auto p = e.find("passive");
        return p == e.end() || !p->is_boolean() || !p->get<bool>();
    });
}
// every placed object let go: it runs as in a mission, its AI flies and shoots (FLY and PLAY SCENE)
// A fighter placed on its own has an AI with no mover ([[obj+0x114]+4] = 0: the game gives craft their mover from a
// flight group or a mission path), so let go it hung in the air (Dec 5 test bug 2, the log 2026-12-05 06:49). For the
// test it is swapped for a flight group of one of its class at its spot ("fly in a circle unless enemy comes in
// range": a flock's member circles its leader and breaks off to chase, as confirmed 2026-12-03). Stop's layout still
// has the lone craft, so it comes back as it was.
bool loneFighter(const Spawned& s) {
    // (walkers stand still in a test, 2026-12-05: an AT-PT has a flock template but stays as it is; the default AI
    //  controller, leveleditor\scripts\default_ai.lua, pins it)
    // (nor the Imperial shuttle 0x75: its flight group of one crashed STOP, FATAL indirect call to 0 in ObjectRemove? when
    //  the stand-in was removed, 2026-12-05 15:20, log 09-12-14; it stays where it was placed instead)
    // (nor one with object scripts or placed landed, 2026-12-09: its Land / take off script holds it on its nodes and
    //  hands it on after a take off; swapped for a flight group it would lose its script and fly off)
    if (s.cls == 0x87 || s.custom || !s.followPath.empty() || !flockTemplateOf(s.cls) || (s.cls >= 0x9B && s.cls <= 0x9D) || s.cls == 0x75 ||
        s.landed || scriptFlies(s.scripts))
        return false;
    const u32 ai = pk32(s.obj + 0x114);
    return guestPtr(ai) && pk32(ai + 4) == 0;
}
// only: just these (a played level's saved objects, loadPlaced); none = every world.spawn object
void letGoPlaced(const std::function<bool(const Spawned&)>& only) {
    std::vector<u32> placed, gone;
    std::vector<Req> flocks;
    for (const Spawned& s : s_spawned) {
        if (!guestPtr(s.obj) || (pk32(s.obj) & 2u)) continue;
        if (only && !only(s)) continue;
        if (!loneFighter(s)) {
            placed.push_back(s.obj);
            continue;
        }
        Req r;
        r.cls = 0x87, r.mod = s.mod, r.act = true;
        r.hasPos = r.hasYaw = true;
        for (int i = 0; i < 3; i++) r.pos[i] = pkf(s.obj + 0xA8 + 4 * u32(i));
        r.yaw = std::atan2(pkf(s.obj + 0x9C), pkf(s.obj + 0xA4)) / kDeg;  // (its nose, row 2)
        r.flock.on = true, r.flock.craft = s.cls, r.flock.count = 1;
        r.uid = s.uid;  // (the stand-in is the same placed object)
        r.stats = objects::statsOf(s.obj);  // (its EDIT STATS changes, SIDE too, go to its stand-in)
        flocks.push_back(std::move(r));
        s_despawns.push_back(s.handle);
        gone.push_back(s.handle);
        std::erase_if(s_asleep, [&](const Asleep& z) { return z.obj == s.obj; });
        logf("spawn", "object %08X (class %02X) has no AI mover: a flight group of one takes its place for the test "
             "(it circles until an enemy comes near)", s.obj, s.cls);
    }
    // (the stand-ins' originals leave the list too: Stop removed their handles again, and the game hands a freed
    //  handle to the next object made, here the flight group's own member: Stop removed it under the flock, FATAL
    //  indirect call to 0 in ObjectRemove, 2026-12-05)
    std::erase_if(s_spawned, [&](const Spawned& s) { return std::find(gone.begin(), gone.end(), s.handle) != gone.end(); });
    for (Req& r : flocks) s_reqs.push_back(std::move(r));
    for (const u32 o : placed) letGo(o), s_engage.push_back(o);
}
// FLY: the layout kept, and everything placed runs as in a mission: held objects are let go too, so AI flies and
// shoots (2026-12-03: the blockade runner didn't shoot at the TIE while flying). PLAY SCENE does the same.
// Stop (playEnd) makes the layout again as it was, held again.
void playBegin() {
    if (s_scene) {  // (Fly from a playing scene: the scene's layout stays the one Stop makes again)
        s_scene = false;
        logf("spawn", "play test from a playing scene: its layout (%zu placed object(s)) kept for Stop", s_layout.size());
    } else {
        layoutBegin();
    }
    letGoPlaced();
}
// world.set_scripts: an object's "parts_gone" put into effect (the level editor's DAMAGED SHIP changes it live). keepParts
// hides (level edit) or removes (play) the gone ones (shield bubbles: their husks, huskPart) and shows the ones back
// again. Only a part already removed for good (changed in play) or a husk can't come back on its own (its parent makes its parts in its create): then the object is made again
// as it is now, its handle changes, its placed id stays ("remade"). Not while a test or PLAY SCENE runs (Stop makes the
// layout again anyway).
std::string applyPartsGone(u32 handle) {
    const auto sit = std::find_if(s_spawned.begin(), s_spawned.end(), [&](const Spawned& s) { return s.handle == handle; });
    const auto pit = std::find_if(s_parts.begin(), s_parts.end(), [&](const PartsOf& po) { return po.handle == handle; });
    if (sit == s_spawned.end() || pit == s_parts.end()) return "";
    const std::vector<int> want = partsGoneOf(sit->scripts);
    bool back = false;
    int took = 0, shown = 0;
    for (size_t i = 0; i < pit->parts.size(); i++) {
        Part& pt = pit->parts[i];
        const bool w = std::binary_search(want.begin(), want.end(), int(i));
        if (w && !pt.gone) {
            pt.gone = true;
            if (!pt.wreck && partDeleted(sit->scripts, int(i))) pt.husk = 2;  // (deleted: no husk)
            took++;
        } else if (!w && pt.gone) {
            if (pt.removed || pt.wreck) back = true;  // (a husk can't turn back into a bubble: made again)
            else pt.gone = false, shown++;
        }
    }
    if (took || shown) logf("spawn", "object %08X: parts_gone: %d more taken off, %d back", sit->obj, took, shown);
    if (!back || s_testOn || s_scene) return "";
    const u32 obj = sit->obj;
    if (!guestPtr(obj) || (pk32(obj) & 2u)) return "";
    s_reqs.push_back(reqFrom(placedNow(*sit)));
    s_despawns.push_back(handle);
    std::erase_if(s_asleep, [&](const Asleep& z) { return z.obj == obj; });
    logf("spawn", "object %08X (placed id %u): parts put back, so it is made again", obj, sit->uid);
    s_spawned.erase(sit);
    return "remade";
}
void playEnd() {
    for (const u32 obj : s_testMade)
        if (guestPtr(obj) && !(pk32(obj) & 2u) &&
            std::find(std::begin(kTestEffectVts), std::end(kTestEffectVts), pk32(obj + 0x80)) != std::end(kTestEffectVts))
            s_testLeft.push_back(obj);
    s_testOn = false, s_testMade.clear();
    s_clearShots = true;
    for (const Spawned& s : s_spawned) {
        s_despawns.push_back(s.handle);
        std::erase_if(s_asleep, [&](const Asleep& z) { return z.obj == s.obj; });
    }
    s_spawned.clear();
    s_hidden.clear();  // (the layout is made again shown: the new objects get the old ones' addresses, 2026-12-07)
    s_noDraw.clear();
    s_muted.clear();
    s_unpowered.clear();
    for (const Placed& p : s_layout) s_reqs.push_back(reqFrom(p));
    s_away.clear();  // (the sequences put away in the test: the layout as it was, s_stash untouched)
    logf("spawn", "play test over: world.spawn objects removed, %zu placed object(s) made again", s_layout.size());
    s_layout.clear();
}

// ---- the level's placed objects in level.json "objects" (custom_level.cpp save / the level's start) -------------
// 2026-12-08: save / load one thing at a time, objects after the terrain. What is kept is what Stop makes again
// (Placed): class and how world.spawn made it, place and turn (scale too), asleep, flight group numbers, its path,
// EDIT STATS, and its placed id (cutscene puppets and events name objects by it). Only the objects placed in the level
// (world.spawn tags them with this mod name, the one level.json "objects" are made under): a level's scripts make theirs
// again themselves at its start.
constexpr const char* kEditorMod = "level_editor";
namespace {
double round1(double v) { return std::round(v * 10.0) / 10.0; }
double round5(double v) { return std::round(v * 100000.0) / 100000.0; }
// a fog volume's numbers as level.json "fog" / Lua: { size = {x, y, z}, colour = "#rrggbb", alpha } (the record's left out)
nlohmann::json fogJson(const FogVol& f) {
    nlohmann::json o = nlohmann::json::object();
    if (f.size[0] > 0 || f.size[1] > 0 || f.size[2] > 0) o["size"] = {round1(f.size[0]), round1(f.size[1]), round1(f.size[2])};
    if (f.rgba[0] >= 0 && f.rgba[1] >= 0 && f.rgba[2] >= 0) {
        char b[8];
        snprintf(b, sizeof b, "#%02x%02x%02x", f.rgba[0] & 0xFF, f.rgba[1] & 0xFF, f.rgba[2] & 0xFF);
        o["colour"] = b;
    }
    if (f.rgba[3] >= 0) o["alpha"] = f.rgba[3];
    return o;
}
nlohmann::json placedOne(const Placed& p) {
    nlohmann::json o = nlohmann::json::object();
    o["id"] = p.s.uid;
    o["class"] = p.s.cls;
    o["pos"] = {round1(p.pos[0]), round1(p.pos[1]), round1(p.pos[2])};
    nlohmann::json rot = nlohmann::json::array();
    for (int i = 0; i < 9; i++) rot.push_back(round5(p.rot[i]));
    o["rot"] = rot;
    if (p.asleep) o["asleep"] = true;
    if (p.s.act) o["act"] = true;
    if (p.s.fromLevel >= 0) o["from"] = p.s.fromLevel;
    if (!p.s.model.empty()) o["model"] = p.s.model;
    if (p.s.free) o["free"] = true;
    if (p.s.keepId) o["keep_id"] = true;
    if (p.s.custom) o["custom"] = true;
    if (!p.s.skin.empty()) o["skin"] = p.s.skin;
    if (!p.s.entity.empty()) o["entity"] = p.s.entity;
    if (p.s.engineSfx >= 0) o["engine_sound"] = p.s.engineSfx;
    if (!p.pickupColor.empty() && p.pickupColor != "red") o["color"] = p.pickupColor;
    if (p.s.landed) o["landed"] = true;
    if (!p.s.scripts.empty()) {
        nlohmann::json sc = nlohmann::json::parse(p.s.scripts, nullptr, false);
        if (!sc.is_discarded()) o["scripts"] = std::move(sc);
    }
    if (p.s.fog.on) o["fog"] = fogJson(p.s.fog);
    if (!p.s.followPath.empty()) {
        o["follow_path"] = p.s.followPath;
        if (p.s.followSpeed > 0) o["follow_speed"] = round1(p.s.followSpeed);
    }
    if (p.s.flock.on) {
        const Req::Flock& f = p.s.flock;
        o["flock"] = {{"craft", f.craft}, {"count", f.count}, {"formation", f.formation}, {"row", f.row}, {"spacing", f.spacing}};
        if (f.speed > 0) o["flock"]["speed"] = round1(f.speed);
    }
    if (p.stats.any) {
        nlohmann::json st = nlohmann::json::object();
        if (p.stats.hasHealth) st["health"] = p.stats.health;
        if (p.stats.team) st["team"] = p.stats.team;
        if (p.stats.hasRof) st["rof"] = round5(p.stats.rof);
        nlohmann::json lz = nlohmann::json::array();
        bool anyLaser = false;
        for (int k = 0; k < 4; k++) {
            lz.push_back(p.stats.hasLaser[k] ? nlohmann::json(round5(p.stats.laser[k])) : nlohmann::json());
            anyLaser = anyLaser || p.stats.hasLaser[k];
        }
        if (anyLaser) st["laser"] = lz;
        if (p.stats.hasWalk) st["walk"] = round1(p.stats.walk);
        if (p.stats.hasVolume) st["volume"] = round1(p.stats.volume);
        if (p.stats.noRadar) st["hide_from_radar"] = true;
        if (p.stats.death == 1 || p.stats.death == 2) st["death"] = p.stats.death == 1 ? "explode" : "crash";  // (DeathStyle)
        nlohmann::json gn = nlohmann::json::object();  // (Gun* keys, API 2.5: {"range": 800, "burst": 3, ...})
        for (int k = 0; k < objects::kGunStatN; k++)
            if (p.stats.hasGun[k]) gn[objects::kGunStatNames[k]] = round5(p.stats.gun[k]);
        if (!gn.empty()) st["guns"] = gn;
        if (!p.stats.weapon.empty()) st["weapon"] = p.stats.weapon;  // (Weapon: a weapon file id)
        if (!p.stats.gun_.empty()) st["gun"] = p.stats.gun_;  // (MAKE NEW GUN: its gun file in the level's objects\weapons)
        o["stats"] = st;
    }
    return o;
}
}  // namespace

nlohmann::json placedJson() {
    nlohmann::json list = nlohmann::json::array();
    if (s_testOn || s_scene) {  // (a test or PLAY SCENE runs: what Stop makes again, not where things flew to)
        for (const Placed& p : s_layout)
            if (p.s.mod == kEditorMod) list.push_back(placedOne(p));
        for (const auto& [uid, o] : s_unmade) list.push_back(o);
        for (const auto& [uid, o] : s_stash) list.push_back(o);  // (other sequences' objects, put away)
        return list;
    }
    for (const Spawned& s : s_spawned) {
        const u32 o = s.obj;
        if (s.mod != kEditorMod || !guestPtr(o) || (pk32(o) & 2u)) continue;
        list.push_back(placedOne(placedNow(s)));
    }
    // (still being made: saved as asked, so a quick SAVE right after placing keeps it)
    for (const Req& r : s_reqs) {
        if (r.mod != kEditorMod || !r.hasPos || !r.uid) continue;
        bool made = false;
        for (const Spawned& s : s_spawned) made = made || s.uid == r.uid;
        if (made) continue;
        Placed p{};
        p.s.handle = 0, p.s.cls = r.cls, p.s.mod = r.mod, p.s.fromLevel = r.from, p.s.model = r.model, p.s.free = r.free;
        p.s.keepId = r.keepId, p.s.skin = r.skin, p.s.engineSfx = r.engineSfx, p.s.act = r.act, p.s.custom = r.custom;
        p.s.followPath = r.followPath, p.s.followSpeed = r.followSpeed, p.s.flock = r.flock, p.s.uid = r.uid;
        p.s.landed = r.landed;
        p.s.scripts = r.scripts;
        p.s.fog = r.fog;
        p.s.entity = r.entity;
        p.asleep = r.frozen, p.stats = r.stats, p.pickupColor = r.pickupColor;
        for (int i = 0; i < 3; i++) p.pos[i] = float(r.pos[i]);
        if (r.hasRot) {
            std::copy(r.rot, r.rot + 9, p.rot);
        } else {  // (its heading only: yaw about up)
            const double y = r.yaw * kDeg;
            const float m[9] = {float(std::cos(y)), 0.f, float(-std::sin(y)), 0.f, 1.f, 0.f, float(std::sin(y)), 0.f, float(std::cos(y))};
            std::copy(m, m + 9, p.rot);
        }
        list.push_back(placedOne(p));
    }
    for (const auto& [uid, o] : s_unmade) list.push_back(o);  // (saved objects that could not be made, as they were)
    for (const auto& [uid, o] : s_stash) list.push_back(o);   // (other sequences' objects, put away: world.stash)
    return list;
}

// the level's placed objects as placed, each as a save writes it, the ones that are not in the world now with them
// (another sequence's, editor markers in a play): world.get_placed
nlohmann::json allPlaced() {
    nlohmann::json list = placedJson();
    if (s_testOn || s_scene || playmode::craftless()) return list;
    std::set<u32> seen;  // (a real play: the level's saved entries for the rest)
    for (const nlohmann::json& o : list) seen.insert(o.value("id", 0u));
    for (const auto& [uid, o] : s_savedRaw)
        if (!seen.contains(uid)) list.push_back(o);
    return list;
}

std::string loadPlaced(const nlohmann::json& list, bool play, bool fresh) {
    if (fresh) s_savedRaw.clear(), s_unmade.clear(), s_stash.clear(), s_away.clear();
    if (!list.is_array() || list.empty()) return "";
    if (!detail::inMission()) return "not in a mission";
    int made = 0, bad = 0;
    if (fresh) s_loadedPlay.clear();
    const auto num = [](const nlohmann::json& o, const char* k, double def) {
        return o.contains(k) && o[k].is_number() ? o[k].get<double>() : def;
    };
    const auto flag = [](const nlohmann::json& o, const char* k) { return o.contains(k) && o[k].is_boolean() && o[k].get<bool>(); };
    const auto str = [](const nlohmann::json& o, const char* k) {
        return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string();
    };
    for (const nlohmann::json& o : list) {
        if (!o.is_object() || !o.contains("class") || !o["class"].is_number_integer() || !o.contains("pos") ||
            !o["pos"].is_array() || o["pos"].size() != 3) {
            bad++;
            continue;
        }
        Req r;
        r.cls = o["class"].get<u32>();
        if (!constructible(r.cls)) {
            bad++;
            continue;
        }
        r.mod = kEditorMod;
        r.hasPos = r.hasYaw = true;
        bool posOk = true;
        for (int i = 0; i < 3; i++) {
            posOk = posOk && o["pos"][i].is_number();
            r.pos[i] = posOk ? o["pos"][i].get<double>() : 0.0;
        }
        if (!posOk) {
            bad++;
            continue;
        }
        if (o.contains("rot") && o["rot"].is_array() && o["rot"].size() == 9) {
            r.hasRot = true;
            for (int i = 0; i < 9; i++) r.rot[i] = o["rot"][i].is_number() ? o["rot"][i].get<float>() : (i % 4 == 0 ? 1.f : 0.f);
            r.yaw = std::atan2(double(r.rot[6]), double(r.rot[8])) / kDeg;
        }
        r.frozen = !play && flag(o, "asleep");
        r.act = flag(o, "act");
        r.from = int(num(o, "from", -1));
        r.model = str(o, "model");
        r.free = flag(o, "free"), r.keepId = flag(o, "keep_id"), r.custom = flag(o, "custom");
        r.skin = str(o, "skin");
        r.entity = str(o, "entity");
        r.pickupColor = str(o, "color");  // (a pickup cone: "green" / "blue"; pickup.cpp checks the name)
        r.landed = flag(o, "landed");
        if (o.contains("scripts") && (o["scripts"].is_array() || o["scripts"].is_object()) && !o["scripts"].empty())
            r.scripts = o["scripts"].dump();
        r.engineSfx = int(num(o, "engine_sound", -1));
        if (o.contains("fog") && o["fog"].is_object()) {
            const nlohmann::json& f = o["fog"];
            r.fog.on = true;
            if (f.contains("size") && f["size"].is_array() && f["size"].size() == 3)
                for (int i = 0; i < 3; i++) r.fog.size[i] = f["size"][i].is_number() ? std::clamp(f["size"][i].get<double>(), 0.0, 100000.0) : 0.0;
            if (const std::string c = str(f, "colour"); !c.empty()) fogColour(c, r.fog);
            r.fog.rgba[3] = int(std::clamp(num(f, "alpha", -1), -1.0, 255.0));
        }
        r.followPath = str(o, "follow_path");
        r.followSpeed = num(o, "follow_speed", 0);
        if (o.contains("flock") && o["flock"].is_object()) {
            const nlohmann::json& f = o["flock"];
            r.flock.on = true;
            r.flock.craft = u32(num(f, "craft", 0x23));
            r.flock.count = u32(std::clamp(num(f, "count", 3), 1.0, 12.0));
            r.flock.formation = u32(std::clamp(num(f, "formation", 0), 0.0, 7.0));
            r.flock.row = u32(std::max(0.0, num(f, "row", 0)));
            r.flock.spacing = u32(std::max(1.0, num(f, "spacing", 20)));
            r.flock.speed = std::max(0.0, num(f, "speed", 0));
        }
        if (o.contains("stats") && o["stats"].is_object()) {
            const nlohmann::json& st = o["stats"];
            objects::StatsCopy& c = r.stats;
            if (st.contains("health") && st["health"].is_number()) c.hasHealth = true, c.health = st["health"].get<s32>();
            c.team = u32(num(st, "team", 0));
            if (st.contains("rof") && st["rof"].is_number()) c.hasRof = true, c.rof = st["rof"].get<double>();
            if (st.contains("laser") && st["laser"].is_array())
                for (int k = 0; k < 4 && k < int(st["laser"].size()); k++)
                    if (st["laser"][k].is_number()) c.hasLaser[k] = true, c.laser[k] = st["laser"][k].get<double>();
            if (st.contains("walk") && st["walk"].is_number()) c.hasWalk = true, c.walk = st["walk"].get<double>();
            if (st.contains("volume") && st["volume"].is_number())
                c.hasVolume = true, c.volume = std::clamp(st["volume"].get<double>(), 0.0, 200.0);
            if (st.contains("death") && st["death"].is_string())
                c.death = st["death"] == "explode" ? 1 : st["death"] == "crash" ? 2 : 0;
            c.noRadar = st.contains("hide_from_radar") && st["hide_from_radar"].is_boolean() && st["hide_from_radar"].get<bool>();
            bool anyGun = false;
            if (st.contains("guns") && st["guns"].is_object())
                for (int k = 0; k < objects::kGunStatN; k++)
                    if (const auto g = st["guns"].find(objects::kGunStatNames[k]); g != st["guns"].end() && g->is_number())
                        c.hasGun[k] = true, c.gun[k] = g->get<double>(), anyGun = true;
            if (st.contains("weapon") && st["weapon"].is_string()) c.weapon = st["weapon"].get<std::string>();
            if (st.contains("gun") && st["gun"].is_string()) c.gun_ = st["gun"].get<std::string>();
            c.any = c.hasHealth || c.team || c.hasRof || c.hasWalk || c.hasVolume || c.noRadar || c.death != 0 || c.hasLaser[0] || c.hasLaser[1] ||
                    c.hasLaser[2] || c.hasLaser[3] || anyGun || !c.weapon.empty() || !c.gun_.empty();
        }
        // its placed id as saved (cutscenes name it); new ones carry on after the highest
        const double id = num(o, "id", 0);
        r.uid = id >= 1 && id < 1e6 ? u32(id) : 0;
        if (!r.uid) r.uid = ++s_nextUid;
        s_nextUid = std::max(s_nextUid, r.uid);
        if (play) s_loadedPlay.push_back(r.uid);
        s_savedRaw[r.uid] = o;
        s_reqs.push_back(std::move(r));
        made++;
    }
    logf("spawn", "%s: %d saved object(s) being placed%s%s", fresh ? "level start" : "one more", made, play ? " (played: let go once made)" : "",
         bad ? (", " + std::to_string(bad) + " entry(ies) skipped (not an object)").c_str() : "");
    return bad ? std::to_string(bad) + " saved object(s) could not be read" : "";
}

// PLAY SCENE / RESET SCENE in the level editor (2026-12-03): the same as a play test's start and end, with no
// craft: the placed objects wake and run while the editor stays on; reset makes the layout again, asleep.
// They are let go as for FLY: held (the default for world.spawn) they woke but stayed pinned with silent guns, and the
// placed TIE / X-wing never moved or fired (Dec 5 test 2026-12-05).
std::string sceneBegin() {
    if (!playmode::inLevel()) return "not in a custom level";
    if (playmode::playing()) return "flying (STOP first)";
    if (s_scene) return "already playing";
    layoutBegin();
    letGoPlaced();
    s_scene = true;
    return "";
}
bool scenePlaying() { return s_scene; }
// plain edit mode (no craft; no PLAY SCENE or cutscene playing): no AI shoots (2026-12-07: a placed AT-ST
// shot at a Rebel ship moved in front of it in the cutscene editor); weapon.fire's shots and a driven object's go.
// A REC FLIGHT take's start and countdown too (cutscene.h recording, before its scene plays; 2026-12-18 "guns still
// fire on 3 2 1")
bool editSilent() {
    return s_onPurpose == 0 && ((playmode::craftless() && !s_scene && !cutscene::playing()) || (cutscene::recording() && !cutscene::playing()));
}
std::string sceneEnd() {
    if (!s_scene) return "the scene is not playing";
    s_scene = false;
    playEnd();
    return "";
}
// A cutscene scene's START reset in a real play (2026-12-18: the editor's PLAY reset it, a real play went on, so a
// Star Destroyer blown up in scene 2 was wreckage from scene 3's first frame): the level's saved objects are removed
// and placed again as the level's start places them (loadPlaced, played: let go once all are made). The objects
// world.spawn made otherwise (scripts, the player's wingmen) stay.
std::string realReset() {
    if (s_scene) return "PLAY SCENE is on (sceneEnd resets it)";
    if (!playmode::inLevel()) return "not in a custom level";
    if (s_savedRaw.empty()) return "the level has no saved objects";
    nlohmann::json list = nlohmann::json::array();
    for (const auto& [uid, o] : s_savedRaw)
        if (!s_away.contains(uid)) list.push_back(o);  // (another sequence's, put away: stays away)
    int gone = 0;
    std::erase_if(s_spawned, [&](const Spawned& s) {
        if (!s_savedRaw.contains(s.uid) || s_away.contains(s.uid)) return false;
        s_despawns.push_back(s.handle);
        const auto mine = [&](const Asleep& z) { return z.obj == s.obj; };
        std::erase_if(s_asleep, mine), std::erase_if(s_hidden, mine), std::erase_if(s_noDraw, mine);
        std::erase_if(s_muted, mine), std::erase_if(s_unpowered, mine);
        gone++;
        return true;
    });
    s_loadedPlay.clear();
    const std::string why = loadPlaced(list, true, false);
    logf("spawn", "real play: START reset, %d placed object(s) removed, %zu made again%s%s", gone, list.size(),
         why.empty() ? "" : ": ", why.c_str());
    return why;
}
bool placedWaiting() { return !s_loadedPlay.empty(); }

// GroundHeightAt? 7FCB4280: out height r3, out normal r4, x f1, z f2 (as the walkers' states call it); 0 = no
// heightmap there. Scratch between our frame and the caller's.
bool groundHeight(Ctx& c, double x, double z, double& y) {
    const u32 scratch = (c.r[1] - 0x80u) & ~0xFu;
    if (!::rt::control::guestCall(c, gfn::GroundHeightAt, {scratch, scratch + 0x10, 0, 0}, {x, z})) return false;
    y = pkf(scratch);
    return std::isfinite(y);
}
bool groundBelow(Ctx& c, double x, double y, double z, double above, double& gy) {
    if (!groundHeight(c, x, z, gy)) return false;
    if (gy <= y + above) return true;
    const int was = mcoll::ignored();
    mcoll::setIgnored(mcoll::kIgnoreAll);
    const bool ok = groundHeight(c, x, z, gy);
    mcoll::setIgnored(was);
    return ok;
}

// obj's collision tree entry (+0xF4, the dsObstacle family's +0x114; entry +0xC = the object), 0: none
u32 spatialEntry(u32 obj) {
    for (const u32 off : {0xF4u, 0x114u})
        if (const u32 e = pk32(obj + off); guestPtr(e) && pk32(e + 0xC) == obj) return e;
    return 0;
}
// The top of the highest placed prop (world.spawn, class group "prop") whose own model box stands over (x, z), below
// `below` (-1e30: none). Its box (modelbounds: its vertices, in its own space) turned and moved by its matrix: upright
// (its up row within ~25 degrees of the world's), the box's footprint and its top there; leaning, the box's corners'
// world box. A prop brought from another level keeps no collision the rays see (2026-12-08 20:11: the lander
// still went through the academy platform, class 0x5F, with mask 0xE).
namespace {
double propsTop(double x, double z, u32 ignore, double below) {
    double best = -1e30;
    for (const Spawned& sp : s_spawned) {
        const u32 o = sp.obj;
        if (!guestPtr(o) || o == ignore || (pk32(o) & 2u) || objects::classGroup(sp.cls) != "prop") continue;
        std::string model = guestPtr(pk32(o + 0xEC)) ? memRecordModel(pk32(o + 0xEC)) : "";
        if (model.empty()) model = sp.model;
        modelbounds::Box b;
        if (!modelbounds::localBox(model, b)) continue;
        double R[3][3], P[3];  // rows: right, up, nose (with any scale)
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++) R[r][k] = pkf(o + 0x84 + 12 * u32(r) + 4 * u32(k));
        for (int k = 0; k < 3; k++) P[k] = pkf(o + 0xA8 + 4 * u32(k));
        const double upLen = std::sqrt(R[1][0] * R[1][0] + R[1][1] * R[1][1] + R[1][2] * R[1][2]);
        double top = -1e30;
        if (upLen > 1e-6 && R[1][1] / upLen > 0.9) {
            const double dx = x - P[0], dz = z - P[2];
            const double rr = R[0][0] * R[0][0] + R[0][2] * R[0][2], nn = R[2][0] * R[2][0] + R[2][2] * R[2][2];
            if (rr < 1e-9 || nn < 1e-9) continue;
            const double lx = (dx * R[0][0] + dz * R[0][2]) / rr, lz = (dx * R[2][0] + dz * R[2][2]) / nn;
            if (lx < b.mn[0] || lx > b.mx[0] || lz < b.mn[2] || lz > b.mx[2]) continue;
            top = P[1] + lx * R[0][1] + b.mx[1] * R[1][1] + lz * R[2][1];
        } else {
            double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
            for (int i = 0; i < 8; i++) {
                const double l[3] = {i & 1 ? b.mx[0] : b.mn[0], i & 2 ? b.mx[1] : b.mn[1], i & 4 ? b.mx[2] : b.mn[2]};
                for (int k = 0; k < 3; k++) {
                    const double w = P[k] + l[0] * R[0][k] + l[1] * R[1][k] + l[2] * R[2][k];
                    mn[k] = std::min(mn[k], w), mx[k] = std::max(mx[k], w);
                }
            }
            if (x < mn[0] || x > mx[0] || z < mn[2] || z > mx[2]) continue;
            top = mx[1];
        }
        if (!std::isfinite(top) || top >= below || top <= best) continue;
        best = top;
        if (std::find(s_propsSaid.begin(), s_propsSaid.end(), o) == s_propsSaid.end() && s_propsSaid.size() < 256) {
            s_propsSaid.push_back(o);
            logf("spawn", "surface: prop %08X (class %02X, model %s) stands at %.0f %.0f, its top %.1f (box y %.1f .. %.1f)", o, sp.cls,
                 model.c_str(), x, z, top, b.mn[1], b.mx[1]);
        }
    }
    return best;
}
}  // namespace

std::string objectModel(u32 obj) {
    if (!guestPtr(obj)) return "";
    std::string model = guestPtr(pk32(obj + 0xEC)) ? memRecordModel(pk32(obj + 0xEC)) : "";
    if (model.empty())
        for (const Spawned& sp : s_spawned)
            if (sp.obj == obj) model = sp.model;
    return model;
}
bool modelRadius(u32 obj, double& r) {
    if (!guestPtr(obj)) return false;
    const std::string model = objectModel(obj);
    modelbounds::Box b;
    if (model.empty() || !modelbounds::localBox(model, b)) return false;
    double u[9], len[3], d2 = 0.0;
    unitRows(obj, u, len);
    for (int k = 0; k < 3; k++) d2 += std::pow((double(b.mx[k]) - b.mn[k]) * len[k], 2.0);
    r = 0.5 * std::sqrt(d2);
    return std::isfinite(r) && r > 0.0;
}
bool surfaceHeight(Ctx& c, double x, double z, double& y, u32 ignore, bool* onWhat) {
    constexpr double kProbe = 3000.0;
    // (the game's rays: 0xC the walkers' ground ray and the box drop's (the terrain and static world), 0xA laser bolts,
    //  0xE crafts' and bolts' others; 0xC missed a placed landing platform, 2026-12-08 19:55: "lander still goes
    //  through the platform", so objects (2) too)
    constexpr u32 kMask = 0xE;
    if (onWhat) *onWhat = false;
    double ground = 0.0;
    const bool hasGround = groundHeight(c, x, z, ground);
    // the lander itself out of the way while the ray is cast (its collision entry moved far up, then back)
    const u32 entry = ignore && guestPtr(ignore) ? spatialEntry(ignore) : 0;
    const u32 keepY = entry ? pk32(ignore + 0xAC) : 0;
    if (entry) {
        wrf(ignore + 0xAC, pkf(ignore + 0xAC) + 1.0e6);
        ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, ignore, entry);
    }
    const double from = (hasGround ? ground : 0.0) + kProbe;
    const u32 sc = (c.r[1] - 0x100u) & ~0xFu;  // (start, direction, the hit: 0x70 bytes)
    wrf(sc, x), wrf(sc + 4, from), wrf(sc + 8, z);
    wrf(sc + 0x10, 0.0), wrf(sc + 0x14, -1.0), wrf(sc + 0x18, 0.0);
    double best = -1e30;
    if (::rt::control::guestCall(c, gfn::CollisionRay, {sc, sc + 0x10, kMask, sc + 0x20, 0, 0, 0, 0}, {kProbe + (hasGround ? 50.0 : 1e5)}) & 0xFF)
        if (const double hy = pkf(sc + 0x24); std::isfinite(hy)) best = hy;
    if (entry) {
        wr32(ignore + 0xAC, keepY);
        ::rt::control::guestCall(c, gfn::ObjectSpatialUpdate, ignore, entry);
    }
    best = std::max(best, propsTop(x, z, ignore, from));  // (placed props by their model's box)
    if (!hasGround && best < -1e29) return false;
    y = hasGround ? std::max(ground, best) : best;
    if (onWhat) *onWhat = best > ground + 0.5 || !hasGround;
    return std::isfinite(y);
}

bool rayDown(Ctx& c, double x, double y, double z, double length, double& hitY) {
    constexpr u32 kMask = 0xE;
    const u32 sc = (c.r[1] - 0x100u) & ~0xFu;  // (start, direction, the hit: 0x70 bytes)
    wrf(sc, x), wrf(sc + 4, y), wrf(sc + 8, z);
    wrf(sc + 0x10, 0.0), wrf(sc + 0x14, -1.0), wrf(sc + 0x18, 0.0);
    if (!(::rt::control::guestCall(c, gfn::CollisionRay, {sc, sc + 0x10, kMask, sc + 0x20, 0, 0, 0, 0}, {length}) & 0xFF)) return false;
    hitY = pkf(sc + 0x24);
    return std::isfinite(hitY);
}

void noteMade(u32 obj) {
    if (s_creating.cls >= 0 && s_creating.made.size() < 256 && guestPtr(obj)) s_creating.made.push_back(obj);
    if (s_testOn && s_testMade.size() < 20000 && guestPtr(obj)) s_testMade.push_back(obj);
}

void firingOnPurpose(bool on) { s_onPurpose += on ? 1 : (s_onPurpose > 0 ? -1 : 0); }
bool firingOnPurposeNow() { return s_onPurpose > 0; }
void setLuaCtx(Ctx* c) { s_luaCtx = c; }
Ctx& luaCtx() { return s_luaCtx ? *s_luaCtx : curCtx(); }
// HIDDEN FOR CUTSCENE (world_spawn.h callWaiting): the "hidden" script's CALL name of a placed object, "" none
std::string waitCall(const Spawned& s) {
    if (s.scripts.empty() || s.scripts.find("\"hidden\"") == std::string::npos) return "";
    const nlohmann::json j = nlohmann::json::parse(s.scripts, nullptr, false);
    if (!j.is_array()) return "";
    for (const nlohmann::json& e : j)
        if (e.is_object() && e.value("name", "") == "hidden") {
            const std::string call = e.contains("call") && e["call"].is_string() ? e["call"].get<std::string>() : "";
            return call.empty() ? "#" + std::to_string(s.uid) : call;  // (no name yet: its placed id)
        }
    return "";
}
// an editor marker's kind (world_spawn.h markerOf), "" none
std::string markerIn(const std::string& scripts) {
    if (scripts.find("\"marker\"") == std::string::npos) return "";
    const nlohmann::json j = nlohmann::json::parse(scripts, nullptr, false);
    if (!j.is_array()) return "";
    for (const nlohmann::json& e : j)
        if (e.is_object())
            if (const auto m = e.find("marker"); m != e.end() && m->is_string()) return m->get<std::string>();
    return "";
}
std::string upperOf(std::string t) {
    for (char& ch : t) ch = char(std::toupper(u8(ch)));
    return t;
}
struct Waiting {
    std::string call;
    Req req;
};
std::vector<Waiting> s_waiting;  // taken away this play, waiting for their CALL
std::vector<u32> s_waitDone;     // placed ids taken away (or called) this play: never taken away twice
// once a frame: in a play, every placed object with "hidden" that is there is taken away (kept to make again); back
// in edit mode (or a new mission) nothing waits
void parkWaiting() {
    const bool editing = playmode::craftless() && !s_scene;
    std::vector<u32> markers;  // (their placed ids: despawnId changes s_spawned)
    for (const Spawned& s : s_spawned) {
        if (!s.uid || !guestPtr(s.obj) || (pk32(s.obj) & 2u) || markerIn(s.scripts).empty()) continue;
        if (!drawSkipped(s.obj)) setDrawSkipped(s.obj, true);
        if (!editing) markers.push_back(s.uid);
    }
    for (const u32 uid : markers) despawnId(uid);  // (every time: a sequence or a START reset makes them again)
    if (editing) {
        s_waiting.clear(), s_waitDone.clear();
        return;
    }
    for (size_t i = 0; i < s_spawned.size(); i++) {
        const Spawned& s = s_spawned[i];
        if (!s.uid || !guestPtr(s.obj) || (pk32(s.obj) & 2u)) continue;
        if (std::find(s_waitDone.begin(), s_waitDone.end(), s.uid) != s_waitDone.end()) continue;
        const std::string call = waitCall(s);
        if (call.empty()) continue;
        Waiting w{call, reqFrom(placedNow(s))};
        w.req.frozen = false, w.req.act = true;  // (made again it runs as in a mission: its AI on, its path ridden)
        const u32 uid = s.uid;
        logf("spawn", "placed object #%u (class %02X) hidden until a CALL %s", uid, s.cls, call.c_str());
        despawnId(uid);  // (s_spawned changes: start over)
        s_waitDone.push_back(uid);
        s_waiting.push_back(std::move(w));
        i = size_t(-1);
    }
}
// the mission's end (frame): the next mission takes its hidden objects away again (2026-12-11: a mission played
// again from the menu kept the last play's list, its TIE bombers were there from the start and the CALL made none)
void forgetWaiting() { s_waiting.clear(), s_waitDone.clear(); }
// A flight group on one of our paths: OBJflock::Update in mover mode 5 (patrol, what world.spawn flocks start in) has
// its fighters fly at a patrol point (+0x17C/+0x180/+0x184) it draws again every 5-10 s (timer +0x178, from
// FlockAnchorPoint? 7FCF4184 and a zone at +0x168 ours don't have), not at the group's own spot (+0xA8) the path moves.
// So the fighters circled near where the group was placed while the path took the group away (2026-12-11, the
// called TIE bombers "flying around behind the SD"; trace: lead fighter looping at its own speed, 700 off). The point is
// put on the path's spot every frame, the timer kept up so it is never drawn again. Mode 5 only (an ATTACK order, mode
// 3, is left alone).
void flockSteerAt(u32 flock, double x, double y, double z) {
    if (!guestPtr(flock) || pk32(flock + 0x80) != kFlockVtable || (pk32(flock) & 2u)) return;
    const u32 st = pk32(flock + 0x114);
    if (!guestPtr(st) || pk32(st + 0xC) != 5) return;
    wrf(flock + 0x17C, x), wrf(flock + 0x180, y), wrf(flock + 0x184, z);
    wrf(flock + 0x178, 5.0);
}
int callWaiting(const std::string& name) {
    const std::string want = upperOf(name);
    int n = 0;
    for (size_t i = 0; i < s_waiting.size();) {
        if (upperOf(s_waiting[i].call) != want) {
            i++;
            continue;
        }
        Req r = std::move(s_waiting[i].req);
        s_waiting.erase(s_waiting.begin() + std::ptrdiff_t(i));
        const u32 uid = r.uid;
        if (const std::string why = detail::queue(std::move(r)); !why.empty())
            logf("spawn", "CALL %s: placed object #%u not made again: %s", name.c_str(), uid, why.c_str());
        else
            n++;
    }
    logf("spawn", "CALL %s: %d hidden object(s) made again", name.c_str(), n);
    return n;
}
std::vector<std::string> waitingNames() {
    std::vector<std::string> v;
    for (const Spawned& s : s_spawned)
        if (std::string c = waitCall(s); !c.empty()) v.push_back(std::move(c));
    for (const Waiting& w : s_waiting) v.push_back(w.call);
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

std::string markerOf(u32 obj) {
    for (const Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) return markerIn(sp.scripts);
    return "";
}
int spawnedClass(u32 obj) {
    for (const Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) return int(sp.cls);
    return -1;
}
std::vector<std::pair<u32, u32>> spawnedObjects() {
    std::vector<std::pair<u32, u32>> v;
    for (const Spawned& sp : s_spawned)
        if (guestPtr(sp.obj) && !(pk32(sp.obj) & 2u)) v.emplace_back(sp.obj, sp.cls);
    return v;
}
void updateOnce(u32 obj) {
    if (obj && s_updateOnce.size() < 64 && std::find(s_updateOnce.begin(), s_updateOnce.end(), obj) == s_updateOnce.end())
        s_updateOnce.push_back(obj);
}

// for the Lua side
// a flight group's (OBJflock) live members, from its member list (+0x130, count +0x128)
std::vector<u32> flockMembers(u32 obj) {
    std::vector<u32> v;
    if (!guestPtr(obj) || pk32(obj + 0x80) != kFlockVtable) return v;
    const u32 arr = pk32(obj + 0x130);
    if (!guestPtr(arr)) return v;
    for (u32 i = 0, n = pk32(obj + 0x128) & 0xFFFF; i < n && i < 32; i++)
        if (const u32 m = pk32(arr + 4 * i); liveObject(m)) v.push_back(m);  // (a shot-down fighter's slot may name freed memory)
    return v;
}
// a team change for any AI object, next frame (world.set_team's queue; stats.set_object "Team")
bool setTeam(u32 obj, u32 team) {
    if (!guestPtr(obj) || team < 1 || team > 3 || s_teams.size() >= 64) return false;
    s_teams.push_back({obj, pk32(obj + 0x80), team});
    return true;
}
void setRadarHidden(u32 obj, bool hidden) {
    if (!guestPtr(obj)) return;
    std::erase_if(s_radarAsked, [&](const RadarOff& r) { return r.obj == obj; });
    if (hidden) s_radarAsked.push_back({obj, pk32(obj + 0x14)});
}
// spline path attachments (spline_path.cpp, game thread)
bool setFollowPath(u32 obj, const std::string& path) {
    for (Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) {
            sp.followPath = path;
            return true;
        }
    return false;
}
bool setFollowSpeed(u32 obj, double speed) {
    for (Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) {
            sp.followSpeed = std::isfinite(speed) ? std::clamp(speed, 0.0, 20000.0) : 0.0;
            return true;
        }
    return false;
}
bool followOf(u32 obj, FollowPath& out) {
    for (const Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) {
            out = {sp.obj, sp.handle, sp.followPath, sp.cls, sp.followSpeed};
            return true;
        }
    return false;
}
u32 spawnedFrom(double v) {
    const u32 k = u32(int64_t(v));
    for (const Spawned& sp : s_spawned)
        if (sp.handle == k || (k && sp.obj == k)) return guestPtr(sp.obj) ? sp.obj : 0;
    return 0;
}
std::vector<FollowPath> followPaths() {
    std::vector<FollowPath> v;
    for (const Spawned& sp : s_spawned)
        if (!sp.followPath.empty() && guestPtr(sp.obj) && !(pk32(sp.obj) & 2u)) v.push_back({sp.obj, sp.handle, sp.followPath, sp.cls, sp.followSpeed});
    return v;
}
void renameFollowPath(const std::string& from, const std::string& to) {
    for (Spawned& sp : s_spawned)
        if (sp.followPath == from) sp.followPath = to;
    for (Placed& p : s_layout)
        if (p.s.followPath == from) p.s.followPath = to;
}
u32 spawnedHandle(u32 obj) {
    for (const Spawned& sp : s_spawned)
        if (obj && sp.obj == obj) return sp.handle;
    return 0;
}
u32 spawnedObject(u32 handle) {
    // (its handle must still give it: a destroyed object stays in s_spawned until the twice-a-second prune)
    for (const Spawned& sp : s_spawned)
        if (sp.handle == handle) return guestPtr(sp.obj) && objectFromHandle(handle) == sp.obj ? sp.obj : 0;
    return 0;
}

namespace detail {
bool inMission() { return guestPtr(pk32(kPlayer)) || playmode::inLevel(); }  // (a custom level in edit mode has no craft)
std::string queue(Req&& r) {
    if (!inMission()) return "not in a mission";
    const bool fresh = !r.uid;  // (a new placed object, not one made again)
    if (!r.uid) r.uid = ++s_nextUid;
    if (!constructible(r.cls)) return "the game can't make class " + std::to_string(r.cls) + " (not one of LevelObjectSpawn's classes)";
    if (int(s_reqs.size()) >= kMaxQueued) return "too many spawns waiting";
    if (fresh && r.mod == kEditorMod && editingNow()) noteEdit({"add", r.uid, ""});  // (level edit undo, 2026-12-19)
    s_reqs.push_back(std::move(r));
    return "";
}
// (frame drops the gone ones twice a second)
const std::vector<Spawned>& alive() { return s_spawned; }
}  // namespace detail

std::string spawnForScene(const SceneSpawn& s) {
    Req r;
    r.mod = "cutscene";
    r.uid = s.uid;
    r.hasPos = r.hasYaw = true;
    std::copy(s.pos, s.pos + 3, r.pos);
    r.yaw = s.yaw;
    r.act = true;
    r.followPath = s.followPath;
    r.followSpeed = std::clamp(s.followSpeed, 0.0, 20000.0);
    r.cls = s.cls;
    if (s.followPath.empty() && flockTemplateOf(s.cls) && !(s.cls >= 0x9B && s.cls <= 0x9D) && s.cls != 0x75) {
        r.cls = 0x87;
        r.flock.on = true, r.flock.craft = s.cls, r.flock.count = u32(std::clamp(s.count, 1, 12));
    }
    for (double v : {r.pos[0], r.pos[1], r.pos[2], r.yaw})
        if (!std::isfinite(v)) return "numbers must be finite";
    return detail::queue(std::move(r));
}
std::string spawnWingman(u32 cls, const double pos[3], double yaw) {
    if (cls < 0x77 || cls > 0x7C) return "not a wingman class (0x77-0x7C)";
    Req r;
    r.mod = "wingmen";
    r.cls = cls;
    r.hasPos = r.hasYaw = true;
    std::copy(pos, pos + 3, r.pos);
    r.yaw = yaw;
    r.act = true;
    for (double v : {r.pos[0], r.pos[1], r.pos[2], r.yaw})
        if (!std::isfinite(v)) return "numbers must be finite";
    return detail::queue(std::move(r));
}
bool idPending(u32 uid) {
    return uid && std::any_of(s_reqs.begin(), s_reqs.end(), [&](const Req& r) { return r.uid == uid; });
}
void despawnId(u32 uid) {
    if (!uid) return;
    std::erase_if(s_reqs, [&](const Req& r) { return r.uid == uid; });
    std::erase_if(s_waiting, [&](const Waiting& w) { return w.req.uid == uid; });  // (REMOVE before its CALL: it never comes)
    for (const Spawned& s : s_spawned)
        if (s.uid == uid) s_despawns.push_back(s.handle);
    std::erase_if(s_spawned, [&](const Spawned& s) { return s.uid == uid; });
}

bool creating() { return s_creating.cls >= 0; }

// A part's Init reads what only its own model has (nodes, clips), so a stand-in isn't enough: the Star Destroyer's small
// guns (OBJsdSmallGun::Init 7FD8E9DC) pose their turret clip at once and read a null one. Only a model the disc has: the
// spawn made again brings it along. Without one the part is made as before (its code may not use the record's model).
bool partWaits(u32 rec) {
    if (s_creating.cls < 0 || rec == s_creating.record || !guestPtr(rec) || recordModelUnused(rd16(rec))) return false;
    const std::string name = memRecordModel(rec);
    if (name.empty() || assets::modelLoaded(name) || assets::models(name).empty()) return false;
    if (noteMissing(name))
        logf("spawn", "world.spawn class 0x%02X: its part(s) of class 0x%02X not made: model \"%s\" isn't loaded", s_creating.cls, rd16(rec), name.c_str());
    return true;
}

void releasePuppets() {
    for (const Puppet& p : s_puppets) s_puppetReqs.emplace_back(p.obj, false);
}
bool spawnsPending() { return !s_reqs.empty() || !s_despawns.empty(); }
void requestPuppet(u32 obj, bool on) {
    if (s_puppetReqs.size() < 256) s_puppetReqs.emplace_back(obj, on);
}
bool isPuppet(u32 obj) { return puppet(obj); }
u32 placedId(double handleOrObject) {
    const u32 obj = anyObject(handleOrObject);
    if (!obj) return 0;
    for (const Spawned& s : s_spawned)
        if (s.obj == obj) return s.uid;
    for (const Spawned& s : s_spawned) {  // (a flight group's member: the group's id)
        const std::vector<u32> ms = flockMembers(s.obj);
        if (std::find(ms.begin(), ms.end(), obj) != ms.end()) return s.uid;
    }
    return 0;
}
u32 objectOfId(u32 uid) {
    for (const Spawned& s : s_spawned)
        if (uid && s.uid == uid && guestPtr(s.obj) && !(pk32(s.obj) & 2u)) {
            // a flight group (a lone TIE's PLAY stand-in, letGoPlaced, keeps its id): its first live member, the craft
            // you see; the group's own object has no model and must not be a puppet (setPuppet)
            if (pk32(s.obj + 0x80) == kFlockVtable) {
                const std::vector<u32> ms = flockMembers(s.obj);
                return ms.empty() ? 0 : ms.front();
            }
            return s.obj;
        }
    return 0;
}
bool soundOwner(u32 em, u32& uid, u32& obj) {
    for (const Spawned& s : s_spawned) {
        if (!s.uid || !guestPtr(s.obj) || (pk32(s.obj) & 2u)) continue;
        std::vector<u32> objs = flockMembers(s.obj);
        objs.push_back(s.obj);
        for (const u32 o : objs)
            if (inside(em, o)) {
                uid = s.uid, obj = o;
                return true;
            }
    }
    return false;
}
std::vector<u32> objectsOfId(u32 uid, u32* group) {
    if (group) *group = 0;
    for (const Spawned& s : s_spawned)
        if (uid && s.uid == uid && guestPtr(s.obj) && !(pk32(s.obj) & 2u)) {
            if (group) *group = s.obj;
            if (pk32(s.obj + 0x80) == kFlockVtable) return flockMembers(s.obj);
            return {s.obj};
        }
    return {};
}
std::string snapshot(u32 uid) {
    for (const Spawned& s : s_spawned)
        if (uid && s.uid == uid && guestPtr(s.obj) && !(pk32(s.obj) & 2u)) return placedOne(placedNow(s)).dump();
    return "";
}
std::string restore(const std::string& json) {
    const nlohmann::json o = nlohmann::json::parse(json, nullptr, false);
    if (!o.is_object() || !o.contains("id") || !o["id"].is_number()) return "not a saved object";
    const double id = o["id"].get<double>();
    if (!(id >= 1 && id < 1e6)) return "not a saved object";
    const u32 uid = u32(id);
    if (objectOfId(uid) || idPending(uid) || s_stash.contains(uid)) return "its placed id " + std::to_string(uid) + " is in use";
    for (const Spawned& s : s_spawned)
        if (s.uid == uid && guestPtr(s.obj) && !(pk32(s.obj) & 2u)) return "its placed id " + std::to_string(uid) + " is in use";
    // (not fresh: the level's saved entries and the unmade ones stay; a restore used to forget them, so a SAVE after an
    //  undo dropped objects that had failed to load)
    return loadPlaced(nlohmann::json::array({o}), false, false);
}
// Sequences (world.stash / world.unstash / world.stashed, 2026-12-19): see s_stash
namespace {
bool playingNow() { return s_testOn || s_scene || !playmode::craftless(); }
bool idAlive(u32 uid) {
    return std::any_of(s_spawned.begin(), s_spawned.end(), [&](const Spawned& s) { return s.uid == uid && guestPtr(s.obj) && !(pk32(s.obj) & 2u); });
}
// the placed object of id uid goes from the world (its parts, flight group members and per-object lists with it)
int removeId(u32 uid) {
    int n = 0;
    for (const Spawned& s : s_spawned) {
        if (s.uid != uid) continue;
        const auto mine = [&](const Asleep& z) { return z.obj == s.obj; };
        std::erase_if(s_asleep, mine), std::erase_if(s_hidden, mine), std::erase_if(s_noDraw, mine);
        std::erase_if(s_muted, mine), std::erase_if(s_unpowered, mine);
        n++;
    }
    despawnId(uid);
    return n;
}
}  // namespace
std::string stash(u32 uid) {
    if (!uid) return "no placed id";
    // (already away; one put away in the editor and made again in this play goes again)
    if (s_away.contains(uid) || (s_stash.contains(uid) && !(playingNow() && (idAlive(uid) || idPending(uid))))) return "";
    const auto sit = std::find_if(s_spawned.begin(), s_spawned.end(), [&](const Spawned& s) { return s.uid == uid; });
    const bool made = sit != s_spawned.end() && guestPtr(sit->obj) && !(pk32(sit->obj) & 2u);
    if (playingNow()) {  // (a test / PLAY SCENE / a real play: removed only; Stop or the level's end brings it back)
        if (!made && !idPending(uid) && sit == s_spawned.end()) return "no placed object " + std::to_string(uid);
        removeId(uid);
        s_away.insert(uid);
        logf("spawn", "sequences: placed id %u put away (play)", uid);
        return "";
    }
    nlohmann::json o;
    if (made) {
        if (sit->mod != kEditorMod) return "not one of the level's placed objects";
        o = placedOne(placedNow(*sit));
    } else if (idPending(uid)) {  // (still being made, e.g. right after the level loaded: its saved entry)
        const auto raw = s_savedRaw.find(uid);
        if (raw == s_savedRaw.end()) return "it is still being made (try again)";
        o = raw->second;
    } else {
        return "no placed object " + std::to_string(uid);
    }
    removeId(uid);
    s_stash[uid] = std::move(o);
    logf("spawn", "sequences: placed id %u put away (kept for SAVE)", uid);
    return "";
}
std::string unstash(u32 uid) {
    if (!uid) return "no placed id";
    if (idAlive(uid) || idPending(uid)) return "";  // (already there)
    if (!playingNow()) {
        const auto it = s_stash.find(uid);
        if (it == s_stash.end()) return "placed id " + std::to_string(uid) + " is not put away";
        nlohmann::json o = std::move(it->second);
        s_stash.erase(it);
        logf("spawn", "sequences: placed id %u back", uid);
        return loadPlaced(nlohmann::json::array({std::move(o)}), false, false);
    }
    // playing: made again as placed (s_stash keeps its entry for SAVE / Stop), let go as the level's start lets go
    nlohmann::json o;
    if (const auto it = s_stash.find(uid); it != s_stash.end()) o = it->second;
    else if (s_testOn || s_scene) {
        for (const Placed& p : s_layout)
            if (p.s.uid == uid) o = placedOne(p);
    }
    if (o.is_null())
        if (const auto raw = s_savedRaw.find(uid); raw != s_savedRaw.end()) o = raw->second;
    if (o.is_null()) return "no saved entry for placed id " + std::to_string(uid);
    s_away.erase(uid);
    logf("spawn", "sequences: placed id %u made again (play)", uid);
    return loadPlaced(nlohmann::json::array({std::move(o)}), true, false);
}
bool putAway(u32 uid) { return s_away.contains(uid) || idPending(uid); }
std::vector<u32> stashed() {
    std::vector<u32> out;
    for (const auto& [uid, o] : s_stash)
        if (!(playingNow() && (idAlive(uid) || idPending(uid)))) out.push_back(uid);
    for (const u32 uid : s_away)
        if (!s_stash.contains(uid)) out.push_back(uid);
    return out;
}
void setPose(u32 obj, const float pos[3], const float rot[9]) {
    // (the object's own row lengths kept: a world.scale size stays; a puppet's size is put back each time, whatever the
    // game's own update made of its rows)
    const double sized = puppetScale(obj);
    for (u32 r = 0; r < 3; r++) {
        const double x = pkf(obj + 0x84 + 12 * r), y = pkf(obj + 0x88 + 12 * r), z = pkf(obj + 0x8C + 12 * r);
        const double len = std::sqrt(x * x + y * y + z * z);
        const double k = sized != 1 ? sized : std::isfinite(len) && len > 1e-6 ? len : 1.0;
        for (u32 i = 0; i < 3; i++) wrf(obj + 0x84 + 12 * r + 4 * i, double(rot[3 * r + i]) * k);
    }
    for (u32 i = 0; i < 3; i++) wrf(obj + 0xA8 + 4 * i, double(pos[i]));
    repin(obj);  // (a held object is pinned: its spot follows; watchPose: its draw pose and collision follow)
}

bool queueTwin(u32 cls, const double pos[3], double yaw, std::string& why) {
    // a flight group of one (the play test's lone fighter fix, letGoPlaced): a lone free copy has no AI mover and
    // floats on its spot (2026-12-05); a flock's member circles its leader and breaks off to chase the player
    const u32 craft = cls == 0x24 ? 0x23u : cls;  // (TIE fighter's second class id: the same OBJtieFighter)
    if (!flockTemplateOf(craft)) {
        why = "no flight group template for this class";
        return false;
    }
    Req r;
    r.cls = 0x87;
    r.hasPos = r.hasYaw = true;
    for (int i = 0; i < 3; i++) r.pos[i] = pos[i];
    r.yaw = yaw;
    r.act = true;  // (the game runs it at once: not held)
    r.flock.on = true, r.flock.craft = craft, r.flock.count = 1;  // (a flock is always made free: no path or scripts)
    r.flock.speed = 210;  // twice an air flock's cruise speed (105): the twins stand out (2026-12-06)
    r.mod = "enemy_spawns";
    why = detail::queue(std::move(r));
    return why.empty();
}
}  // namespace rt::worldspawn

// ---- Lua ------------------------------------------------------------------------------------------------------
// world.spawn{ class = <id>, x, y, z, yaw, pitch, roll, distance = 300, from = <level>, model = <name>,
//              frozen = false, act = false, custom = false, skin = <model>, engine_sound = <sfx id>, craft = <name>,
//              done = function(handle, why) end }
//                              skin: the model it wears instead of its record's (any model on the disc, e.g.
//                              "NabooStarFighter_wm"); craft: a player craft as an AI ship ("naboo", "rudi", "slave1",
//                              "xwing", ...): its class (unless class is given), skin and engine sound
//                              act: the game runs it as in a mission; without it the object is held (world.set_held):
//                              pinned, guns and lasers silent, a turret level with no target, until Lua acts
//                              -> true, or false and why (the object comes in done: a few frames when its assets
//                                 come from another level)
// world.despawn(handle)        -> true, or false and why
// world.set_asleep(handle[, on])   -> true, or false and why: asleep (on, default) / awake: its Update skipped (no AI,
//                                 no guns, no moving; the game's flag +0 & 0x10). world.spawn objects only
// world.set_held(handle[, on])     -> true, or false and why: held (on, default) / let go (the game runs it)
// world.spawned()              -> { {handle, class, mod, from, model, frozen, held, object}, ... } what world.spawn made
// world.spawnable(class)       -> "level" | "disc" (from another level), or nil and why
// world.spawn_classes()        -> { {class, model, models = {...}, levels = {n, ...}}, ... } every class with a record
//                                 on the disc (model: the first one; models: every model its records name)
// world.asset_packs()          -> { {alias, models = {...}, bytes}, ... } donor packs loaded this level
namespace rt::lua::worldspawn {
namespace ws = rt::worldspawn;
namespace {
const char* modNow() {
    const int m = currentMod();
    return m >= 0 ? modName(m) : "?";
}
// world.set_scripts / world.spawned().scripts / world.spawn scripts: Lua tables <-> JSON (strings, numbers, booleans and
// tables; a table with keys 1..n is a list, else an object with its keys as text). Functions and the like are left out
nlohmann::json luaToJson(const sol::object& o, int depth) {
    switch (o.get_type()) {
        case sol::type::boolean: return o.as<bool>();
        case sol::type::number: {
            const double d = o.as<double>();
            if (!std::isfinite(d)) return nullptr;
            if (std::floor(d) == d && std::abs(d) < 9.0e15) return int64_t(d);
            return d;
        }
        case sol::type::string: return o.as<std::string>();
        case sol::type::table: {
            if (depth > 8) return nullptr;
            const sol::table t = o.as<sol::table>();
            const size_t n = t.size();
            size_t count = 0;
            for (const auto& kv : t) {
                (void)kv;
                count++;
            }
            if (n > 0 && count == n) {
                nlohmann::json a = nlohmann::json::array();
                for (size_t i = 1; i <= n; i++) a.push_back(luaToJson(sol::object(t[i]), depth + 1));
                return a;
            }
            nlohmann::json m = nlohmann::json::object();
            for (const auto& kv : t) {
                std::string key;
                if (kv.first.get_type() == sol::type::string) key = kv.first.as<std::string>();
                else if (kv.first.get_type() == sol::type::number) key = std::to_string(int64_t(kv.first.as<double>()));
                else continue;
                const sol::type vt = kv.second.get_type();
                if (vt == sol::type::function || vt == sol::type::userdata || vt == sol::type::lightuserdata || vt == sol::type::thread)
                    continue;
                m[key] = luaToJson(kv.second, depth + 1);
            }
            return m;
        }
        default: return nullptr;
    }
}
sol::object jsonToLua(sol::state_view lua, const nlohmann::json& j) {
    if (j.is_boolean()) return sol::make_object(lua, j.get<bool>());
    if (j.is_number()) return sol::make_object(lua, j.get<double>());
    if (j.is_string()) return sol::make_object(lua, j.get<std::string>());
    if (j.is_array()) {
        sol::table t = lua.create_table();
        int i = 1;
        for (const nlohmann::json& e : j) t[i++] = jsonToLua(lua, e);
        return t;
    }
    if (j.is_object()) {
        sol::table t = lua.create_table();
        for (auto it = j.begin(); it != j.end(); ++it) t[it.key()] = jsonToLua(lua, it.value());
        return t;
    }
    return sol::make_object(lua, sol::lua_nil);
}
// a Lua value as the compact JSON kept in Spawned::scripts ("" for nil / an empty table)
std::string scriptsText(const sol::object& o) {
    if (!o.valid() || o.get_type() == sol::type::lua_nil) return "";
    if (o.get_type() != sol::type::table) throw sol::error("scripts is a table (a list of {name = .., ...})");
    const nlohmann::json j = luaToJson(o, 0);
    if (j.empty()) return "";
    std::string out = j.dump();
    if (out.size() > 16384) throw sol::error("scripts: too much (16 KB at most)");
    return out;
}
}  // namespace

void reset() {
    ws::s_reqs.clear();
    ws::s_despawns.clear();
    ws::s_freezes.clear();
    ws::s_gunSwaps.clear();
    ws::s_fires.clear();
    ws::s_launches.clear();
    ws::s_shots.clear();
    hardpoints::clearShotGroups();
    ws::s_poses.clear();
    ws::s_holds.clear();
}

void bind(sol::state& lua) {
    rt::assets::setModelInUse(&ws::modelInUse);
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");

    world["spawn"] = [](const sol::table& o) -> std::tuple<bool, sol::object> {
        sol::state_view lua(o.lua_state());
        auto no = [&](const std::string& why) { return std::make_tuple(false, sol::make_object(lua, why)); };
        ws::Req r;
        r.mod = modNow();
        sol::object cls = o["class"];
        const ws::CraftSkin* craft = nullptr;
        u32 entityHost = 0;  // (entity = "<model>": its json's host class, unless class is given)
        if (const sol::optional<std::string> en = o["entity"]) {
            rt::skins::Entity e;
            std::string why;
            if (!rt::skins::entityOf(*en, e, why)) return no("entity: " + why);
            r.entity = *en, entityHost = e.host;
        }
        if (const sol::optional<std::string> cn = o["craft"]) {
            craft = ws::craftSkin(*cn);
            if (!craft) {
                std::string names;
                for (const ws::CraftSkin& k : ws::kCraftSkins) names += (names.empty() ? "" : ", ") + std::string(k.name);
                return no("unknown craft \"" + *cn + "\" (" + names + ")");
            }
            r.skin = craft->model;
            r.engineSfx = craft->engineSfx;
        }
        // (as a double: a whole number that came out of a float (ai.targets()'s class, math) is a Lua float, and sol's
        //  strict int read threw "not a numeric type that fits exactly an integer", turning the calling mod off)
        if (cls.get_type() == sol::type::number) {
            const double c = cls.as<double>();
            if (!(c >= 0 && c <= 0xFFFF) || c != std::floor(c)) return no("class must be a whole number (an object class id)");
            r.cls = u32(c);
        }
        else if (craft) r.cls = craft->host;
        else if (entityHost) r.cls = entityHost;
        else return no("class must be an object class id (objects.*, enemy_ships.*, ...), or give craft");
        const sol::optional<double> x = o["x"], y = o["y"], z = o["z"];
        if (x || y || z) {
            if (!x || !y || !z) return no("give x, y and z together (or none: ahead of you)");
            r.hasPos = true, r.pos[0] = *x, r.pos[1] = *y, r.pos[2] = *z;
        }
        if (const sol::optional<double> yaw = o["yaw"]) r.hasYaw = true, r.yaw = *yaw;
        r.pitch = o.get_or("pitch", 0.0);
        r.roll = o.get_or("roll", 0.0);
        if (const sol::optional<sol::table> rw = o["rows"]) {  // (its turn and size exactly: world.spawned's rows, the clipboard's paste)
            if (rw->size() != 9) return no("rows = { 9 numbers } (world.spawned's rows)");
            for (int i = 0; i < 9; i++) {
                const sol::optional<double> v = (*rw)[i + 1];
                if (!v || !std::isfinite(*v)) return no("rows = { 9 numbers } (world.spawned's rows)");
                r.rot[i] = float(*v);
            }
            r.hasRot = true;
        }
        r.distance = std::clamp(o.get_or("distance", 300.0), 0.0, 20000.0);
        r.from = o.get_or("from", -1);
        r.model = o.get_or("model", std::string());
        r.frozen = o.get_or("frozen", false);
        r.act = o.get_or("act", false);
        r.free = o.get_or("free", false);
        r.keepId = o.get_or("keep_id", false);
        r.custom = o.get_or("custom", false);
        r.followPath = o.get_or("follow_path", std::string());  // (rides that spline path; in edit mode from Play on)
        r.followSpeed = std::clamp(o.get_or("follow_speed", 0.0), 0.0, 20000.0);  // (0: its own)
        r.scripts = scriptsText(sol::object(o["scripts"]));  // (its object scripts: the clipboard's paste keeps them)
        if (const sol::optional<sol::table> fg = o["fog"]) {  // (a fog volume, class 0x9E: OBJVolFog)
            if (r.cls != 0x9E) return no("fog = {...} goes with class 0x9E (a fog volume)");
            r.fog.on = true;
            if (const sol::optional<sol::table> sz = (*fg)["size"]) {
                for (int i = 0; i < 3; i++) {
                    const double v = sz->get_or(i + 1, 0.0);
                    if (!std::isfinite(v) || v < 0 || v > 100000) return no("fog size must be 3 numbers, 0-100000 (0: the record's)");
                    r.fog.size[i] = v;
                }
            }
            if (const sol::optional<std::string> col = (*fg)["colour"]; col && !ws::fogColour(*col, r.fog))
                return no("fog colour must be \"#rrggbb\"");
            if (const sol::optional<double> a = (*fg)["alpha"]) {
                if (!(*a >= 0 && *a <= 255)) return no("fog alpha must be 0-255");
                r.fog.rgba[3] = int(*a);
            }
        }
        if (r.custom && !ws::customCopy(r.cls)) return no("class " + std::to_string(r.cls) + " has no _custom copy (yet)");
        if (const sol::optional<sol::table> fl = o["flock"]) {  // (a flight group: class 0x87, the game's OBJflock)
            if (r.cls != 0x87) return no("flock = {...} goes with class 0x87 (objects.FLOCK)");
            r.flock.on = true;
            r.flock.craft = u32(std::clamp(fl->get_or("craft", 0x23), 0, 0xFF));
            r.flock.count = u32(std::clamp(fl->get_or("count", 3), 1, 12));
            r.flock.formation = u32(std::clamp(fl->get_or("formation", 0), 0, 7));
            r.flock.row = u32(std::clamp(fl->get_or("row", 0), 0, 12));
            r.flock.spacing = u32(std::clamp(fl->get_or("spacing", 20), 1, 1000));
            r.flock.speed = std::clamp(fl->get_or("speed", 0.0), 0.0, 2000.0);
        }
        r.variant = std::clamp(o.get_or("variant", -1), -1, 2);
        r.ground = o.get_or("ground", false);
        r.atPointer = o.get_or("at_pointer", false);
        if (r.atPointer) r.rayKept = cam::pointerRay(r.rayEye, r.rayDir);
        if (const sol::optional<std::string> sk = o["skin"]) r.skin = *sk;
        if (r.skin.size() > 31 || std::any_of(r.skin.begin(), r.skin.end(), [](char ch) { return u8(ch) < 0x20 || u8(ch) > 0x7E; }))
            return no("skin must be a model name (at most 31 characters)");
        if (const sol::optional<int> es = o["engine_sound"]) {
            if (*es < 0 || *es > 0xFFFE) return no("engine_sound must be a sound id (0-65534)");
            r.engineSfx = *es;
        }
        for (double v : {r.pos[0], r.pos[1], r.pos[2], r.yaw, r.pitch, r.roll})
            if (!std::isfinite(v)) return no("numbers must be finite");
        sol::object done = o["done"];
        if (done.get_type() == sol::type::function) r.done = makeCallback(done.as<sol::protected_function>());
        const std::string why = ws::detail::queue(std::move(r));
        if (!why.empty()) return no(why);
        return {true, sol::make_object(lua, sol::lua_nil)};
    };
    // world.flock(handle) -> a flight group's state, or nil and why (phase 0 check of the game's OBJflock; also logs it)
    // world.flock(h [, {quiet = true}]): quiet = not written to the spawn log (core.spawner looks 4 times a second)
    world["flock"] = [](double hd, sol::optional<sol::table> opt, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        auto no = [&](const std::string& why) { return std::make_tuple(sol::make_object(lua, sol::lua_nil), sol::make_object(lua, why)); };
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return no("not in a mission");
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return no("not an object world.spawn made");
        const u32 obj = it->obj;
        if (it->cls != 0x87 || !rt::guestPtr(obj) || pk32(obj + 0x80) != ws::kFlockVtable) return no("not a flight group (or it is gone)");
        if (!(opt && (*opt).get_or("quiet", false))) ws::logFlock(obj, "now");
        sol::table t = lua.create_table(), ms = lua.create_table();
        const u32 st = pk32(obj + 0x114), arr = pk32(obj + 0x130), n = pk32(obj + 0x128) & 0xFFFF;
        t["x"] = pkf(obj + 0xA8), t["y"] = pkf(obj + 0xAC), t["z"] = pkf(obj + 0xB0);
        t["mode"] = rt::guestPtr(st) ? int(pk32(st + 0xC)) : -1;
        t["state"] = int(pk32(obj + 0x128) >> 24);
        t["count"] = int(n);
        t["alive"] = int(pk32(obj + 0x12C) >> 16);
        t["formation"] = int(pk32(obj + 0x140) >> 24);
        t["craft"] = int(it->flock.craft);  // (what world.spawn's flock asked for: the editor's FLIGHT GROUP panel)
        t["spacing"] = int(it->flock.spacing);
        t["speed"] = it->flock.speed;
        t["row"] = int(it->flock.row);
        int k = 1;
        if (rt::guestPtr(arr))
            for (u32 i = 0; i < n && i < 32; i++) {
                const u32 m = pk32(arr + 4 * i);
                if (!rt::guestPtr(m)) continue;
                sol::table e = lua.create_table();
                e["object"] = double(m);
                e["x"] = pkf(m + 0xA8), e["y"] = pkf(m + 0xAC), e["z"] = pkf(m + 0xB0);
                e["asleep"] = (pk32(m) & 0x10u) != 0;
                ms[k++] = e;
            }
        t["members"] = ms;
        return {sol::make_object(lua, t), sol::make_object(lua, sol::lua_nil)};
    };
    world["despawn"] = [](double hd) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        if (std::none_of(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; }))
            return {false, "not an object world.spawn made"};
        ws::s_despawns.push_back(h);
        ws::s_spawned.erase(std::remove_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; }),
                            ws::s_spawned.end());
        return {true, ""};
    };
    // world.set_landed(handle[, on = true]) -> true, or false and why: marks a world.spawn object as placed in its
    // landing pose (wings folded / gear down; 2026-12-08). Kept through Play / Stop and saved in level.json
    // "landed"; world.spawned() says `landed`. Only the mark: the level editor's Lua puts the pose on (ai.land_wings).
    world["set_landed"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        it->landed = on.value_or(true);
        return {true, ""};
    };
    // world.set_scripts(handle, list | nil) -> true, or false and why (2026-12-09): the object scripts a world.spawn
    // object carries (the level editor's ADD SCRIPTS: {{name = "land_takeoff", height = 80}, ...}). Kept through Play /
    // Stop and saved in level.json "scripts"; world.spawned() gives them back as `scripts`. Only the list: the scripts in
    // leveleditor\scripts read it and do the work
    world["set_scripts"] = [](double hd, sol::object list) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        it->scripts = scriptsText(list);
        return {true, ws::applyPartsGone(h)};  // ("remade": parts came back, so it was made again with a new handle)
    };
    // world.parts(handle) -> { {index, class, handle, gone, x, y, z}, ... }, or nil and why (2026-12-10: the
    // level editor's DAMAGED SHIP): the parts a world.spawn object's create made as objects of their own (a Star
    // Destroyer: shield bubbles 0x2A, bridge 0x2B, ion cannons 0x2C, small guns 0x2E), in the order made: index is the
    // number an object script's "parts_gone" names. x, y, z: where the part sits in the object's own axes (right, up,
    // forward from its origin, real size: fx.emitter's offset), also for gone ones. An empty list: it has none
    world["parts"] = [](double hd, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        const u32 h = u32(int64_t(hd));
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end() || !guestPtr(it->obj))
            return {sol::make_object(lua, sol::lua_nil), sol::make_object(lua, std::string("not an object world.spawn made"))};
        sol::table out = lua.create_table();
        const auto pit = std::find_if(ws::s_parts.begin(), ws::s_parts.end(), [&](const ws::PartsOf& po) { return po.handle == h; });
        if (pit == ws::s_parts.end()) return {sol::make_object(lua, out), sol::make_object(lua, sol::lua_nil)};
        double u[9], len[3];
        ws::unitRows(it->obj, u, len);
        for (size_t i = 0; i < pit->parts.size(); i++) {
            const ws::Part& pt = pit->parts[i];
            sol::table t = lua.create_table();
            t["index"] = int(i) + 1;
            t["class"] = int(pt.cls);
            t["handle"] = double(pt.handle);
            t["gone"] = pt.gone;
            t["x"] = pt.pos[0] * len[0], t["y"] = pt.pos[1] * len[1], t["z"] = pt.pos[2] * len[2];
            out.add(t);
        }
        return {sol::make_object(lua, out), sol::make_object(lua, sol::lua_nil)};
    };
    // world.hull_points(handle [, n = 64]) -> { {x, y, z}, ... }, or nil and why: up to n points on the object's hull
    // (its model's own vertices, read from the disc, spread evenly over the list), in its own axes (right, up, forward
    // from its origin, real size: fx.emitter's offset). Always the same points for the same model and n (fires put
    // there are where they were after a load)
    world["hull_points"] = [](double hd, sol::optional<int> n, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        const auto none = [&](const char* why) { return std::tuple<sol::object, sol::object>{sol::make_object(lua, sol::lua_nil), sol::make_object(lua, std::string(why))}; };
        const u32 obj = ws::anyObject(hd);
        if (!guestPtr(obj)) return none("no such object");
        std::string model = guestPtr(pk32(obj + 0xEC)) ? ws::memRecordModel(pk32(obj + 0xEC)) : "";
        if (model.empty())
            for (const ws::Spawned& s : ws::s_spawned)
                if (s.obj == obj) model = s.model;
        if (model.empty()) return none("its model is unknown");
        std::vector<std::array<float, 3>> pts;
        if (!::rt::modelbounds::hullPoints(model, pts) || pts.empty()) return none("its model's geometry isn't readable (yet: ask again)");
        double u[9], len[3];
        ws::unitRows(obj, u, len);
        const size_t want = size_t(std::clamp(n.value_or(64), 1, 1024));
        sol::table out = lua.create_table();
        for (size_t k = 0; k < want && k < pts.size(); k++) {
            const auto& q = pts[pts.size() <= want ? k : k * pts.size() / want];
            sol::table t = lua.create_table();
            t["x"] = q[0] * len[0], t["y"] = q[1] * len[1], t["z"] = q[2] * len[2];
            out.add(t);
        }
        return {sol::make_object(lua, out), sol::make_object(lua, sol::lua_nil)};
    };
    world["set_asleep"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        it->frozen = on.value_or(true);
        ws::s_freezes.emplace_back(h, it->frozen);
        return {true, ""};
    };
    // world.is_asleep(handle) / world.is_hidden(handle) -> true / false as the object is now (asleep: the game's own sleep
    // bit, whoever set it: world.set_asleep, a cutscene's FREEZE, the level editor; hidden: not drawn, a cutscene's HIDE),
    // or nil (not an object world.spawn made, or gone)
    const auto liveObj = [](double hd) -> u32 {
        const u32 h = u32(int64_t(hd));
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        return it != ws::s_spawned.end() && rt::guestPtr(it->obj) && pk32(it->obj + 0x14) == h ? it->obj : 0;
    };
    world["is_asleep"] = [liveObj](double hd) -> sol::optional<bool> {
        const u32 obj = liveObj(hd);
        if (!obj) return sol::nullopt;
        return (pk32(obj) & 0x10u) != 0;
    };
    world["is_hidden"] = [liveObj](double hd) -> sol::optional<bool> {
        const u32 obj = liveObj(hd);
        if (!obj) return sol::nullopt;
        return ws::hidden(obj);
    };
    // world.set_held(handle[, on = true]) -> true, or false and why: held (see world.spawn: pinned, guns and lasers silent,
    // a turret level with no target) or let go (false: the game runs it as in a mission). Next frame.
    world["set_held"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        ws::s_holds.emplace_back(h, on.value_or(true));
        return {true, ""};
    };
    // world.set_position(handle, {x, y, z}) -> true, or false and why: puts an object at that place (missing ones
    // stay), as the free camera's move does (+0xA8): any object, a world.spawn handle, a game handle (world.pick,
    // world.info, trigger zones) or its address (camera.get_selected). Its draw pose, collision and bound sphere follow.
    // Its own update still runs: called every frame it holds an awake object on one spot (the Hangar's walkers walk on
    // the spot: asleep, walkers vanish); a puppet (world.set_puppet) stays where it is put.
    world["set_position"] = [](double hd, const sol::table& t) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        const sol::optional<double> x = t["x"], y = t["y"], z = t["z"];
        if (x && std::isfinite(*x)) wrf(o + 0xA8, *x);
        if (y && std::isfinite(*y)) wrf(o + 0xAC, *y);
        if (z && std::isfinite(*z)) wrf(o + 0xB0, *z);
        const double nan = std::nan(""), xyz[3] = {x.value_or(nan), y.value_or(nan), z.value_or(nan)};
        ws::movePin(o, xyz);
        ws::watchPose(o);
        return {true, ""};
    };
    // world.set_power(handle [, on]) -> true, or false and why: on = false powers it down (2026-12-11: "no engine
    // lights, no sound, etc. not the same as turning off ai"): it keeps updating, moving and animating, but its sounds
    // play at volume 0 and its engine glows aren't drawn; on = true (or left out) powers it up again. Any object, as
    // world.set_position takes it.
    world["set_power"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        ws::setPowered(o, on.value_or(true));
        return {true, ""};
    };
    // world.get_power(handle) -> false when world.set_power took it down, else true (nil: no such object)
    world["get_power"] = [](sol::this_state ts, double hd) -> sol::object {
        const u32 o = ws::anyObject(hd);
        if (!o) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, !ws::unpowered(o));
    };
    // world.turn(handle, yaw [, pitch]) -> true, or false and why: turns any object (as world.set_position takes it) by
    // that many degrees (yaw round the world's up, then pitch: nose up). A pinned object stays turned (the Hangar's
    // stick turns the ship).
    world["turn"] = [](double hd, double yaw, sol::optional<double> pitch) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        const double p = pitch.value_or(0.0);
        if (!std::isfinite(yaw) || !std::isfinite(p)) return {false, "not a number"};
        ws::turnObject(o, std::clamp(yaw, -360.0, 360.0), std::clamp(p, -360.0, 360.0));
        ws::watchPose(o);
        return {true, ""};
    };
    // world.get_rotation(h) -> { right = {x, y, z}, up = {...}, nose = {...}, yaw, pitch, roll } (API 2.5): its rows
    // (+0x84 / +0x90 / +0x9C, unit length) and the same as degrees (yaw 0 = +z, 90 = +x; pitch nose up +; roll right
    // wing down +). nil, why without the object.
    world["get_rotation"] = [](double hd, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 o = ws::anyObject(hd);
        if (!o) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, "no such object (gone?)")};
        double m[9];
        for (int i = 0; i < 9; i++) m[i] = pkf(o + 0x84 + 4 * u32(i));
        for (int r = 0; r < 3; r++) {
            const double l = std::sqrt(m[3 * r] * m[3 * r] + m[3 * r + 1] * m[3 * r + 1] + m[3 * r + 2] * m[3 * r + 2]);
            if (l > 1e-6) for (int i = 0; i < 3; i++) m[3 * r + i] /= l;
        }
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        const char* names[3] = {"right", "up", "nose"};
        for (int r = 0; r < 3; r++) t[names[r]] = lv.create_table_with(1, m[3 * r], 2, m[3 * r + 1], 3, m[3 * r + 2]);
        const double nx = m[6], ny = m[7], nz = m[8];
        t["yaw"] = std::atan2(nx, nz) / ws::kDeg;
        t["pitch"] = std::asin(std::clamp(ny, -1.0, 1.0)) / ws::kDeg;
        // roll: its up against the level up round the nose (level right = world up x nose)
        double rx = nz, rz = -nx;  // (0,1,0) x (nx,ny,nz) = (nz, 0, -nx)
        const double rl = std::sqrt(rx * rx + rz * rz);
        double roll = 0;
        if (rl > 1e-6) {
            rx /= rl, rz /= rl;
            const double u0x = ny * rz, u0y = nz * rx - nx * rz, u0z = -ny * rx;  // level up = nose x right
            const double upDotR0 = m[3] * rx + m[5] * rz, upDotU0 = m[3] * u0x + m[4] * u0y + m[5] * u0z;
            roll = std::atan2(-upDotR0, upDotU0) / ws::kDeg;
        }
        t["roll"] = roll;
        return {sol::make_object(ts, t), sol::make_object(ts, sol::lua_nil)};
    };
    // world.set_rotation(h, { right, up, nose } or { yaw, pitch, roll }) -> true, or false and why (API 2.5): turns any
    // object to exactly that (vectors: nose and up are enough, made square; degrees as world.get_rotation gives them).
    // Its drawn size is kept. Its draw pose and collision follow. An awake object's own update may turn it again: a
    // puppet (world.set_puppet) keeps it.
    world["set_rotation"] = [](double hd, const sol::table& t) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        double m[9];
        const auto vec = [&](const char* key, int row) {
            const sol::optional<sol::table> v = t[key];
            if (!v) return false;
            for (int i = 0; i < 3; i++) m[3 * row + i] = v->get_or(i + 1, 0.0);
            return true;
        };
        if (vec("nose", 2)) {
            if (!vec("up", 1)) m[3] = 0, m[4] = 1, m[5] = 0;
            // right = up x nose
            m[0] = m[4] * m[8] - m[5] * m[7], m[1] = m[5] * m[6] - m[3] * m[8], m[2] = m[3] * m[7] - m[4] * m[6];
        } else {
            const double yaw = t.get_or("yaw", 0.0) * ws::kDeg, pitch = t.get_or("pitch", 0.0) * ws::kDeg, roll = t.get_or("roll", 0.0) * ws::kDeg;
            const double nx = std::sin(yaw) * std::cos(pitch), ny = std::sin(pitch), nz = std::cos(yaw) * std::cos(pitch);
            double rx = nz, rz = -nx;  // level right = world up x nose
            const double rl = std::sqrt(rx * rx + rz * rz);
            if (rl > 1e-6) rx /= rl, rz /= rl;
            else rx = 1, rz = 0;
            const double u0x = ny * rz, u0y = nz * rx - nx * rz, u0z = -ny * rx;  // nose x right
            const double c = std::cos(roll), sn = std::sin(roll);
            m[0] = rx * c + u0x * sn, m[1] = u0y * sn, m[2] = rz * c + u0z * sn;  // right = r0 cos + u0 sin
            m[3] = u0x * c - rx * sn, m[4] = u0y * c, m[5] = u0z * c - rz * sn;  // up = u0 cos - r0 sin
            m[6] = nx, m[7] = ny, m[8] = nz;
        }
        for (const double v : m)
            if (!std::isfinite(v)) return {false, "not a number"};
        ws::setRotation(o, m);
        ws::watchPose(o);
        return {true, ""};
    };
    // world.set_velocity(h, x, y, z) -> true, or false and why (API 2.5): its velocity (+0xB4, world units a second)
    // and speed (+0xC0, its length). What the game's movement and other ships' aim read; a puppet doesn't move by it
    // (move it with world.set_position).
    world["set_velocity"] = [](double hd, double x, double y, double z) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return {false, "not a number"};
        wrf(o + 0xB4, x), wrf(o + 0xB8, y), wrf(o + 0xBC, z);
        wrf(o + 0xC0, std::sqrt(x * x + y * y + z * z));
        return {true, ""};
    };
    // world.explode(h) / world.remove(h) -> true, or false and why (API 2.5), next frame. explode: its class's own
    // explosion where it is (fireball, debris; capital ships 0x64..0x6A so far, OBJcapital::Explode? 7FD07CAC), the
    // object stays; remove: the object goes (its own Remove, ObjectRemove? 7FC0CFC8: any object, not your craft).
    // For a wreck world.set_keep_on_death kept: explode, then remove.
    world["explode"] = [](double hd) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        const u32 cls = track::objectClass(o);
        if (cls < 0x64 || cls > 0x6A) return {false, "only capital ships (0x64..0x6A) so far"};
        if (ws::s_ends.size() >= 64) return {false, "too many waiting"};
        ws::s_ends.push_back({pk32(o + 0x14), false});
        return {true, ""};
    };
    world["remove"] = [](double hd) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        if (o == pk32(ws::kPlayer)) return {false, "not the player's craft"};
        if (ws::s_ends.size() >= 64) return {false, "too many waiting"};
        ws::s_ends.push_back({pk32(o + 0x14), true});
        return {true, ""};
    };
    // terrain.get_height(x, z) -> the ground's height there (the game's own GroundHeightAt?, what walkers stand on),
    // or nil: no ground (space, off the map, the menus) (API 2.5). Any time Lua runs on the game thread: Lua's frame
    // (events, timers) or a key binding / the console (curCtx(); 2026-12-12: a test key got nil in edit mode).
    ::rt::lua::apiTable(world.lua_state(), "terrain")["get_height"] = [](double x, double z, sol::this_state ts) -> sol::object {
        double y = 0;
        if (!std::isfinite(x) || !std::isfinite(z)) return sol::make_object(ts, sol::lua_nil);
        Ctx& c = ws::s_luaCtx ? *ws::s_luaCtx : curCtx();
        if (!ws::groundHeight(c, x, z, y)) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, y);
    };
    // world.set_puppet(handle [, on = true]) -> true, or false and why: any object (level objects too; as world.set_position
    // takes it) stops running its AI and moves only where Lua puts it (world.set_position / world.turn), as the original
    // cutscenes' actors: the game's cutscene flag (0x20) and the object told it is in a scene (vt +0x44). Next frame.
    // false lets it go; every puppet is let go when a cutscene ends and when the mission ends. Not the player's craft.
    // world.get_puppet(handle) -> true while it is one.
    world["set_puppet"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        if (o == pk32(ws::kPlayer)) return {false, "not the player's craft"};
        if (ws::s_puppetReqs.size() >= 256) return {false, "too many puppet changes waiting"};
        ws::s_puppetReqs.emplace_back(o, on.value_or(true));
        return {true, ""};
    };
    world["get_puppet"] = [](double hd) { return ws::puppet(ws::anyObject(hd)); };
    // world.scale(handle, s) -> true, or false and why: a pinned object, or one a cutscene flies (a puppet), is drawn
    // s times its size (0.01 - 4; looks only, its collision keeps its size). The Hangar shrinks Home One and the Mon Calamari cruiser so the camera can come
    // close (far off, the level's fog washed them white; 2026-12-02).
    world["scale"] = [](double hd, double scale) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 o = ws::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        if (!std::isfinite(scale)) return {false, "not a number"};
        const double size = std::clamp(scale, 0.01, 4.0);
        if (!ws::scalePinned(o, size) && !ws::scalePuppet(o, size)) return {false, "pin it first (world.pin)"};
        return {true, ""};
    };
    // world.facing(handle) -> yaw, pitch (degrees; yaw 0 = +z, 90 = +x, pitch up +) of its nose (+0x9C), or nil: which
    // way it points. Spawned crafts don't always face the yaw asked (rebel AI crafts come in at their formation heading).
    world["facing"] = [](double hd, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 h = u32(int64_t(hd));
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (!ws::detail::inMission() || it == ws::s_spawned.end() || !rt::guestPtr(it->obj))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        const double fx = pkf(it->obj + 0x9C), fy = pkf(it->obj + 0xA0), fz = pkf(it->obj + 0xA4);
        const double len = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (!(len > 1e-6)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, std::atan2(fx, fz) / ws::kDeg), sol::make_object(ts, std::asin(std::clamp(fy / len, -1.0, 1.0)) / ws::kDeg)};
    };
    // world.destroy(handle [, mode]) -> true, or false and why: blows it up the game's own way (the editor's Destroy:
    // the class's Damage, CraftDestroy for player crafts), next frame. mode: SHIP_DESTROY_INSTANT (explodes on the
    // spot) or SHIP_DESTROY_CRASH (an AI fighter dives down burning, an AT-ST falls over on its legs); default
    // world.get_destroy_mode(), which starts as SHIP_DESTROY_INSTANT. Other classes (capital ships, turrets, ...) die
    // their own one way. An asleep object wakes first. A pinned object stays pinned, so it blows up on its spot
    // (unpinned, the AT-ST landing craft flew off to its path and vanished; 2026-12-02), except a crashing fighter.
    world["SHIP_DESTROY_INSTANT"] = 0;
    world["SHIP_DESTROY_CRASH"] = 1;
    lua["SHIP_DESTROY_INSTANT"] = 0;
    lua["SHIP_DESTROY_CRASH"] = 1;
    world["destroy"] = [](double hd, sol::optional<int> mode) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        if (mode && *mode != 0 && *mode != 1) return {false, "mode must be SHIP_DESTROY_INSTANT or SHIP_DESTROY_CRASH"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        const int how = mode ? *mode : ws::destroyMode();
        ws::destroy(it->obj, how);
        lua::log("world.destroy: %08X (%s)", h, how == 1 ? "crash" : "instant");
        return {true, ""};
    };
    // world.delete(h) -> true, or false and why: the editor's Delete (deleteObject): the object goes from the level
    // outright, no death, nothing left; a placed one (or a fighter of a placed flight group: the group) with all its
    // parts, and it is no longer saved. h: a world.spawn handle, a game handle or an address; not your craft
    // world.snapshot(id) -> the placed object `id` as a save writes it (JSON text), or nil; world.restore(text) -> true, or
    // false and why: makes it again from that text, with its own placed id (the level editor's undo, 2026-12-19)
    world["snapshot"] = [](sol::this_state ts, double id) -> sol::object {
        const std::string j = id >= 1 && id < 1e6 ? ws::snapshot(u32(id)) : std::string();
        return j.empty() ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, j);
    };
    world["restore"] = [](const std::string& text) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const std::string why = ws::restore(text);
        return {why.empty(), why};
    };
    // Sequences (2026-12-19): world.stash(id) puts placed object `id` away (another sequence's): gone from the world,
    // but still saved; world.unstash(id) makes it again; world.stashed() -> the ids put away. While the level plays
    // (a test, PLAY SCENE, a real play) stash only removes it and unstash makes it again as placed, let go; Stop makes
    // the layout again as it was. Each -> true, or false and why
    world["stash"] = [](double id) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const std::string why = id >= 1 && id < 1e6 ? ws::stash(u32(id)) : std::string("not a placed id");
        return {why.empty(), why};
    };
    world["unstash"] = [](double id) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const std::string why = id >= 1 && id < 1e6 ? ws::unstash(u32(id)) : std::string("not a placed id");
        return {why.empty(), why};
    };
    world["stashed"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const u32 uid : ws::stashed()) out[i++] = double(uid);
        return out;
    };
    world["delete"] = [](double hd) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 obj = ws::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (!ws::deleteObject(obj)) return {false, "nothing to delete (or your craft)"};
        lua::log("world.delete: %08X", obj);
        return {true, ""};
    };
    // world.set_destroy_mode([mode]) -> the mode world.destroy and the editor's Destroy use when none is given
    // (SHIP_DESTROY_INSTANT until a script sets it; back to instant at each mission start)
    ::rt::lua::getSet(world, "destroy_mode", [](sol::optional<int> mode) -> int {
        if (mode && (*mode == 0 || *mode == 1)) ws::setDestroyMode(*mode);
        return ws::destroyMode();
    });
    // world.pin(handle [, on = true [, { y = true, rotation = true }]]) -> true, or false and why: the object stays
    // awake (drawn, animating: a walker's legs walk) but is put back on its spot (and turn) every frame, and its guns
    // hold fire. y = false: its height is its own (walkers keep to the ground); rotation = false: it may turn;
    // fire = true: its AI guns fire as in a mission (the default AI's standing walkers). A driven object (control.take)
    // isn't put back: its pin follows it.
    world["pin"] = [](double hd, sol::optional<bool> on, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        const bool keepY = opts ? opts->get_or("y", true) : true;
        const bool keepRot = opts ? opts->get_or("rotation", true) : true;
        const bool fire = opts ? opts->get_or("fire", false) : false;
        ws::setPinned(it->obj, on.value_or(true), keepY, keepRot, fire);
        for (ws::Held& z : ws::s_held)
            if (z.obj == it->obj) z.ownPin = false;  // (the mod's pin now: letting go of the hold keeps it)
        return {true, ""};
    };
    // world.pose(handle, "stand") -> true, or false and why: an AT-AT strikes the pose Hoth's AT-ATs take at the end of
    // their route (and stays in it: still turning its head and firing). AtatSetPose? 7FD129B0 (this, 1), what
    // OBJatat::Update calls when the route ends (+0x3E9 set, +0x3EA 0). AT-ATs only for now.
    world["pose"] = [](double hd, sol::optional<std::string> name) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        if (name.value_or("stand") != "stand") return {false, "the only pose is \"stand\""};
        if (pk32(it->obj + 0x80) != gaddr::kAtatVtable) return {false, "only an AT-AT has that pose"};
        if (pk8(it->obj + 0x3EA)) return {false, "it is in a pose already"};
        if (ws::s_poses.size() < 16) ws::s_poses.push_back(it->obj);
        return {true, ""};
    };
    // weapon.fire(h [, n]) -> true, or false and why (API 2.5: also was weapon.fire_turret and control.fire). A turret
    // (world.turrets id or its world.spawn handle): its guns fire n times (max 8 queued) at its next updates; an object
    // control.take drives: n bolts, one per fire_interval; any other object world.spawn made: every AI gun fires one shot
    // this frame (n: that many), also while pinned or asleep. Where shots go is the gun's own business. Passes
    // world.set_weapons_on(h, false) (Lua's own shots). For the Hangar's FIRE, cutscenes and node guns.
    ::rt::lua::apiTable(world.lua_state(), "weapon")["fire"] = [](double hd, sol::optional<int> count) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const int n = std::clamp(count.value_or(1), 1, 16);
        if (std::string why; ::rt::lua::turret::fireTurret(hd, n, why)) return {why.empty(), why};
        if (::rt::lua::control::queueFire(hd, n)) return {true, ""};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        std::vector<u32> owners;  // (its own guns, a blockade runner's gun mounts too: objects::gunsOf)
        for (const auto& [g, owner] : ::rt::objects::gunsOf(it->obj))
            if (std::find(owners.begin(), owners.end(), owner) == owners.end()) owners.push_back(owner);
        if (owners.empty()) return {false, "it has no AI guns"};
        for (int k = 0; k < n; k++)
            for (const u32 o : owners)
                if (ws::s_fires.size() < 64) ws::s_fires.push_back(o);
        return {true, ""};
    };
    // weapon.launch(handle, kind[, {damage, ahead, sound}]) -> true, or false and why: one secondary shot from an object
    // world.spawn made, next frame: kind "proton" / "torpedo", "cluster" / "missile", "bomb", "ion" (a bolt) or "homing" (a
    // TIE fighter's homing missile at your craft, sound 0xEA unless `sound`; a flight group: from its first fighter), from
    // `ahead` units in front of its middle along its nose (default 0), as its own shot; `sound` = a game sound id played
    // at the object (the launchers make none). The game's launchers
    // (hardpoints.cpp launchFrom; damage and speed the player crafts' own unless `damage`). Any object, any side.
    ::rt::lua::apiTable(world.lua_state(), "weapon")["launch"] = [](double hd, const std::string& kind, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        using ::rt::objects::Fires;
        const u32 h = u32(int64_t(hd));
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const auto it = std::find_if(ws::s_spawned.begin(), ws::s_spawned.end(), [&](const ws::Spawned& s) { return s.handle == h; });
        if (it == ws::s_spawned.end()) return {false, "not an object world.spawn made"};
        if (!rt::guestPtr(it->obj)) return {false, "it is gone"};
        static const std::pair<const char*, Fires> kKinds[] = {{"proton", Fires::Proton}, {"torpedo", Fires::Proton},
                                                                {"cluster", Fires::Cluster}, {"missile", Fires::Cluster},
                                                                {"bomb", Fires::Bomb}, {"ion", Fires::Ion}};
        ws::LaunchReq r;
        r.obj = it->obj;
        bool known = false;
        for (const auto& [n, f] : kKinds)
            if (kind == n) r.kind = f, known = true;
        if (kind == "homing") r.homing = known = true, r.sound = 0xEA;
        if (!known) return {false, "kind: proton, torpedo, cluster, missile, bomb, ion or homing"};
        if (opts) {
            r.damage = s32(opts->get_or("damage", 0.0));
            r.ahead = std::clamp(opts->get_or("ahead", 0.0), 0.0, 5000.0);
            const double snd = opts->get_or("sound", -1.0);
            if (snd >= 0 && snd < 0x10000) r.sound = u32(snd);
        }
        if (ws::s_launches.size() >= 32) return {false, "too many waiting"};
        ws::s_launches.push_back(r);
        return {true, ""};
    };
    // weapon.shoot(shooter, { from = {x, y, z}, to = {x, y, z} | dir = {x, y, z}, look, damage, speed, width, length, sound })
    // -> true, or false and why (2026-12-11, node guns: a mod fires from Ship Editor nodes): one game laser bolt, next
    // frame, as `shooter`'s own shot (its team, its kills). shooter: a world.spawn handle, an object (world.turrets' id,
    // camera.get_selected) or a game handle (world.objects). look: "green", "red" (default), "ion", "pink", "pink_large" or
    // 0-4. damage / speed / width / length: the Y-wing's laser numbers when left out. sound: a game sound id at `from`.
    // The bolt passes through the shooter and what sits on it (a blockade runner's guns, a world.spawn ship's parts) and
    // through ignore = {handle, ...} (up to 32: world.objects / world.turrets ids), its "own collision". shooter 0: nobody's
    // shot (owner -1, no side: it hits anything, the player included; the trench's hidden gun, 2026-12-15).
    ::rt::lua::apiTable(world.lua_state(), "weapon")["shoot"] = [](double id, sol::table o) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        ws::ShotReq q;
        q.id = u32(int64_t(id));
        auto vec = [&](const char* key, double out[3]) {
            const sol::optional<sol::table> t = o[key];
            if (!t) return false;
            const sol::optional<double> x = (*t)["x"], y = (*t)["y"], z = (*t)["z"];
            const sol::optional<double> a = (*t)[1], b = (*t)[2], cc = (*t)[3];
            if (x && y && z) out[0] = *x, out[1] = *y, out[2] = *z;
            else if (a && b && cc) out[0] = *a, out[1] = *b, out[2] = *cc;
            else return false;
            return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
        };
        if (!vec("from", q.from)) return {false, "from = {x, y, z} needed"};
        double to[3];
        if (vec("to", to)) {
            for (int k = 0; k < 3; k++) q.dir[k] = to[k] - q.from[k];
        } else if (!vec("dir", q.dir)) {
            return {false, "to = {x, y, z} or dir = {x, y, z} needed"};
        }
        if (q.dir[0] * q.dir[0] + q.dir[1] * q.dir[1] + q.dir[2] * q.dir[2] < 1e-12) return {false, "no direction"};
        const sol::object lk = o["look"];
        if (lk.is<double>()) {
            q.look = int(lk.as<double>());
            if (q.look < 0 || q.look > 4) return {false, "look: 0-4"};
        } else if (lk.is<std::string>()) {
            static const std::pair<const char*, int> kLooks[] = {{"green", 0}, {"red", 1}, {"ion", 2}, {"pink", 3}, {"pink_large", 4}};
            bool known = false;
            for (const auto& [n, v] : kLooks)
                if (lk.as<std::string>() == n) q.look = v, known = true;
            if (!known) return {false, "look: green, red, ion, pink or pink_large"};
        }
        q.damage = s32(std::clamp(o.get_or("damage", 0.0), 0.0, 1e6));
        q.speed = std::clamp(o.get_or("speed", 0.0), 0.0, 20000.0);
        q.width = std::clamp(o.get_or("width", 0.0), 0.0, 100.0);
        q.length = std::clamp(o.get_or("length", 0.0), 0.0, 1000.0);
        const double snd = o.get_or("sound", -1.0);
        if (snd >= 0 && snd < 0x10000) q.sound = u32(snd);
        if (const sol::optional<sol::table> ig = o["ignore"]) {
            for (size_t k = 1; k <= ig->size() && q.ignore.size() < 32; k++)
                if (const sol::optional<double> v = (*ig)[k]) q.ignore.push_back(u32(int64_t(*v)));
        }
        if (ws::s_shots.size() >= 64) return {false, "too many waiting"};
        ws::s_shots.push_back(q);
        return {true, ""};
    };
    // world.get_team(t) -> "rebel" | "imperial" | "neutral", and its number (1 / 2 / 3), or nil and why
    // world.set_team(t, team) -> true, or false and why: team = "friendly" (the player's), "enemy" (the other one),
    // "rebel", "imperial", "neutral", or 1 / 2 / 3. t = a world.spawn handle or an object (world.turrets' id,
    // camera.get_selected). The game's own team change (ObjectSetTeam? 7FCDC76C, a mission script action): who it is
    // friends with (ObjectDamage's team check), who shoots at it, and what its guns pick as targets. Next frame.
    ::rt::lua::getSet(world, "team", [](double id, sol::optional<sol::object> team, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view lua(ts);
        auto no = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{team ? sol::make_object(lua, false) : sol::make_object(lua, sol::lua_nil),
                                                        sol::make_object(lua, why)};
        };
        if (!ws::detail::inMission()) return no("not in a mission");
        const u32 v = u32(int64_t(id));
        const u32 o = ws::spawnedObject(v) ? ws::spawnedObject(v) : v;
        if (!rt::guestPtr(o) || !rt::guestPtr(pk32(o + 0x80))) return no("not an object");
        if (pk32(o) & 2u) return no("it is gone");
        static const char* kNames[] = {"", "rebel", "imperial", "neutral"};
        const u32 now = pk32(o + 8);
        if (!team || team->get_type() == sol::type::lua_nil) {
            if (now < 1 || now > 3) return no("it has no team");
            return {sol::make_object(lua, kNames[now]), sol::make_object(lua, int(now))};
        }
        if (now < 1 || now > 3) return no("it has no team");
        const u32 craft = pk32(ws::kPlayer);
        const u32 mine = rt::guestPtr(craft) && (pk32(craft + 8) == 1 || pk32(craft + 8) == 2) ? pk32(craft + 8) : 1;
        u32 to = 0;
        if (team->is<std::string>()) {
            const std::string s = team->as<std::string>();
            if (s == "friendly") to = mine;
            else if (s == "enemy") to = 3 - mine;
            else
                for (u32 i = 1; i <= 3; i++)
                    if (s == kNames[i]) to = i;
        } else if (team->is<double>()) {
            const double d = team->as<double>();
            if (d == 1 || d == 2 || d == 3) to = u32(d);
        }
        if (!to) return no("team must be \"friendly\", \"enemy\", \"rebel\", \"imperial\", \"neutral\" or 1 / 2 / 3");
        if (ws::s_teams.size() >= 64) return no("too many team changes waiting");
        ws::s_teams.push_back({o, pk32(o + 0x80), to});
        return {sol::make_object(lua, true), sol::make_object(lua, "")};
    });
    // gun swaps (guns.h): objects by address (world.spawned's object, camera.get_selected)
    ::rt::lua::apiTable(world.lua_state(), "weapon")["guns"] = [](double od, sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const rt::guns::Gun& g : rt::guns::list(u32(int64_t(od)))) {
            sol::table t = lua.create_table();
            t["index"] = i;
            t["fire"] = double(g.fire);
            t["from"] = rt::guns::label(g.fire);
            t["own"] = double(g.orig);
            t["swapped"] = g.fire != g.orig;
            t["ammo"] = g.ammo;
            out[i++] = t;
        }
        return out;
    };
    ::rt::lua::apiTable(world.lua_state(), "weapon")["types"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const rt::guns::Type& g : rt::guns::types()) {
            sol::table t = lua.create_table();
            t["fire"] = double(g.fire);
            t["from"] = g.from;
            out[i++] = t;
        }
        return out;
    };
    ::rt::lua::apiTable(world.lua_state(), "weapon")["set_gun"] = [](double od, int index, sol::optional<double> fire) -> std::tuple<bool, std::string> {
        if (!ws::detail::inMission()) return {false, "not in a mission"};
        const u32 f = fire ? u32(int64_t(*fire)) : 0;
        if (f && !rt::guns::isFireFunction(f)) return {false, "not a fire function (take one from weapon.types)"};
        ws::s_gunSwaps.push_back({u32(int64_t(od)), index, f});
        return {true, ""};
    };
    // editor.is_scene_playing() -> true while the placed objects play a scene with no craft (PLAY SCENE; false when no
    // editor is built in)
    ::rt::lua::apiTable(world.lua_state(), "editor")["is_scene_playing"] = []() { return ws::s_scene; };
    world["spawned"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const ws::Spawned& s : ws::detail::alive()) {
            sol::table t = lua.create_table();
            t["handle"] = double(s.handle);
            t["class"] = int(s.cls);
            t["mod"] = s.mod;
            t["from"] = s.from;
            t["frozen"] = s.frozen;
            t["held"] = ws::held(s.obj);
            t["custom"] = s.custom;
            if (!s.model.empty()) t["model"] = s.model;  // (the model world.spawn asked for: one of its class's)
            if (!s.entity.empty()) t["entity"] = s.entity;  // (world.spawn entity: the custom entity model it wears)
            {  // (its rows +0x84 now: right, up, nose, each as long as its size that way (S in the editor); level.json "rot")
                sol::table rw = lua.create_table();
                for (int i = 0; i < 9; i++) rw[i + 1] = double(pkf(s.obj + 0x84 + 4 * u32(i)));
                t["rows"] = rw;
            }
            if (!s.followPath.empty()) t["follow_path"] = s.followPath;
            if (s.followSpeed > 0) t["follow_speed"] = s.followSpeed;
            t["object"] = double(s.obj);
            t["id"] = double(s.uid);  // (its placed-object id: the same through Play / Stop; cutscene puppets use it)
            t["landed"] = s.landed;
            if (s.fog.on) t["fog"] = jsonToLua(lua, ws::fogJson(s.fog));
            if (!s.scripts.empty()) {
                const nlohmann::json sc = nlohmann::json::parse(s.scripts, nullptr, false);
                if (!sc.is_discarded()) t["scripts"] = jsonToLua(lua, sc);
            }
            out[i++] = t;
        }
        return out;
    };
    // world.get_placed(script) -> the level's placed objects that carry object script `script`, as placed: { {id, class,
    // x, y, z, yaw, pitch, rows = {9}, script = its entry}, ... }, the ones not in the world now with them (another
    // sequence's, an editor marker while the level plays)
    world["get_placed"] = [](const std::string& script, sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        if (!ws::detail::inMission()) return out;
        int n = 1;
        for (const nlohmann::json& o : ws::allPlaced()) {
            const auto sc = o.find("scripts"), pos = o.find("pos"), rot = o.find("rot");
            if (sc == o.end() || !sc->is_array() || pos == o.end() || pos->size() != 3 || rot == o.end() || rot->size() != 9) continue;
            const auto e = std::find_if(sc->begin(), sc->end(), [&](const nlohmann::json& x) { return x.is_object() && x.value("name", "") == script; });
            if (e == sc->end()) continue;
            double r[9];
            for (int i = 0; i < 9; i++) r[i] = (*rot)[size_t(i)].get<double>();
            const double len = std::sqrt(r[6] * r[6] + r[7] * r[7] + r[8] * r[8]);
            sol::table t = lua.create_table();
            t["id"] = double(o.value("id", 0u)), t["class"] = o.value("class", 0);
            t["x"] = (*pos)[0].get<double>(), t["y"] = (*pos)[1].get<double>(), t["z"] = (*pos)[2].get<double>();
            t["yaw"] = std::atan2(r[6], r[8]) / ws::kDeg;  // (its nose, the third row)
            t["pitch"] = len > 0 ? std::asin(std::clamp(r[7] / len, -1.0, 1.0)) / ws::kDeg : 0.0;
            t["rows"] = jsonToLua(lua, *rot);
            t["script"] = jsonToLua(lua, *e);
            out[n++] = t;
        }
        return out;
    };
    world["spawnable"] = [](int cls, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        auto res = [&](sol::object a, const std::string& b) { return std::make_tuple(a, b.empty() ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, b)); };
        if (!ws::constructible(u32(cls))) return res(sol::make_object(ts, sol::lua_nil), "the game can't make this class");
        if (ws::detail::inMission())
            if (const u32 rec = ws::levelRecord(u32(cls))) {
                const std::string m = ws::recordModelUnused(u32(cls)) ? std::string() : ws::memRecordModel(rec);
                if (m.empty() || rt::assets::modelLoaded(m)) return res(sol::make_object(ts, "level"), "");
            }
        if (!rt::assets::indexReady()) {
            const std::string e = rt::assets::indexError();
            return res(sol::make_object(ts, sol::lua_nil), e.empty() ? "the disc index is being built (a second)" : e);
        }
        for (const auto& ref : rt::assets::records(u32(cls)))
            if (ws::recordModelUnused(u32(cls)) || ref.model.empty() || !rt::assets::models(ref.model, ref.level).empty())
                return res(sol::make_object(ts, "disc"), "");
        return res(sol::make_object(ts, sol::lua_nil), "no level on the disc has a record of this class");
    };
    world["spawn_classes"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        if (!rt::assets::indexReady()) return out;
        int i = 1;
        for (const u32 cls : rt::assets::classes()) {
            if (!ws::constructible(cls)) continue;
            const auto refs = rt::assets::records(cls);
            sol::table t = lua.create_table(), lv = lua.create_table();
            t["class"] = int(cls);
            std::vector<std::string> models;
            std::vector<int> levels;
            for (const auto& r : refs) {
                if (!r.model.empty() && std::none_of(models.begin(), models.end(), [&](auto& m) { return ws::sameName(m, r.model); }))
                    models.push_back(r.model);
                if (std::find(levels.begin(), levels.end(), r.level) == levels.end()) levels.push_back(r.level);
            }
            sol::table ms = lua.create_table();
            for (size_t k = 0; k < models.size(); k++) ms[k + 1] = models[k];
            for (size_t k = 0; k < levels.size(); k++) lv[k + 1] = levels[k];
            t["model"] = models.empty() ? std::string() : models[0];
            t["models"] = ms;
            t["levels"] = lv;
            out[i++] = t;
        }
        return out;
    };
    world["asset_packs"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const auto& p : rt::assets::packs()) {
            sol::table t = lua.create_table(), m = lua.create_table();
            t["alias"] = p.alias;
            t["bytes"] = double(p.bytes);
            int k = 1;
            for (const auto& s : p.models) m[k++] = s;
            t["models"] = m;
            out[i++] = t;
        }
        return out;
    };
}
}  // namespace rt::lua::worldspawn

// AiGunFire 0x7FCDEF58 (hle, hooks.txt): the guns of an asleep object (flag +0 & 0x10: world.set_asleep, world.spawn
// frozen, the editor's Frozen) don't fire, whatever starts them (2026-12-01: an asleep TIE bomber still fired
// its missiles). The gun's owner is gun +0x68.
namespace rt {
void hle_AiGunFire(Ctx& c) {
    const u32 gun = c.r[3];
    const u32 owner = rt::guestPtr(gun) ? pk32(gun + 0x68) : 0;
    if (rt::guestPtr(owner) && (worldspawn::asleep(owner) || worldspawn::editSilent() || (worldspawn::pinnedSilent(owner) && !turret::firesAtWill(owner)) ||
                                         control::holdsFire(owner) || turret::holdsFire(owner) ||
                                         (pk32(owner) & 0x10u))) {
        // (each gun once, the first 64: two held guns taking turns logged every frame, 30,000 lines in 4 minutes)
        static std::unordered_set<u32> s_saidGuns;
        if (s_saidGuns.size() < 64 && s_saidGuns.insert(gun).second) {
            logf("spawn", "gun %08X of asleep object %08X (vt %08X) held fire (its fire function %08X)", gun, owner,
                 pk32(owner + 0x80), pk32(gun + 0x90));
        }
        return;
    }
    const objects::FireScope fireScope(owner, 0);  // (its FireSound: object_track.cpp hle_SoundPlay)
    // weapon.set_gun_fire: the game's own call (ammo, burst, gaps, its fire function) with its shots caught at their
    // muzzles (hardpoints.h muzzleCatch), then our launch from each (hardpoints.cpp gunLaunch). Ammo 0: no shot, as the game.
    if (const rt::guns::GunLaunch l = rt::guns::launchOf(gun); l.kind != rt::guns::Launch::Own && rt::guestPtr(owner)) {
        const bool shoots = s16(u16(pk16(gun + 0x98))) != 0;
        rt::hardpoints::muzzleCatchBegin();
        gfn::AiGunFire_orig(c);
        const auto muzzles = rt::hardpoints::muzzleCatchEnd();
        if (shoots) rt::hardpoints::gunLaunch(c, gun, l, muzzles);
        return;
    }
    gfn::AiGunFire_orig(c);
}

// AiLaserBoltFire 0x7FC6F0F0 (hle, hooks.txt; matrix r3, laser entry r5, owner handle r6 = obj +0x14): every AI bolt
// fire function ends here (AtstGunFire, the AI fighters' own lasers, which don't go through AiGunFire). A held
// object's bolts (world.spawn without act) aren't fired, unless they are weapon.fire / weapon.auto shots or
// its turret fires at will (world.turret auto_fire). The return value isn't used by its callers. It reads the laser entry
// (r5: width, length, speed, damage) only on entry, so objects.cpp gives one object its own numbers for the call.
void hle_AiLaserBoltFire(Ctx& c) {
    skins::boltFromSkin(c.r[6], c.r[3]);           // (a skinned owner's bolt: from its skin's muzzle)
    if (hardpoints::muzzleCatch(c.r[3])) return;  // (a swapped gun's shot: its launch goes from here instead)
    if (worldspawn::editSilent() && !control::controlsHandle(c.r[6])) {
        static bool s_told = false;
        if (!s_told) s_told = true, logf("spawn", "edit mode: AI lasers held (a driven object's and weapon.fire's go)");
        return;
    }
    if (!worldspawn::s_held.empty() && worldspawn::s_onPurpose == 0)
        if (const u32 obj = worldspawn::heldByHandle(c.r[6]); obj && !turret::firesAtWill(obj)) {
            static u32 s_last = 0;
            if (obj != s_last) {
                s_last = obj;
                logf("spawn", "held object %08X (vt %08X): its AI laser held", obj, pk32(obj + 0x80));
            }
            return;
        }
    if (lua::player::weaponsOff(c.r[6], lua::player::kFireLaser))  // (world.set_weapons_on; no muzzle flash either)
        return objects::blockedShot(c.r[3]);
    boltpool::Use bank(false);  // (a full pool: the bolt goes in an extra bank, bolt_pool.h)
    const objects::FireScope fireScope(0, c.r[6]);  // (its FireSound: object_track.cpp hle_SoundPlay)
    lua::player::noteFire(c.r[6], c.r[3], false);  // "weapon_fire" (lua_player.cpp, API 2.0 phase 2)
    objects::aiBoltFire(c, gfn::AiLaserBoltFire_orig);  // (per-object laser numbers: stats.set_object, objects.cpp)
}

// ModelCreate 0x7FC10390 (hle, hooks.txt; name r3, r4 0): the model guard, see Creating. Only while one of our spawns
// is being made: a name that isn't loaded (or none: the Hoth turret's missing wreck) gets a loaded model instead.
void hle_ModelCreate(Ctx& c) {
    if (const u32 p = c.r[3]; rt::guestPtr(p & ~3u))  // (what a custom level takes from the packs: custom_mission.h)
        cmission::notePackUse('m', worldspawn::guestStr(p), "");
    auto& k = worldspawn::s_creating;
    if (k.cls >= 0) {
        const u32 p = c.r[3];
        const std::string name = rt::guestPtr(p & ~3u) ? worldspawn::guestStr(p) : std::string();
        if (name.empty() || !assets::modelLoaded(name)) {
            if (!name.empty()) worldspawn::noteMissing(name);
            logf("spawn", "world.spawn class 0x%02X: its create asked for model \"%s\" (not loaded): a stand-in (%08X)", k.cls,
                 name.empty() ? "(none)" : name.c_str(), k.fallback);
            if (k.fallback) c.r[3] = k.fallback;
        }
    }
    const u32 namePtr = c.r[3];  // (hi_detail.h: which model each instance is)
    const std::string made = rt::guestPtr(namePtr & ~3u) ? worldspawn::guestStr(namePtr) : std::string();
    gfn::ModelCreate_orig(c);
    ::rt::hidetail::noteModel(c.r[3], made);
}

// ObjectListDraw 0x7FC0CC64 (hle, hooks.txt): (list r3, pass r4) draws each object of the list whose flags +0 have
// none of 0x16 set, so the game's asleep flag 0x10 also hid them (2026-12-02: the level editor's placed objects
// were invisible). Our asleep objects (s_asleep: world.set_asleep, world.spawn frozen, the editor's Frozen) lose the flag
// for the draw and get it back after: drawn, still not updated. Hidden ones (setHidden: cutscene HIDE events) and
// skinned ones (setDrawSkipped) get the flag for the draw instead, and their own flags back after it. The skip point:
// ObjectListDraw's test 7FC0CC94 (andi. flags, 0x16) before its call of Draw (vt +0x14) at 7FC0CCAC; a turret's Draw is
// the shared OBJturboLaserTurret+::Draw 7FCF914C (the Hoth turret's vtable 0x7FDD5F94 too).
void hle_ObjectListDraw(Ctx& c) {
    worldspawn::followPoses(c);  // (moved objects: their draw pose, collision and bound sphere follow)
    auto& sleepers = worldspawn::s_asleep;
    auto& hidden = worldspawn::s_hidden;
    auto& noDraw = worldspawn::s_noDraw;
    if (sleepers.empty() && hidden.empty() && noDraw.empty()) return gfn::ObjectListDraw_orig(c);
    const auto live = [](const worldspawn::Asleep& z) { return rt::guestPtr(z.obj) && pk32(z.obj + 0x80) == z.vt; };
    for (const auto& z : sleepers)
        if (live(z)) wr32(z.obj, pk32(z.obj) & ~0x10u);
    std::vector<std::pair<u32, u32>> own;  // (hidden: their flags as they were)
    for (const auto* list : {&hidden, &noDraw})
        for (const auto& z : *list)
            if (live(z)) own.emplace_back(z.obj, pk32(z.obj)), wr32(z.obj, pk32(z.obj) | 0x10u);
    gfn::ObjectListDraw_orig(c);
    for (const auto& [obj, flags] : own) wr32(obj, flags);
    for (const auto& z : sleepers)
        if (live(z)) wr32(z.obj, pk32(z.obj) | 0x10u);
}

// ObjectListUpdate 0x7FC0C994 (hle, hooks.txt): after the game has updated a list of objects, pinned objects go back
// on their spot (world.pin). Putting them back once a frame from the mod tick was not enough: Hoth's walkers follow
// their mission path, which sets their position afresh in their own update, so they walked away (2026-12-01).
// Here the reset lands after the update and before the draw. Then world.attach's children go on their parents
// (attach.cpp): the parents have moved this frame, and a pinned child's pin moves along.
void hle_ObjectListUpdate(Ctx& c) {
    gfn::ObjectListUpdate_orig(c);
    if (!worldspawn::s_pinned.empty()) worldspawn::keepPinned();
    cutscene::keepPosed();  // (a playing scene's puppets / MOVE objects on this frame's poses)
    if (attach::any()) attach::place(c);
}
}  // namespace rt
