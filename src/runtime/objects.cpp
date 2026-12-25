// Object stat files: seed, layers and apply. See objects.h and API\research\object-json\OBJECT-JSON.md.
//
// Where the values are (API\research\hardcoded-values\VALUES.md, OBJECT-JSON.md sections 4 and 12):
//   player craft configs: [0x80095E30] = count (15), [0x80095E34] = pointer array indexed by craft (craft+0x368);
//     built at every level load by PlayerConfigInitAll 7FC2F528 (each PLAYERconfigEntry*::Init, weapons by
//     CraftWeaponSetup 7FC684C0, ammo by CraftSecondaryAmmo 7FC68E98). A craft copies them when it is made
//     (health CraftStartHealth? 7FC30508, laser block LaserInit? 7FC3911C), so the hook's writes reach every craft.
//   AI laser table: 0x8005C870, 28 bytes per entry (AiLaserEntry 7FC69078), static data shared by its classes.
//   AI missile table: 0x8005CB48, 32 bytes per entry (AiMissileEntry 7FC6908C).
//   AI health: ObjectBaseInit 7FCDC8CC (obj r3, record r5): obj+0xE4 = the level record's health (100 without one).
//   AI fire rate: AiGunUpdate 7FCDEB50 (gun r3, dt f1): countdown +0xA8, owner +0x68 (as the enemy fire cheats).
#include "entity_skins.h"
#include "objects.h"
#include "lua_atat.h"
#include "game_addrs.h"
#include "cheats.h"
#include "control.h"
#include "custom_sound.h"
#include "weapon_models.h"
#include "effects.h"
#include "custom_level.h"
#include "object_track.h"
#include "world_spawn.h"
#include "lua_core.h"
#include "lua_player.h"
#include "guns.h"
#include "hardpoints.h"
#include "turret.h"
#include "game_funcs.h"
#include "game_constants.h"
#include "mod_config.h"  // (nlohmann/json)
#include "ship_nodes.h"
#include "ship_parts.h"
#include "mod_list.h"
#include "model_settings.h"
#include "rl_import.h"
#include "rs_import.h"
#include "runtime.h"
#include "lang.h"
#include "hook_chain.h"

#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace rt::objects {
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;  // (files keep the plan's field order)

namespace {
constexpr gaddr::GameAddr kConfigCount{0x80095E30u}, kConfigArray{0x80095E34u};
constexpr gaddr::GameAddr kAiLaserTable{0x8005C870u};
constexpr u32 kAiLaserStride = 28;
constexpr int kCrafts = 15, kAiLasers = 26, kRawBytes = 0x210;

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// a float rounded for people (6 significant digits), so 197.39999 reads 197.4
double nice(double v) {
    if (!std::isfinite(v)) return 0.0;
    char b[32];
    std::snprintf(b, sizeof b, "%.6g", v);
    return std::atof(b);
}
u32 f2w(double v) {
    const float f = float(v);
    u32 w;
    std::memcpy(&w, &f, 4);
    return w;
}
// a number, a bool (1 / 0) or a string holding a number ("200": hand-edited files), else false
bool numberOf(const json* j, double* out) {
    if (!j) return false;
    if (j->is_number()) return *out = j->get<double>(), true;
    if (j->is_boolean()) return *out = j->get<bool>() ? 1.0 : 0.0, true;
    if (!j->is_string()) return false;
    const std::string& t = j->get_ref<const std::string&>();
    char* end = nullptr;
    const double d = std::strtod(t.c_str(), &end);
    if (t.empty() || end != t.c_str() + t.size() || !std::isfinite(d)) return false;
    return *out = d, true;
}

// ---- player crafts ---------------------------------------------------------------------------------
struct CraftInfo {
    const char* id;          // file name without .json
    const char* constant;    // playable_crafts.X
    const char* weaponType;  // lasers / ion_charged
    const char* boostType;   // toggle / burst / unknown
    double boostMultiplier;  // 0 = not read yet
};
// Boost: API\research\debug-overlay\BOOST.md (Falcon, shuttle, Slave I not read yet). Charged ion: VALUES.md.
const CraftInfo kCraftInfo[kCrafts] = {
    {"playercraft_xwing", "XWING", "lasers", "toggle", 1.5},
    {"playercraft_bwing", "BWING", "ion_charged", "toggle", 1.2},
    {"playercraft_awing", "AWING", "lasers", "burst", 1.5},
    {"playercraft_cloud_car", "CLOUD_CAR", "lasers", "unknown", 0},
    {"playercraft_snowspeeder", "SNOWSPEEDER", "lasers", "burst", 1.5},
    {"playercraft_ywing", "YWING", "ion_charged", "unknown", 0},
    {"playercraft_millennium_falcon", "MILLENNIUM_FALCON", "lasers", "unknown", 0},
    {"playercraft_falcon_gun_turret", "FALCON_GUN_TURRET", "lasers", "none", 0},
    {"playercraft_tie_fighter", "TIE_FIGHTER", "lasers", "unknown", 0},
    {"playercraft_vader_tie", "VADER_TIE", "lasers", "unknown", 0},
    {"playercraft_t16_skyhopper", "T16_SKYHOPPER", "ion_charged", "burst", 1.5},
    {"playercraft_imperial_shuttle", "IMPERIAL_SHUTTLE", "lasers", "unknown", 0},
    {"playercraft_slave_i", "SLAVE_I", "lasers", "unknown", 0},
    {"playercraft_naboo_starfighter", "NABOO_STARFIGHTER", "lasers", "unknown", 0},
    {"playercraft_rudi", "RUDI", "lasers", "toggle", 1.5},
};
constexpr int kSnowspeeder = 4;

enum class T { F32, S32, U8Bool, Rof };
struct Field {
    const char* key;
    u32 off;
    T type;
};
// cfg offsets (VALUES.md section 1, OBJECT-JSON.md sections 4 and 12), in the files' order. All are applied.
const Field kSpeedFields[] = {
    {"Health", 0xF4, T::F32},
    {"MinSpeed", 0x0C, T::F32},
    {"MaxSpeed", 0x10, T::F32},
    {"SpeedLimitA", 0x14, T::F32},
};
const Field kHandlingFields[] = {
    {"TurnRate", 0x2C, T::F32},
    {"PitchRate", 0x34, T::F32},
    {"RollRate", 0x44, T::F32},
    {"BankLimit", 0x4C, T::F32},
    {"BankLimitLow", 0x48, T::F32},  // (the other side's limit, negative: the TIE's -65, RS's TIE bomber -60; 2026-12-15)
};
const Field kWeaponFields[] = {
    {"WeaponROF", 0x110, T::Rof},
    {"WeaponROFHeld", 0x114, T::Rof},
    {"WeaponPower", 0x118, T::S32},
    {"WeaponPowerUpgraded", 0x11C, T::S32},
    {"LaserSpeed", 0x128, T::F32},
    {"LaserWidth", 0x12C, T::F32},
    {"LaserLength", 0x130, T::F32},
};
const Field kSecondaryFields[] = {
    {"WeaponSecondaryAmmo", 0x14C, T::S32},
    {"WeaponSecondarySpeed", 0x13C, T::F32},
    {"WeaponSecondaryDamage", 0x160, T::S32},
    {"WeaponSecondaryVolley", 0x170, T::S32},
    {"LockOnRange", 0x15C, T::F32},
};
const Field kAltitudeFields[] = {
    {"GroundHover", 0x80, T::U8Bool},
    {"GroundHoverHeight", 0x84, T::F32},
    {"FlightCeilingHeight", 0x9C, T::F32},
    {"FlightCeilingFade", 0xA0, T::F32},
    {"FlightCeilingBonus", 0xA4, T::F32},
};
// Charged ion cannon (B-wing, Y-wing, Skyhopper only: other crafts hold other data there). ChargedShotParams 7FC68F98
// blends each min -> max by charge time / ChargeTime (VALUES.md 1, "Charged ion cannon"). A and B: meaning not known yet.
const Field kIonFields[] = {
    {"ChargeTime", 0x188, T::F32},
    {"ChargeAMin", 0x18C, T::F32},
    {"ChargeAMax", 0x190, T::F32},
    {"ChargeBMin", 0x194, T::F32},
    {"ChargeBMax", 0x198, T::F32},
    {"ChargeSpeedMin", 0x19C, T::F32},
    {"ChargeSpeedMax", 0x1A0, T::F32},
    {"ChargeDamageMin", 0x1A4, T::S32},
    {"ChargeDamageMax", 0x1A8, T::S32},
};
struct FieldGroup {
    const Field* f;
    size_t n;
};

// ---- weapon files (thread "Add weapon JSON stat files", 2026-12-06) ----
// A player craft's weapons live in weapons\laser_<craft>.json (WeaponPrimary) and weapons\secondary_<craft>.json
// (WeaponSecondary); the craft file names them and keeps only what it overrides (2026-12-02: the weapon file is
// the default, the ship using it may override any field). A craft key -> the weapon file's own key:
struct WeaponKey {
    const char* craftKey;
    const char* weaponKey;
    bool secondary;  // in the WeaponSecondary file (else WeaponPrimary)
};
const WeaponKey kWeaponKeys[] = {
    {"WeaponROF", "ROF", false},
    {"WeaponROFHeld", "ROFHeld", false},
    {"WeaponPower", "Damage", false},
    {"WeaponPowerUpgraded", "DamageUpgraded", false},
    {"LaserSpeed", "LaserSpeed", false},
    {"LaserWidth", "LaserWidth", false},
    {"LaserLength", "LaserLength", false},
    {"LaserEnd", "LaserEnd", false},
    {"LaserEndScale", "LaserEndScale", false},
    {"LaserEndOnHit", "LaserEndOnHit", false},
    {"LaserEndSound", "LaserEndSound", false},
    {"LaserEndChance", "LaserEndChance", false},
    {"LaserLooks", "LaserLooks", false},
    {"ChargeTime", "ChargeTime", false},
    {"ChargeAMin", "ChargeAMin", false},
    {"ChargeAMax", "ChargeAMax", false},
    {"ChargeBMin", "ChargeBMin", false},
    {"ChargeBMax", "ChargeBMax", false},
    {"ChargeSpeedMin", "ChargeSpeedMin", false},
    {"ChargeSpeedMax", "ChargeSpeedMax", false},
    {"ChargeDamageMin", "ChargeDamageMin", false},
    {"ChargeDamageMax", "ChargeDamageMax", false},
    {"WeaponSecondaryAmmo", "Ammo", true},
    {"WeaponSecondarySpeed", "Speed", true},
    {"WeaponSecondaryDamage", "Damage", true},
    {"WeaponSecondaryVolley", "Volley", true},
    {"LockOnRange", "LockOnRange", true},
};
const WeaponKey* weaponKeyOf(const std::string& craftKey) {
    for (const WeaponKey& w : kWeaponKeys)
        if (craftKey == w.craftKey) return &w;
    return nullptr;
}
// The secondary weapon class each craft fires (read only until W2's class swap). "?" = a guess, "unknown" = not read.
const char* const kSecondaryBase[] = {
    "proton",       // X-wing (torpedoes)
    "proton?",      // B-wing
    "concussion?",  // A-wing (homing missiles, volley 4)
    "",             // Cloud car: none
    "",             // Snowspeeder: none
    "bomb?",        // Y-wing (speed 60)
    "concussion?",  // Falcon
    "",             // Falcon gun turret: none
    "",             // TIE fighter: none
    "cluster",      // Vader's TIE (2026-12-06: fires them from both sides)
    "unknown",      // Skyhopper
    "unknown",      // Imperial shuttle (unlimited)
    "unknown",      // Slave I
    "proton",       // Naboo starfighter
    "unknown",      // Rudi
};
template <size_t N>
constexpr FieldGroup group(const Field (&a)[N]) {
    return {a, N};
}
const FieldGroup kCraftGroups[] = {group(kSpeedFields), group(kHandlingFields), group(kWeaponFields), group(kSecondaryFields),
                                   group(kAltitudeFields)};

json readField(u32 cfg, const Field& f) {
    switch (f.type) {
        case T::F32: return nice(pkf(cfg + f.off));
        case T::S32: return s32(pk32(cfg + f.off));
        case T::U8Bool: return pk8(cfg + f.off) != 0;
        case T::Rof: {
            const double t = pkf(cfg + f.off);
            return t > 0.0 && std::isfinite(t) ? nice(1.0 / t) : 0.0;
        }
    }
    return nullptr;
}

u32 craftConfig(int i) {
    if (pk32(kConfigCount) != u32(kCrafts)) return 0;
    const u32 arr = pk32(kConfigArray);
    if (!guestPtr(arr)) return 0;
    const u32 cfg = pk32(arr + 4u * u32(i));
    return guestPtr(cfg) ? cfg : 0;
}

bool configsReady() {
    for (int i = 0; i < kCrafts; i++) {
        const u32 cfg = craftConfig(i);
        if (!cfg) return false;
        const float hp = pkf(cfg + 0xF4);
        if (!std::isfinite(hp) || hp <= 0.f) return false;
    }
    return true;
}

// Laser bolt end effects (bolt_end.cpp, thread "Add mini explosions where laser bolts end", 2026-12-03): what a
// bolt shows where it ends. LaserEnd "none" | "puff" (the small fireball sprite, ExplosionSmall 7FC7C844) | "spark" (the
// laser hit spark burst, HitEffect 7FC85500) | "both"; LaserEndScale its size; LaserEndOnHit also where it hits
// something (the game's own hit effects play there too); LaserEndSound the puff's bang (sound 0x92); LaserEndChance the
// share of bolt ends that play it (1 every bolt, 0.5 a random half; To DO 12-15-26 item 4, 2026-12-05). AI class files say
// "weapon": their WeaponLaser file's fields.
void addLaserEnd(json& j, const char* effect) {
    j["LaserEnd"] = effect;
    j["LaserEndScale"] = 1.0;
    j["LaserEndOnHit"] = false;
    j["LaserEndSound"] = false;
    j["LaserEndChance"] = 1.0;
}

bool isIon(int i) { return std::strcmp(kCraftInfo[i].weaponType, "ion_charged") == 0; }
bool hasSecondary(int i) { return kSecondaryBase[i][0] != 0 && s32(pk32(craftConfig(i) + 0x14C)) != 0; }
std::string shortName(int i) { return std::string(kCraftInfo[i].id).substr(std::strlen("playercraft_")); }
std::string primaryId(int i) { return "laser_" + shortName(i); }
std::string secondaryId(int i) { return "secondary_" + shortName(i); }

// A craft's values. withWeapons: also every field its weapon files hold (the game's view: _original, s_original, the
// live values); without: the craft file as seeded (its weapons named, their numbers in weapons\).
json craftValues(int i, bool withWeapons = true) {
    const u32 cfg = craftConfig(i);
    const CraftInfo& ci = kCraftInfo[i];
    const bool sec = hasSecondary(i);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = ci.id;
    j["Object"] = std::string("playable_crafts.") + ci.constant;
    j["Class"] = "starship";
    const s32 team = s32(pk32(cfg + 0x08));
    j["Team"] = team == 1 ? "rebel" : team == 2 ? "imperial" : std::to_string(team);
    for (const Field& f : kSpeedFields) j[f.key] = readField(cfg, f);
    j["BoostType"] = ci.boostType;
    if (ci.boostMultiplier > 0) j["BoostMultiplier"] = ci.boostMultiplier;
    for (const Field& f : kHandlingFields) j[f.key] = readField(cfg, f);
    j["WeaponType"] = ci.weaponType;
    j["WeaponPrimary"] = primaryId(i);
    j["WeaponSecondary"] = sec ? secondaryId(i) : std::string("none");
    if (withWeapons) {
        for (const Field& f : kWeaponFields) j[f.key] = readField(cfg, f);
        addLaserEnd(j, "none");
        if (isIon(i))
            for (const Field& f : kIonFields) j[f.key] = readField(cfg, f);
    }
    if (withWeapons || !sec)  // (no secondary file: its numbers stay the craft's own)
        for (const Field& f : kSecondaryFields) j[f.key] = readField(cfg, f);
    // FlightCeiling (OBJECT-JSON.md section 12): the snowspeeder's own MaxAltitude 7FC5FC04 uses
    // cfg+0x9C above the ground; every other craft uses the level's ceiling.
    j["FlightCeiling"] = i == kSnowspeeder ? json(nice(pkf(cfg + 0x9C))) : json("level");
    for (const Field& f : kAltitudeFields) j[f.key] = readField(cfg, f);
    return j;
}

// weapons\laser_<craft>.json: the craft's lasers (or charged ion cannon), as the game built them
json primaryValues(int i) {
    const u32 cfg = craftConfig(i);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = primaryId(i);
    j["Base"] = isIon(i) ? "ion_charged" : "laser";
    j["UsedBy"] = kCraftInfo[i].id;
    for (const WeaponKey& w : kWeaponKeys) {
        if (w.secondary) continue;
        for (const Field& f : kWeaponFields)
            if (std::strcmp(f.key, w.craftKey) == 0) j[w.weaponKey] = readField(cfg, f);
    }
    addLaserEnd(j, "none");
    if (isIon(i))
        for (const Field& f : kIonFields) j[f.key] = readField(cfg, f);
    return j;
}

// weapons\secondary_<craft>.json: its torpedoes / missiles / bombs (slot 0's numbers; ammo goes in all 4 slots)
json secondaryValues(int i) {
    const u32 cfg = craftConfig(i);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = secondaryId(i);
    j["Base"] = kSecondaryBase[i];
    j["UsedBy"] = kCraftInfo[i].id;
    for (const WeaponKey& w : kWeaponKeys) {
        if (!w.secondary) continue;
        for (const Field& f : kSecondaryFields)
            if (std::strcmp(f.key, w.craftKey) == 0) j[w.weaponKey] = readField(cfg, f);
    }
    return j;
}

json craftRaw(int i) {
    const u32 cfg = craftConfig(i);
    json raw = json::object();
    char k[8], v[12];
    for (u32 o = 0; o < u32(kRawBytes); o += 4) {
        std::snprintf(k, sizeof k, "0x%03X", o);
        std::snprintf(v, sizeof v, "%08X", pk32(cfg + o));
        raw[k] = v;
    }
    return raw;
}

// ---- AI lasers -------------------------------------------------------------------------------------
const char* const kAiLaserUsers[kAiLasers] = {
    "(unused?)", "TIE fighter, flock/misc", "AI X-wing", "AI A-wing, Falcon, Skyhopper, Snowspeeder", "AI B-wing",
    "AI Y-wing (gun 1)", "AI Y-wing (gun 2)", "(unknown)", "Imperial shuttle", "Star Destroyer ion cannon",
    "Star Destroyer small gun", "Death Star turret", "Turbolaser turret", "AT-AT", "AT-ST", "AT-PT",
    "Troopers", "(small gun, unnamed)", "Hoth turret, observation tower", "Hoth cannon", "(heavy, unnamed)",
    "Hoth tripod", "Blockade runner", "Home One, Mon Cal cruiser", "Maw gun tower, Yavin rebel turret", "Maw gun sphere"};

// the applied fields of an entry (+16..+24 are guesses: written to the files, not applied)
const Field kAiLaserFields[] = {
    {"LaserWidth", 0, T::F32},
    {"LaserLength", 4, T::F32},
    {"LaserSpeed", 8, T::F32},
    {"Damage", 12, T::S32},
};

std::string aiLaserId(int i) {
    char b[24];
    std::snprintf(b, sizeof b, "ai_laser_%02d", i);
    return b;
}
u32 aiLaserEntry(int i) { return kAiLaserTable + kAiLaserStride * u32(i); }

json aiLaserValues(int i) {
    const u32 e = aiLaserEntry(i);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = aiLaserId(i);
    j["Base"] = "laser";
    j["UsedBy"] = kAiLaserUsers[i];
    for (const Field& f : kAiLaserFields) j[f.key] = readField(e, f);
    // +16..+24: its muzzle flash (AiLaserNozzleCreate 7FC6F7FC reads them; 2026-12-11), applied per flash
    j["MuzzleFlashLook"] = "game";  // ("game": the look its gun class passes; 0-4 / a look name; "none": no flash)
    j["MuzzleFlashSize"] = nice(pkf(e + 16));
    j["MuzzleFlashOffset"] = nice(pkf(e + 20));
    j["MuzzleFlashDrift"] = nice(pkf(e + 24));
    j["MuzzleFlashTime"] = 0.15;
    // the blast sprite at the muzzle (LaserBlastAdd 7FC757FC, lasBlst* textures; the bright flash seen in testing)
    j["MuzzleBlastLook"] = "game";  // ("game": its gun class's, or its bolts' look when an object's LaserLook is set)
    j["MuzzleBlastSize"] = 1.0;     // (times the gun class's own)
    addLaserEnd(j, "none");
    return j;
}

// ---- AI missiles ----------------------------------------------------------------------------------
// AI missile table 0x8005CB48, 32 bytes per entry (AiMissileEntry 7FC6908C, VALUES.md 4.3): speed f32 +0, damage s32 +4,
// homing turn rate f32 +8 (deg/s); +12..+28 guesses (written to the files, not applied).
constexpr gaddr::GameAddr kAiMissileTable{0x8005CB48u};
constexpr u32 kAiMissileStride = 32;
constexpr int kAiMissiles = 2;
const char* const kAiMissileUsers[kAiMissiles] = {"(unknown)", "TIE fighter (OBJtieFighter homing missile 7FC71584)"};
const Field kAiMissileFields[] = {
    {"Speed", 0, T::F32},
    {"Damage", 4, T::S32},
    {"HomingTurnRate", 8, T::F32},
};
std::string aiMissileId(int i) {
    char b[24];
    std::snprintf(b, sizeof b, "ai_missile_%02d", i);
    return b;
}
u32 aiMissileEntry(int i) { return kAiMissileTable + kAiMissileStride * u32(i); }
json aiMissileValues(int i) {
    const u32 e = aiMissileEntry(i);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = aiMissileId(i);
    j["Base"] = "homing_rocket";
    j["UsedBy"] = kAiMissileUsers[i];
    for (const Field& f : kAiMissileFields) j[f.key] = readField(e, f);
    j["Unknown12"] = nice(pkf(e + 12));     // not applied
    j["TrackingCone"] = nice(pkf(e + 16));  // guess (cosine of the angle it keeps its target in), not applied
    j["LockOnRange"] = nice(pkf(e + 20));   // guess, not applied
    j["Unknown24"] = nice(pkf(e + 24));     // not applied
    j["Unknown28"] = nice(pkf(e + 28));     // not applied
    return j;
}

// ---- AI classes ------------------------------------------------------------------------------------
// The file kind of a class id (objects.X, CLASS-IDS.md); nullptr = no file (menus, cutscene-only, markers).
constexpr int kAtatClass = 155;  // OBJatat (0x9B)
struct AiKind {
    const char* prefix;
    const char* cls;
};
AiKind aiKind(int id) {
    switch (id) {
        case 10: case 49: case 51: case 55: case 118: case 134: case 135: case 142: case 148: case 149: case 150:
        case 151: case 158: case 168: case 169: return {nullptr, nullptr};
        default: break;
    }
    if ((id >= 35 && id <= 39) || (id >= 108 && id <= 124) || id == 161 || id == 162) return {"aicraft_", "starship"};
    if (id == 40 || (id >= 100 && id <= 106)) return {"capital_", "capital"};
    if ((id >= 42 && id <= 48) || id == 52 || id == 56 || id == 63 || (id >= 64 && id <= 68) || id == 72 || id == 73 ||
        id == 74 || id == 75 || id == 76 || id == 86 || id == 87 || id == 98 || id == 99)
        return {"turret_", "gunturret"};
    if (id >= 155 && id <= 157) return {"ground_", "ground"};
    if (id == 159 || id == 160 || id == 153 || id == 85 || id == 81 || id == 79 || id == 80 || id == 83 || (id >= 125 && id <= 133))
        return {"ground_", "ground"};
    return {"prop_", "prop"};
}
// The AI laser entry a class fires (OBJECT-JSON.md 4, functionNames.txt): -1 none known
int aiLaserOf(int id) {
    switch (id) {
        case 35: case 36: case 37: case 38: case 39: case 124: return 1;
        case 110: case 119: return 2;
        case 108: case 120: case 112: case 123: case 113: case 114: case 115: return 3;
        case 109: case 121: return 4;
        case 111: case 122: return 5;
        case 117: return 8;
        case 44: case 45: return 9;
        case 46: case 47: return 10;
        case 48: return 11;
        case 56: return 12;
        case 155: return 13;
        case 156: return 14;
        case 157: return 15;
        case 68: case 72: return 18;
        case 63: return 19;
        case 64: case 65: case 66: return 21;
        case 102: return 22;
        case 104: case 105: return 23;
        case 87: case 98: return 24;
        case 86: return 25;
        default: return -1;
    }
}
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
std::string aiId(const r2const::Named& n) { return aiKind(int(n.value)).prefix + lower(n.name); }

json aiValues(const r2const::Named& n) {
    const int id = int(n.value);
    const AiKind k = aiKind(id);
    json j = json::object();
    j["Schema"] = 1;
    j["Id"] = aiId(n);
    j["Object"] = std::string("objects.") + n.name;
    j["ClassId"] = id;
    j["Class"] = k.cls;
    j["Name"] = n.label;
    // Health: "level" keeps the level's (each placed object has its own); a number is the fallback for objects
    // with no level health (custom levels, spawns), or wins everywhere with HealthOverrideLevels
    j["Health"] = "level";
    j["HealthRandom"] = 0;
    j["HealthOverrideLevels"] = false;
    // a fallen AT-AT (tow cable, or placed as a wreck) gets the game's 200 here, whatever its Health
    if (id == kAtatClass) {
        j["FallenHealth"] = 200;
        // lua_atat.cpp: a standing AT-AT loses health from shots (at 0 it falls; the game's: only the tow cable), how it
        // falls ("random" = the game's pick, "up", "collapse", "side"), and what a fallen one can be shot in ("head" =
        // the game's three head parts, "any")
        j["StandingDamage"] = false;
        j["FallStyle"] = "random";
        j["FallenHitParts"] = "head";
    }
    if (const int l = aiLaserOf(id); l >= 0) {
        j["WeaponLaser"] = aiLaserId(l);  // read only: the entry it fires (edit that weapon file; per-class copies later)
        j["WeaponROFScale"] = 1.0;
        j["LaserEnd"] = "weapon";  // (its WeaponLaser file's LaserEnd fields; a value of its own uses this file's)
    }
    if (id == 35) j["WeaponMissile"] = aiMissileId(1);  // read only (VALUES.md 4.3; other classes' not traced)
    return j;
}

// ---- state -----------------------------------------------------------------------------------------
std::mutex s_mu;
// id -> values. s_original: the game's (session's first level). s_default: objects\ (+ weapons\). s_mods: each
// enabled mod's partial files (merged in mod order, source per field kept). s_level: the custom level's. s_lua: stats.set.
std::map<std::string, json> s_original, s_default, s_mods, s_level, s_lua;
// The level editor's changes for the running custom level (stats.set_map: map > user copy > engine defaults): id ->
// changed fields, also merged into s_level so they count at once; level.save writes them into the level's own
// objects\ folder (saveLevelEdits); dropped unsaved when another level loads.
std::map<std::string, json> s_mapEdits;
std::string s_mapEditsLevel;
std::map<std::string, std::map<std::string, std::string>> s_modSource;  // id -> field -> mod folder
std::map<std::string, std::map<u32, u32>> s_originalRaw;                 // id -> offset -> the game's word
bool s_seeded = false, s_loaded = false;

// fast copies for the object / gun hooks (rebuilt by applyLocked)
struct AiFast {
    s32 health = -1;  // -1 keep the level's
    s32 random = 0;
    bool override = false;
    float rofScale = 1.0f;
    s32 fallen = -1;  // FallenHealth (AT-AT): -1 keep the game's 200
    AtatRules atat;   // StandingDamage, FallStyle, FallenHitParts (AT-AT)
};
std::array<AiFast, 256> s_ai;
std::atomic<bool> s_anyRof{false};
std::array<double, kCrafts> s_speedScale{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};  // file MaxSpeed / the game's
std::array<std::atomic<bool>, kCrafts> s_plainIon{};  // an ion craft's file "IonGlow": false (applyLocked, plainIon)
std::array<std::atomic<int>, kCrafts> s_ionLook{};     // and its "IonColour": a custom look 5-7, else 0 (plainIon)
std::atomic<u32> s_ionLooks{0};                         // bit n: custom look n is an ion colour (ionLook)
std::array<ChargedShot, kCrafts> s_charged{};          // each craft's hold-B charged shot (applyLocked, chargedShot; s_mu)
// a player craft's shots (applyLocked): LaserLooks per muzzle, and its Hardpoints: the muzzles that fire another
// weapon file's numbers, kept as factors of the craft's own (shapeShot)
struct PointShot {
    bool set = false;
    double damage = 0, damageUp = 0;           // the point's weapon file Damage / DamageUpgraded
    double speed = 1, width = 1, length = 1;   // its LaserSpeed / LaserWidth / LaserLength over the craft's
    std::vector<int> looks;                    // its LaserLooks (empty: the craft's)
    Fires fires = Fires::Laser;                // C1: what it fires (Fires / Base)
    double projSpeed = 0, radius = 0, cooldown = 0;  // C1 projectiles: Speed, BlastRadius, Cooldown (0: the game's / none)
    int count = 0;                             // C2: Count (0: the craft's), Spread degrees, BlastDamage
    double spread = -1, blastDamage = 0;       // (spread -1: the craft's)
    Shot::Implode implode;                     // the imploder's fields ("Implode": true)
    std::string effect;                        // E1: its Effect file where a projectile ends ("": none)
    ModelRef model;                            // M3: its Model
};
// an extra gun point (H2): fires with one of the craft's own guns, from a model node and/or an offset
struct ExtraPoint {
    int with = 0;            // the gun (0-3) it fires with
    int node = 0;            // model node (0: the craft's centre)
    float offset[3] = {};    // craft space: right, up, forward
    PointShot shot;          // its weapon (set = false: the craft's own)
};
constexpr size_t kMaxExtraPoints = 16;
struct CraftShots {
    std::vector<int> looks;                    // the craft's LaserLooks (empty: the game's own)
    double damage = 0, damageUp = 0;           // the craft's WeaponPower / WeaponPowerUpgraded
    std::array<PointShot, 4> points{};         // gun:0-3 (top left, top right, bottom left, bottom right)
    std::vector<ExtraPoint> extras;            // node:N / body points
    std::vector<ExtraPoint> secondary;         // SecondaryHardpoints (H4): where its torpedoes / missiles leave from
    bool secondaryLinked = true;               // SecondaryFire: "linked" (every point each shot) / "alternate"
    Fires secondaryFires = Fires::Laser;       // C1: its WeaponSecondary file's "Fires" (Laser: the game's own)
    double secondaryRadius = 0;                // and that file's BlastRadius (0: the game's for bombs, none for missiles)
    int count = 1;                             // C2: its WeaponPrimary file's Count / Spread (every gun not named)
    double spread = 0;
    int secondaryCount = 1;                    // C2: its WeaponSecondary file's Count / Spread / BlastDamage
    double secondarySpread = 0, secondaryBlastDamage = 0;
    Shot::Implode secondaryImplode;            // and its imploder fields
    Weave secondaryWeave;                      // and its Pattern / TrailEffect (RS missile flight)
    std::string secondaryEffect;               // and its Effect (E1)
    ModelRef secondaryModel;                   // and its Model (M3)
    LockOn secondaryLockOn;                    // and its LockOn fields (RS hold-to-lock missiles)
    OwnWeapons own;                            // a LockOn primary, a secondary of ours (objects.h OwnWeapons)
    CraftExtras extra;                         // boost, laser heat, model muzzles (objects.h CraftExtras)
    CameraView cameras[2];                     // CameraChase / CameraCockpit (objects.h craftCamera)
    bool hasCamera[2] = {false, false};
};
std::array<CraftShots, kCrafts> s_shots{};
std::vector<u32> s_objColours;  // objects' LaserLook colours (0xRRGGBB) wanting a custom look (s_mu; dropped per level)
std::array<std::atomic<u32>, 3> s_lookRgb{};      // custom looks 5-7: 0x01RRGGBB, 0 unused (applyLocked)
std::array<LaserEnd, kCrafts> s_endCraft{};  // LaserEnd fields in use (applyLocked): player crafts by index
std::array<LaserEnd, 256> s_endAi{};         // AI classes by id
std::atomic<bool> s_anyEnd{false};
std::minstd_rand s_rng{12345};

fs::path folderPath() {
    const char* base = SDL_GetBasePath();
    if (!base || !*base) return {};
    return pathOf(base) / "objects";
}

bool writeJson(const fs::path& p, const json& j) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump(2) << "\n";
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        fs::rename(tmp, p, ec);
    }
    return !ec;
}

json readJson(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    json j = json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        logf("objects", "%s: not valid JSON, ignored", utf8Of(p).c_str());
        return json();
    }
    return j;
}

// the fields of a file that count (keys starting with "_" are comments), compared without their order
nlohmann::json valuesOnly(const json& j) {
    nlohmann::json r = nlohmann::json::object();
    for (auto it = j.begin(); it != j.end(); ++it)
        if (!it.key().empty() && it.key()[0] != '_') r[it.key()] = nlohmann::json::parse(it.value().dump());
    return r;
}

// every field of a file holds the game's value (new fields may be missing)
bool unedited(const nlohmann::json& have, const nlohmann::json& game) {
    // (the ai_laser files' old guessed fields, now MuzzleFlashSize / Offset / Drift: a file that only has them is unedited)
    static const char* const kRetired[] = {"Spread", "FireInterval", "Lead"};
    auto retired = [&](const std::string& k) {
        return !game.contains(k) && game.contains("MuzzleFlashSize") && std::find(std::begin(kRetired), std::end(kRetired), k) != std::end(kRetired);
    };
    for (auto it = have.begin(); it != have.end(); ++it)
        if (retired(it.key())) continue;
        else if (!game.contains(it.key()) || game[it.key()] != it.value()) return false;
    return true;
}

// every *.json in dir and dir\weapons: id (file name) -> values
std::map<std::string, json> readFolder(const fs::path& dir) {
    std::map<std::string, json> out;
    std::error_code ec;
    for (const fs::path& d : {dir, dir / "weapons"}) {
        if (!fs::is_directory(d, ec)) continue;
        for (const auto& e : fs::directory_iterator(d, ec)) {
            if (!e.is_regular_file(ec) || e.path().extension() != ".json") continue;
            json j = readJson(e.path());
            if (!j.is_null()) out[utf8Of(e.path().stem())] = std::move(j);
        }
    }
    return out;
}

// every *.wav in dir\sounds (custom_sound.cpp): name -> its path, added over `out`
void readSounds(const fs::path& dir, std::map<std::string, fs::path>& out) {
    std::error_code ec;
    const fs::path d = dir / "sounds";
    if (!fs::is_directory(d, ec)) return;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        std::string ext = utf8Of(e.path().extension());
        for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (e.is_regular_file(ec) && ext == ".wav") out[utf8Of(e.path().stem())] = e.path();
    }
}

// every *.glb in dir\models (M1, weapon_models.cpp): name -> its path, added over `out`
void readModels(const fs::path& dir, std::map<std::string, fs::path>& out) {
    std::error_code ec;
    const fs::path d = dir / "models";
    if (!fs::is_directory(d, ec)) return;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        std::string ext = utf8Of(e.path().extension());
        for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (e.is_regular_file(ec) && ext == ".glb") out[utf8Of(e.path().stem())] = e.path();
    }
}

// every *.png in dir\textures (effects.cpp, a sprite layer's "Texture"): name -> its path, added over `out`
void readTextures(const fs::path& dir, std::map<std::string, fs::path>& out) {
    std::error_code ec;
    const fs::path d = dir / "textures";
    if (!fs::is_directory(d, ec)) return;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        std::string ext = utf8Of(e.path().extension());
        for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (e.is_regular_file(ec) && ext == ".png") out[utf8Of(e.path().stem())] = e.path();
    }
}

// every *.json in dir\models (model_settings.h): model name -> its settings, merged key by key over `out` (a later
// layer's key wins: the map's own file over a mod's over the exe folder's)
void readModelSettings(const fs::path& dir, std::map<std::string, nlohmann::json>& out) {
    std::error_code ec;
    const fs::path d = dir / "models";
    if (!fs::is_directory(d, ec)) return;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        std::string ext = utf8Of(e.path().extension());
        for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (!e.is_regular_file(ec) || ext != ".json") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false, true);
        if (!j.is_object()) {
            logf("objects", "%s: not a JSON object, skipped", utf8Of(e.path()).c_str());
            continue;
        }
        nlohmann::json& m = out[utf8Of(e.path().stem())];
        if (!m.is_object()) m = nlohmann::json::object();
        for (auto it = j.begin(); it != j.end(); ++it) m[it.key()] = it.value();
    }
}

// every *.json in dir\effects (E1): name -> its text, added over `out` (a file replaces one of the same name whole)
void readEffects(const fs::path& dir, std::map<std::string, std::string>& out) {
    std::error_code ec;
    const fs::path d = dir / "effects";
    if (!fs::is_directory(d, ec)) return;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        if (!e.is_regular_file(ec) || e.path().extension() != ".json") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        out[utf8Of(e.path().stem())] = ss.str();
    }
}

// objects\, the mods' objects\ and the running custom level's objects\ (caller holds s_mu); their effects\ folders
// the same way (effects.cpp)
void loadLayersLocked() {
    const fs::path root = folderPath();
    s_default = root.empty() ? std::map<std::string, json>{} : readFolder(root);
    std::map<std::string, std::string> fx;
    std::map<std::string, fs::path> snd, mdl, tex;
    std::map<std::string, nlohmann::json> mset;  // (model_settings.h: <name>.json beside the .glb files)
    // (leveleditor\models\ next to the exe first: the sprite trees, tools\sprite_trees; objects\models\ wins a name)
    if (!root.empty()) readModels(root.parent_path() / "leveleditor", mdl);
    if (!root.empty()) msettings::seed(root / "models");  // (a settings file for each .glb that has none)
    if (!root.empty()) readEffects(root, fx), readTextures(root, tex), readSounds(root, snd), readModels(root, mdl), readModelSettings(root, mset);
    s_mods.clear();
    s_modSource.clear();
    std::error_code ec;
    for (const modlist::Folder& f : modlist::folders()) {  // (the running level's own mods last)
        if (!f.enabled || f.replaced) continue;
        readEffects(f.dir / "objects", fx);
        readTextures(f.dir / "objects", tex);
        readSounds(f.dir / "objects", snd);
        readModels(f.dir / "objects", mdl);
        readModelSettings(f.dir / "objects", mset);
        for (auto& [id, j] : readFolder(f.dir / "objects")) {
            json& m = s_mods[id];
            if (m.is_null()) m = json::object();
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key().empty() || it.key()[0] == '_') continue;
                m[it.key()] = it.value();
                s_modSource[id][it.key()] = f.name;
            }
        }
    }
    // the custom level's own folder (<level>\objects), read while it loads: these layers are read at every level load
    // (hleConfigInit), before the level runs (currentId is "" then, and a map in leveleditor\ is in no mods root). Its
    // models get their settings file too
    s_level.clear();
    const std::string lvl = level::loadingId();
    if (const std::string dir = level::loadingDir(); !dir.empty()) {
        if (const fs::path d = pathOf(dir) / "objects"; fs::is_directory(d, ec)) {
            s_level = readFolder(d);
            readEffects(d, fx);
            readTextures(d, tex);
            readSounds(d, snd);
            readModels(d, mdl);
            msettings::seed(d / "models");
            readModelSettings(d, mset);
        }
    }
    if (s_mapEditsLevel != lvl) s_mapEdits.clear(), s_mapEditsLevel = lvl;  // (unsaved edits of another level: gone)
    for (const auto& [id, f] : s_mapEdits) {
        json& m = s_level[id];
        if (!m.is_object()) m = json::object();
        for (auto it = f.begin(); it != f.end(); ++it) m[it.key()] = it.value();
    }
    // "rs:<name>" models and sounds named in these files: made from the player's Rebel Strike disc (rs_import.h)
    std::set<std::string> rs;
    for (const auto& [name, text] : fx) rsimport::namesIn(text, rs);
    for (const auto* layer : {&s_default, &s_mods, &s_level})
        for (const auto& [id, j] : *layer) rsimport::namesIn(j.dump(), rs);
    rsimport::provide(rs, snd, mdl);
    // "rl:<model>[@detail]": Rogue Leader's own models as .glb files, made on a thread (rl_import.h; registered once ready)
    for (const auto* layer : {&s_default, &s_mods, &s_level})
        for (const auto& [id, j] : *layer) rlimport::requestIn(j.dump());
    effects::setTextures(tex);
    effects::setFiles(fx);
    csound::setFiles(snd);
    wmodels::setFiles(mdl);
    msettings::setFiles(std::move(mset));
    s_loaded = true;
}

int craftIndex(const std::string& id) {
    for (int i = 0; i < kCrafts; i++)
        if (id == kCraftInfo[i].id) return i;
    return -1;
}

// ---- craft variants' files (objects.h addCraftFile / setCraftFile) ----
struct VariantFile {
    int base = -1, flightFrom = -1;
    json fields;                                        // its seed's own fields
    std::vector<std::pair<std::string, json>> weapons;  // weapon files to seed with it
};
std::map<std::string, VariantFile> s_variantFiles;  // file id -> its base craft
std::array<std::string, kCrafts> s_fileFor{};        // craft index -> the file it flies with now ("" its own)
// the file craft i flies with now
std::string fileOf(int i) { return s_fileFor[size_t(i)].empty() ? std::string(kCraftInfo[i].id) : s_fileFor[size_t(i)]; }
// a variant file's base craft file ("" not one)
std::string variantBase(const std::string& id) {
    const auto it = s_variantFiles.find(id);
    return it == s_variantFiles.end() ? std::string() : std::string(kCraftInfo[it->second.base].id);
}
// a player craft's file or a variant's: its weapon fields come from the weapon files it names
bool isCraftFile(const std::string& id) { return craftIndex(id) >= 0 || s_variantFiles.count(id) != 0; }
bool anyLayerHas(const std::string& id) {
    return s_original.count(id) || s_default.count(id) || s_mods.count(id) || s_level.count(id) || s_lua.count(id);
}

const json* layered(const std::string& id, const std::string& key, std::string* source, bool withLua = true);

// the weapon file a craft names (WeaponPrimary / WeaponSecondary), "" for "none" or a file nobody has (logged once)
std::string weaponFileOf(const std::string& craftId, bool secondary, bool withLua = true) {
    const json* n = layered(craftId, secondary ? "WeaponSecondary" : "WeaponPrimary", nullptr, withLua);
    if (!n || !n->is_string()) return {};
    const std::string w = n->get<std::string>();
    if (w.empty() || w == "none") return {};
    if (anyLayerHas(w)) return w;
    static std::map<std::string, bool> logged;
    if (!logged[craftId + "/" + w]) logged[craftId + "/" + w] = true, logf("objects", "%s: weapon file %s not found", craftId.c_str(), w.c_str());
    return {};
}

// the value in use for one field, and where it came from ("" = nowhere). withLua false: without stats.set (the
// "default" the stats panel shows). A player craft's weapon field (kWeaponKeys) comes from the craft's own layers when
// one overrides it, else from the weapon file it names (all that file's layers), else the game's.
const json* layered(const std::string& id, const std::string& key, std::string* source, bool withLua) {
    auto find = [&](const std::map<std::string, json>& m) -> const json* {
        const auto it = m.find(id);
        if (it == m.end()) return nullptr;
        const auto f = it->second.find(key);
        return f == it->second.end() ? nullptr : &*f;
    };
    if (withLua)
        if (const json* v = find(s_lua)) {
            if (source) *source = "lua";
            return v;
        }
    if (const json* v = find(s_level)) {
        if (source) *source = "level:" + level::loadingId();
        return v;
    }
    if (const json* v = find(s_mods)) {
        if (source) *source = "mod:" + s_modSource[id][key];
        return v;
    }
    if (const json* v = find(s_default)) {
        if (source) *source = "default";
        return v;
    }
    if (const WeaponKey* w = weaponKeyOf(key); w && isCraftFile(id)) {
        const std::string wid = weaponFileOf(id, w->secondary, withLua);
        if (!wid.empty())
            if (const json* v = layered(wid, w->weaponKey, source, withLua)) {
                if (source) *source += " (" + wid + ")";
                return v;
            }
    }
    if (const std::string b = variantBase(id); !b.empty())  // (a craft variant's file: what it leaves out is its base's)
        return layered(b, key, source, withLua);
    if (const json* v = find(s_original)) {
        if (source) *source = "game";
        return v;
    }
    if (source) source->clear();
    return nullptr;
}

// one id's LaserEnd fields; false when its LaserEnd is "weapon" (or it has none)
bool laserEndOf(const std::string& id, LaserEnd* out) {
    const json* e = layered(id, "LaserEnd", nullptr);
    if (!e || !e->is_string()) return false;
    const std::string v = e->get<std::string>();
    LaserEnd r;
    if (v == "puff") r.effect = LaserEnd::kPuff;
    else if (v == "spark") r.effect = LaserEnd::kSpark;
    else if (v == "both") r.effect = LaserEnd::kPuff | LaserEnd::kSpark;
    else if (v == "none") r.effect = 0;
    else if (v == "weapon" || v.empty()) return false;
    else r.file = v;  // (E1: an effect file, objects\effects\<name>.json)
    double d;
    if (numberOf(layered(id, "LaserEndScale", nullptr), &d) && d > 0.0) r.scale = std::min(d, 20.0);
    if (numberOf(layered(id, "LaserEndOnHit", nullptr), &d)) r.onHit = d != 0.0;
    if (numberOf(layered(id, "LaserEndSound", nullptr), &d)) r.sound = d != 0.0;
    if (numberOf(layered(id, "LaserEndChance", nullptr), &d) && std::isfinite(d)) r.chance = std::clamp(d, 0.0, 1.0);
    *out = r;
    return true;
}

// every field of an id, layers merged (base: the default file, else the game's)
json effective(const std::string& id) {
    json r = json::object();
    if (const std::string b = variantBase(id); !b.empty()) r = effective(b);  // (a variant: its base's, then its own)
    for (const auto* m : {&s_original, &s_default, &s_mods, &s_level, &s_lua}) {
        const auto it = m->find(id);
        if (it == m->end()) continue;
        for (auto f = it->second.begin(); f != it->second.end(); ++f)
            if (!f.key().empty() && f.key()[0] != '_') r[f.key()] = f.value();
    }
    if (isCraftFile(id))  // (a player craft's weapon fields: from the weapon files it names, unless it overrides them)
        for (const WeaponKey& w : kWeaponKeys)
            if (const json* v = layered(id, w.craftKey, nullptr)) r[w.craftKey] = *v;
    return r;
}

// one field's word to write: the value in use, or the game's own word when that is unchanged (no rounding drift)
bool wantWord(const std::string& id, const Field& f, u32* out) {
    const std::string vb = variantBase(id), gid = vb.empty() ? id : vb;  // (a variant file: its base's own words)
    const auto raw = s_originalRaw.find(gid);
    if (raw == s_originalRaw.end()) return false;
    const auto orw = raw->second.find(f.off);
    if (orw == raw->second.end()) return false;
    *out = orw->second;
    const json* v = layered(id, f.key, nullptr);
    double d;
    if (!numberOf(v, &d)) return true;
    const auto orig = s_original.find(gid);
    if (orig != s_original.end()) {
        const auto ov = orig->second.find(f.key);
        if (ov != orig->second.end() && *ov == *v) return true;
    }
    switch (f.type) {
        case T::F32: *out = f2w(d); break;
        case T::S32: *out = u32(s32(std::lround(d))); break;
        case T::U8Bool: *out = d != 0.0 ? 1u : 0u; break;
        case T::Rof:
            if (!(d > 0.0)) return true;  // 0 / negative: keep the game's
            *out = f2w(1.0 / d);
            break;
    }
    return true;
}

void writeField(u32 base, const Field& f, u32 w) {
    if (f.type == T::U8Bool) {
        if (pk8(base + f.off) != (w & 0xFF)) wr8(base + f.off, w & 0xFF);
    } else if (pk32(base + f.off) != w) {
        wr32(base + f.off, w);
    }
}

// One LaserLooks entry: a look 0-4 (or its name), or a colour ("#RRGGBB" or a name): the colours in use get the custom
// looks 5-7 (bolt_tex.cpp) in the order the crafts' files name them, a fourth one falls back to red. -1: not valid.
int lookOf(const json& e, std::vector<u32>& custom) {
    double d;
    if (numberOf(&e, &d)) return d >= 0 && d <= 4 && d == std::floor(d) ? int(d) : -1;
    if (!e.is_string()) return -1;
    std::string t = e.get<std::string>();
    for (char& ch : t) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    static const std::pair<const char*, int> kLooks[] = {{"green", 0}, {"red", 1}, {"ion", 2}, {"pink", 3}, {"pink_large", 4}};
    for (const auto& [name, look] : kLooks)
        if (t == name) return look;
    static const std::pair<const char*, u32> kColours[] = {{"white", 0xFFFFFF}, {"blue", 0x3070FF}, {"yellow", 0xFFE030},
                                                           {"orange", 0xFF8020}, {"purple", 0xA040FF}, {"cyan", 0x30FFFF}};
    s64 rgb = -1;
    for (const auto& [name, c] : kColours)
        if (t == name) rgb = c;
    if (rgb < 0 && t.size() == 7 && t[0] == '#' && std::all_of(t.begin() + 1, t.end(), [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)) != 0; }))
        rgb = s64(std::strtoul(t.c_str() + 1, nullptr, 16));
    if (rgb < 0) return -1;
    if (const auto it = std::find(custom.begin(), custom.end(), u32(rgb)); it != custom.end()) return 5 + int(it - custom.begin());
    if (custom.size() >= s_lookRgb.size()) {
        static bool logged = false;
        if (!logged) logged = true, logf("objects", "LaserLooks: more than 3 custom bolt colours in use, #%06X drawn red", u32(rgb));
        return 1;
    }
    custom.push_back(u32(rgb));
    return 4 + int(custom.size());
}

// LaserLooks of file `id` (the game's textures 0-4, or colours: custom looks 5-7)
std::vector<int> looksOf(const std::string& id, std::vector<u32>& customLooks) {
    std::vector<int> looks;
    if (const json* lk = layered(id, "LaserLooks", nullptr); lk && lk->is_array())
        for (const auto& e : *lk)
            if (const int look = lookOf(e, customLooks); look >= 0) looks.push_back(look);
    return looks;
}

// a point's place: "node:N" (a node of the craft's model) or "body" (its centre), moved by "Offset" [right, up,
// forward]; "" or why not
std::string placeOf(const json& e, ExtraPoint& x) {
    const std::string point = e.is_object() && e.contains("Point") && e["Point"].is_string() ? e["Point"].get<std::string>() : "";
    if (point.compare(0, 5, "node:") == 0) {
        char* end = nullptr;
        const long n = std::strtol(point.c_str() + 5, &end, 10);
        if (point.size() <= 5 || *end || n < 1 || n > 255) return "Point \"" + point + "\" is not node:1 - node:255";
        x.node = int(n);
    } else if (point != "body") {
        return "Point \"" + point + "\" is not gun:0 - gun:3, node:N or body";
    }
    if (e.contains("Offset")) {
        const json& o = e["Offset"];
        double d[3];
        if (!o.is_array() || o.size() != 3 || !numberOf(&o[0], &d[0]) || !numberOf(&o[1], &d[1]) || !numberOf(&o[2], &d[2]))
            return "Offset of " + point + " is not [right, up, forward]";
        for (int k = 0; k < 3; k++) x.offset[k] = float(d[k]);
    }
    return {};
}

// Custom weapons C1: what weapon file `file` fires: its "Fires" ("laser", "ion", "proton", "cluster", "bomb"), else (not
// explicitOnly) its Base when that is one of proton / cluster / bomb (the read-only Base of a secondary file; guesses
// with "?" don't count). -1: not named (or not known: logged once).
int firesOf(const std::string& file, bool explicitOnly) {
    static const std::pair<const char*, Fires> kNames[] = {{"laser", Fires::Laser}, {"ion", Fires::Ion}, {"proton", Fires::Proton},
                                                           {"torpedo", Fires::Proton}, {"cluster", Fires::Cluster}, {"bomb", Fires::Bomb},
                                                           {"none", Fires::None}};
    auto named = [&](const json* v, bool projectilesOnly) -> int {
        if (!v || !v->is_string()) return -1;
        const std::string t = v->get<std::string>();
        for (const auto& [n, f] : kNames)
            if (t == n && (!projectilesOnly || (f != Fires::Laser && f != Fires::Ion))) return int(f);
        return -2;
    };
    const int f = named(layered(file, "Fires", nullptr), false);
    if (f == -2) {
        static std::map<std::string, bool> logged;
        if (!logged[file]) logged[file] = true, logf("objects", "%s: Fires is not laser, ion, proton, cluster or bomb (ignored)", file.c_str());
    }
    if (f >= 0 || explicitOnly) return f < 0 ? -1 : f;
    const int b = named(layered(file, "Base", nullptr), true);
    return b < 0 ? -1 : b;
}

// The imploder fields of weapon file `file` (2026-12-06): "Implode": true, StopAfter, HoldTime, PullRadius,
// PullTime, PullSpeed, KillRadius, BurstSpeed (each optional, clamped). The sonic mine (2026-12-09, sonic_mine.cpp): "Shockwave":
// { StartRadius, EndRadius, Time, Thickness, Shape, Damage, StaticDamage, LineOfSight, Friendly } and "Duck": { Down,
// Hold, Up, Level }
Shot::Implode implodeOf(const std::string& file) {
    Shot::Implode m;
    const json* on = layered(file, "Implode", nullptr);
    m.on = on && ((on->is_boolean() && on->get<bool>()) || (on->is_number() && on->get<double>() != 0.0));
    const json* sw = layered(file, "Shockwave", nullptr);
    if (sw && sw->is_object()) {
        m.on = m.shell = true;
        m.stopAfter = 1.2;  // (Rebel Strike's flight; the charge is RS's own timing, sonic_mine.cpp)
        m.duckDown = 0.3, m.duckUp = 0.5;  // (RS's AudioDuck?: 0.3 s down, back over 0.5 s after the boom)
        m.holdFx = "", m.explodeFx = "sonic_xplo", m.pullFx = "", m.endFx = "", m.launchFx = "sonic_release";
        auto sub = [&](const char* key, double& v, double lo, double hi) {
            if (const auto it = sw->find(key); it != sw->end() && it->is_number() && std::isfinite(it->get<double>()))
                v = std::clamp(it->get<double>(), lo, hi);
        };
        auto flag = [&](const char* key, bool& v) {
            if (const auto it = sw->find(key); it != sw->end() && it->is_boolean()) v = it->get<bool>();
        };
        sub("StartRadius", m.shellStart, 0.0, 5000.0);
        sub("EndRadius", m.shellEnd, 1.0, 5000.0);
        sub("Time", m.shellTime, 0.1, 30.0);
        sub("Thickness", m.shellThick, 1.0, 1000.0);
        sub("Damage", m.shellDamage, 0.0, 100000.0);
        sub("StaticDamage", m.shellStatic, 0.0, 100000.0);
        flag("LineOfSight", m.los);
        flag("Friendly", m.friendly);
        if (const auto it = sw->find("Shape"); it != sw->end() && it->is_string()) m.disc = it->get<std::string>() != "sphere";
        if (const json* dk = layered(file, "Duck", nullptr); dk && dk->is_object()) {
            auto d = [&](const char* key, double& v, double lo, double hi) {
                if (const auto it = dk->find(key); it != dk->end() && it->is_number() && std::isfinite(it->get<double>()))
                    v = std::clamp(it->get<double>(), lo, hi);
            };
            d("Down", m.duckDown, 0.0, 10.0);
            d("Hold", m.duckHold, 0.0, 30.0);
            d("Up", m.duckUp, 0.0, 10.0);
            d("Level", m.duckLevel, 0.0, 1.0);
        }
    }
    if (!m.on) return m;
    auto field = [&](const char* key, double& v, double lo, double hi) {
        double d;
        if (numberOf(layered(file, key, nullptr), &d) && std::isfinite(d)) v = std::clamp(d, lo, hi);
    };
    field("StopAfter", m.stopAfter, 0.0, 10.0);
    field("HoldTime", m.hold, 0.0, 10.0);
    field("PullRadius", m.radius, 10.0, 5000.0);
    field("PullTime", m.pullTime, 0.1, 20.0);
    field("PullSpeed", m.pullSpeed, 1.0, 5000.0);
    field("KillRadius", m.killRadius, 1.0, 1000.0);
    field("BurstSpeed", m.burstSpeed, 0.0, 2000.0);
    // E1: its effect files (objects\effects\; "none": nothing)
    auto fx = [&](const char* key, std::string& v) {
        if (const json* e = layered(file, key, nullptr); e && e->is_string()) v = e->get<std::string>() == "none" ? "" : e->get<std::string>();
    };
    fx("HoldEffect", m.holdFx);
    fx("ExplodeEffect", m.explodeFx);
    fx("PullEffect", m.pullFx);
    fx("EndEffect", m.endFx);
    fx("LaunchEffect", m.launchFx);
    return m;
}

// Rebel Strike's missile flight fields of weapon file `file` (objects.h Weave): "Pattern" corkscrew / jinks with
// PatternSize, PatternSpeed, FadeIn, FadeOut (defaults: RS's widest patterns, 3 and 7), "TrailEffect", "TrailEvery"
Weave weaveOf(const std::string& file) {
    Weave w;
    if (const json* p = layered(file, "Pattern", nullptr); p && p->is_string()) {
        const std::string v = p->get<std::string>();
        if (v == "corkscrew") w.mode = 1, w.size = 5, w.speed = 1200, w.fadeIn = 20, w.fadeOut = 10;
        else if (v == "jinks") w.mode = 2, w.size = 15, w.speed = 50, w.fadeIn = 15, w.fadeOut = 5;
        else if (v != "none") logf("objects", "%s: Pattern \"%s\" is not corkscrew, jinks or none (ignored)", file.c_str(), v.c_str());
    }
    auto field = [&](const char* key, double& v, double lo, double hi) {
        double d;
        if (numberOf(layered(file, key, nullptr), &d) && std::isfinite(d)) v = std::clamp(d, lo, hi);
    };
    field("PatternSize", w.size, 0.0, 500.0);
    field("PatternSpeed", w.speed, 0.1, 10000.0);
    field("FadeIn", w.fadeIn, 0.0, 5000.0);
    field("FadeOut", w.fadeOut, 0.0, 5000.0);
    if (const json* e = layered(file, "TrailEffect", nullptr); e && e->is_string() && e->get<std::string>() != "none") w.trailFx = e->get<std::string>();
    field("TrailEvery", w.trailEvery, 0.01, 2.0);
    return w;
}

// Rebel Strike's hold-to-lock missiles (objects.h LockOn): "LockOn", "VolleyPattern", "MaxLocks", "LockOnRange",
// "AmmoRegen", "LockSound", "LaunchSound", "LaunchSoundCockpit"
LockOn lockOnOf(const std::string& file) {
    LockOn l;
    if (const json* o = layered(file, "LockOn", nullptr); o && o->is_boolean()) l.on = o->get<bool>();
    if (!l.on) return l;
    // RS's flight patterns by number (RS-WEAPONS.md 2b: WPNplayerSecondary +0x4C, HomingSetSpiral / HomingSetJink):
    // {mode, size, speed, fade in, fade out}; the corkscrews' speed the middle of RS's random range
    static const double kRs[8][5] = {{0, 0, 0, 0, 0},       {1, 1, 380, 2.5, 2.5}, {1, 3, 750, 15, 5}, {1, 5, 1200, 20, 10},
                                     {2, 1, 5, 5, 5},       {2, 3, 5, 15, 5},      {2, 5, 30, 15, 5},  {2, 15, 50, 15, 5}};
    if (const json* p = layered(file, "VolleyPattern", nullptr); p && p->is_number()) {
        const int n = int(std::clamp(std::lround(p->get<double>()), 0L, 7L));
        l.volleyMode = int(kRs[n][0]), l.volleyRs = n > 0;
        l.volleySize = kRs[n][1], l.volleySpeed = kRs[n][2], l.volleyFadeIn = kRs[n][3], l.volleyFadeOut = kRs[n][4];
    } else if (p && p->is_string()) {
        const std::string v = p->get<std::string>();
        if (v == "corkscrew") l.volleyMode = 1;
        else if (v == "jinks") l.volleyMode = 2;
        else if (v != "none") logf("objects", "%s: VolleyPattern \"%s\" is not none, corkscrew or jinks (none)", file.c_str(), v.c_str());
    }
    double d;
    if (numberOf(layered(file, "MaxLocks", nullptr), &d) && std::isfinite(d)) l.maxLocks = int(std::clamp(std::lround(d), 1L, 8L));
    if (numberOf(layered(file, "LockOnRange", nullptr), &d) && std::isfinite(d) && d > 0) l.range = std::clamp(d, 50.0, 20000.0);
    if (numberOf(layered(file, "AmmoRegen", nullptr), &d) && std::isfinite(d)) l.regen = std::clamp(d, 0.0, 600.0);
    auto str = [&](const char* key, std::string& v) {
        if (const json* e = layered(file, key, nullptr); e && e->is_string() && e->get<std::string>() != "none") v = e->get<std::string>();
    };
    str("LockSound", l.lockSound);
    if (const json* t = layered(file, "LockTargets", nullptr); t && t->is_string()) {
        const std::string v = t->get<std::string>();
        if (v == "all") l.allTargets = true;
        else if (v != "fighters") logf("objects", "%s: LockTargets \"%s\" is not fighters or all (fighters)", file.c_str(), v.c_str());
    }
    str("LaunchSound", l.launchSound);
    l.launchSoundCockpit = l.launchSound;
    str("LaunchSoundCockpit", l.launchSoundCockpit);
    return l;
}

// E1: the effect file weapon file `file` plays where its torpedo / missile / bomb ends: its "Effect" ("none": nothing),
// else `def` ("blast" for one with a BlastRadius, else nothing: the game's own explosion only)
std::string effectOf(const std::string& file, const char* def) {
    const json* e = layered(file, "Effect", nullptr);
    if (!e || !e->is_string()) return def;
    const std::string v = e->get<std::string>();
    return v == "none" ? std::string() : v;
}

bool colourOf(const json& t, u32& rgb) {  // [r, g, b] 0-255 or "#RRGGBB"
    if (t.is_array() && t.size() == 3 && t[0].is_number() && t[1].is_number() && t[2].is_number()) {
        rgb = 0;
        for (size_t i = 0; i < 3; i++) rgb = rgb << 8 | u32(std::clamp(t[i].get<double>(), 0.0, 255.0));
        return true;
    }
    if (!t.is_string()) return false;
    const std::string v = t.get<std::string>();
    if (v.size() != 7 || v[0] != '#') return false;
    char* end = nullptr;
    rgb = u32(std::strtoul(v.c_str() + 1, &end, 16));
    return !*end;
}

// M3: weapon file `file`'s projectile model: "Model" (objects\models\<name>.glb; "none" / missing: the game's own),
// "ModelScale" (0.01-100), "ModelRotate" [x, y, z] degrees, "Spin" degrees / s (-3600..3600); "Trail" (default: true
// with the game's own model, false with a Model: a custom projectile leaves no game torpedo / missile trail
// 2026-12-09); "TrailColor" [r, g, b] 0-255 or "#RRGGBB" (2026-12-17; with or without a Model)
ModelRef modelOf(const std::string& file) {
    ModelRef m;
    const json* n = layered(file, "Model", nullptr);
    const bool custom = n && n->is_string() && n->get<std::string>() != "none";
    m.trail = !custom;
    if (const json* t = layered(file, "Trail", nullptr); t && t->is_boolean()) m.trail = t->get<bool>();
    if (const json* t = layered(file, "TrailColor", nullptr)) {
        u32 rgb = 0;
        if (colourOf(*t, rgb)) m.trailRgba = rgb << 8 | 0xFFu;
        else {
            static std::map<std::string, bool> logged;
            if (!logged[file]) logged[file] = true, logf("objects", "%s: TrailColor wants [r, g, b] (0-255) or \"#RRGGBB\"", file.c_str());
        }
    }
    if (!custom) return m;
    m.name = n->get<std::string>();
    double d;
    if (numberOf(layered(file, "ModelScale", nullptr), &d) && std::isfinite(d)) m.scale = std::clamp(d, 0.01, 100.0);
    if (numberOf(layered(file, "Spin", nullptr), &d) && std::isfinite(d)) m.spin = std::clamp(d, -3600.0, 3600.0);
    if (const json* r = layered(file, "ModelRotate", nullptr); r && r->is_array() && r->size() == 3)
        for (size_t i = 0; i < 3; i++)
            if ((*r)[i].is_number()) m.rot[i] = std::clamp((*r)[i].get<double>(), -360.0, 360.0);
    return m;
}

// A player craft's shots (caller holds s_mu): its LaserLooks, and its Hardpoints (H1, 2026-12-06: each gun point
// can fire its own weapon file): [{ "Point": "gun:0", "Weapon": "laser_red" }, ...], gun:0-3 = the craft's own muzzles
// top left, top right, bottom left, bottom right (seen from behind); the points not named fire the craft's weapon.
// H2 (2026-12-06): extra points fire one more bolt each time their gun ("With", default gun:0) fires:
// { "Point": "node:12", "Weapon": "laser_big", "With": "gun:1", "Offset": [right, up, forward] }, or "Point": "body"
// (the craft's centre) with an Offset; no Weapon: the craft's own.
// Hardpoints "nodes:<name or tag>" (2026-12-15): the craft file's "Nodes" class (its Ship Editor file, nodes\class_XX.json,
// e.g. "0x25" the TIE interceptor) gives the points: one "body" point per node, the node's place as its Offset (plus the
// entry's own Offset). false: not a nodes: point.
bool nodesPoints(const std::string& id, const json& e, std::vector<ExtraPoint>& out, std::string& why) {
    const std::string point = e.is_object() && e.contains("Point") && e["Point"].is_string() ? e["Point"].get<std::string>() : "";
    if (point.compare(0, 6, "nodes:") != 0) return false;
    int cls = -1;
    if (const json* n = layered(id, "Nodes", nullptr); n && n->is_string()) cls = int(std::strtol(n->get<std::string>().c_str(), nullptr, 0));
    else if (n && n->is_number()) cls = n->get<int>();
    if (cls <= 0 || cls > 255) {
        why = point + " needs the file's \"Nodes\": the ship class whose nodes it uses (\"0x25\")";
        return true;
    }
    json plain = e;
    plain["Point"] = "body";
    ExtraPoint base;
    if (why = placeOf(plain, base); !why.empty()) return true;
    const auto pts = shipnodes::nodePoints(cls, point.substr(6));
    if (pts.empty()) why = point + ": class " + std::to_string(cls) + " has no such node (Ship Editor)";
    for (const auto& p : pts) {
        ExtraPoint x = base;
        for (int k = 0; k < 3; k++) x.offset[k] += float(p[size_t(k)]);
        out.push_back(x);
    }
    return true;
}

// CameraChase / CameraCockpit (objects.h craftCamera): { "Eye": [x, y, z], "Look": [x, y, z], "Value": n }
bool cameraOf(const std::string& id, const char* key, CameraView& out) {
    const json* c = layered(id, key, nullptr);
    if (!c || !c->is_object()) return false;
    auto vec = [&](const char* k, float v[3]) {
        if (!c->contains(k) || !(*c)[k].is_array() || (*c)[k].size() != 3) return false;
        for (size_t i = 0; i < 3; i++) {
            double d;
            if (!numberOf(&(*c)[k][i], &d) || !std::isfinite(d)) return false;
            v[i] = float(std::clamp(d, -1000.0, 1000.0));
        }
        return true;
    };
    out.eye = vec("Eye", out.eyeAt), out.look = vec("Look", out.lookAt);
    double d;
    if (c->contains("Value") && numberOf(&(*c)["Value"], &d) && std::isfinite(d)) out.value = true, out.valueIs = float(d);
    return out.eye || out.look || out.value;
}

// BoostMultiplier, BoostTrail, LaserMuzzles, and the primary file's HeatTime / CoolTime (objects.h CraftExtras)
CraftExtras extrasOf(const std::string& id) {
    CraftExtras x;
    static std::map<std::string, bool> logged;
    auto bad = [&](const std::string& why) {
        if (!logged[id + why]) logged[id + why] = true, logf("objects", "%s: %s (ignored)", id.c_str(), why.c_str());
    };
    double d;
    if (numberOf(layered(id, "BoostMultiplier", nullptr), &d) && d >= 1) x.boost = std::min(d, 10.0);
    if (const json* t = layered(id, "BoostTrail", nullptr); t && *t != "none") {
        if (u32 rgb; colourOf(*t, rgb)) x.boostTrail = rgb << 8 | 0xFFu;
        else bad("BoostTrail wants [r, g, b] (0-255), \"#RRGGBB\" or \"none\"");
    }
    if (const json* m = layered(id, "LaserMuzzles", nullptr); m && *m != "none") {
        if (*m == "linked") x.muzzles = CraftExtras::Muzzles::Linked;
        else if (*m == "alternate") x.muzzles = CraftExtras::Muzzles::Alternate;
        else bad("LaserMuzzles is not linked, alternate or none");
    }
    if (const std::string pw = weaponFileOf(id, false); !pw.empty()) {
        if (numberOf(layered(pw, "HeatTime", nullptr), &d) && d > 0) x.heatTime = std::clamp(d, 0.1, 600.0), x.coolTime = 2.0;
        if (numberOf(layered(pw, "CoolTime", nullptr), &d) && d > 0) x.coolTime = std::clamp(d, 0.1, 600.0);
    }
    return x;
}

CraftShots shotsOf(const std::string& id, std::vector<u32>& customLooks, bool ownSecondary) {
    auto num = [](const std::string& file, const char* key) {
        double d = 0;
        return numberOf(layered(file, key, nullptr), &d) && std::isfinite(d) ? d : 0.0;
    };
    CraftShots cs;
    cs.extra = extrasOf(id);
    cs.looks = looksOf(id, customLooks);
    cs.damage = num(id, "WeaponPower"), cs.damageUp = num(id, "WeaponPowerUpgraded");
    const double speed = num(id, "LaserSpeed"), width = num(id, "LaserWidth"), length = num(id, "LaserLength");
    static std::map<std::string, bool> logged;
    auto bad = [&](const std::string& why) {
        if (!logged[id + why]) logged[id + why] = true, logf("objects", "%s: Hardpoints: %s (ignored)", id.c_str(), why.c_str());
    };
    // H4 (2026-12-06, "vader's tie fires his clusters from both sides of his ship each shot"):
    // "SecondaryHardpoints": [{ "Point": "body", "Offset": [-2, 0, 1] }, ...], "SecondaryFire": "linked" / "alternate"
    if (const json* sp = layered(id, "SecondaryHardpoints", nullptr); sp && sp->is_array()) {
        for (const json& e : *sp) {
            ExtraPoint x;
            std::vector<ExtraPoint> fromNodes;
            if (std::string why; nodesPoints(id, e, fromNodes, why)) {
                if (!why.empty()) bad("SecondaryHardpoints: " + why);
                for (const ExtraPoint& n : fromNodes)
                    if (cs.secondary.size() < kMaxExtraPoints) cs.secondary.push_back(n);
            } else if (const std::string why = placeOf(e, x); !why.empty()) bad("SecondaryHardpoints: " + why);
            else if (cs.secondary.size() >= kMaxExtraPoints) bad("more than 16 secondary points");
            else cs.secondary.push_back(x);
        }
        const json* f = layered(id, "SecondaryFire", nullptr);
        const std::string fire = f && f->is_string() ? f->get<std::string>() : "linked";
        if (fire != "linked" && fire != "alternate") bad("SecondaryFire \"" + fire + "\" is not linked or alternate");
        cs.secondaryLinked = fire != "alternate";
    }
    // C1: the craft's own secondary swapped for another launcher by its WeaponSecondary file's "Fires"; C2 its
    // Count / Spread / BlastRadius / BlastDamage, and the primary file's Count / Spread
    auto countOf = [&](const std::string& file) { return int(std::clamp(std::lround(num(file, "Count")), 0L, 16L)); };
    auto spreadOf = [&](const std::string& file) { return std::clamp(num(file, "Spread"), 0.0, 90.0); };
    if (const std::string sw = weaponFileOf(id, true); !sw.empty()) {
        const int f = firesOf(sw, true);
        if (f == int(Fires::Laser) || f == int(Fires::Ion)) bad("secondary " + sw + ": Fires laser / ion from a secondary is not supported yet");
        else if (f > 0) cs.secondaryFires = Fires(f);
        cs.secondaryRadius = std::max(0.0, num(sw, "BlastRadius"));
        cs.secondaryBlastDamage = std::max(0.0, num(sw, "BlastDamage"));
        cs.secondaryCount = std::max(1, countOf(sw)), cs.secondarySpread = spreadOf(sw);
        cs.secondaryImplode = implodeOf(sw);
        cs.secondaryWeave = weaveOf(sw);
        const Fires sf = cs.secondaryFires != Fires::Laser ? cs.secondaryFires : Fires(std::max(0, firesOf(sw, false)));
        cs.secondaryEffect = effectOf(sw, cs.secondaryRadius > 0 && sf != Fires::Bomb ? "blast" : "");
        cs.secondaryModel = modelOf(sw);
        cs.secondaryLockOn = lockOnOf(sw);
        // a craft with no secondary of its own (the TIE fighter): its file's projectile from our own launcher
        if (const int of = firesOf(sw, false); ownSecondary && (of == int(Fires::Proton) || of == int(Fires::Cluster) || of == int(Fires::Bomb))) {
            OwnWeapons& o = cs.own;
            o.secondary = Fires(of);
            o.secondaryAmmo = layered(sw, "Ammo", nullptr) ? int(std::lround(num(sw, "Ammo"))) : -1;
            o.secondaryDamage = num(sw, "Damage");
            if (const json* v = layered(sw, "Cooldown", nullptr)) numberOf(v, &o.secondaryCooldown);
            o.secondaryCooldown = std::clamp(o.secondaryCooldown, 0.05, 60.0);
            o.secondaryRegen = std::clamp(num(sw, "AmmoRegen"), 0.0, 600.0);
            auto str = [&](const char* key, std::string& v) {
                if (const json* e = layered(sw, key, nullptr); e && e->is_string() && e->get<std::string>() != "none") v = e->get<std::string>();
            };
            str("LaunchSound", o.secondarySound);
            o.secondarySoundCockpit = o.secondarySound;
            str("LaunchSoundCockpit", o.secondarySoundCockpit);
            if (const json* d = layered(sw, "DropOffset", nullptr); d && d->is_array() && d->size() == 3)
                for (size_t k = 0; k < 3; k++) {
                    double v;
                    if (numberOf(&(*d)[k], &v) && std::isfinite(v)) o.dropOffset[k] = std::clamp(v, -100.0, 100.0);
                }
        }
    }
    if (const std::string pw = weaponFileOf(id, false); !pw.empty()) {
        cs.count = std::max(1, countOf(pw)), cs.spread = spreadOf(pw);
        // a LockOn primary (the TIE bomber): RS hold-to-lock homing missiles from the primary trigger, the lasers silent
        if (LockOn l = lockOnOf(pw); l.on) {
            SecondaryExtras& e = cs.own.primary;
            e.lockOn = l;
            e.radius = std::max(0.0, num(pw, "BlastRadius")), e.blastDamage = std::max(0.0, num(pw, "BlastDamage"));
            e.weave = weaveOf(pw);
            e.effect = effectOf(pw, e.radius > 0 ? "blast" : "");
            e.model = modelOf(pw);
            cs.own.primaryAmmo = layered(pw, "Ammo", nullptr) ? int(std::lround(num(pw, "Ammo"))) : -1;
            cs.own.primaryDamage = num(pw, "Damage"), cs.own.primarySpeed = num(pw, "Speed");
        }
    }
    cs.hasCamera[0] = cameraOf(id, "CameraChase", cs.cameras[0]);
    cs.hasCamera[1] = cameraOf(id, "CameraCockpit", cs.cameras[1]);
    const json* hp = layered(id, "Hardpoints", nullptr);
    if (!hp || !hp->is_array()) return cs;
    auto gunOf = [](const std::string& t) { return t.size() == 5 && t.compare(0, 4, "gun:") == 0 && t[4] >= '0' && t[4] <= '3' ? t[4] - '0' : -1; };
    for (const json& e : *hp) {
        auto str = [&](const char* k) { return e.is_object() && e.contains(k) && e[k].is_string() ? e[k].get<std::string>() : std::string(); };
        const std::string point = str("Point"), w = str("Weapon"), with = str("With");
        PointShot p;
        if (w == "none") {  // (a silent gun: "Weapon": "none", e.g. to test one gun at a time; 2026-12-06)
            p.set = true;
            p.fires = Fires::None;
        } else if (!w.empty()) {
            if (!anyLayerHas(w)) {
                bad("weapon file \"" + w + "\" not found");
                continue;
            }
            p.set = true;
            p.damage = num(w, "Damage");
            p.damageUp = num(w, "DamageUpgraded") > 0 ? num(w, "DamageUpgraded") : p.damage;
            auto ratio = [&](const char* key, double own) { return own > 0 && num(w, key) > 0 ? num(w, key) / own : 1.0; };
            p.speed = ratio("LaserSpeed", speed), p.width = ratio("LaserWidth", width), p.length = ratio("LaserLength", length);
            p.looks = looksOf(w, customLooks);
            // C2: Count / Spread / BlastDamage of the point's file
            if (layered(w, "Count", nullptr)) p.count = int(std::clamp(std::lround(num(w, "Count")), 1L, 16L));
            if (layered(w, "Spread", nullptr)) p.spread = std::clamp(num(w, "Spread"), 0.0, 90.0);
            p.blastDamage = std::max(0.0, num(w, "BlastDamage"));
            // C1: a projectile point fires the file's own Damage / Speed / BlastRadius, Cooldown (default 0.5 s)
            const int f = firesOf(w, false);
            if (f > 0) p.fires = Fires(f);
            p.implode = implodeOf(w);  // (an imploder is a straight-flying torpedo)
            if (p.implode.on && f < 0) p.fires = Fires::Proton;
            if (p.fires != Fires::Laser && p.fires != Fires::Ion) {
                p.projSpeed = std::max(0.0, num(w, "Speed"));
                p.radius = std::max(0.0, num(w, "BlastRadius"));
                double cd = 0.5;
                if (const json* v = layered(w, "Cooldown", nullptr)) numberOf(v, &cd);
                p.cooldown = std::clamp(cd, 0.0, 60.0);
                p.effect = effectOf(w, p.radius > 0 && p.fires != Fires::Bomb ? "blast" : "");
                p.model = modelOf(w);
            }
        }
        if (const int g = gunOf(point); g >= 0) {  // one of the craft's own guns (H1)
            if (p.set) cs.points[size_t(g)] = std::move(p);
            else bad("gun point " + point + " names no Weapon");
            continue;
        }
        // an extra point (H2): "node:N" (a node of the craft's model), "body" (its centre), moved by Offset, or
        // "nodes:<name or tag>" (Ship Editor nodes of the file's Nodes class)
        std::vector<ExtraPoint> xs(1);
        if (std::string why; nodesPoints(id, e, xs, why)) {
            xs.erase(xs.begin());
            if (!why.empty()) bad(why);
        } else if (const std::string why2 = placeOf(e, xs[0]); !why2.empty()) {
            bad(why2);
            continue;
        }
        const int withGun = with.empty() ? 0 : gunOf(with);
        if (withGun < 0) {
            bad("With \"" + with + "\" is not gun:0 - gun:3");
            continue;
        }
        for (ExtraPoint& x : xs) {
            if (cs.extras.size() >= kMaxExtraPoints) {
                bad("more than 16 extra points");
                break;
            }
            x.with = withGun;
            x.shot = p;
            cs.extras.push_back(std::move(x));
        }
    }
    return cs;
}

// A craft's hold-B charged shot from its files (caller holds s_mu): see objects.h ChargedShot
ChargedShot chargedOf(const std::string& id, int i, u32 cfg) {
    ChargedShot s;
    s.native = isIon(i);
    s.mode = s.native ? kChargeNative : kChargeNone;
    if (const json* m = layered(id, "ChargedShot", nullptr); m && m->is_string()) {
        const std::string& t = m->get_ref<const std::string&>();
        if (t == "native") s.mode = s.native ? kChargeNative : kChargeIon;  // (a craft without one: the generic shot)
        else if (t == "ion") s.mode = s.native ? kChargeNative : kChargeIon;
        else if (t == "none") s.mode = kChargeNone;
        else if (t == "lua") s.mode = kChargeLua;
    } else if (m && m->is_boolean() && !m->get<bool>()) {
        s.mode = kChargeNone;
    }
    auto num = [&](const char* key, double& v, double lo, double hi) {
        double d;
        if (numberOf(layered(id, key, nullptr), &d) && std::isfinite(d)) v = std::clamp(d, lo, hi);
    };
    if (s.native && guestPtr(cfg)) {  // (the ion crafts' own config: the file's values are written there)
        auto cf = [&](u32 off, double& v) { const double d = pkf(cfg + off); if (std::isfinite(d)) v = d; };
        cf(0x188, s.time), cf(0x18C, s.aMin), cf(0x190, s.aMax), cf(0x194, s.bMin), cf(0x198, s.bMax);
        cf(0x19C, s.speedMin), cf(0x1A0, s.speedMax);
        s.damageMin = double(s32(pk32(cfg + 0x1A4))), s.damageMax = double(s32(pk32(cfg + 0x1A8)));
    } else {
        num("ChargeTime", s.time, 0.05, 60), num("ChargeAMin", s.aMin, 0, 10000), num("ChargeAMax", s.aMax, 0, 10000);
        num("ChargeBMin", s.bMin, 0, 1000), num("ChargeBMax", s.bMax, 0, 1000);
        num("ChargeSpeedMin", s.speedMin, 1, 100000), num("ChargeSpeedMax", s.speedMax, 1, 100000);
        num("ChargeDamageMin", s.damageMin, 0, 1e7), num("ChargeDamageMax", s.damageMax, 0, 1e7);
    }
    if (!(s.time > 0.05)) s.time = 1.5;
    num("ChargeStart", s.start, 0.05, 10);
    double d;
    if (numberOf(layered(id, "ChargeNeedsFull", nullptr), &d)) s.needsFull = d != 0.0;
    if (numberOf(layered(id, "ChargeBolts", nullptr), &d) && std::isfinite(d)) s.bolts = std::clamp(int(d), 1, 8);
    num("ChargeBoltSpacing", s.spacing, 0, 100);
    if (numberOf(layered(id, "ChargeSound", nullptr), &d) && std::isfinite(d)) s.sound = s32(d);
    if (numberOf(layered(id, "ChargeFireSound", nullptr), &d) && std::isfinite(d)) s.fireSound = s32(d);
    return s;
}

// writes the values in use into the game (caller holds s_mu): player configs (when built), the AI laser
// table, the AI class tables for the hooks
void applyLocked() {
    if (configsReady()) {
        std::vector<u32> customLooks;  // (LaserLooks colours)
        u32 ionLooks = 0;              // (IonColour looks)
        for (int i = 0; i < kCrafts; i++) {
            const u32 cfg = craftConfig(i);
            const std::string id = fileOf(i), gid = kCraftInfo[i].id;  // (id: a craft variant's file while one is flown)
            const bool noSecondary = kSecondaryBase[i][0] == 0;  // (the game made it none: a file's goes to our launcher)
            for (const FieldGroup& g : kCraftGroups) {
                if (noSecondary && g.f == kSecondaryFields) continue;
                for (size_t k = 0; k < g.n; k++) {
                    u32 w;
                    if (wantWord(id, g.f[k], &w)) writeField(cfg, g.f[k], w);
                }
            }
            if (isIon(i))  // (only the ion crafts' configs have these)
                for (const Field& f : kIonFields) {
                    u32 w;
                    if (wantWord(id, f, &w)) writeField(cfg, f, w);
                }
            {  // "IonGlow": false: its charged ion shots fly as plain bolts (plainIon)
                double g = 1.0;
                s_plainIon[size_t(i)] = isIon(i) && numberOf(layered(id, "IonGlow", nullptr), &g) && g == 0.0;
                // "IonColour" (a colour as LaserLooks takes it): those plain ion shots get a custom look in that colour,
                // still counted as ion hits (bolt_end.cpp LaserBoltUpdate)
                int look = 0;
                if (s_plainIon[size_t(i)])
                    if (const json* ic = layered(id, "IonColour", nullptr); ic && ic->is_string())
                        if (const int l = lookOf(*ic, customLooks); l >= 5 && l <= 7) look = l, ionLooks |= 1u << u32(l);
                s_ionLook[size_t(i)] = look;
            }
            s_shots[size_t(i)] = shotsOf(id, customLooks, noSecondary);
            s_charged[size_t(i)] = chargedOf(id, i, cfg);  // (the hold-B charged shot: charged_shot.cpp)
            // the config has 4 ammo slots, +0x14C..+0x158 (CraftWeaponSetup fills each from CraftSecondaryAmmo; which one
            // a craft starts with is not known): a changed WeaponSecondaryAmmo goes in all 4
            u32 ammo;
            if (!noSecondary && wantWord(id, kSecondaryFields[0], &ammo) && ammo != s_originalRaw[gid][0x14C])
                for (u32 slot : {0x150u, 0x154u, 0x158u}) wr32(cfg + slot, ammo);
            // the chase camera keeps up with a faster MaxSpeed as with the ship speed cheat (cheats.cpp cameraFrame)
            u32 speed;
            const double base = s2d(s_originalRaw[gid][0x10]);
            s_speedScale[size_t(i)] = wantWord(id, kSpeedFields[2], &speed) && base > 0.0 ? s2d(speed) / base : 1.0;
            // FlightCeiling on the snowspeeder is its ceiling height when changed (the others use the level's
            // ceiling: changing theirs is phase 4)
            if (i == kSnowspeeder) {
                const json* fc = layered(id, "FlightCeiling", nullptr);
                const auto orig = s_original.find(gid);
                double h;
                if (numberOf(fc, &h) && orig != s_original.end() && orig->second.value("FlightCeiling", json()) != *fc)
                    wr32(cfg + 0x9C, f2w(h));
            }
        }
        for (const u32 c : s_objColours)  // (objects' LaserLook colours: after the crafts', while there is room)
            if (std::find(customLooks.begin(), customLooks.end(), c) == customLooks.end() && customLooks.size() < s_lookRgb.size())
                customLooks.push_back(c);
        for (size_t k = 0; k < s_lookRgb.size(); k++) s_lookRgb[k] = k < customLooks.size() ? 0x01000000u | customLooks[k] : 0u;
        s_ionLooks = ionLooks;
    }
    for (int i = 0; i < kAiLasers; i++) {
        const u32 e = aiLaserEntry(i);
        for (const Field& f : kAiLaserFields) {
            u32 w;
            if (wantWord(aiLaserId(i), f, &w)) writeField(e, f, w);
        }
    }
    for (int i = 0; i < kAiMissiles; i++) {
        const u32 e = aiMissileEntry(i);
        for (const Field& f : kAiMissileFields) {
            u32 w;
            if (wantWord(aiMissileId(i), f, &w)) writeField(e, f, w);
        }
    }
    std::array<AiFast, 256> ai{};
    bool anyRof = false;
    for (const r2const::Named& n : r2const::objects::kRows) {
        const int cid = int(n.value);
        if (cid < 0 || cid > 255 || !aiKind(cid).prefix) continue;
        const std::string id = aiId(n);
        AiFast& a = ai[size_t(cid)];
        double v;
        if (numberOf(layered(id, "Health", nullptr), &v)) a.health = s32(std::lround(v));
        if (numberOf(layered(id, "HealthRandom", nullptr), &v)) a.random = std::max(0, s32(std::lround(v)));
        if (numberOf(layered(id, "HealthOverrideLevels", nullptr), &v)) a.override = v != 0.0;
        if (numberOf(layered(id, "FallenHealth", nullptr), &v) && v >= 1.0) a.fallen = s32(std::lround(std::min(v, 1e7)));
        if (cid == kAtatClass) {
            if (numberOf(layered(id, "StandingDamage", nullptr), &v)) a.atat.standingDamage = v != 0.0;
            if (const json* f = layered(id, "FallStyle", nullptr); f && f->is_string()) a.atat.fallStyle = atatStyleOf(f->get<std::string>());
            if (const json* f = layered(id, "FallenHitParts", nullptr); f && f->is_string()) a.atat.fallenAnyPart = f->get<std::string>() == "any";
        }
        if (numberOf(layered(id, "WeaponROFScale", nullptr), &v) && v > 0.0 && v < 100.0) a.rofScale = float(v);
        if (a.rofScale != 1.0f) anyRof = true;
    }
    s_ai = ai;
    s_anyRof = anyRof;
    // laser bolt end effects (bolt_end.cpp): player crafts, AI classes (their own, else their WeaponLaser file's)
    bool anyEnd = false;
    for (int i = 0; i < kCrafts; i++) {
        LaserEnd e;
        if (!laserEndOf(fileOf(i), &e)) e = LaserEnd{};
        s_endCraft[size_t(i)] = e;
        anyEnd |= e.effect != 0 || !e.file.empty();
    }
    std::array<LaserEnd, 256> ends{};
    for (const r2const::Named& n : r2const::objects::kRows) {
        const int cid = int(n.value);
        if (cid < 0 || cid > 255 || !aiKind(cid).prefix) continue;
        LaserEnd e;
        if (!laserEndOf(aiId(n), &e)) {
            const int l = aiLaserOf(cid);
            if (l < 0 || !laserEndOf(aiLaserId(l), &e)) e = LaserEnd{};
        }
        ends[size_t(cid)] = e;
        anyEnd |= e.effect != 0 || !e.file.empty();
    }
    s_endAi = ends;
    s_anyEnd = anyEnd;
}

void seedLocked() {
    const fs::path root = folderPath();
    if (root.empty()) {
        logf("objects", "the program's folder is unknown: no object files");
        return;
    }
    int wrote = 0, kept = 0, refreshed = 0, moved = 0;
    std::error_code ec;
    // values: the game's (s_original, _original\); fileValues: the default file as seeded when it differs (player
    // crafts: their weapon numbers live in weapons\, OBJECT-JSON.md section 15)
    auto one = [&](const fs::path& dir, const std::string& id, json values, json raw, const std::map<u32, u32>& words,
                   json fileValues = json()) {
        json orig = values;
        orig["_about"] = "The game's own values, read from the running game (rewritten every session). Read only: edit " + id +
                         ".json one folder up instead.";
        if (!raw.is_null()) orig["_raw"] = std::move(raw);
        writeJson(root / "_original" / dir / (id + ".json"), orig);
        s_original[id] = values;
        s_originalRaw[id] = words;
        json def = fileValues.is_null() ? values : fileValues;
        def["_about"] = "AceLoader default values for this object (seeded from the game). Edit them: the game uses this "
                        "file. Mods, custom levels and Lua can change them on top. _original\\ has the game's own.";
        const fs::path p = root / dir / (id + ".json");
        if (fs::exists(p, ec)) {
            // a file nobody edited (every field it has still holds the game's value) is rewritten, so it gets the
            // new fields, their order and the current _about; an edited one keeps every value it changed
            const json have = readJson(p);
            if (have.is_null() || have.dump() == def.dump()) {
                kept++;
                return;
            }
            const nlohmann::json game = valuesOnly(values);
            if (unedited(valuesOnly(have), game)) {
                if (writeJson(p, def)) refreshed++;
                return;
            }
            if (fileValues.is_null()) {
                kept++;
                return;
            }
            // an edited craft file: the fields that moved to its weapon files leave it when they still hold the game's
            // value (a changed one stays: it overrides the weapon file); the rest keeps the file's values
            json out = json::object();
            for (auto it = def.begin(); it != def.end(); ++it)
                if (it.key() != "_about") out[it.key()] = have.contains(it.key()) ? have[it.key()] : it.value();
            for (auto it = have.begin(); it != have.end(); ++it) {
                if (out.contains(it.key()) || it.key() == "_about") continue;
                const bool same = game.contains(it.key()) && game[it.key()] == nlohmann::json::parse(it.value().dump());
                if (weaponKeyOf(it.key()) && same) continue;
                out[it.key()] = it.value();
            }
            out["_about"] = def["_about"];
            if (out.dump() == have.dump()) {
                kept++;
                return;
            }
            if (writeJson(p, out)) {
                moved++;
                logf("objects", "%s: weapon numbers moved to its weapon files (changed ones kept as overrides)", utf8Of(p).c_str());
            }
            return;
        }
        if (writeJson(p, def)) wrote++;
        else logf("objects", "cannot write %s", utf8Of(p).c_str());
    };
    for (int i = 0; i < kCrafts; i++) {
        std::map<u32, u32> words;
        const u32 cfg = craftConfig(i);
        for (const FieldGroup& g : kCraftGroups)
            for (size_t k = 0; k < g.n; k++) words[g.f[k].off] = g.f[k].type == T::U8Bool ? pk8(cfg + g.f[k].off) : pk32(cfg + g.f[k].off);
        if (isIon(i))
            for (const Field& f : kIonFields) words[f.off] = pk32(cfg + f.off);
        // its weapon files first (the craft file names them)
        one(fs::path("weapons"), primaryId(i), primaryValues(i), json(), {});
        if (hasSecondary(i)) one(fs::path("weapons"), secondaryId(i), secondaryValues(i), json(), {});
        one(fs::path(), kCraftInfo[i].id, craftValues(i, true), craftRaw(i), words, craftValues(i, false));
    }
    for (int i = 0; i < kAiLasers; i++) {
        std::map<u32, u32> words;
        for (const Field& f : kAiLaserFields) words[f.off] = pk32(aiLaserEntry(i) + f.off);
        one(fs::path("weapons"), aiLaserId(i), aiLaserValues(i), json(), words);
    }
    for (int i = 0; i < kAiMissiles; i++) {
        std::map<u32, u32> words;
        for (const Field& f : kAiMissileFields) words[f.off] = pk32(aiMissileEntry(i) + f.off);
        one(fs::path("weapons"), aiMissileId(i), aiMissileValues(i), json(), words);
    }
    for (const r2const::Named& n : r2const::objects::kRows)
        if (n.value >= 0 && n.value <= 255 && aiKind(int(n.value)).prefix) one(fs::path(), aiId(n), aiValues(n), json(), {});
    effects::seed(root / "effects");  // (E1: written only when missing)
    std::error_code sec;
    fs::create_directories(root / "sounds", sec);  // (custom sound files: the folder, to drop WAVs into)
    fs::create_directories(root / "models", sec);  // (custom models, M1: .glb files)
    logf("objects", "seeded %s: %d new default files, %d refreshed (unedited), %d kept as they were, %d craft files' weapon "
         "numbers moved to weapons\\; game values in _original", utf8Of(root).c_str(), wrote, refreshed, kept, moved);
}
// Craft variants' files (addCraftFile), written when missing: the base file's values in use (the speeds and handling of
// flightFrom's), then the variant's own fields; its weapon files likewise. true: one was written (read the folder again).
bool seedVariantsLocked() {
    const fs::path root = folderPath();
    if (root.empty() || !configsReady()) return false;
    bool wrote = false;
    std::error_code ec;
    for (const auto& [id, v] : s_variantFiles) {
        for (const auto& [wid, wj] : v.weapons) {
            const fs::path p = root / "weapons" / (wid + ".json");
            if (fs::exists(p, ec)) continue;
            json w = json::object();
            w["Schema"] = 1, w["Id"] = wid, w["UsedBy"] = id;
            for (auto it = wj.begin(); it != wj.end(); ++it) w[it.key()] = it.value();
            w["_about"] = "AceLoader default values for this weapon (a craft variant's, written once). Edit them: the game uses this file.";
            if (writeJson(p, w)) wrote = true, logf("objects", "craft variant weapon file %s written", utf8Of(p).c_str());
        }
        const fs::path p = root / (id + ".json");
        if (fs::exists(p, ec)) continue;
        const std::string baseId = kCraftInfo[v.base].id;
        json j = craftValues(v.base, false);
        for (auto it = j.begin(); it != j.end(); ++it)
            if (const json* now = layered(baseId, it.key(), nullptr, false)) it.value() = *now;
        for (const Field& f : kSecondaryFields) j.erase(f.key);  // (its WeaponSecondary file's numbers)
        if (v.flightFrom >= 0) {
            const std::string from = kCraftInfo[v.flightFrom].id;
            for (const FieldGroup& g : {group(kSpeedFields), group(kHandlingFields)})
                for (size_t k = 0; k < g.n; k++)
                    if (std::strcmp(g.f[k].key, "Health") != 0)
                        if (const json* x = layered(from, g.f[k].key, nullptr, false)) j[g.f[k].key] = *x;
        }
        j["Id"] = id;
        j["Base"] = baseId;
        for (auto it = v.fields.begin(); it != v.fields.end(); ++it) j[it.key()] = it.value();
        j["_about"] = "A craft variant's values (craft_variant: flown as " + baseId +
                      ", written once from its values). Edit them: the game uses this file while the variant is flown. A field "
                      "left out is " + baseId + "'s.";
        if (writeJson(p, j)) wrote = true, logf("objects", "craft variant file %s written", utf8Of(p).c_str());
    }
    return wrote;
}
}  // namespace

std::string folder() { return utf8Of(folderPath()); }

std::string saveLevelEdits(const std::string& levelDir) {
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_mapEdits.empty() || levelDir.empty()) return "";
    const fs::path out = pathOf(levelDir) / "objects", root = folderPath();
    std::error_code ec;
    for (auto it = s_mapEdits.begin(); it != s_mapEdits.end();) {
        const std::string file = it->first + ".json";
        // (a weapon file goes in weapons\ as in objects\; a file the level already has is added to)
        fs::path p = out / file;
        if (!fs::is_regular_file(p, ec) && (it->second.contains("Base") || fs::is_regular_file(out / "weapons" / file, ec) ||
                                            (!root.empty() && fs::is_regular_file(root / "weapons" / file, ec))))
            p = out / "weapons" / file;
        json j = fs::is_regular_file(p, ec) ? readJson(p) : json::object();
        if (!j.is_object()) j = json::object();
        for (auto f = it->second.begin(); f != it->second.end(); ++f) j[f.key()] = f.value();
        if (!writeJson(p, j)) return "can't write " + utf8Of(p);
        logf("objects", "level edits saved: %s (%zu field(s))", utf8Of(p).c_str(), it->second.size());
        it = s_mapEdits.erase(it);
    }
    return "";
}

void addCraftFile(const std::string& id, int base, int flightFrom, const nlohmann::json& fields,
                  const std::vector<std::pair<std::string, nlohmann::json>>& weapons) {
    if (base < 0 || base >= kCrafts || id.empty() || craftIndex(id) >= 0) return;
    std::lock_guard<std::mutex> lock(s_mu);
    VariantFile& v = s_variantFiles[id];
    v.base = base, v.flightFrom = flightFrom >= 0 && flightFrom < kCrafts ? flightFrom : -1;
    v.fields = fields.is_object() ? json::parse(fields.dump()) : json::object();  // (ordered here)
    v.weapons.clear();
    for (const auto& [wid, wj] : weapons) v.weapons.emplace_back(wid, json::parse(wj.dump()));
}

void setCraftFile(int base, const std::string& id) {
    if (base < 0 || base >= kCrafts) return;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_fileFor[size_t(base)] == id) return;
    s_fileFor[size_t(base)] = id;
    if (!s_loaded) return;
    const u32 p = pk32(gaddr::kPlayer), craft = guestPtr(p) && guestPtr(pk32(p + 0x80)) ? p : 0;  // (as playerCraftNow)
    const u32 cfg = craft && pk32(craft + 0x368) == u32(base) ? pk32(craft + 0x37C) : 0;
    const double oldMax = guestPtr(cfg) ? double(pkf(cfg + 0xF4)) : 0.0;
    applyLocked();
    // your craft's health keeps its share of the new maximum (cfg +0xF4; health now craft +0x6F4)
    if (const double newMax = guestPtr(cfg) ? double(pkf(cfg + 0xF4)) : 0.0; oldMax > 0 && newMax > 0 && newMax != oldMax)
        wr32(craft + 0x6F4, f2w(std::max(1.0, double(pkf(craft + 0x6F4)) * newMax / oldMax)));
    logf("objects", "%s flies with %s", kCraftInfo[base].id, fileOf(base).c_str());
}

// A weapon file's imploder / sonic mine fields (weapon.sonic_mine; trailer shots, 2026-12-10)
Shot::Implode weaponImplode(const std::string& file) {
    std::lock_guard lk(s_mu);
    return implodeOf(file);
}

// a class's object file (world_spawn.cpp's spawn audit and the level editor's object list)
namespace {
const r2const::Named* classRow(u32 cls) {
    for (const r2const::Named& n : r2const::objects::kRows)
        if (int(n.value) == int(cls) && aiKind(int(cls)).prefix) return &n;
    return nullptr;
}
}  // namespace
std::string classFileId(u32 cls) {
    const r2const::Named* n = classRow(cls);
    return n ? aiId(*n) : std::string();
}
std::string classGroup(u32 cls) {
    const r2const::Named* n = classRow(cls);
    return n ? aiKind(int(cls)).cls : "";
}
std::string className(u32 cls) {
    const r2const::Named* n = classRow(cls);
    return n ? std::string(n->name) : std::string();
}

double speedScale(u32 craft) {
    if (!guestPtr(craft)) return 1.0;
    const u32 i = pk32(craft + 0x368);
    return i < u32(kCrafts) ? s_speedScale[i] : 1.0;
}

bool plainIon(u32 craft, float* accel, float* max, int* look) {
    if (!guestPtr(craft)) return false;
    const u32 i = pk32(craft + 0x368);
    if (i >= u32(kCrafts) || !s_plainIon[i].load()) return false;
    const u32 cfg = pk32(craft + 0x37C);  // (the craft's own config entry)
    if (!guestPtr(cfg)) return false;
    *accel = pkf(cfg + 0x134), *max = pkf(cfg + 0x138);  // (as every player laser bolt: LaserBoltFire f6 / f7)
    *look = s_ionLook[i] >= 5 ? s_ionLook[i].load() : 2;
    return true;
}

bool ionLook(int look) { return look >= 5 && look <= 7 && (s_ionLooks.load() >> u32(look) & 1u) != 0; }

bool chargedShot(u32 craft, ChargedShot& out) {
    if (!guestPtr(craft)) return false;
    const u32 i = pk32(craft + 0x368);
    if (i >= u32(kCrafts)) return false;
    std::lock_guard lk(s_mu);
    out = s_charged[i];
    return true;
}

// which muzzle a shot leaves from, by where its fire matrix (pos +0x24) sits on the craft (rows of +0x84: side, up;
// position +0xA8): 0 top left, 1 top right, 2 bottom left, 3 bottom right (seen from behind; guns near the middle
// height count as top, so a 2-gun craft uses 0 and 1)
static int muzzleOf(u32 craft, u32 matrix) {
    if (!guestPtr(matrix)) return 0;
    float d[3], right = 0, up = 0;
    for (u32 k = 0; k < 3; k++) d[k] = pkf(matrix + 0x24 + 4 * k) - pkf(craft + 0xA8 + 4 * k);
    for (u32 k = 0; k < 3; k++) right += d[k] * pkf(craft + 0x84 + 4 * k), up += d[k] * pkf(craft + 0x90 + 4 * k);
    if (!std::isfinite(right) || !std::isfinite(up)) return 0;
    return (up < -0.3f ? 2 : 0) + (right < 0.f ? 1 : 0);  // (the +0x84 row points to the craft's left: the test)
}

// a shot the game fired as the craft's (s) made point p's, from muzzle m
static void applyPoint(const CraftShots& cs, const PointShot& p, int m, Shot& s) {
    if (p.set && p.fires == Fires::None) {
        s.fires = Fires::None;
        return;
    }
    s.count = p.set && p.count > 0 ? p.count : cs.count;  // C2
    s.spread = p.set && p.spread >= 0 ? p.spread : cs.spread;
    if (p.set && p.fires != Fires::Laser && p.fires != Fires::Ion) {  // C1: a torpedo / missile / bomb instead
        s.fires = p.fires;
        s.damage = s32(std::lround(p.damage));
        s.speed = p.projSpeed, s.radius = p.radius, s.cooldown = p.cooldown, s.blastDamage = p.blastDamage;
        s.implode = p.fires == Fires::Proton ? p.implode : Shot::Implode{};
        s.effect = p.effect;
        s.model = p.model;
        return;
    }
    if (p.set) {
        // the game passes the craft's damage, its upgraded damage or (charged ion) one in between
        if (cs.damageUp != cs.damage && s.damage == s32(cs.damageUp)) s.damage = s32(std::lround(p.damageUp));
        else if (s.damage == s32(cs.damage)) s.damage = s32(std::lround(p.damage));
        else if (cs.damage > 0) s.damage = s32(std::lround(s.damage * p.damage / cs.damage));
        s.speed *= p.speed, s.width *= p.width, s.length *= p.length;
    }
    const std::vector<int>& l = p.set && !p.looks.empty() ? p.looks : cs.looks;
    if (!l.empty()) s.look = l[size_t(m) % l.size()];
    if (p.set && p.fires == Fires::Ion) s.fires = Fires::Ion, s.look = 2;  // (the bolt's look byte is also its type: 2 = ion)
}

static const CraftShots* shotsFor(u32 craft) {
    if (!guestPtr(craft)) return nullptr;
    const u32 i = pk32(craft + 0x368);
    return i < u32(kCrafts) ? &s_shots[i] : nullptr;
}

void shapeShot(u32 craft, u32 matrix, Shot& s) {
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    if (!cs) return;
    const int m = muzzleOf(craft, matrix);
    s.slot = m;
    applyPoint(*cs, cs->points[size_t(m)], m, s);
}

// A model node's position in the craft's model space (as ModelNodeMatrix 7FC1171C finds it: the model handle at
// craft +0xC8 -> the model table (+0x3428 generations, +0x3424 models, by handle & 0xFFF; the
// generation is handle >> 12) -> the posed node matrices [model +0xC +0x14C], 48 bytes each from node 1, the
// translation in column 3). false: no model, or not a sensible node (past the model's nodes reads other data).
// The table: 0x7FDE9AD0 (ModelInstDraw's notes; the one that holds pointers in the game, found by the wingtip
// trails 2026-12-07), else 0x7FDF9AD0 (ModelNodeMatrix's notes: empty in the game, so no node was ever found)
static u32 modelTable() {
    for (const u32 t : {GA(0x7FDE9AD0u), GA(0x7FDF9AD0u)})
        if (guestPtr(pk32(t + 0x3428)) && guestPtr(pk32(t + 0x3424))) return t;
    return 0;
}
u32 modelOf(u32 obj) {
    const u32 table = modelTable();
    const u32 h = guestPtr(obj) ? pk32(obj + 0xC8) : 0;
    if (!h || !table) return 0;
    const u32 slot = (h << 2) & 0x3FFC;
    if (pk32(pk32(table + 0x3428) + slot) != ((h >> 12) & 0xFFFFF)) return 0;
    const u32 model = pk32(pk32(table + 0x3424) + slot);
    return guestPtr(model) ? model : 0;
}
u32 nodePose(u32 obj, int node) {
    if (node < 1 || node > 255) return 0;
    const u32 model = modelOf(obj);
    const u32 poses = guestPtr(model) ? pk32(model + 0xC + 0x14C) : 0;
    if (!guestPtr(poses)) return 0;
    const u32 m = poses + u32(node - 1) * 48;
    float t[3];
    for (int k = 0; k < 3; k++) t[k] = pkf(m + 12 + 16 * u32(k));
    const float r0 = std::fabs(pkf(m)) + std::fabs(pkf(m + 4)) + std::fabs(pkf(m + 8));  // (a node has a rotation)
    const bool ok = r0 > 0.01f && r0 < 10.f && std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]) &&
                    std::fabs(t[0]) < 1000 && std::fabs(t[1]) < 1000 && std::fabs(t[2]) < 1000;
    return ok ? m : 0;
}
static bool nodeLocal(u32 craft, int node, float out[3]) {
    const u32 m = nodePose(craft, node);
    if (!m) return false;
    for (int k = 0; k < 3; k++) out[k] = pkf(m + 12 + 16 * u32(k));
    return true;
}

// model space -> world: the craft's rows (+0x84 points left, +0x90 up, +0x9C forward), its position +0xA8
static void toWorld(u32 craft, const float local[3], float out[3]) {
    for (u32 k = 0; k < 3; k++)
        out[k] = pkf(craft + 0xA8 + 4 * k) + local[0] * pkf(craft + 0x84 + 4 * k) + local[1] * pkf(craft + 0x90 + 4 * k) +
                 local[2] * pkf(craft + 0x9C + 4 * k);
}

void extraShots(u32 craft, u32 matrix, const Shot& raw, std::vector<ExtraShot>& out) {
    out.clear();
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    if (!cs || cs->extras.empty()) return;
    const int m = muzzleOf(craft, matrix);
    for (size_t xi = 0; xi < cs->extras.size(); xi++) {
        const ExtraPoint& x = cs->extras[xi];
        if (x.with != m) continue;
        float local[3] = {0, 0, 0};
        if (x.node && !nodeLocal(craft, x.node, local)) continue;
        local[0] -= x.offset[0], local[1] += x.offset[1], local[2] += x.offset[2];  // (Offset x = right: model x is left)
        ExtraShot e;
        toWorld(craft, local, e.pos);
        e.shot = raw;
        e.shot.slot = 4 + int(xi);
        applyPoint(*cs, x.shot, m, e.shot);
        out.push_back(e);
    }
}

bool secondaryPoints(u32 craft, std::vector<std::array<float, 3>>& out) {
    out.clear();
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    if (!cs) return true;
    for (const ExtraPoint& x : cs->secondary) {
        float local[3] = {0, 0, 0};
        if (x.node && !nodeLocal(craft, x.node, local)) continue;
        local[0] -= x.offset[0], local[1] += x.offset[1], local[2] += x.offset[2];
        std::array<float, 3> w;
        toWorld(craft, local, w.data());
        out.push_back(w);
    }
    return cs->secondaryLinked;
}

u32 craftConfigOf(int craft) { return craft >= 0 && craft < kCrafts ? craftConfig(craft) : 0; }

bool craftCamera(int craft, int view, CameraView& out) {
    if (craft < 0 || craft >= kCrafts || view < 0 || view > 1) return false;
    std::lock_guard lk(s_mu);
    const CraftShots& cs = s_shots[size_t(craft)];
    if (!cs.hasCamera[view]) return false;
    out = cs.cameras[view];
    return true;
}

OwnWeapons ownWeapons(u32 craft) {
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    return cs ? cs->own : OwnWeapons{};
}

CraftExtras craftExtras(u32 craft) {
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    return cs ? cs->extra : CraftExtras{};
}

SecondaryExtras secondaryExtras(u32 craft) {
    std::lock_guard lk(s_mu);
    SecondaryExtras e;
    if (const CraftShots* cs = shotsFor(craft))
        e.count = cs->secondaryCount, e.spread = cs->secondarySpread, e.radius = cs->secondaryRadius, e.blastDamage = cs->secondaryBlastDamage,
        e.implode = cs->secondaryImplode, e.weave = cs->secondaryWeave, e.effect = cs->secondaryEffect, e.model = cs->secondaryModel,
        e.lockOn = cs->secondaryLockOn;
    return e;
}

Fires secondaryFires(u32 craft, double* radius) {
    std::lock_guard lk(s_mu);
    const CraftShots* cs = shotsFor(craft);
    if (radius) *radius = cs ? cs->secondaryRadius : 0.0;
    return cs ? cs->secondaryFires : Fires::Laser;
}

// (configs: speed +0x13C, damage +0x160, bomb radius +0x174, each + slot x 4; bomb fuse? +0x184 (BombCreate +0xE4))
LaunchDefaults launchDefaults(Fires f) {
    LaunchDefaults d;
    const int craft = f == Fires::Proton ? 0 : f == Fires::Cluster ? 9 : f == Fires::Bomb || f == Fires::Ion ? 5 : -1;  // X-wing, Vader, Y-wing
    const u32 cfg = craft >= 0 ? craftConfig(craft) : 0;
    if (!cfg) return d;
    if (f == Fires::Ion) {  // (the Y-wing's own bolt: LaserSpeed / LaserWidth / LaserLength, WeaponPower)
        d.speed = pkf(cfg + 0x128), d.width = pkf(cfg + 0x12C), d.length = pkf(cfg + 0x130);
        d.damage = s32(pk32(cfg + 0x118));
        for (double* v : {&d.speed, &d.width, &d.length})
            if (!std::isfinite(*v) || *v < 0) *v = 0;
        return d;
    }
    u32 slot = 0;
    if (f == Fires::Bomb)  // the Y-wing's bomb slot: the one with a blast radius
        for (u32 k = 0; k < 4; k++)
            if (const float r = pkf(cfg + 0x174 + 4 * k); std::isfinite(r) && r > 0.5f && r < 5000.f) {
                slot = k;
                break;
            }
    d.speed = pkf(cfg + 0x13C + 4 * slot);
    d.damage = s32(pk32(cfg + 0x160 + 4 * slot));
    if (f == Fires::Bomb) d.radius = pkf(cfg + 0x174 + 4 * slot), d.fuse = pkf(cfg + 0x184);
    if (!std::isfinite(d.speed) || d.speed < 0) d.speed = 0;
    if (!std::isfinite(d.radius) || d.radius < 0) d.radius = 0;
    if (!std::isfinite(d.fuse)) d.fuse = 0;
    return d;
}

std::vector<NodeInfo> craftNodes(u32 craft) {
    std::vector<NodeInfo> r;
    for (int n = 1; n <= 64; n++) {
        float l[3];
        if (!nodeLocal(craft, n, l)) break;
        r.push_back({n, -l[0], l[1], l[2]});
    }
    return r;
}

int lookColour(int look) {
    if (look < 5 || look >= 5 + int(s_lookRgb.size())) return -1;
    const u32 v = s_lookRgb[size_t(look - 5)];
    return v ? int(v & 0xFFFFFF) : -1;
}

double cruiseSpeed(u32 cls) {
    if (classGroup(cls) != "starship") return 0.0;
    const std::string name = className(cls);
    std::lock_guard lk(s_mu);
    for (const CraftInfo& ci : kCraftInfo)
        if (name == ci.constant) {
            double v = 0;
            if (numberOf(layered(ci.id, "MaxSpeed", nullptr), &v) && v > 1.0) return v;
        }
    return 200.0;
}

// ---- one object's live stats (stats.object / set_object / reset_object) ------------------------------
// mods\object_stats (free cam, any mission) and the level editor's EDIT STATS share one panel
// (leveleditor\_lib\stats_panel.lua), its rows built here (aiRowsLocked / craftRowsLocked). Plan: API\research\object-stats-editor\.
//   AI objects: Health = obj+0xE4 now (s32, as ObjectBaseInit sets it), Team = obj+0x08 (world.set_team's change),
//     WeaponROFScale = its guns' countdown scale (AiGunUpdate, owner gun+0x68), and its AI laser numbers: every AI bolt
//     goes through AiLaserBoltFire 7FC6F0F0 (laser entry r5, owner handle r6 = obj+0x14), which reads the entry's
//     width +0 / length +4 / speed +8 / damage +12 once on entry, so the object's own numbers are written into the
//     entry for that one call (aiBoltFire) and the class's put back after.
//   The player's craft: Health = craft+0x6F4 now (f32); every other field is its craft's config (the stats.set layer).
// Kept per object address with its vtable (a reused address is another object), dropped at every level load.
namespace {
constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr int kLaserN = 4;  // kAiLaserFields: LaserWidth, LaserLength, LaserSpeed, Damage
const char* const kDeathNames[3] = {"game", "explode", "crash"};  // DeathStyle
struct ObjOver {
    u32 vt = 0, handle = 0;
    s32 startHealth = 0;  // its health when stats first looked at it: the "default" the panel shows
    u32 startTeam = 0;
    bool hasHealth = false;  // set by stats (health and side are written at once; these remember the change)
    s32 health = 0;
    u32 team = 0;
    u32 askedTeam = 0;  // the side last asked for: world.set_team changes it next frame, the panel shows it at once
    bool hasRof = false;
    double rof = 1.0;
    bool hasLaser[kLaserN] = {};
    double laser[kLaserN] = {};
    bool hasWalk = false;  // WalkSpeed (ground units on a spline path)
    double walk = 0.0;
    bool hasVolume = false;  // Volume (its 3D sounds, %: sound_limit.cpp)
    double volume = 100.0;
    // FireSound: its AI guns' shot sound (fireSound): a game sound id, a sound file's name (custom_sound.h), or none
    bool hasFireSound = false;
    int fireSound = -1;         // (-1: none, unless fireSoundFile or fireSoundFn)
    std::string fireSoundFile;
    int fireSoundFn = 0;        // a stock gun's own shot sound: 1 the Death Star turrets' (DeathStarTurretShotSound?)
    bool hasLook = false;  // LaserLook: its bolts' look (AiLaserBoltFire r4: 0 green, 1 red, 2 ion, 3 pink, 4 pink large)
    u32 look = 0;
    u32 lookRgb = 0;      // LaserLook as a colour: 0x01RRGGBB, drawn with a custom look 5-7; look = the nearest game
                          // look (its muzzle flash and blast)
    std::string gunFile;  // Gun (MAKE NEW GUN): the gun file it fires as (objects\weapons\<id>.json, the level's own
                          // first): its fields were set on it; the level saves the name with it
    bool hasFlashLook = false;  // MuzzleFlashLook: its muzzle flash's look (-1 none); else its LaserLook, else the file's
    int flashLook = 0;
    bool hasFlashSize = false, hasFlashTime = false;  // MuzzleFlashSize / MuzzleFlashTime
    double flashSize = 0.4, flashTime = 0.15;
    bool hasBlastLook = false, hasBlastSize = false;  // MuzzleBlastLook (0-3, -1 none) / MuzzleBlastSize (x)
    int blastLook = 0;
    double blastSize = 1.0;
    // MissileSpeed / MissileDamage / MissileTurnRate: its homing missiles (HomingMissileLaunch 7FC71584 f1 / r4 / params +0xC)
    bool hasMslSpeed = false, hasMslDamage = false, hasMslTurn = false;
    double mslSpeed = 0, mslDamage = 0, mslTurn = 0;
    // BombSpeed / BombDamage / BombRadius: its bombs (an AI's BombDrop 7FC73664 f2 / r5 / f3: TIE bombers)
    bool hasBombSpeed = false, hasBombDamage = false, hasBombRadius = false;
    double bombSpeed = 0, bombDamage = 0, bombRadius = 0;
    bool noRadar = false;  // HideFromRadar: no blip on the player's radar (worldspawn::setRadarHidden)
    int death = 0;  // DeathStyle (API 2.0 G12): 0 the game's, 1 explode, 2 crash (deathStyle(); object_track.cpp, lua_player.cpp keepOnDeath)
    // IonPoints / IonStunTime (API 2.0 G14): its ion meter (+0x100) and how long an emptied meter stuns it (+0x104;
    // -1 = for good), applied when a hit stuns it (ionStunned) and IonPoints at once too
    bool hasIonPoints = false, hasIonStun = false;
    s32 ionPoints = 0, startIon = 0;
    double ionStun = 0;
    // Gun* keys (API 2.5): its AI guns' stats (GunStat order), written to every gun (gunsOf) and to guns it gets later
    // (aiGunUpdate); each gun's own numbers before the first change, for reset and the panel's defaults
    bool hasGun[kGunStatN] = {};
    double gun[kGunStatN] = {};
    std::map<u32, std::array<double, kGunStatN>> gunOrig;  // gun block -> its numbers before
    // Weapon: the weapon file its AI guns fire (EDIT STATS WEAPON; "" = its own). A laser file sets the four laser
    // numbers above; a missile / torpedo / bomb / ion file makes every gun launch that (guns.h GunLaunch)
    std::string weapon;
    rt::guns::GunLaunch launch;
    bool anyGun() const {
        for (const bool b : hasGun)
            if (b) return true;
        return false;
    }
    bool anyFire() const {
        return !gunFile.empty() || hasRof || hasLook || hasFlashLook || hasFlashSize || hasFlashTime || hasBlastLook || hasBlastSize || hasLaser[0] ||
               hasLaser[1] || hasLaser[2] || hasLaser[3] || hasMslSpeed || hasMslDamage || hasMslTurn || hasBombSpeed || hasBombDamage ||
               hasBombRadius || anyGun() || !weapon.empty();
    }
};
std::map<u32, ObjOver> s_objs;  // under s_mu
std::atomic<bool> s_anyObj{false};

bool objAlive(u32 obj, u32 vt) { return guestPtr(obj) && vt && pk32(obj + 0x80) == vt && !(pk32(obj) & 2u); }
// (caller holds s_mu) drops objects that are gone, and whether any left changes the guns' work
void objsChangedLocked() {
    bool any = false;
    for (auto it = s_objs.begin(); it != s_objs.end();) {
        if (!objAlive(it->first, it->second.vt) || pk32(it->first + 0x14) != it->second.handle) {  // (gone, or another object there)
            it = s_objs.erase(it);
            continue;
        }
        any |= it->second.anyFire();
        ++it;
    }
    s_anyObj = any;
}
u32 playerCraftNow() {
    const u32 p = pk32(kPlayerPtr);
    return guestPtr(p) && guestPtr(pk32(p + 0x80)) && pk32(p + 0x368) < u32(kCrafts) ? p : 0;
}
// the class id of an AI object (world.spawn's, else the debug overlay's tracking), 0 unknown
u32 objClassOf(u32 obj) {
    const int sc = worldspawn::spawnedClass(obj);
    if (sc > 0 && sc < 256) return u32(sc);
    const u32 c = track::objectClass(obj);
    return c < 256 ? c : 0;
}
// a world.spawn handle or an object address -> the object, 0 when neither is one
u32 resolveObject(double v) {
    if (!(v > 0.0) || v > double(0xFFFFFFFFu)) return 0;
    const u32 n = u32(int64_t(v));
    u32 o = worldspawn::spawnedObject(n) ? worldspawn::spawnedObject(n) : n;
    // (else any game handle: a world.parts part, world.pick, world.info; Endor remake 2026-12-10: the mission script
    //  keeps a Star Destroyer's bridge whole while its shield generators stand)
    if (!(guestPtr(o) && guestPtr(pk32(o + 0x80)))) o = worldspawn::anyObject(v);
    return guestPtr(o) && guestPtr(pk32(o + 0x80)) && !(pk32(o) & 2u) ? o : 0;
}
// (caller holds s_mu) the object's entry, made the first time stats looks at it
ObjOver& objEntryLocked(u32 obj) {
    ObjOver& o = s_objs[obj];
    // (a new object at a reused address: a new handle. The editor's Play / Stop makes objects again at the same
    //  address with the same vtable, and an old entry's changes (and its handle) stayed: DeathStyle never matched,
    //  2026-12-11)
    if (o.vt != pk32(obj + 0x80) || o.handle != pk32(obj + 0x14)) {
        o = ObjOver{};
        o.vt = pk32(obj + 0x80);
        o.handle = pk32(obj + 0x14);
        o.startHealth = s32(pk32(obj + 0xE4));
        o.startIon = s32(pk32(obj + 0x100));
        o.startTeam = pk32(obj + 0x08);
    }
    return o;
}
// (caller holds s_mu) the Gun* keys set on ov onto one of its guns (its own numbers kept first, for reset)
void applyGunsLocked(ObjOver& ov, u32 gun, u32 owner) {
    if (!ov.anyGun()) return;
    if (!ov.gunOrig.count(gun)) {
        std::array<double, kGunStatN> was{};
        for (int k = 0; k < kGunStatN; k++) was[size_t(k)] = gunStat(gun, owner, k);
        ov.gunOrig[gun] = was;
    }
    for (int k = 0; k < kGunStatN; k++)
        if (ov.hasGun[k]) setGunStat(gun, owner, k, ov.gun[k]);
}
void applyGunsLocked(ObjOver& ov, u32 obj) {
    for (const auto& [g, owner] : gunsOf(obj)) applyGunsLocked(ov, g, owner);
}
const char* const kTeamNames[] = {"", "rebel", "imperial", "neutral"};
// a ground unit's own walking speed when nothing set one (walkSpeed): the walkers by their vtable (AT-ST 22 and AT-PT 16
// as walker.cpp drives them; AT-AT 4: 2026-12-05 tested WALK SPEED, "4 is the speed, or close to it"), else
// its AI's speed (+0xC0, made from its velocity), else 25
double defaultWalkSpeed(u32 obj) {
    const u32 vt = pk32(obj + 0x80);
    if (vt == GA(0x7FDD59ECu)) return 22.0;  // OBJatst
    if (vt == GA(0x7FDD2294u)) return 16.0;  // OBJatpt
    if (vt == gaddr::kAtatVtable) return 4.0;  // OBJatat
    const double own = pkf(obj + 0xC0);
    return std::isfinite(own) && own > 1.0 && own < 400.0 ? own : 25.0;
}
bool isGroundClass(u32 cls) { return cls && aiKind(int(cls)).cls && std::string(aiKind(int(cls)).cls) == "ground"; }
// a flight group's stats are its members' (rt::worldspawn::flockMembers): the panel shows the first one's and a
// change goes to every one (2026-12-05)
// (caller holds s_mu) one AI object's stat: "" or why not
// a bolt look -> its muzzle blast texture (lasBlstGreen / Red / Blue / PinkyRed; pink large: red)
int blastOfLook(u32 look) { return look <= 3 ? int(look) : look == 4 ? 1 : -2; }
// a MuzzleBlastLook value: 0-3 (or green / red / blue / ion / pink / pink_large), -1 "none", -2 not one
int blastLookOf(const json& e) {
    double d;
    if (numberOf(&e, &d)) return d >= -1 && d <= 3 && d == std::floor(d) ? int(d) : -2;
    if (!e.is_string()) return -2;
    const std::string t = e.get<std::string>();
    if (t == "none") return -1;
    if (t == "blue") return 2;
    std::vector<u32> none;
    const int look = lookOf(e, none);
    return look >= 0 ? blastOfLook(u32(look)) : -2;
}

// (caller holds s_mu) what an AI gun fires with weapon file `id` (objects\weapons\<id>.json, any layer): its "Base"
// (laser, ion_charged, homing_rocket, proton, cluster, bomb) or "Fires": "bomb". False: not one an AI gun can fire
bool weaponLaunchLocked(const std::string& id, rt::guns::GunLaunch* l, bool* laser) {
    using rt::guns::Launch;
    const json* b = layered(id, "Base", nullptr);
    const json* f = layered(id, "Fires", nullptr);
    std::string base = b && b->is_string() ? b->get<std::string>() : f && f->is_string() ? f->get<std::string>() : "";
    if (!base.empty() && base.back() == '?') base.pop_back();
    *laser = base == "laser";
    if (base == "laser") l->kind = Launch::Own;
    else if (base == "ion_charged" || base == "ion") l->kind = Launch::Ion;
    else if (base == "homing_rocket" || base == "homing") l->kind = Launch::Homing;
    else if (base == "proton") l->kind = Launch::Proton;
    else if (base == "cluster") l->kind = Launch::Cluster;
    else if (base == "bomb") l->kind = Launch::Bomb;
    else return false;
    double v = 0;
    l->damage = !*laser && numberOf(layered(id, "Damage", nullptr), &v) && v > 0 ? int(std::min(v, 100000.0)) : 0;
    if (l->kind == Launch::Ion) {  // (its bolt: the file's size and speed)
        if (numberOf(layered(id, "LaserWidth", nullptr), &v) && v > 0) l->width = std::min(v, 50.0);
        if (numberOf(layered(id, "LaserLength", nullptr), &v) && v > 0) l->length = std::min(v, 2000.0);
        if (numberOf(layered(id, "LaserSpeed", nullptr), &v) && v > 0) l->speed = std::min(v, 20000.0);
    }
    if (l->kind != Launch::Ion) {
        if (numberOf(layered(id, "Speed", nullptr), &v) && v > 0) l->speed = std::min(v, 20000.0);
        l->model = modelOf(id);  // (its projectile's Model, as the player's weapons: M3)
        // "Destroyable": true (or "yes"): bolts can shoot it down (shoot_down.h); "MissileHealth" the bolt damage it
        // takes (1: any bolt), "HitRadius" the sphere bolts are tested against, "Effect" what plays where it goes
        const json* d = layered(id, "Destroyable", nullptr);
        l->shootDown.on = d && ((d->is_string() && d->get<std::string>() == "yes") || (numberOf(d, &v) && v != 0));
        if (l->shootDown.on) {
            if (numberOf(layered(id, "MissileHealth", nullptr), &v) && v > 0) l->shootDown.health = std::min(v, 100000.0);
            if (numberOf(layered(id, "HitRadius", nullptr), &v) && v > 0) l->shootDown.radius = std::min(v, 1000.0);
            l->shootDown.effect = effectOf(id, "blast");
        }
    }
    return true;
}
// (caller holds s_mu) the WEAPON row's choices: "own", then every weapon file an AI gun can fire, by kind (lasers, ion,
// missiles, torpedoes, bombs) and name; labels = kind and what uses it ("ION: Y-WING"). Files whose "UsedBy" is a guess
// in brackets ("(unknown)", "(unused?)") are left out.
void weaponChoicesLocked(std::vector<std::string>& ids, std::vector<std::string>& labels, const std::string& ownLaser) {
    using rt::guns::Launch;
    std::map<std::pair<int, std::string>, std::pair<std::string, std::string>> sorted;  // (kind, label) -> (id, label)
    std::set<std::string> seen;
    for (const auto* m : {&s_original, &s_default, &s_mods, &s_level})
        for (const auto& [id, j] : *m) {
            rt::guns::GunLaunch l;
            bool laser = false;
            if (!seen.insert(id).second || !weaponLaunchLocked(id, &l, &laser)) continue;
            const json* u = layered(id, "UsedBy", nullptr);
            std::string by = u && u->is_string() ? u->get<std::string>() : "";
            if (!by.empty() && by[0] == '(') continue;
            if (by.rfind("playercraft_", 0) == 0) by = by.substr(12);
            if (by.empty()) by = id;
            const auto paren = by.find(" (");
            if (paren != std::string::npos && by.find(')') == by.size() - 1 && by.find("gun") == std::string::npos) by.resize(paren);
            for (char& ch : by) ch = ch == '_' ? ' ' : char(std::toupper(static_cast<unsigned char>(ch)));
            static const char* const kKinds[] = {"ENG_WEAPON_LASER", "ENG_WEAPON_HOMING_MISSILE", "ENG_WEAPON_TORPEDO",
                                                 "ENG_WEAPON_CLUSTER_MISSILE", "ENG_WEAPON_BOMB", "ENG_WEAPON_ION"};
            static const int kOrder[] = {0, 2, 3, 4, 5, 1};  // (lasers, ion, missiles, torpedoes, cluster, bombs)
            const int k = int(l.kind);
            const std::string label = ::rt::lang::text(l.shootDown.on ? "ENG_WEAPON_CHOICE_DESTROYABLE" : "ENG_WEAPON_CHOICE", {::rt::lang::text(kKinds[k]), by});
            sorted[{kOrder[k], label + " " + id}] = {id, label};
        }
    ids = {"own"};
    labels = {ownLaser.empty() ? ::rt::lang::text("ENG_WEAPON_OWN") : ::rt::lang::text("ENG_WEAPON_OWN_LASER", {ownLaser})};
    for (const auto& [key, v] : sorted) ids.push_back(v.first), labels.push_back(v.second);
}
// (caller holds s_mu) ov's launch onto every gun of obj (a laser file / its own: each gun's own shot again)
void applyLaunchLocked(const ObjOver& ov, u32 obj) {
    for (const auto& [g, owner] : gunsOf(obj))
        if (rt::guns::launchOf(g).kind != ov.launch.kind || ov.launch.kind != rt::guns::Launch::Own)
            rt::guns::setLaunch(g, owner, ov.launch);
}
// (caller holds s_mu) obj's guns fire weapon file `id` ("own" / "": their own again); "" or why not
std::string setWeaponLocked(ObjOver& ov, u32 obj, const std::string& id) {
    if (gunsOf(obj).empty()) return "it has no AI guns";
    if (id.empty() || id == "own") {
        if (!ov.weapon.empty())
            for (int k = 0; k < kLaserN; k++) ov.hasLaser[k] = false;
        ov.weapon.clear(), ov.launch = {};
        applyLaunchLocked(ov, obj);
        return "";
    }
    rt::guns::GunLaunch l;
    bool laser = false;
    if (!weaponLaunchLocked(id, &l, &laser)) return "Weapon: " + id + " is not a weapon file an AI gun can fire";
    if (laser)  // (its bolts: the file's width, length, speed and damage)
        for (int k = 0; k < kLaserN; k++) {
            double v = 0;
            if (numberOf(layered(id, kAiLaserFields[k].key, nullptr), &v) && v >= 0) ov.hasLaser[k] = true, ov.laser[k] = v;
        }
    ov.weapon = id, ov.launch = l;
    applyLaunchLocked(ov, obj);
    return "";
}

sol::object toLua(const json& j, sol::state_view l);  // (below, with the Lua bindings)
bool known(const std::string& id);
std::string setAiLocked(u32 obj, const std::string& key, const sol::object& value, bool isNum, double d);

// an object's LaserLook value: a look 0-4 or its name, or a colour (as LaserLooks: white, blue, yellow, orange, purple,
// cyan, #RRGGBB) -> rgb 0x01RRGGBB with the nearest game look for its muzzle flash and blast. false: not one.
bool aiLookOf(const json& e, u32& look, u32& rgb) {
    std::vector<u32> custom;
    const int l = lookOf(e, custom);
    if (l < 0) return false;
    rgb = 0, look = u32(l);
    if (l >= 5 && !custom.empty()) {
        const u32 c = custom.back(), r = c >> 16 & 0xFF, g = c >> 8 & 0xFF, b = c & 0xFF;
        rgb = 0x01000000u | c;
        look = b > r && b > g ? 2u : g > r && g > b ? 0u : 1u;  // (blue-ish: ion's, green-ish: green, else red)
    }
    return true;
}
// a bolt look for an object's colour: the custom look holding it (5-7), else its nearest game look
u32 aiColourLook(u32 rgb, u32 fallback) {
    for (size_t k = 0; k < s_lookRgb.size(); k++)
        if (s_lookRgb[k].load() == rgb) return u32(5 + k);
    return fallback;
}
// the fields a gun file sets on an object (Gun): its bolts, fire rate, its guns' numbers, muzzle flash and blast
bool isGunKey(const std::string& k) {
    if (k == "LaserLook" || k == "WeaponROFScale" || k == "FireSound" || k == "MuzzleFlashLook" || k == "MuzzleFlashSize" || k == "MuzzleFlashTime" ||
        k == "MuzzleBlastLook" || k == "MuzzleBlastSize")
        return true;
    for (const Field& f : kAiLaserFields)
        if (k == f.key) return true;
    for (int i = 0; i < kGunStatN; i++)
        if (k == kGunStatKeys[i] && i != kGunAmmo) return true;
    return false;
}

std::string setAiLocked(u32 obj, const std::string& key, const sol::object& value, bool isNum, double d) {
    ObjOver& ov = objEntryLocked(obj);
    if (key == "Health") {
        if (!isNum || !(d >= 1)) return "Health is a number, 1 or more";
        ov.hasHealth = true, ov.health = s32(std::lround(std::min(d, 1e7)));
        wr32(obj + 0xE4, u32(ov.health));
        if (const s32 full = wingmanMaxHealth(obj); full > 0 && ov.health > full) setWingmanMaxHealth(obj, ov.health);
    } else if (key == "Team") {
        u32 to = 0;
        if (value.get_type() == sol::type::string) {
            const std::string sv = value.as<std::string>();
            for (u32 i = 1; i <= 3; i++)
                if (sv == kTeamNames[i]) to = i;
        } else if (isNum && (d == 1 || d == 2 || d == 3)) {
            to = u32(d);
        }
        if (!to) return "Team is \"rebel\", \"imperial\" or \"neutral\"";
        if (!rt::worldspawn::setTeam(obj, to)) return "it can't change sides now";
        ov.team = to == ov.startTeam ? 0 : to;
        ov.askedTeam = to;
    } else if (key == "WeaponROFScale") {
        if (!isNum || !(d > 0)) return "WeaponROFScale is a number above 0";
        ov.hasRof = true, ov.rof = std::clamp(d, 0.05, 50.0);
    } else if (key == "WalkSpeed") {
        if (!isGroundClass(objClassOf(obj))) return "WalkSpeed is for ground units";
        if (!isNum || !(d > 0)) return "WalkSpeed is a number above 0";
        ov.hasWalk = true, ov.walk = std::clamp(d, 0.5, 500.0);
    } else if (key == "Volume") {
        if (!isNum || !(d >= 0)) return "Volume is a number, 0 to 200 (%)";
        ov.hasVolume = true, ov.volume = std::clamp(d, 0.0, 200.0);
    } else if (key == "FireSound") {
        const std::string sv = value.get_type() == sol::type::string ? value.as<std::string>() : std::string();
        const bool off = (value.get_type() == sol::type::boolean && !value.as<bool>()) || sv == "none";
        char* end = nullptr;
        const long hex = sv.rfind("0x", 0) == 0 ? std::strtol(sv.c_str() + 2, &end, 16) : -1;
        ov.fireSoundFn = 0;
        if (off) {
            ov.fireSound = -1, ov.fireSoundFile.clear();
        } else if (sv == "death_star_turret") {  // (its 4 random variations, at the shot's muzzle)
            ov.fireSound = -1, ov.fireSoundFile.clear(), ov.fireSoundFn = 1;
        } else if (isNum && d >= 0 && d < 0x10000 && d == std::floor(d)) {
            ov.fireSound = int(d), ov.fireSoundFile.clear();
        } else if (hex >= 0 && hex < 0x10000 && end && !*end) {
            ov.fireSound = int(hex), ov.fireSoundFile.clear();
        } else if (!sv.empty()) {
            if (!rt::csound::exists(sv)) return "no sound file " + sv + " (objects\\sounds\\" + sv + ".wav)";
            ov.fireSound = -1, ov.fireSoundFile = sv;
        } else {
            return "FireSound is a game sound id (a number, or \"0x92\"), \"death_star_turret\", a sound file's name, or \"none\" / false";
        }
        ov.hasFireSound = true;
    } else if (key == "LaserLook") {
        // (2026-12-11: Extra Guns' turrets on a Rebel ship fired the Star Destroyer gun's green bolts)
        // (also a look's name or a colour, as LaserLooks takes them; "game" = its class's again)
        if (value.get_type() == sol::type::string && value.as<std::string>() == "game") {
            ov.hasLook = false, ov.lookRgb = 0;
        } else {
            u32 look = 0, rgb = 0;
            if (!aiLookOf(isNum ? json(d) : value.get_type() == sol::type::string ? json(value.as<std::string>()) : json(), look, rgb))
                return "LaserLook is green, red, ion, pink, pink_large (0-4), a colour (white, blue, yellow, orange, purple, "
                       "cyan or #RRGGBB) or game";
            ov.hasLook = true, ov.look = look, ov.lookRgb = rgb;
            if (rgb && std::find(s_objColours.begin(), s_objColours.end(), rgb & 0xFFFFFFu) == s_objColours.end())
                s_objColours.push_back(rgb & 0xFFFFFFu), applyLocked();  // (a custom look for it now)
        }
    } else if (key == "Gun") {
        const std::string id = value.get_type() == sol::type::string ? value.as<std::string>() : std::string();
        if (id.empty()) {
            ov.gunFile.clear();  // (its numbers stay as the file set them)
        } else {
            if (!known(id)) return "no gun file " + id + " (objects\\weapons\\" + id + ".json)";
            const json j = effective(id);
            sol::state_view l(::rt::lua::state());
            for (auto it = j.begin(); it != j.end(); ++it) {
                const std::string& k = it.key();
                if (!isGunKey(k)) continue;
                const sol::object v = toLua(it.value(), l);
                double dv = 0;
                const bool num = v.get_type() == sol::type::number;
                if (num) dv = v.as<double>();
                if (std::string why = setAiLocked(obj, k, v, num, dv); !why.empty())
                    logf("objects", "gun %s on object %08X: %s (skipped)", id.c_str(), obj, why.c_str());
            }
            ov.gunFile = id;
        }
    } else if (key == "MuzzleFlashLook") {
        int look = -2;
        if (value.get_type() == sol::type::string && value.as<std::string>() == "none") look = -1;
        else if (isNum && d >= -1 && d <= 4 && d == std::floor(d)) look = int(d);
        else if (value.get_type() == sol::type::string) {
            std::vector<u32> none;
            const int l = lookOf(json(value.as<std::string>()), none);
            if (l >= 0 && l <= 4) look = l;
        }
        if (look < -1) return "MuzzleFlashLook is 0 green, 1 red, 2 ion, 3 pink, 4 pink large, or \"none\" (-1)";
        ov.hasFlashLook = true, ov.flashLook = look;
    } else if (key == "MuzzleBlastLook") {
        const int look = value.get_type() == sol::type::string ? blastLookOf(json(value.as<std::string>())) : isNum ? blastLookOf(json(d)) : -2;
        if (look < -1) return "MuzzleBlastLook is 0 green, 1 red, 2 blue, 3 pink, or \"none\" (-1)";
        ov.hasBlastLook = true, ov.blastLook = look;
    } else if (key == "MuzzleBlastSize") {
        if (!isNum || !(d >= 0)) return "MuzzleBlastSize is a number (times the gun's own), 0 or more";
        ov.hasBlastSize = true, ov.blastSize = std::min(d, 20.0);
    } else if (key == "MuzzleFlashSize") {
        if (!isNum || !(d >= 0)) return "MuzzleFlashSize is a number, 0 or more";
        ov.hasFlashSize = true, ov.flashSize = std::min(d, 100.0);
    } else if (key == "MuzzleFlashTime") {
        if (!isNum || !(d > 0)) return "MuzzleFlashTime is a number of seconds above 0";
        ov.hasFlashTime = true, ov.flashTime = std::min(d, 5.0);
    } else if (key == "MissileSpeed") {
        if (!isNum || !(d > 0)) return "MissileSpeed is a number above 0 (world units a second)";
        ov.hasMslSpeed = true, ov.mslSpeed = std::min(d, 20000.0);
    } else if (key == "MissileDamage") {
        if (!isNum || !(d >= 0)) return "MissileDamage is a number, 0 or more";
        ov.hasMslDamage = true, ov.mslDamage = std::min(d, 1e6);
    } else if (key == "MissileTurnRate") {
        if (!isNum || !(d >= 0)) return "MissileTurnRate is a number, 0 or more (0: it flies straight)";
        ov.hasMslTurn = true, ov.mslTurn = std::min(d, 10000.0);
    } else if (key == "DeathStyle") {
        int st = -1;
        if (value.get_type() == sol::type::string) {
            const std::string sv = value.as<std::string>();
            for (int i = 0; i < 3; i++)
                if (sv == kDeathNames[i]) st = i;
        } else if (isNum && (d == 0 || d == 1 || d == 2)) {
            st = int(d);
        }
        if (st < 0) return "DeathStyle is \"game\", \"explode\" or \"crash\"";
        ov.death = st;
    } else if (key == "HideFromRadar") {
        const std::string sv = value.get_type() == sol::type::string ? value.as<std::string>() : std::string();
        const bool isBool = value.get_type() == sol::type::boolean;
        if (!isBool && sv != "on" && sv != "off") return "HideFromRadar is true / false (or \"on\" / \"off\")";
        ov.noRadar = isBool ? value.as<bool>() : sv == "on";
        rt::worldspawn::setRadarHidden(obj, ov.noRadar);
    } else if (key == "IonPoints") {
        if (!isNum || !(d >= 0)) return "IonPoints is a number, 0 or more (ion damage it takes before it is stunned)";
        ov.hasIonPoints = true, ov.ionPoints = s32(std::lround(std::min(d, 1e9)));
        wr32(obj + 0x100, u32(ov.ionPoints));
    } else if (key == "IonStunTime") {
        if (value.get_type() == sol::type::string && value.as<std::string>() == "forever") {
            ov.hasIonStun = true, ov.ionStun = -1;
        } else {
            if (!isNum || !(d > 0)) return "IonStunTime is seconds above 0, or \"forever\"";
            ov.hasIonStun = true, ov.ionStun = std::min(d, 1e7);
        }
    } else if (key == "BombSpeed") {
        if (!isNum || !(d >= 0)) return "BombSpeed is a number, 0 or more (world units a second)";
        ov.hasBombSpeed = true, ov.bombSpeed = std::min(d, 20000.0);
    } else if (key == "BombDamage") {
        if (!isNum || !(d >= 0)) return "BombDamage is a number, 0 or more";
        ov.hasBombDamage = true, ov.bombDamage = std::min(d, 1e6);
    } else if (key == "BombRadius") {
        if (!isNum || !(d >= 0)) return "BombRadius is a number, 0 or more (its blast)";
        ov.hasBombRadius = true, ov.bombRadius = std::min(d, 5000.0);
    } else if (key == "Weapon") {
        if (value.get_type() != sol::type::string) return "Weapon is a weapon file id (objects\\weapons) or \"own\"";
        if (std::string why = setWeaponLocked(ov, obj, value.as<std::string>()); !why.empty()) return why;
    } else if (key.rfind("Gun", 0) == 0) {  // (API 2.5: GunRange, GunCone, ... see GunStat)
        int k = -1;
        for (int i = 0; i < kGunStatN; i++)
            if (key == kGunStatKeys[i]) k = i;
        if (k < 0) return "unknown stat: " + key;
        static const double kLo[kGunStatN] = {0, 0, 1, 0, 0, 0, -1, 0, 0};
        static const double kHi[kGunStatN] = {1e6, 180, 255, 600, 600, 10, 32767, 180, 100000};
        if (!isNum || !(d >= kLo[k] && d <= kHi[k]))
            return key + " is a number, " + std::to_string(int(kLo[k])) + " to " + std::to_string(long(kHi[k]));
        if (gunsOf(obj).empty()) return "it has no AI guns";
        if (k == kGunLead && !rt::turret::isTurret(obj)) return "GunLead is for turrets";
        ov.hasGun[k] = true, ov.gun[k] = d;
        applyGunsLocked(ov, obj);
    } else {
        int i = -1;
        for (int k = 0; k < kLaserN; k++)
            if (key == kAiLaserFields[k].key) i = k;
        if (i < 0) return "unknown stat: " + key;
        if (!isNum || d < 0) return key + " is a number, 0 or more";
        ov.hasLaser[i] = true, ov.laser[i] = d;
    }
    logf("objects", "object %08X (class %u): %s set", obj, objClassOf(obj), key.c_str());
    return "";
}
// (caller holds s_mu) one AI object back to what it had
void resetAiLocked(u32 obj, const std::string* key) {  // (key null: all)
    const auto it = s_objs.find(obj);
    if (it == s_objs.end() || it->second.vt != pk32(obj + 0x80)) return;
    ObjOver& ov = it->second;
    const bool all = !key;
    if (all || *key == "Health") wr32(obj + 0xE4, u32(ov.startHealth)), ov.hasHealth = false;
    if ((all || *key == "Team") && ov.startTeam >= 1 && ov.startTeam <= 3 && pk32(obj + 0x08) != ov.startTeam)
        rt::worldspawn::setTeam(obj, ov.startTeam), ov.askedTeam = ov.startTeam;
    if (all || *key == "Team") ov.team = 0;
    if (all || *key == "WeaponROFScale") ov.hasRof = false;
    if (all || *key == "WalkSpeed") ov.hasWalk = false;
    if (all || *key == "Volume") ov.hasVolume = false;
    if (all || *key == "FireSound") ov.hasFireSound = false;
    if (all || *key == "LaserLook") ov.hasLook = false, ov.lookRgb = 0;
    if (all || *key == "Gun") ov.gunFile.clear();
    if (all || *key == "MuzzleFlashLook") ov.hasFlashLook = false;
    if (all || *key == "MuzzleFlashSize") ov.hasFlashSize = false;
    if (all || *key == "MuzzleFlashTime") ov.hasFlashTime = false;
    if (all || *key == "MuzzleBlastLook") ov.hasBlastLook = false;
    if (all || *key == "MuzzleBlastSize") ov.hasBlastSize = false;
    if (all || *key == "MissileSpeed") ov.hasMslSpeed = false;
    if (all || *key == "MissileDamage") ov.hasMslDamage = false;
    if (all || *key == "MissileTurnRate") ov.hasMslTurn = false;
    if (all || *key == "DeathStyle") ov.death = 0;
    if ((all || *key == "HideFromRadar") && ov.noRadar) rt::worldspawn::setRadarHidden(obj, false), ov.noRadar = false;
    if ((all || *key == "IonPoints") && ov.hasIonPoints) wr32(obj + 0x100, u32(ov.startIon)), ov.hasIonPoints = false;
    if (all || *key == "IonStunTime") ov.hasIonStun = false;
    if (all || *key == "BombSpeed") ov.hasBombSpeed = false;
    if (all || *key == "BombDamage") ov.hasBombDamage = false;
    if (all || *key == "BombRadius") ov.hasBombRadius = false;
    for (int k = 0; k < kGunStatN; k++) {
        if (!(all || *key == kGunStatKeys[k]) || !ov.hasGun[k]) continue;
        ov.hasGun[k] = false;
        for (const auto& [g, owner] : gunsOf(obj))  // (each gun back to its own number)
            if (const auto o = ov.gunOrig.find(g); o != ov.gunOrig.end()) setGunStat(g, owner, k, o->second[size_t(k)]);
    }
    if ((all || *key == "Weapon") && !ov.weapon.empty()) setWeaponLocked(ov, obj, "own");
    for (int k = 0; k < kLaserN; k++)
        if (all || *key == kAiLaserFields[k].key) ov.hasLaser[k] = false;
}
}  // namespace

bool aiWeaponFile(const std::string& id) {
    std::lock_guard<std::mutex> lock(s_mu);
    rt::guns::GunLaunch l;
    bool laser = false;
    return weaponLaunchLocked(id, &l, &laser);
}

const char* const kGunStatKeys[kGunStatN] = {"GunRange",    "GunCone",   "GunBurst",     "GunShotGap", "GunBurstGap",
                                             "GunRandom",   "GunAmmo",   "GunAimAssist", "GunLead"};
const char* const kGunStatNames[kGunStatN] = {"range", "cone", "burst", "shot_gap", "burst_gap", "random", "ammo", "aim_assist", "lead"};
namespace {
constexpr double kDeg = 57.29577951308232;
double fin0(float f) { return std::isfinite(f) ? double(f) : 0.0; }
}  // namespace
double gunStat(u32 gun, u32 owner, int k) {
    if (!guestPtr(gun)) return 0.0;
    switch (k) {
        case kGunRange: return fin0(pkf(gun + 0x8C));
        case kGunCone: {
            const float c = pkf(gun + 0x88);
            return std::isfinite(c) ? std::acos(std::clamp(double(c), -1.0, 1.0)) * kDeg : 0.0;
        }
        case kGunBurst: return double(pk32(gun + 0x94) >> 24);
        case kGunShotGap: return fin0(pkf(gun + 0x9C));
        case kGunBurstGap: return fin0(pkf(gun + 0xA0));
        case kGunRandom: return fin0(pkf(gun + 0xA4));
        case kGunAmmo: return double(s16(pk32(gun + 0x98) >> 16));
        case kGunAimAssist: return fin0(pkf(gun + 0xB0)) * kDeg;
        case kGunLead: return guestPtr(owner) && rt::turret::isTurret(owner) ? fin0(pkf(owner + 0x230)) : 0.0;
        default: return 0.0;
    }
}
void setGunStat(u32 gun, u32 owner, int k, double v) {
    if (!guestPtr(gun) || !std::isfinite(v)) return;
    auto f = [](double x) { return std::bit_cast<u32>(float(x)); };
    switch (k) {
        case kGunRange: wr32(gun + 0x8C, f(v)); break;
        case kGunCone: wr32(gun + 0x88, f(std::cos(std::clamp(v, 0.0, 180.0) / kDeg))); break;
        case kGunBurst: wr32(gun + 0x94, (pk32(gun + 0x94) & 0x00FFFFFFu) | (u32(std::clamp(std::lround(v), 1L, 255L)) << 24)); break;
        case kGunAmmo: wr32(gun + 0x98, (pk32(gun + 0x98) & 0xFFFFu) | (u32(u16(s16(std::clamp(std::lround(v), -1L, 32767L)))) << 16)); break;
        case kGunAimAssist: wr32(gun + 0xB0, f(v / kDeg)); break;
        case kGunLead:
            if (guestPtr(owner) && rt::turret::isTurret(owner)) wr32(owner + 0x230, f(v));
            break;
        case kGunRandom: wr32(gun + 0xA4, f(v)); break;
        case kGunShotGap:
        case kGunBurstGap: {
            wr32(gun + (k == kGunShotGap ? 0x9C : 0xA0), f(v));
            // (a long wait already counting down: no longer than the new gap)
            const float left = pkf(gun + 0xA8);
            const double most = std::max(fin0(pkf(gun + 0x9C)), fin0(pkf(gun + 0xA0)));
            if (std::isfinite(left) && left > most) wr32(gun + 0xA8, f(most));
            break;
        }
        default: break;
    }
}
std::vector<std::pair<u32, u32>> gunsOf(u32 obj) {
    std::vector<std::pair<u32, u32>> v;
    if (!guestPtr(obj)) return v;
    std::vector<u32> owners{obj};
    if (pk32(obj + 0x80) == GA(0x7FDD3CACu))  // (OBJblockadeRunner: its guns are their own objects)
        for (const u32 off : {0x454u, 0x458u})
            if (const u32 h = pk32(obj + off); h != 0xFFFFFFFFu && h != 0)
                if (const u32 g = rt::worldspawn::anyObject(double(h)); g && g != obj) owners.push_back(g);
    for (const u32 o : owners)
        for (const rt::guns::Gun& g : rt::guns::list(o)) v.push_back({g.addr, o});
    return v;
}

StatsCopy statsOf(u32 obj) {
    StatsCopy s;
    const std::vector<u32> members = rt::worldspawn::flockMembers(obj);
    const u32 one = members.empty() ? obj : members.front();
    std::lock_guard<std::mutex> lock(s_mu);
    const auto it = s_objs.find(one);
    if (it == s_objs.end() || !objAlive(one, it->second.vt)) return s;
    const ObjOver& ov = it->second;
    s.hasHealth = ov.hasHealth, s.health = ov.health, s.team = ov.team, s.hasRof = ov.hasRof, s.rof = ov.rof;
    for (int k = 0; k < kLaserN; k++) s.hasLaser[k] = ov.hasLaser[k], s.laser[k] = ov.laser[k];
    s.hasWalk = ov.hasWalk, s.walk = ov.walk;
    s.hasVolume = ov.hasVolume, s.volume = ov.volume;
    s.death = ov.death, s.noRadar = ov.noRadar;
    for (int k = 0; k < kGunStatN; k++) s.hasGun[k] = ov.hasGun[k], s.gun[k] = ov.gun[k];
    s.weapon = ov.weapon;
    s.gun_ = ov.gunFile;
    s.any = !s.gun_.empty() || s.hasHealth || s.team || ov.anyFire() || ov.hasWalk || ov.hasVolume || ov.death != 0 || ov.noRadar;
    return s;
}
void applyStats(u32 obj, const StatsCopy& s) {
    if (!s.any) return;
    std::vector<u32> targets = rt::worldspawn::flockMembers(obj);
    if (targets.empty()) targets.push_back(obj);
    std::lock_guard<std::mutex> lock(s_mu);
    for (const u32 one : targets) {
        if (!guestPtr(one)) continue;
        ObjOver& ov = objEntryLocked(one);
        if (s.hasHealth) ov.hasHealth = true, ov.health = s.health, wr32(one + 0xE4, u32(s.health));
        // (kept also when the host is on that side already: a custom entity's JSON side comes after, and a side chosen here wins)
        if (s.team && (pk32(one + 0x08) == s.team || rt::worldspawn::setTeam(one, s.team))) ov.team = ov.askedTeam = s.team;
        ov.hasRof = s.hasRof, ov.rof = s.rof;
        for (int k = 0; k < kLaserN; k++) ov.hasLaser[k] = s.hasLaser[k], ov.laser[k] = s.laser[k];
        ov.hasWalk = s.hasWalk, ov.walk = s.walk;
        ov.hasVolume = s.hasVolume, ov.volume = s.volume;
        ov.death = s.death;
        if (s.noRadar || ov.noRadar) rt::worldspawn::setRadarHidden(one, s.noRadar);
        ov.noRadar = s.noRadar;
        for (int k = 0; k < kGunStatN; k++) ov.hasGun[k] = s.hasGun[k], ov.gun[k] = s.gun[k];
        applyGunsLocked(ov, one);
        if (!s.weapon.empty()) {  // (its launch; the laser numbers came above, as saved)
            bool laser[kLaserN];
            for (int k = 0; k < kLaserN; k++) laser[k] = ov.hasLaser[k];
            if (const std::string why = setWeaponLocked(ov, one, s.weapon); !why.empty())
                logf("objects", "object %08X: weapon %s not put back (%s)", one, s.weapon.c_str(), why.c_str());
            for (int k = 0; k < kLaserN; k++) ov.hasLaser[k] = laser[k], ov.laser[k] = s.laser[k];
        }
        if (!s.gun_.empty()) {  // (its gun file's fields on top: LaserLook and the muzzle looks live only there)
            sol::state_view l(::rt::lua::state());
            if (std::string why = setAiLocked(one, "Gun", sol::make_object(l, s.gun_), false, 0); !why.empty())
                logf("objects", "object %08X: Gun %s: %s", one, s.gun_.c_str(), why.c_str());
        }
    }
    objsChangedLocked();
    logf("objects", "object %08X: its EDIT STATS changes put back (%zu object(s))", obj, targets.size());
}

bool setOwnTeam(u32 obj, u32 team) {
    if (!guestPtr(obj) || team < 1 || team > 3) return false;
    std::lock_guard<std::mutex> lock(s_mu);
    ObjOver& ov = objEntryLocked(obj);
    ov.startTeam = team;
    if (ov.team == team) ov.team = 0;  // (the side asked for is its own now: nothing to keep)
    if (ov.team) return false;
    ov.askedTeam = team;
    return true;
}

namespace {
u32 s_fireObj = 0, s_fireHandle = 0;  // (the AI gun firing now: FireScope)
bool s_inFireSound = false;            // (fireSound's own sound: the Death Star routine plays through SoundPlay too)
}  // namespace
FireScope::FireScope(u32 obj, u32 handle) : obj_(s_fireObj), handle_(s_fireHandle) { s_fireObj = obj, s_fireHandle = handle; }
FireScope::~FireScope() { s_fireObj = obj_, s_fireHandle = handle_; }
bool fireSound(Ctx& c, void (*orig)(Ctx&)) {
    if ((!s_fireObj && !s_fireHandle) || s_inFireSound || !s_anyObj.load(std::memory_order_relaxed)) return false;
    u32 obj = 0;
    int id = -1, fn = 0;
    std::string file;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& [o, ov] : s_objs)
            if ((o == s_fireObj || (s_fireHandle && ov.handle == s_fireHandle)) && objAlive(o, ov.vt)) {
                if (!ov.hasFireSound) return false;
                obj = o, id = ov.fireSound, file = ov.fireSoundFile, fn = ov.fireSoundFn;
                break;
            }
    }
    if (!obj) return false;
    static int s_said = 0;
    const bool say = s_said < 6 && ++s_said;
    if (say)
        logf("objects", "object %08X: shot sound %u (from %08X) -> %s", obj, c.r[3], u32(c.lr),
             fn == 1 ? "death_star_turret" : !file.empty() ? file.c_str() : id >= 0 ? std::to_string(id).c_str() : "none");
    if (fn == 1 && guestPtr(c.r[4])) {
        s_inFireSound = true;
        const u32 h = rt::control::guestCall(c, gfn::DeathStarTurretShotSound, c.r[4]);
        s_inFireSound = false;  // (the emitter: the shot's matrix, place +0x24)
        if (say) logf("objects", "object %08X: Death Star turret shot sound: handle %08X (FFFFFFFF: none, its sound not loaded?)", obj, h);
    } else if (id >= 0) {
        c.r[3] = u32(id);
        orig(c);
    } else if (!file.empty()) {
        float m[12];
        double at[3] = {pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0)};
        if (const int i = rt::wmodels::skinMuzzleIndex(obj, false); i >= 0 && rt::wmodels::skinMuzzleAt(obj, i, m))
            at[0] = m[9], at[1] = m[10], at[2] = m[11];
        rt::csound::play(file, soundVolume(obj), at);
    }
    return true;
}

double soundVolume(u32 obj) {
    if (!guestPtr(obj)) return 1.0;
    std::lock_guard<std::mutex> lock(s_mu);
    const auto it = s_objs.find(obj);
    return it != s_objs.end() && it->second.vt == pk32(obj + 0x80) && it->second.hasVolume ? it->second.volume / 100.0 : 1.0;
}

double walkSpeed(u32 obj) {
    if (!guestPtr(obj)) return 25.0;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        const auto it = s_objs.find(obj);
        if (it != s_objs.end() && it->second.vt == pk32(obj + 0x80) && it->second.hasWalk) return it->second.walk;
    }
    return defaultWalkSpeed(obj);
}

LaserEnd laserEnd(u32 owner, bool player) {
    if (!s_anyEnd.load(std::memory_order_relaxed) || !guestPtr(owner) || !guestPtr(pk32(owner + 0x80))) return {};
    if (player) {
        const u32 i = pk32(owner + 0x368);
        return i < u32(kCrafts) ? s_endCraft[i] : LaserEnd{};
    }
    const u32 cls = objClassOf(owner);
    return cls > 0 && cls < 256 ? s_endAi[cls] : LaserEnd{};
}

void aiGunUpdate(u32 gun, double dt) {
    const bool anyObj = s_anyObj.load(std::memory_order_relaxed);
    if ((!s_anyRof.load(std::memory_order_relaxed) && !anyObj) || !guestPtr(gun) || !(dt > 0.0 && dt < 0.5)) return;
    const u32 owner = pk32(gun + 0x68);
    if (!guestPtr(owner)) return;
    if (anyObj) {  // (Gun* keys: a gun it got after they were set)
        std::lock_guard<std::mutex> lock(s_mu);
        const auto it = s_objs.find(owner);
        if (it != s_objs.end() && it->second.anyGun() && !it->second.gunOrig.count(gun) && objAlive(owner, it->second.vt))
            applyGunsLocked(it->second, gun, owner);
        // (Weapon: a gun it got after it was set)
        if (it != s_objs.end() && it->second.launch.kind != rt::guns::Launch::Own && objAlive(owner, it->second.vt) &&
            rt::guns::launchOf(gun).kind != it->second.launch.kind)
            rt::guns::setLaunch(gun, owner, it->second.launch);
    }
    const u32 cls = track::objectClass(owner);
    double k = cls > 0 && cls <= 255 ? s_ai[cls].rofScale : 1.0;
    if (anyObj) {  // (an object's own scale wins over its class's)
        std::lock_guard<std::mutex> lock(s_mu);
        const auto it = s_objs.find(owner);
        if (it != s_objs.end() && it->second.hasRof && objAlive(owner, it->second.vt)) k = it->second.rof;
    }
    if (k == 1.0) return;
    // as the enemy fire cheats (cheats.cpp aiGunUpdate): dt x (k - 1) more off the countdown fires k times as fast
    const double t = s2d(rd32(gun + 0xA8));
    if (std::isfinite(t)) wr32(gun + 0xA8, d2s(rsingle(t - dt * (k - 1.0))));
}

// The AI bolt just fired (game thread): its start (matrix +0x24: the point LaserBlastAdd gets as r4 right after),
// look, shooter and laser entry; and the last muzzle flash's shooter and entry (its gun fires its bolt next)
namespace {
struct ShotNote {
    u32 pos = 0, look = 0, handle = 0, entry = 0;
};
ShotNote s_shot;
struct NozzleNote {
    u32 handle = 0, entry = 0;
};
NozzleNote s_nozzle;
// your bolt just fired (LaserBoltFire 7FC6F1D0, hle_game.cpp): its matrix +0x24, the point every player fire
// function then passes LaserBlastAdd as r4 (PLAYERcraft::FireLasers 7FC3AF30, WeaponFire 7FC655C0, ...)
u32 s_playerShot = 0;
// a shot world.set_weapons_on stopped (blockedShot): its start, so its LaserBlastAdd flash is skipped too
u32 s_blockedShot = 0;
void noteShot(u32 mtx, u32 look, u32 handle, u32 entry) { s_shot = {guestPtr(mtx) ? mtx + 0x24 : 0, look, handle, entry}; }
// (caller holds s_mu) your craft's playercraft file id (its stats.set layer and stats.set_object keys), "" none
std::string playerCraftId() {
    const u32 craft = playerCraftNow();
    const u32 ci = craft ? pk32(craft + 0x368) : kCrafts;
    return ci < u32(kCrafts) ? fileOf(int(ci)) : std::string();
}
int aiLaserIndex(u32 entry) {
    return entry >= kAiLaserTable && entry < kAiLaserTable + kAiLaserStride * kAiLasers && (entry - kAiLaserTable) % kAiLaserStride == 0
               ? int((entry - kAiLaserTable) / kAiLaserStride)
               : -1;
}
}  // namespace

void blockedShot(u32 mtx) { s_blockedShot = guestPtr(mtx) ? mtx + 0x24 : 0; }

void aiBoltFire(Ctx& c, void (*orig)(Ctx&)) {
    const u32 entry = c.r[5], handle = c.r[6];
    if (!s_anyObj.load(std::memory_order_relaxed) || !guestPtr(entry) || !handle) {
        noteShot(c.r[3], c.r[4], handle, entry);
        return orig(c);
    }
    bool has[kLaserN] = {};
    double val[kLaserN] = {};
    bool any = false;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& [obj, o] : s_objs)
            if (o.handle == handle && objAlive(obj, o.vt)) {
                for (int i = 0; i < kLaserN; i++) has[i] = o.hasLaser[i], val[i] = o.laser[i], any |= has[i];
                if (o.hasLook) c.r[4] = o.lookRgb ? aiColourLook(o.lookRgb, o.look) : o.look;  // (its look: r4, read by the bolt's setup)
                break;
            }
    }
    noteShot(c.r[3], c.r[4], handle, entry);
    if (!any) return orig(c);
    u32 saved[kLaserN];
    for (int i = 0; i < kLaserN; i++) {
        const Field& f = kAiLaserFields[i];
        saved[i] = pk32(entry + f.off);
        if (has[i]) wr32(entry + f.off, f.type == T::S32 ? u32(s32(std::lround(val[i]))) : f2w(val[i]));
    }
    orig(c);
    for (int i = 0; i < kLaserN; i++)
        if (has[i]) wr32(entry + kAiLaserFields[i].off, saved[i]);
}

void aiIonBoltArgs(Ctx& c) {
    const u32 handle = c.r[6];
    // (its laser entry: the one its muzzle flash was just made with, Star Destroyer gun Fire 7FCFA634)
    struct Note {
        Ctx& c;
        u32 handle;
        ~Note() { noteShot(c.r[3], c.r[4], handle, s_nozzle.handle == handle ? s_nozzle.entry : 0); }
    } note{c, handle};
    if (!s_anyObj.load(std::memory_order_relaxed) || !handle) return;
    std::lock_guard<std::mutex> lock(s_mu);
    for (const auto& [obj, o] : s_objs)
        if (o.handle == handle && objAlive(obj, o.vt)) {
            // (2026-12-11: Extra Guns' SD-gun turrets fire through here, not AiLaserBoltFire: green bolts)
            if (o.hasLook) c.r[4] = o.lookRgb ? aiColourLook(o.lookRgb, o.look) : o.look;
            if (o.hasLaser[0]) c.f[1] = c.ps1[1] = rsingle(o.laser[0]);  // LaserWidth
            if (o.hasLaser[1]) c.f[2] = c.ps1[2] = rsingle(o.laser[1]);  // LaserLength
            if (o.hasLaser[2]) c.f[3] = c.ps1[3] = rsingle(o.laser[2]);  // LaserSpeed
            if (o.hasLaser[3]) c.r[5] = u32(s32(std::lround(o.laser[3])));  // Damage
            return;
        }
}

// AiLaserNozzleCreate 7FC6F7FC (hle): an AI gun's muzzle flash (WPNLaserNozzle, 0x10C, vt 0x7FDC8BC0) as it fires
// (parent handle r3, node r4, look r5 = the object list it joins, table 0x7FDC89E8, drawn with bolt look texture r5;
// AI laser entry r6: +16 size -> +0xE8, +20 forward offset -> +0xEC, +24 drift -> +0xFC; life +0xF8 = 0.15 s). Each
// gun class passes its own look (Star Destroyer small gun 0 green, blockade runner 1 red, Home One 3 pink), so a gun
// whose bolts were recoloured flashed its old colour first (2026-12-11). Its ai_laser file's MuzzleFlash*
// fields, then the object's own (stats.set_object: MuzzleFlashLook, else its LaserLook; MuzzleFlashSize/Time).
void aiNozzleCreate(Ctx& c, void (*orig)(Ctx&)) {
    if (rt::hardpoints::muzzleCatching()) return void(c.r[3] = 0);  // (a swapped gun's shot: no laser flash)
    const u32 entry = c.r[6], handle = c.r[3];
    s_nozzle = {handle, entry};
    // (world.set_weapons_on: a stopped gun shows no flash either; look 2 = an ion gun's)
    if (rt::lua::player::weaponsOff(handle, c.r[5] == 2 ? rt::lua::player::kFireIon : rt::lua::player::kFireLaser)) {
        c.r[3] = 0;
        return;
    }
    int look = -2;  // (-2: the caller's, -1: none)
    double size = -1, offset = 0, drift = 0, time = -1;
    bool hasOffset = false, hasDrift = false;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (entry >= kAiLaserTable && entry < kAiLaserTable + kAiLaserStride * kAiLasers && (entry - kAiLaserTable) % kAiLaserStride == 0) {
            const std::string id = aiLaserId(int((entry - kAiLaserTable) / kAiLaserStride));
            if (const json* l = layered(id, "MuzzleFlashLook", nullptr)) {
                std::vector<u32> none;
                if (l->is_string() && l->get<std::string>() == "none") look = -1;
                else if (const int v = lookOf(*l, none); v >= 0 && v <= 4) look = v;
            }
            double d;
            if (numberOf(layered(id, "MuzzleFlashSize", nullptr), &d) && d >= 0) size = std::min(d, 100.0);
            if (numberOf(layered(id, "MuzzleFlashOffset", nullptr), &d) && std::isfinite(d)) hasOffset = true, offset = std::clamp(d, -100.0, 100.0);
            if (numberOf(layered(id, "MuzzleFlashDrift", nullptr), &d) && std::isfinite(d)) hasDrift = true, drift = std::clamp(d, -100.0, 100.0);
            if (numberOf(layered(id, "MuzzleFlashTime", nullptr), &d) && d > 0) time = std::min(d, 5.0);
        }
        if (s_anyObj.load(std::memory_order_relaxed) && handle)
            for (const auto& [obj, o] : s_objs)
                if (o.handle == handle && objAlive(obj, o.vt)) {
                    if (o.hasFlashLook) look = o.flashLook;
                    else if (o.hasLook) look = int(o.look);
                    if (o.hasFlashSize) size = o.flashSize;
                    if (o.hasFlashTime) time = o.flashTime;
                    break;
                }
    }
    if (look == -1) {
        c.r[3] = 0;  // (no flash: the callers don't use the result)
        return;
    }
    if (look >= 0) c.r[5] = u32(look);
    orig(c);
    const u32 n = c.r[3];
    if (!guestPtr(n)) return;
    if (size >= 0) wr32(n + 0xE8, f2w(size));
    if (hasOffset) wr32(n + 0xEC, f2w(offset));
    if (hasDrift) wr32(n + 0xFC, f2w(drift));
    if (time > 0) wr32(n + 0xF8, f2w(time));
    rt::skins::flashFromSkin(handle, n);  // (a skinned owner's: at its skin muzzle)
}

// LaserBlastAdd 7FC757FC (hle): the blast sprite at a gun's muzzle as it fires (kind r3 = texture lasBlstGreen 0 /
// Red 1 / Blue 2 / PinkyRed 3, point r4, size f1, range f2, alpha r5; faded by camera distance), drawn for a frame or
// two: the bright flash. Each gun passes its own kind (Star Destroyer small gun 0 green), so turrets with red bolts
// flashed green first (2026-12-11). When r4 is the start of the AI bolt just fired (s_shot): its ai_laser file's
// MuzzleBlastLook / MuzzleBlastSize, then the shooter's own (MuzzleBlastLook, else its LaserLook; MuzzleBlastSize).
void aiBlastAdd(Ctx& c, void (*orig)(Ctx&)) {
    if (rt::hardpoints::muzzleCatching()) return;  // (a swapped gun's shot: no laser blast)
    if (s_playerShot && c.r[4] == s_playerShot) {  // (yours: your playercraft file's MuzzleBlastLook / MuzzleBlastSize)
        s_playerShot = 0;
        int look = -2;
        double size = 1.0;
        {
            std::lock_guard<std::mutex> lock(s_mu);
            if (const std::string id = playerCraftId(); !id.empty()) {
                if (const json* l = layered(id, "MuzzleBlastLook", nullptr)) look = blastLookOf(*l);
                double d;
                if (numberOf(layered(id, "MuzzleBlastSize", nullptr), &d) && d >= 0) size = std::min(d, 20.0);
            }
        }
        if (look == -1 || size <= 0) return;  // (no blast)
        if (look >= 0) c.r[3] = u32(look);
        if (size != 1.0) c.f[1] = c.ps1[1] = rsingle(c.f[1] * size);
        return orig(c);
    }
    if (s_blockedShot && c.r[4] == s_blockedShot) return void(s_blockedShot = 0);  // (a stopped shot: no flash)
    const ShotNote shot = s_shot;
    if (!shot.pos || c.r[4] != shot.pos) return orig(c);
    s_shot.pos = 0;
    int look = -2;
    double size = 1.0;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (const int i = aiLaserIndex(shot.entry); i >= 0) {
            const std::string id = aiLaserId(i);
            if (const json* l = layered(id, "MuzzleBlastLook", nullptr)) look = blastLookOf(*l);
            double d;
            if (numberOf(layered(id, "MuzzleBlastSize", nullptr), &d) && d >= 0) size = std::min(d, 20.0);
        }
        if (s_anyObj.load(std::memory_order_relaxed) && shot.handle)
            for (const auto& [obj, o] : s_objs)
                if (o.handle == shot.handle && objAlive(obj, o.vt)) {
                    if (o.hasBlastLook) look = o.blastLook;
                    else if (o.hasLook) look = blastOfLook(o.look);
                    if (o.hasBlastSize) size = o.blastSize;
                    break;
                }
    }
    if (look == -1 || size <= 0) return;  // (no blast)
    if (look >= 0) c.r[3] = u32(look);
    if (size != 1.0) c.f[1] = c.ps1[1] = rsingle(c.f[1] * size);
    orig(c);
}

// HomingMissileLaunch 7FC71584 (hle, API 2.0 phase 2 G11, 2026-12-11; was AiHomingMissileFire?): every homing missile
// (OBJtieFighter::FireMissile? 7FCF7DB8, and the player's A-wing / Falcon secondary 7FC3A348). Matrix r3, damage r4
// (s32), owner handle r5, params r6 {+0 kind 0x3B, +4/+8 target handles, +0xC homing turn rate, +0x10..+0x20 the
// missile table's +0xC..+0x1C}, speed f1. The shooter's MissileSpeed / MissileDamage / MissileTurnRate (stats.set_object)
// replace its table values (AiMissileEntry 7FC6908C) for its own missiles; "weapon_fire" gets weapon = "missile".
void homingMissileLaunch(Ctx& c, void (*orig)(Ctx&)) {
    if (rt::hardpoints::muzzleCatch(c.r[3])) return void(c.r[3] = 0);  // (a swapped gun's own missile)
    const u32 owner = c.r[5];
    if (rt::lua::player::weaponsOff(owner, rt::lua::player::kFireMissile)) return void(c.r[3] = 0);  // (world.set_weapons_on)
    const shipparts::SecondaryLaunch pod(owner, c.r[3]);  // (a custom ship's: from its next "_secondary")
    if (s_anyObj.load(std::memory_order_relaxed) && owner && owner != 0xFFFFFFFFu) {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& [obj, o] : s_objs)
            if (o.handle == owner && objAlive(obj, o.vt)) {
                if (o.hasMslSpeed) c.f[1] = c.ps1[1] = rsingle(o.mslSpeed);
                if (o.hasMslDamage) c.r[4] = u32(s32(std::lround(o.mslDamage)));
                if (o.hasMslTurn && guestPtr(c.r[6])) wr32(c.r[6] + 0xC, f2w(o.mslTurn));
                break;
            }
    }
    const u32 craft = playerCraftNow();
    rt::lua::player::noteFire(owner, c.r[3], craft && pk32(craft + 0x14) == owner, rt::lua::player::kFireMissile);
    orig(c);
}

// BombDrop 7FC73664 for an AI shooter (hardpoints.cpp hle_BombDrop, before the game's code; API 2.0 phase 2, 2026-12-11):
// OBJtieBomber::FireBombs? 7FCF7E7C passes matrix r3, r4 0, damage r5 100, owner handle r6, r7 1, r8 0, fuse? f1,
// speed f2, blast radius f3. The shooter's BombSpeed / BombDamage / BombRadius replace them; "weapon_fire" weapon "bomb".
bool aiBombDrop(Ctx& c) {
    const u32 owner = c.r[6];
    if (rt::lua::player::weaponsOff(owner, rt::lua::player::kFireBomb)) return false;  // (world.set_weapons_on)
    if (s_anyObj.load(std::memory_order_relaxed) && owner && owner != 0xFFFFFFFFu) {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& [obj, o] : s_objs)
            if (o.handle == owner && objAlive(obj, o.vt)) {
                if (o.hasBombDamage) c.r[5] = u32(s32(std::lround(o.bombDamage)));
                if (o.hasBombSpeed) c.f[2] = c.ps1[2] = rsingle(o.bombSpeed);
                if (o.hasBombRadius) c.f[3] = c.ps1[3] = rsingle(o.bombRadius);
                break;
            }
    }
    rt::lua::player::noteFire(owner, c.r[3], false, rt::lua::player::kFireBomb);
    return true;
}

int deathStyle(u32 obj) {
    if (!guestPtr(obj)) return 0;
    std::lock_guard<std::mutex> lock(s_mu);
    const auto it = s_objs.find(obj);
    return it != s_objs.end() && it->second.vt == pk32(obj + 0x80) && it->second.handle == pk32(obj + 0x14) ? it->second.death : 0;  // (dying: no alive check)
}

// An ion hit just stunned it (object_track.cpp hle_ObjectDamage): the game set its stun timer and refilled the meter
// from its level record; its own IonStunTime / IonPoints (stats.set_object) win
void ionStunned(u32 obj) {
    if (!guestPtr(obj)) return;  // (a stun is rare: no fast path)
    std::lock_guard<std::mutex> lock(s_mu);
    const auto it = s_objs.find(obj);
    if (it == s_objs.end() || it->second.vt != pk32(obj + 0x80) || it->second.handle != pk32(obj + 0x14)) return;
    const ObjOver& ov = it->second;
    if (ov.hasIonPoints) wr32(obj + 0x100, u32(ov.ionPoints));
    if (ov.hasIonStun) {
        const float t = ov.ionStun < 0 ? 1e8f : float(ov.ionStun);
        wr32(obj + 0x104, std::bit_cast<u32>(t));
    }
}

bool isCapital(u32 obj) {
    if (!guestPtr(obj)) return false;
    const u32 c = objClassOf(obj);
    return c == 40 || (c >= 100 && c <= 106);
}

void notePlayerShot(u32 mtx) { s_playerShot = guestPtr(mtx) ? mtx + 0x24 : 0; }

// LaserChargeUpdate 7FC39198 (hle, API 2.0 phase 2, 2026-12-11; was LaserUpdate?): every player craft's laser block,
// once a frame from its FireLasers (block r3 = craft + 0xC50 X-wing, 0x9F0 Y-wing / NSF / cloud car / T-16, 0x9F8 A-wing
// / Falcon, 0x9FC B-wing, 0x764 snowspeeder, 0x7CC TIE / Vader, 0xA44 Rudi, 0xAF4 shuttle, 0xCE0 Slave I; pad r4 =
// craft +0x380; dt f1). Block: +0x00 craft, +0x04 fire cooldown (s), +0x08 cooldown after a tap, +0x0C hold-repeat
// timer, +0x10 hold-repeat interval (first one x1.2), +0x14 charge 0..1 (the power bar: +0.5 a second while fire is up
// and the cooldown is over; a tap at >= 1 fires mode 3 = full power, then 0), +0x18 charged hum sound (-1 none; starts
// once the charge passes 0.01), +0x1C held (repeating), +0x1D guns off (S-foils closed). Returns the fire mode for
// WeaponFire: 0 none, 1 tap, 2 held repeat, 3 full-power tap (also stored at mission stats 0x7FDF04F0 +0x6C). The
// X-wing's WeaponFire passes its blast range 8 for modes 1/2 and 50 for 3/0: why only full-power shots show a blast
// from the chase camera. LaserChargeRate (your playercraft file / stats.set) scales the charge's climb.
u32 s_laserBlock = 0;
// lasers that overheat (HeatTime / CoolTime, 2026-12-22): the heat goes up by the time between two shots with each one
// and down while the trigger is up; at 1 they are off until it is back at 0, the trigger held or not
struct LaserHeat {
    u32 craft = 0, handle = 0;
    double heat = 0;
    bool cooling = false;
};
LaserHeat s_heat;
void laserHeatUpdate(Ctx& c, void (*orig)(Ctx&), u32 block, u32 craft, const CraftExtras& x) {
    const double dt = std::isfinite(c.f[1]) ? std::clamp(c.f[1], 0.0, 0.1) : 0.0;
    const u32 handle = pk32(craft + 0x14);
    if (s_heat.craft != craft || s_heat.handle != handle) s_heat = {craft, handle};  // (a new craft starts cool)
    LaserHeat& h = s_heat;
    wrf(block + 0x14, -1.f);  // (the game's charge stays under what starts its hum or makes a full-power shot)
    orig(c);
    const bool held = (pk8(block + 0x1C)) != 0;
    if (cheats::noOverheat()) h.heat = 0, h.cooling = false;
    else if (h.cooling) {
        if ((h.heat -= dt / x.coolTime) <= 0) h.heat = 0, h.cooling = false;
    } else if (c.r[3] != 0) {
        const float gap = pkf(block + (c.r[3] == 2 ? 0x10 : 0x08));
        h.heat += (std::isfinite(gap) && gap > 0 ? double(gap) : dt) / x.heatTime;
        if (h.heat >= 1) h.heat = 1, h.cooling = true;  // (this shot is the last)
        shipparts::gunHeat(handle, h.heat, h.cooling);
        wrf(block + 0x14, float(1.0 - h.heat));
        return;
    } else if (!held) {
        h.heat = std::max(0.0, h.heat - dt / x.coolTime);
    }
    if (h.cooling) c.r[3] = 0, wr32(gaddr::kStats + 0x6C, 0);
    shipparts::gunHeat(handle, h.heat, h.cooling);
    wrf(block + 0x14, float(1.0 - h.heat));
}
void laserChargeUpdate(Ctx& c, void (*orig)(Ctx&)) {
    const u32 block = c.r[3];
    if (const u32 craft = guestPtr(block) ? pk32(block) : 0; craft && craft == playerCraftNow())
        if (const CraftExtras x = craftExtras(craft); x.heatTime > 0) {
            s_laserBlock = block;
            return laserHeatUpdate(c, orig, block, craft, x);
        }
    const float before = guestPtr(block) ? pkf(block + 0x14) : 0.f;
    orig(c);
    if (!guestPtr(block)) return;
    const u32 craft = pk32(block);
    if (craft != playerCraftNow()) return;
    s_laserBlock = block;
    const float after = pkf(block + 0x14);
    if (!(after > before) || !std::isfinite(after)) return;  // (only its climb: a shot drops it to 0)
    double rate = 1.0;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (const std::string id = playerCraftId(); !id.empty())
            if (double d; numberOf(layered(id, "LaserChargeRate", nullptr), &d) && d >= 0) rate = std::min(d, 100.0);
    }
    if (rate == 1.0) return;
    wr32(block + 0x14, f2w(std::min(1.0, double(before) + double(after - before) * rate)));
}
u32 playerLaserBlock() {
    const u32 b = s_laserBlock;
    return guestPtr(b) && pk32(b) == playerCraftNow() && b ? b : 0;
}

// PLAYERcraftSnowspeeder::BoostUpdate 7FC60120 (hle, 2026-12-22; craft r3), every frame: +0x484, which scales the
// craft's least, cruise and top speed (cfg +0xC / +0x14 / +0x10), is 1 -> 1.5 over 1.5 s from the press (timer +0xE48),
// 1.5 until 3 s, 1 again at 4.5 s; 0.25 with the tow cable out. A BoostMultiplier other than 1.5 stretches that curve.
// The throttle only gains 17.5 units / s a second (cfg +0x20 / +0x24), so the speed asked for (+0x6CC) goes up and down
// with the multiplier here; the speed itself (+0xC0) follows it (cfg +0x1C a frame).
void boostUpdate(Ctx& c, void (*orig)(Ctx&)) {
    constexpr double kGameTop = 1.5;
    const u32 craft = c.r[3];
    const double before = guestPtr(craft) ? double(pkf(craft + 0x484)) : 0.0;
    orig(c);
    if (!guestPtr(craft) || craft != playerCraftNow()) return;
    const double top = craftExtras(craft).boost, game = pkf(craft + 0x484);
    if (!(top > 0) || top == kGameTop || !(game >= 1)) return;
    const double now = 1.0 + (game - 1.0) * (top - 1.0) / (kGameTop - 1.0);
    wrf(craft + 0x484, float(now));
    if (const double asked = pkf(craft + 0x6CC); before >= 1 && before <= 10 && now != before && std::isfinite(asked))
        wrf(craft + 0x6CC, float(asked * now / before));
}

// LaserImageCreate 7FC6F694 (hle, API 2.0 phase 2 G9, 2026-12-11): your guns' muzzle flash (WPNLaserImage, 0x10C, as
// AiLaserNozzleCreate's; parent handle r3 = your craft's, or the cockpit model's in cockpit view; node r4; look r5 =
// bolt texture table 0x7FDC89E8, PLAYERcraft::FireLasers passes 0; f1 size -> LaserImageSetup?, f2 forward offset,
// f3 drift -> +0xFC; life +0xF8 = 0.15 s const). Your playercraft file's MuzzleFlashLook ("none" / -1: no flash, 0-4 or
// a look name) / MuzzleFlashSize (times the gun's own) / MuzzleFlashTime (seconds), its stats.set layer included
// (stats.set_object on your craft sets that layer).
void playerImageCreate(Ctx& c, void (*orig)(Ctx&)) {
    int look = -2;
    double size = -1, time = -1;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (const std::string id = playerCraftId(); !id.empty()) {
            if (const json* l = layered(id, "MuzzleFlashLook", nullptr)) {
                std::vector<u32> none;
                if (l->is_string() && l->get<std::string>() == "none") look = -1;
                else if (double d; numberOf(l, &d) && d == -1) look = -1;
                else if (const int v = lookOf(*l, none); v >= 0 && v <= 4) look = v;
            }
            double d;
            if (numberOf(layered(id, "MuzzleFlashSize", nullptr), &d) && d >= 0) size = std::min(d, 20.0);
            if (numberOf(layered(id, "MuzzleFlashTime", nullptr), &d) && d > 0) time = std::min(d, 5.0);
        }
    }
    if (look == -1 || size == 0) {
        c.r[3] = 0;  // (no flash: the callers don't use the result)
        return;
    }
    if (look >= 0) c.r[5] = u32(look);
    if (size > 0) c.f[1] = c.ps1[1] = rsingle(c.f[1] * size);
    const Ctx args = c;
    const auto flash = [&] {
        c = args;
        orig(c);
        const u32 n = c.r[3];
        if (guestPtr(n) && time > 0) wr32(n + 0xF8, f2w(time));
        return n;
    };
    // LaserMuzzles: a flash at each "_muzzle" the shot leaves from (the bolts come after: hardpoints::muzzlesFor). Not in
    // the cockpit view: its parent is the cockpit model there
    if (const u32 craft = playerCraftNow(); craft && c.r[3] == pk32(craft + 0x14))
        if (const std::vector<int> at = hardpoints::muzzlesFor(craft, false); !at.empty()) {
            for (const int i : at) rt::skins::flashAt(craft, flash(), i);
            return;
        }
    flash();
}

// ---- hooks (hooks.txt; the game's bodies are f_<addr>_orig) ------------------------------------------
// PlayerConfigInitAll 7FC2F528 (LevelInitSystems?, every level load): every PLAYERconfigEntry is built. The session's
// first one seeds the files; then the layers are read again (files can be edited between missions) and applied.
void hleConfigInit(Ctx& c) {
    gfn::PlayerConfigInitAll_orig(c);
    std::lock_guard<std::mutex> lock(s_mu);
    if (!s_seeded && configsReady()) {
        s_seeded = true;
        seedLocked();
    }
    loadLayersLocked();
    if (s_seeded && seedVariantsLocked()) loadLayersLocked();
    applyLocked();
    s_objs.clear();  // (one object's stats last for its mission)
    s_objColours.clear();
    s_anyObj = false;
}

// ObjectBaseInit 7FCDC8CC (obj r3, record r5): health +0xE4 from the level record. A class file's Health is the
// fallback: used in custom levels (and their spawns), or in every level with HealthOverrideLevels. The AI wingmen
// set 100 after this (WingmanRegister): wingmanRegistered gives them the file's Health again by the same rules.
namespace {
void fileHealth(u32 obj, u32 record) {
    if (!guestPtr(obj)) return;
    const u32 cls = record ? pk16(record) : 0;  // (the class id: u16 record+0)
    if (cls == 0 || cls > 255) return;
    const AiFast a = s_ai[cls];
    if (a.health < 0) return;
    if (!a.override && record && level::currentId().empty() && !level::loading()) return;
    s32 hp = a.health;
    if (a.random > 0) hp += s32(s_rng() % u32(a.random + 1));
    wr32(obj + 0xE4, u32(std::max<s32>(1, hp)));
    static std::array<bool, 256> logged{};  // (once per class a session: the log shows the files reach the game)
    if (!logged[cls]) logged[cls] = true, logf("objects", "class %u spawned with the file's Health %d", cls, hp);
}
}  // namespace
void hleObjectBaseInit(Ctx& c) {
    const u32 obj = c.r[3], record = c.r[5];
    gfn::ObjectBaseInit_orig(c);
    fileHealth(obj, record);
    cheats::objectInit(obj, record);  // (enemy_health, enemy_spawns: Rogue Elites)
    lua::player::noteBaseHealth(obj);  // (world.get_max_health, lua_player.cpp)
}

// API 2.0 G13. A wingman's mover (obj+0x114 -> +4, vtable +0x74 = 0x7FDCD804, made by WingmanRegister) keeps the
// wingman's full health at +0x110: WingmenUpdate? 7FCE88C8 calls it damaged below 1/2 and badly below 1/4.
u32 wingmanMover(u32 obj) {
    if (!guestPtr(obj)) return 0;
    const u32 block = pk32(obj + 0x114);
    if (!guestPtr(block)) return 0;
    const u32 m = pk32(block + 4);
    return guestPtr(m) && pk32(m + 0x74) == GA(0x7FDCD804u) ? m : 0;
}
s32 wingmanMaxHealth(u32 obj) {
    const u32 m = wingmanMover(obj);
    return m ? s32(pk32(m + 0x110)) : 0;
}
void setWingmanMaxHealth(u32 obj, s32 hp) {
    if (const u32 m = wingmanMover(obj); m && hp > 0) wr32(m + 0x110, u32(hp));
}
// WingmanRegister 7FCE83E8 (wingmen_ext.cpp hle, after the game's): health +0xE4 = 100 and its mover +0x110 = the same
void wingmanRegistered(u32 obj) {
    if (!guestPtr(obj)) return;
    const u32 record = pk32(obj + 0xEC);
    fileHealth(obj, guestPtr(record) ? record : 0);
    setWingmanMaxHealth(obj, s32(pk32(obj + 0xE4)));
    lua::player::noteBaseHealth(obj);
}
// An AT-AT down: the game sets its health to 200 (AtatFall 7FD11A80 after the tow cable, OBJatatCreate 7FD99030
// for one placed fallen, record +0x3C bit 0x80000). The class file's FallenHealth replaces it.
void atatFallen(u32 obj) {
    if (!guestPtr(obj) || s32(pk32(obj + 0xE4)) != 200) return;  // (AtatFall's other branch leaves health alone)
    const u32 record = pk32(obj + 0xEC);
    const u32 cls = guestPtr(record) ? pk16(record) : 0;
    if (cls == 0 || cls > 255 || s_ai[cls].fallen < 1) return;
    wr32(obj + 0xE4, u32(s_ai[cls].fallen));
    lua::player::noteBaseHealth(obj);
}

AtatRules atatRules() { return s_ai[kAtatClass].atat; }
int atatStyleOf(const std::string& name) {
    if (name == "up") return 0;
    if (name == "collapse") return 1;
    if (name == "side") return 2;
    return -1;  // ("random" and anything else: the game's own pick)
}

// ---- Lua -------------------------------------------------------------------------------------------
namespace {
sol::object toLua(const json& j, sol::state_view l) {
    switch (j.type()) {
        case json::value_t::null: return sol::make_object(l.lua_state(), sol::lua_nil);
        case json::value_t::boolean: return sol::make_object(l.lua_state(), j.get<bool>());
        case json::value_t::number_integer:
        case json::value_t::number_unsigned: return sol::make_object(l.lua_state(), j.get<long long>());
        case json::value_t::number_float: return sol::make_object(l.lua_state(), j.get<double>());
        case json::value_t::string: return sol::make_object(l.lua_state(), j.get<std::string>());
        case json::value_t::array: {
            sol::table t = l.create_table();
            for (size_t i = 0; i < j.size(); i++) t[i + 1] = toLua(j[i], l);
            return t;
        }
        case json::value_t::object: {
            sol::table t = l.create_table();
            for (auto it = j.begin(); it != j.end(); ++it)
                if (it.key().empty() || it.key()[0] != '_') t[it.key()] = toLua(it.value(), l);
            return t;
        }
        default: return sol::make_object(l.lua_state(), sol::lua_nil);
    }
}

json fromLua(const sol::object& o) {
    switch (o.get_type()) {
        case sol::type::boolean: return o.as<bool>();
        case sol::type::number: {
            const double d = o.as<double>();
            if (std::floor(d) == d && std::fabs(d) < 1e15) return (long long)d;
            return d;
        }
        case sol::type::string: return o.as<std::string>();
        default: return nullptr;
    }
}

sol::object pickOne(const json& j, const sol::optional<std::string>& field, sol::state_view l) {
    if (j.is_null()) return sol::make_object(l.lua_state(), sol::lua_nil);
    if (!field) return toLua(j, l);
    const auto f = j.find(*field);
    return f == j.end() ? sol::make_object(l.lua_state(), sol::lua_nil) : toLua(*f, l);
}
json mapGet(const std::map<std::string, json>& m, const std::string& id) {
    const auto it = m.find(id);
    return it == m.end() ? json() : it->second;
}
bool known(const std::string& id) {
    return s_original.count(id) || s_default.count(id) || s_mods.count(id) || s_level.count(id);
}

// ---- one object's stats for Lua (the panel's rows) ----
// A row: key, label, kind ("number" / "choice"), value, default, step, min, max, choices, main (the object_stats mod's
// short list), unit, note. The rows come from here so the panel (leveleditor\_lib\stats_panel.lua) needs no list of
// its own and grows as fields get decoded.
struct Row {
    std::string key, label, kind = "number", unit, note;
    std::string group;  // (2026-12-19) the EDIT STATS tab it goes on: MAIN / GUNS / LASER, a craft's SPEED / HANDLING / ...
    double value = 0, def = 0, step = 1, min = 0, max = 1e6;
    std::string svalue, sdef;
    std::vector<std::string> choices;
    std::vector<std::string> labels;  // (optional) what the panel shows for each choice
    bool main = false;
};
// "WeaponSecondaryAmmo" -> "WEAPON_SECONDARY_AMMO" (its text key ENG_STAT_<that>: a translation can name it)
std::string snakeOf(const std::string& key) {
    std::string r;
    for (size_t i = 0; i < key.size(); i++) {
        const char ch = key[i];
        if (i && std::isupper(static_cast<unsigned char>(ch)) && !std::isupper(static_cast<unsigned char>(key[i - 1]))) r += '_';
        r += char(std::toupper(static_cast<unsigned char>(ch)));
    }
    return r;
}
std::string labelOf(const std::string& key) {  // "WeaponSecondaryAmmo" -> "WEAPON SECONDARY AMMO"
    std::string r;
    for (size_t i = 0; i < key.size(); i++) {
        const char ch = key[i];
        if (i && std::isupper(static_cast<unsigned char>(ch)) && !std::isupper(static_cast<unsigned char>(key[i - 1]))) r += ' ';
        r += char(std::toupper(static_cast<unsigned char>(ch)));
    }
    return r;
}
// (caller holds s_mu)
std::vector<Row> aiRowsLocked(u32 obj, u32 cls) {
    ObjOver& o = objEntryLocked(obj);
    std::vector<Row> rows;
    Row h;
    h.key = "Health", h.label = ::rt::lang::text("ENG_STAT_HEALTH"), h.value = double(s32(pk32(obj + 0xE4))), h.def = double(o.startHealth);
    h.step = 10, h.min = 1, h.max = 1000000, h.main = true;
    rows.push_back(h);
    // (a side just asked for shows at once: the panel redraws before world.set_team changes it next frame, so a second
    //  click went imperial -> neutral again and never reached rebel, 2026-12-05)
    const u32 team = o.askedTeam >= 1 && o.askedTeam <= 3 ? o.askedTeam : pk32(obj + 0x08);
    if (team >= 1 && team <= 3) {
        Row t;
        t.key = "Team", t.label = ::rt::lang::text("ENG_STAT_SIDE"), t.kind = "choice", t.main = true;
        t.choices = {"rebel", "imperial", "neutral"};
        t.svalue = kTeamNames[team], t.sdef = o.startTeam >= 1 && o.startTeam <= 3 ? kTeamNames[o.startTeam] : t.svalue;
        rows.push_back(t);
    }
    if (isGroundClass(cls)) {  // (spline_path.cpp: how fast it walks a path; 2026-12-05)
        Row w;
        w.key = "WalkSpeed", w.label = ::rt::lang::text("ENG_STAT_WALK_SPEED"), w.unit = ::rt::lang::text("ENG_UNIT_PER_SECOND");
        w.def = defaultWalkSpeed(obj);
        w.value = o.hasWalk ? o.walk : w.def;
        w.step = 1, w.min = 1, w.max = 200, w.main = true;
        w.note = ::rt::lang::text("ENG_STAT_WALK_SPEED_NOTE");
        rows.push_back(w);
    }
    {  // (its 3D sounds: engines, guns, explosions; sound_limit.cpp. 2026-12-08: "the ties are much louder")
        Row v;
        v.key = "Volume", v.label = ::rt::lang::text("ENG_STAT_VOLUME"), v.unit = "%";
        v.def = 100;
        v.value = o.hasVolume ? o.volume : v.def;
        v.step = 10, v.min = 0, v.max = 200, v.main = true;
        v.note = ::rt::lang::text("ENG_STAT_VOLUME_NOTE");
        rows.push_back(v);
    }
    {  // (its blip on the player's radar: battles far off that aren't the player's)
        Row n;
        n.key = "HideFromRadar", n.label = ::rt::lang::text("ENG_STAT_HIDE_FROM_RADAR"), n.kind = "choice", n.main = true;
        n.choices = {"off", "on"};
        n.svalue = o.noRadar ? "on" : "off", n.sdef = "off";
        n.note = ::rt::lang::text("ENG_STAT_HIDE_FROM_RADAR_NOTE");
        rows.push_back(n);
    }
    {  // (API 2.0 G12: how it dies)
        Row d;
        d.key = "DeathStyle", d.label = ::rt::lang::text("ENG_STAT_DEATH"), d.kind = "choice";
        d.choices = {kDeathNames[0], kDeathNames[1], kDeathNames[2]};
        d.svalue = kDeathNames[o.death >= 0 && o.death <= 2 ? o.death : 0], d.sdef = kDeathNames[0];
        d.note = ::rt::lang::text("ENG_STAT_DEATH_NOTE");
        rows.push_back(d);
    }
    if (const auto gl = gunsOf(obj); !gl.empty()) {  // (API 2.5: its AI guns, as its first gun has them)
        const u32 g = gl.front().first, owner = gl.front().second;
        const auto orig = o.gunOrig.find(g);
        static const char* const kLabels[kGunStatN] = {"ENG_STAT_GUN_RANGE", "ENG_STAT_AIM_CONE", "ENG_STAT_BURST",
                                                       "ENG_STAT_SHOT_GAP", "ENG_STAT_BURST_GAP", "ENG_STAT_RANDOM_WAIT",
                                                       "ENG_STAT_AMMO", "ENG_STAT_AIM_ASSIST", "ENG_STAT_LEAD"};
        static const char* const kUnits[kGunStatN] = {"", "ENG_UNIT_DEGREES", "ENG_UNIT_SHOTS", "ENG_UNIT_SECONDS", "ENG_UNIT_SECONDS",
                                                      "ENG_UNIT_TIMES", "", "ENG_UNIT_DEGREES", "ENG_UNIT_PER_SECOND"};
        static const double kStep[kGunStatN] = {50, 5, 1, 0.05, 0.25, 0.1, 10, 1, 50};
        static const double kMin[kGunStatN] = {0, 0, 1, 0, 0, 0, -1, 0, 0};
        static const double kMax[kGunStatN] = {100000, 180, 255, 60, 60, 10, 32767, 180, 100000};
        static const char* const kNotes[kGunStatN] = {"ENG_STAT_GUN_RANGE_NOTE", "ENG_STAT_AIM_CONE_NOTE", "ENG_STAT_BURST_NOTE",
                                                      "ENG_STAT_SHOT_GAP_NOTE", "ENG_STAT_BURST_GAP_NOTE", "ENG_STAT_RANDOM_WAIT_NOTE",
                                                      "ENG_STAT_AMMO_NOTE", "ENG_STAT_AIM_ASSIST_NOTE", "ENG_STAT_LEAD_NOTE"};
        for (int k = 0; k < kGunStatN; k++) {
            if (k == kGunLead && !rt::turret::isTurret(owner)) continue;
            Row r;
            r.key = kGunStatKeys[k], r.label = ::rt::lang::text(kLabels[k]), r.unit = *kUnits[k] ? ::rt::lang::text(kUnits[k]) : std::string(), r.note = ::rt::lang::text(kNotes[k]);
            r.value = gunStat(g, owner, k);
            r.def = orig != o.gunOrig.end() ? orig->second[size_t(k)] : r.value;
            r.step = kStep[k], r.min = kMin[k], r.max = kMax[k];
            rows.push_back(r);
        }
    }
    const int laser = cls ? aiLaserOf(int(cls)) : -1;
    if (!gunsOf(obj).empty()) {  // (its guns' weapon file: a turret that fires missiles, ion, torpedoes, bombs)
        Row w;
        w.key = "Weapon", w.label = ::rt::lang::text("ENG_STAT_WEAPON"), w.kind = "choice", w.main = true;
        weaponChoicesLocked(w.choices, w.labels, laser >= 0 ? aiLaserId(laser) : std::string());
        w.svalue = o.weapon.empty() ? "own" : o.weapon, w.sdef = "own";
        w.note = laser >= 0 ? ::rt::lang::text("ENG_STAT_WEAPON_NOTE_LASER", {aiLaserId(laser)}) : ::rt::lang::text("ENG_STAT_WEAPON_NOTE");
        rows.push_back(w);
    }
    const bool guns = laser >= 0 || (cls && aiKind(int(cls)).cls && std::string(aiKind(int(cls)).cls) == "gunturret");
    if (guns) {
        Row r;
        r.key = "WeaponROFScale", r.label = ::rt::lang::text("ENG_STAT_FIRE_RATE"), r.unit = ::rt::lang::text("ENG_UNIT_TIMES");
        r.def = cls ? s_ai[cls].rofScale : 1.0;
        r.value = o.hasRof ? o.rof : r.def;
        r.step = 0.25, r.min = 0.05, r.max = 50, r.main = true;
        r.note = ::rt::lang::text("ENG_STAT_FIRE_RATE_SCALE_NOTE");
        rows.push_back(r);
        Row lk;  // (MAKE NEW GUN: any colour)
        lk.key = "LaserLook", lk.label = ::rt::lang::text("ENG_STAT_BOLT_LOOK"), lk.kind = "choice";
        lk.choices = {"game", "green", "red", "ion", "pink", "pink_large", "blue", "white", "yellow", "orange", "purple", "cyan"};
        lk.sdef = "game", lk.svalue = "game";
        if (o.hasLook && !o.lookRgb && o.look <= 4) lk.svalue = lk.choices[o.look + 1];
        if (o.hasLook && o.lookRgb) {
            static const std::pair<const char*, u32> kNamed[] = {{"blue", 0x3070FF}, {"white", 0xFFFFFF}, {"yellow", 0xFFE030},
                                                                 {"orange", 0xFF8020}, {"purple", 0xA040FF}, {"cyan", 0x30FFFF}};
            char hex[16];
            std::snprintf(hex, sizeof hex, "#%06X", o.lookRgb & 0xFFFFFFu);
            lk.svalue = hex;
            for (const auto& [n, c] : kNamed)
                if ((o.lookRgb & 0xFFFFFFu) == c) lk.svalue = n;
        }
        lk.note = ::rt::lang::text("ENG_STAT_BOLT_LOOK_NOTE");
        rows.push_back(lk);
    }
    if (laser >= 0) {
        const u32 e = aiLaserEntry(laser);
        static const char* const kLabels[kLaserN] = {"ENG_STAT_LASER_WIDTH", "ENG_STAT_LASER_LENGTH", "ENG_STAT_LASER_SPEED",
                                                     "ENG_STAT_LASER_DAMAGE"};
        static const double kStep[kLaserN] = {0.1, 5, 50, 1}, kMax[kLaserN] = {50, 2000, 20000, 100000};
        // damage first (the main one), then the looks
        for (int i : {3, 2, 1, 0}) {
            const Field& f = kAiLaserFields[i];
            Row r;
            r.key = f.key, r.label = ::rt::lang::text(kLabels[i]);
            r.def = f.type == T::S32 ? double(s32(pk32(e + f.off))) : double(nice(pkf(e + f.off)));
            r.value = o.hasLaser[i] ? o.laser[i] : r.def;
            r.step = kStep[i], r.min = 0, r.max = kMax[i], r.main = i == 3;
            if (i == 3) r.note = ::rt::lang::text("ENG_STAT_LASER_DAMAGE_NOTE", {aiLaserId(laser)});
            rows.push_back(r);
        }
    }
    // the EDIT STATS tabs (2026-12-19, dark UI plan W4): MAIN (health, side, walk, volume, death), GUNS (its guns' aim
    // and timing), LASER (what they fire: weapon, fire rate, bolt look, the laser's numbers)
    for (Row& r : rows) {
        const std::string& k = r.key;
        if (k == "Weapon" || k == "WeaponROFScale" || k == "LaserLook" || k.rfind("Laser", 0) == 0) r.group = ::rt::lang::text("ENG_STAT_TAB_LASER");
        else if (k == "Health" || k == "Team" || k == "WalkSpeed" || k == "Volume" || k == "HideFromRadar" || k == "DeathStyle") r.group = ::rt::lang::text("ENG_STAT_TAB_MAIN");
        else r.group = ::rt::lang::text("ENG_STAT_TAB_GUNS");
    }
    return rows;
}
// (caller holds s_mu) the player's craft: health now, then every number of its config (stats.set layer)
std::vector<Row> craftRowsLocked(u32 craft) {
    std::vector<Row> rows;
    const int ci = int(pk32(craft + 0x368));
    const std::string id = fileOf(ci);
    const u32 cfg = pk32(craft + 0x37C);
    Row h;
    h.key = "Health", h.label = ::rt::lang::text("ENG_STAT_HEALTH"), h.value = nice(pkf(craft + 0x6F4)), h.def = guestPtr(cfg) ? nice(pkf(cfg + 0xF4)) : 0;
    h.step = 10, h.min = 1, h.max = 1000000, h.main = true, h.note = ::rt::lang::text("ENG_STAT_HEALTH_NOW_NOTE");
    h.group = ::rt::lang::text("ENG_STAT_TAB_SPEED");
    rows.push_back(h);
    const json now = effective(id);
    // (the EDIT STATS tabs: kCraftGroups' order)
    static const char* const kGroupNames[] = {"ENG_STAT_TAB_SPEED", "ENG_STAT_TAB_HANDLING", "ENG_STAT_TAB_WEAPONS",
                                              "ENG_STAT_TAB_SECONDARY", "ENG_STAT_TAB_ALTITUDE"};
    size_t gi = 0;
    // the value without stats.set (files, mods, level; weapon fields from its weapon files)
    auto below = [&](const char* key) -> const json* { return layered(id, key, nullptr, false); };
    for (const FieldGroup& g : kCraftGroups) {
        const std::string groupName = ::rt::lang::text(gi < sizeof(kGroupNames) / sizeof(kGroupNames[0]) ? kGroupNames[gi] : "ENG_STAT_TAB_MORE");
        gi++;
        for (size_t k = 0; k < g.n; k++) {
            const Field& f = g.f[k];
            const std::string key = std::string(f.key) == "Health" ? "MaxHealth" : f.key;
            const std::string src = std::string(f.key);
            Row r;
            r.key = key;
            r.group = groupName;
            r.label = key == "MaxHealth" ? ::rt::lang::text("ENG_STAT_FULL_HEALTH") : key == "MaxSpeed" ? ::rt::lang::text("ENG_STAT_TOP_SPEED")
                    : key == "WeaponROF" ? ::rt::lang::text("ENG_STAT_FIRE_RATE") : key == "WeaponPower" ? ::rt::lang::text("ENG_STAT_LASER_DAMAGE")
                    : ::rt::lang::textOr("ENG_STAT_" + snakeOf(key), labelOf(key));
            r.main = key == "MaxSpeed" || key == "WeaponROF" || key == "WeaponPower";
            const auto v = now.find(src);
            double d = 0, dd = 0;
            if (f.type == T::U8Bool) {
                r.kind = "choice", r.choices = {"on", "off"};
                r.svalue = v != now.end() && numberOf(&*v, &d) && d != 0 ? "on" : "off";
                const json* b = below(f.key);
                r.sdef = b && numberOf(b, &dd) && dd != 0 ? "on" : "off";
            } else {
                if (v != now.end()) numberOf(&*v, &d);
                const json* b = below(f.key);
                if (!b || !numberOf(b, &dd)) dd = d;
                r.value = d, r.def = dd;
                const bool isInt = f.type == T::S32;
                r.step = isInt ? 1 : f.type == T::Rof ? 1 : std::max(0.1, std::pow(10.0, std::floor(std::log10(std::max(1.0, std::fabs(dd))))) / 10.0);
                r.min = 0, r.max = 1000000;
                if (f.type == T::Rof) r.unit = ::rt::lang::text("ENG_UNIT_PER_SECOND"), r.note = ::rt::lang::text("ENG_STAT_ROF_NOTE");
                if (key == "MaxHealth") r.note = ::rt::lang::text("ENG_STAT_NEXT_CRAFT_NOTE");
            }
            rows.push_back(r);
        }
    }
    return rows;
}
sol::table rowsToLua(const std::vector<Row>& rows, sol::state_view l) {
    sol::table t = l.create_table();
    int n = 1;
    for (const Row& r : rows) {
        sol::table e = l.create_table();
        e["key"] = r.key, e["label"] = r.label, e["kind"] = r.kind, e["main"] = r.main;
        if (!r.unit.empty()) e["unit"] = r.unit;
        if (!r.note.empty()) e["note"] = r.note;
        if (!r.group.empty()) e["group"] = r.group;
        if (r.kind == "choice") {
            e["value"] = r.svalue, e["default"] = r.sdef;
            sol::table c = l.create_table();
            for (size_t i = 0; i < r.choices.size(); i++) c[i + 1] = r.choices[i];
            e["choices"] = c;
            if (r.labels.size() == r.choices.size()) {
                sol::table lb = l.create_table();
                for (size_t i = 0; i < r.labels.size(); i++) lb[i + 1] = r.labels[i];
                e["labels"] = lb;
            }
            e["changed"] = r.svalue != r.sdef;
        } else {
            e["value"] = nice(r.value), e["default"] = nice(r.def), e["step"] = r.step, e["min"] = r.min, e["max"] = r.max;
            e["changed"] = std::fabs(r.value - r.def) > 1e-6 * std::max(1.0, std::fabs(r.def));
        }
        t[n++] = e;
    }
    return t;
}
// the game's values now for a player craft (cheats included), or null when the configs aren't built
json liveCraft(const std::string& id) {
    for (int i = 0; i < kCrafts; i++)
        if (id == kCraftInfo[i].id || id == s_fileFor[size_t(i)]) return configsReady() ? craftValues(i) : json();
    return json();
}
}  // namespace
}  // namespace rt::objects

namespace rt {
// (hooks.txt hle names)
void hle_PlayerConfigInitAll(Ctx& c) { objects::hleConfigInit(c); }
void hle_ObjectBaseInit(Ctx& c) { objects::hleObjectBaseInit(c); }
// AtatFall 7FD11A80 (obj r3) / OBJatatCreate 7FD99030 (obj r3, record r4): API 2.0 G13, FallenHealth
void hle_AtatFall(Ctx& c) {
    const u32 obj = c.r[3];
    gfn::AtatFall_orig(c);
    // the game sets 200 only for an AT-AT with a script id (and no cutscene flag); one without (spawned, scripts cut)
    // fell with the health it had standing (1 when StandingDamage brought it down: the next hit killed it). Every fall
    // ends at the fallen health: 200, or the class file's FallenHealth (atatFallen)
    if (guestPtr(obj) && pk8(obj + 0x3E5)) wr32(obj + 0xE4, 200);
    objects::atatFallen(obj);
    atat::fell(obj);  // ("atat_fell", lua_atat.cpp)
}
void hle_OBJatatCreate(Ctx& c) {
    const u32 obj = c.r[3], record = c.r[4];
    gfn::OBJatatCreate_orig(c);
    if (guestPtr(record) && (pk32(record + 0x3C) & 0x80000)) objects::atatFallen(obj);  // (placed fallen)
}
void hle_AiLaserNozzleCreate(Ctx& c) { objects::aiNozzleCreate(c, gfn::AiLaserNozzleCreate_orig); }
void hle_LaserBlastAdd(Ctx& c) { objects::aiBlastAdd(c, gfn::LaserBlastAdd_orig); }
void chain::muzzleFlash(Ctx& c) { objects::playerImageCreate(c, gfn::MuzzleFlash_orig); }
void hle_LaserChargeUpdate(Ctx& c) { objects::laserChargeUpdate(c, gfn::LaserChargeUpdate_orig); }
void hle_SnowspeederBoostUpdate(Ctx& c) { objects::boostUpdate(c, gfn::SnowspeederBoostUpdate_orig); }
void hle_HomingMissileLaunch(Ctx& c) { objects::homingMissileLaunch(c, gfn::HomingMissileLaunch_orig); }
}  // namespace rt

namespace rt::lua::objects {
namespace o = rt::objects;

void bind(sol::state& lua) {
    {
        std::lock_guard<std::mutex> lock(o::s_mu);
        o::s_lua.clear();  // (a reload starts the mods again: their stats.set calls come again)
        if (!o::s_loaded) o::loadLayersLocked();
        o::applyLocked();
    }
    sol::table t = lua.create_named_table("stats");  // ("objects" is the class id constants table)
    // stats.list() -> { "aicraft_tie_bomber", ..., "playercraft_xwing", ..., "ai_laser_00", "laser_xwing", ... }: every known id (sorted)
    t["list"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table r = l.create_table();
        std::lock_guard<std::mutex> lock(o::s_mu);
        std::map<std::string, bool> ids;
        for (const auto* m : {&o::s_original, &o::s_default, &o::s_mods, &o::s_level}) for (const auto& [id, j] : *m) ids[id] = true;
        int n = 1;
        for (const auto& [id, b] : ids) r[n++] = id;
        return r;
    };
    // stats.get(id [, field]): the value in use (all layers: game, default file, mods, custom level, stats.set)
    t["get"] = [](const std::string& id, sol::optional<std::string> field, sol::this_state ts) {
        std::lock_guard<std::mutex> lock(o::s_mu);
        return o::known(id) || o::s_lua.count(id) ? o::pickOne(o::effective(id), field, sol::state_view(ts))
                                                    : sol::make_object(ts, sol::lua_nil);
    };
    // stats.live(id [, field]): a player craft's values in the game now (cheats included); nil when not built
    t["live"] = [](const std::string& id, sol::optional<std::string> field, sol::this_state ts) {
        return o::pickOne(o::liveCraft(id), field, sol::state_view(ts));
    };
    // stats.default(id [, field]): the file's value (objects folder, <id>.json)
    t["default"] = [](const std::string& id, sol::optional<std::string> field, sol::this_state ts) {
        std::lock_guard<std::mutex> lock(o::s_mu);
        return o::pickOne(o::mapGet(o::s_default, id), field, sol::state_view(ts));
    };
    // stats.original(id [, field]): the game's own value (known after the session's first level load)
    t["original"] = [](const std::string& id, sol::optional<std::string> field, sol::this_state ts) {
        std::lock_guard<std::mutex> lock(o::s_mu);
        return o::pickOne(o::mapGet(o::s_original, id), field, sol::state_view(ts));
    };
    // stats.source(id, field) -> "game" / "default" / "mod:<folder>" / "level:<id>" / "lua", nil when no layer has it
    t["source"] = [](const std::string& id, const std::string& field, sol::this_state ts) -> sol::object {
        std::lock_guard<std::mutex> lock(o::s_mu);
        std::string src;
        if (!o::layered(id, field, &src)) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, src);
    };
    // stats.set(id, field, value) or stats.set(id, { field = value, ... }): on top of every file, at once
    // (player crafts: their config now and at every level load; AI lasers: the next shot; AI health: the next spawn)
    t["set"] = [](const std::string& id, sol::object a, sol::object b, sol::this_state ts) -> sol::object {
        std::lock_guard<std::mutex> lock(o::s_mu);
        if (!o::known(id)) return sol::make_object(ts, "unknown object id: " + id);
        o::json& m = o::s_lua[id];
        if (m.is_null()) m = o::json::object();
        if (a.get_type() == sol::type::table) {
            for (auto& [k, v] : a.as<sol::table>())
                if (k.get_type() == sol::type::string) m[k.as<std::string>()] = o::fromLua(v);
        } else if (a.get_type() == sol::type::string) {
            m[a.as<std::string>()] = o::fromLua(b);
        } else {
            return sol::make_object(ts, std::string("stats.set(id, field, value) or stats.set(id, {field = value})"));
        }
        o::applyLocked();
        return sol::make_object(ts, sol::lua_nil);
    };
    // stats.set_map(id, field, value) or stats.set_map(id, {field = value, ...}) -> true | false, why: the level
    // editor's change for the running custom level only (map > user copy > engine defaults). Used at once; level.save
    // writes the changed fields into the level's objects\<id>.json (weapons\ for weapon files); leaving without saving
    // drops them. A nil value drops that field's unsaved change.
    t["set_map"] = [](const std::string& id, sol::object a, sol::object b) -> std::tuple<bool, std::string> {
        const std::string lvl = ::rt::level::currentId();
        if (lvl.empty()) return {false, "no custom level is running"};
        std::lock_guard<std::mutex> lock(o::s_mu);
        // (a new file: a gun MAKE NEW GUN made, {Base = "ai_gun", ...}; it goes in the level's objects\weapons)
        const bool isNew = a.get_type() == sol::type::table && a.as<sol::table>()["Base"].valid();
        if (id.empty() || id.find_first_of("/\\.:") != std::string::npos) return {false, "not a file name: " + id};
        if (!o::known(id) && !isNew) return {false, "unknown object id: " + id};
        if (o::s_mapEditsLevel != lvl) o::s_mapEdits.clear(), o::s_mapEditsLevel = lvl;
        std::vector<std::pair<std::string, sol::object>> fields;
        if (a.get_type() == sol::type::table) {
            for (auto& [k, v] : a.as<sol::table>())
                if (k.get_type() == sol::type::string) fields.emplace_back(k.as<std::string>(), v);
        } else if (a.get_type() == sol::type::string) {
            fields.emplace_back(a.as<std::string>(), b);
        } else {
            return {false, "stats.set_map(id, field, value) or stats.set_map(id, {field = value})"};
        }
        bool dropped = false;
        o::json& m = o::s_mapEdits[id];
        if (!m.is_object()) m = o::json::object();
        for (auto& [k, v] : fields) {
            if (k.empty() || k[0] == '_') continue;
            if (v.get_type() == sol::type::lua_nil) m.erase(k), dropped = true;
            else m[k] = o::fromLua(v);
        }
        if (m.empty()) o::s_mapEdits.erase(id);
        if (dropped) o::loadLayersLocked();  // (the level's file value back)
        else {
            o::json& l = o::s_level[id];
            if (!l.is_object()) l = o::json::object();
            for (auto& [k, v] : fields)
                if (!k.empty() && k[0] != '_') l[k] = o::fromLua(v);
        }
        o::applyLocked();
        return {true, ""};
    };
    // stats.get_map_edits() -> {id = {field = value, ...}, ...}: the running level's unsaved stats.set_map changes
    t["get_map_edits"] = [](sol::this_state ts) {
        std::lock_guard<std::mutex> lock(o::s_mu);
        sol::state_view l(ts);
        sol::table out = l.create_table();
        if (o::s_mapEditsLevel == ::rt::level::currentId())
            for (const auto& [id, f] : o::s_mapEdits) out[id] = o::toLua(f, l);
        return out;
    };
    // stats.reset([id [, field]]): drops stats.set values (all, one object's, or one field), back to the files'
    t["reset"] = [](sol::optional<std::string> id, sol::optional<std::string> field) {
        std::lock_guard<std::mutex> lock(o::s_mu);
        if (!id) o::s_lua.clear();
        else if (!field) o::s_lua.erase(*id);
        else if (auto it = o::s_lua.find(*id); it != o::s_lua.end()) it->second.erase(*field);
        o::applyLocked();
    };
    // stats.reload(): reads the files again (objects\, mods, the custom level) and applies them
    t["reload"] = []() {
        std::lock_guard<std::mutex> lock(o::s_mu);
        o::loadLayersLocked();
        o::applyLocked();
    };
    // stats.folder(): where the files are
    t["folder"] = []() { return o::folder(); };
    // stats.nodes() -> { {node = 1, x = right, y = up, z = forward}, ... }: the player craft's model nodes and where
    // they sit on it now (craft space), for Hardpoints "node:N" points; read until the first that makes no sense, so
    // the last few may be other data. nil without a player craft
    t["nodes"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = o::playerCraftNow();
        if (!craft) return sol::make_object(ts, sol::lua_nil);
        sol::state_view l(ts);
        sol::table r = l.create_table();
        int i = 1;
        for (const o::NodeInfo& n : o::craftNodes(craft))
            r[i++] = l.create_table_with("node", n.node, "x", n.x, "y", n.y, "z", n.z);
        return r;
    };
    // ---- one object, live (mods\object_stats, the level editor's EDIT STATS) ----
    // stats.object(t) -> { object, handle, id, name, kind = "ai" | "player", class, rows = { {key, label, kind, value,
    // default, step, min, max, choices, main, changed, unit, note}, ... }, gun = its gun file (stats key Gun; nil none) },
    // or nil and why. t = a world.spawn handle or an object (camera.get_selected()).
    t["object"] = [](double v, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        sol::state_view l(ts);
        const u32 obj = o::resolveObject(v);
        if (!obj) return {sol::make_object(l, sol::lua_nil), sol::make_object(l, "not an object (or it is gone)")};
        const std::string skinName = ::rt::skins::nameOf(obj);  // (a custom entity: its model's name; before our lock)
        std::lock_guard<std::mutex> lock(o::s_mu);
        sol::table r = l.create_table();
        r["object"] = double(obj);
        r["handle"] = double(pk32(obj + 0x14));
        if (obj == o::playerCraftNow()) {
            const int ci = int(pk32(obj + 0x368));
            r["kind"] = "player";
            r["id"] = o::fileOf(ci);
            r["name"] = ::rt::lang::text("ENG_STAT_YOUR_CRAFT", {o::kCraftInfo[ci].constant});
            r["rows"] = o::rowsToLua(o::craftRowsLocked(obj), l);
        } else {
            // (a flight group: its first member's rows, the name says how many a change goes to)
            const std::vector<u32> members = rt::worldspawn::flockMembers(obj);
            const u32 one = members.empty() ? obj : members.front();
            const u32 cls = o::objClassOf(one);
            r["kind"] = "ai";
            r["class"] = int(cls);
            r["id"] = cls ? o::classFileId(cls) : std::string();
            r["name"] = members.empty() ? (!skinName.empty() ? skinName : cls ? o::className(cls) : std::string())
                                        : ::rt::lang::text("ENG_STAT_FLIGHT_GROUP", {std::to_string(members.size()), cls ? o::className(cls) : ::rt::lang::text("ENG_STAT_SHIPS")});
            if (!members.empty()) r["members"] = int(members.size());
            r["rows"] = o::rowsToLua(o::aiRowsLocked(one, cls), l);
            if (const auto g = o::s_objs.find(one); g != o::s_objs.end() && !g->second.gunFile.empty()) r["gun"] = g->second.gunFile;
            o::objsChangedLocked();
        }
        return {sol::object(r), sol::make_object(l, sol::lua_nil)};
    };
    // stats.set_object(t, key, value) -> true, or false and why. At once: health and side now, fire rate on its next
    // shots, laser numbers on its next bolt. The player's craft: Health now; other keys are its craft's stats.set
    // ("MaxHealth" = its file's Health).
    t["set_object"] = [](double v, const std::string& key, sol::object value, sol::this_state ts) -> std::tuple<bool, std::string> {
        const u32 obj = o::resolveObject(v);
        if (!obj) return {false, "not an object (or it is gone)"};
        double d = 0;
        const bool isNum = value.get_type() == sol::type::number;
        if (isNum) d = value.as<double>();
        std::lock_guard<std::mutex> lock(o::s_mu);
        if (obj == o::playerCraftNow()) {
            const std::string id = o::fileOf(int(pk32(obj + 0x368)));
            if (key == "Health") {
                if (!isNum || !(d > 0)) return {false, "Health is a number above 0"};
                wr32(obj + 0x6F4, o::f2w(std::min(d, 1e6)));
                return {true, ""};
            }
            const std::string field = key == "MaxHealth" ? "Health" : key;
            o::json& m = o::s_lua[id];
            if (m.is_null()) m = o::json::object();
            if (value.get_type() == sol::type::string) {
                const std::string sv = value.as<std::string>();
                m[field] = sv == "on" ? o::json(true) : sv == "off" ? o::json(false) : o::json(sv);
            } else {
                m[field] = o::fromLua(value);
            }
            o::applyLocked();
            return {true, ""};
        }
        // (a flight group: every member)
        std::vector<u32> targets = rt::worldspawn::flockMembers(obj);
        if (targets.empty()) targets.push_back(obj);
        std::string why;
        for (const u32 one : targets)
            if (std::string e = o::setAiLocked(one, key, value, isNum, d); !e.empty() && why.empty()) why = e;
        o::objsChangedLocked();
        return {why.empty(), why};
    };
    // stats.reset_object(t [, key]): back to what it had (health and side as when stats first looked at it; fire rate
    // and lasers its class's). The player's craft: full health, its craft's stats.set values dropped.
    t["reset_object"] = [](double v, sol::optional<std::string> key) -> bool {
        const u32 obj = o::resolveObject(v);
        if (!obj) return false;
        std::lock_guard<std::mutex> lock(o::s_mu);
        if (obj == o::playerCraftNow()) {
            const std::string id = o::fileOf(int(pk32(obj + 0x368)));
            const u32 cfg = pk32(obj + 0x37C);
            if ((!key || *key == "Health") && rt::guestPtr(cfg)) wr32(obj + 0x6F4, pk32(cfg + 0xF4));
            if (!key) o::s_lua.erase(id);
            else if (auto it = o::s_lua.find(id); it != o::s_lua.end()) it->second.erase(*key == "MaxHealth" ? "Health" : *key);
            o::applyLocked();
            return true;
        }
        std::vector<u32> targets = rt::worldspawn::flockMembers(obj);
        if (targets.empty()) targets.push_back(obj);
        for (const u32 one : targets) o::resetAiLocked(one, key ? &*key : nullptr);
        o::objsChangedLocked();
        return true;
    };

}
}  // namespace rt::lua::objects
