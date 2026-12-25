// Lua mods: the player's and the mission's state (read only) and the gameplay events. See lua_player.h.
//
// Where the values are (API\research\player-data\PLAYER-DATA.md; the debug overlay reads the same):
//   craft [0x7FDEFE14]: +0x368 type (playable_crafts), +0x370 state (playercraft_state), +0x6F4 health (f32),
//     +0x37C its config (+0xF4 max health; Advanced Shields adds 10 %: the most seen counts too),
//     +0xA8 position, +0x484 boost multiplier, +0x6FB guns on, +0x08 team (1 rebel, 2 imperial),
//     wings: X-wing +0xC44, B-wing +0x9F0, Rudi +0xA14; burst timers (ready at 15 s): A-wing +0x9F0,
//     snowspeeder +0xE48, T-16 +0xF50
//   lives: byte 0x800962EE. Mission stats 0x7FDF04F0 (StatsReset): +0 / +4 shots, +0xC hits, +0x10
//     enemies appeared, +0x14 destroyed by the player, +0x18 friendlies, +0x1C friendlies lost, +0x20
//     lives lost, +0x24 mission time (s), +0x28 / +0x2C targeting computer uses / seconds
//   script timers: 64 f32 at 0x7FDE84A4, running bits 0x80095D20 / 24
//   weapons: WeaponInit (weapon r3, craft r4): +0 count, +4 max (0: unlimited)
//   player.set_lives writes the lives byte (LoseLife 7FD7648C: a death at 1 ends the game). mission.fail: lives 1, then
//   the craft destroyed (the game's own game over). mission.default_craft: MissionDefaultCraft? 7FC45F54 done here
//   (pure: mission 7 / 10 by [0x7FDE8230], else the table 0x7FDBEA10[mission]) for the mission picked (0x7FDE8258,
//   as MissionSelectUpdate passes it). missions.add_mode / play / mode: play modes on the mission select (mission_select.h)
// Events are found by comparing with the last frame (hits, deaths, respawns, lives) or from the hooks
// (StatsObjectDestroyed): queued on the game's thread and handed to Lua in frame().
#include "lua_player.h"
#include "bolt_end.h"
#include "charged_shot.h"
#include "camera_api.h"
#include "control.h"
#include "player_ion.h"
#include "collide_events.h"
#include "wingmen_ext.h"
#include "world_spawn.h"

#include "craft_swap.h"
#include "guns.h"
#include "turret.h"
#include "objects.h"
#include "custom_level.h"
#include "mission_select.h"
#include "rs1_import.h"
#include "rs_import.h"
#include "ship_parts.h"
#include "space_debris.h"
#include "game_paths.h"
#include "weapon_models.h"
#include "model_damage.h"

#include "object_track.h"
#include "game_addrs.h"
#include "game_constants.h"
#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::lua::player {
namespace {

namespace pc = r2const::playable_crafts;

constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;
constexpr gaddr::GameAddr kStats = gaddr::kStats;
constexpr gaddr::GameAddr kLives = gaddr::kLivesOrFrontEnd;
constexpr gaddr::GameAddr kCameraPtr = gaddr::kCameraPtr;
constexpr gaddr::GameAddr kScriptTimers = gaddr::kScriptTimers;
constexpr gaddr::GameAddr kTimerRunHi = gaddr::kTimerRunHi, kTimerRunLo = gaddr::kTimerRunLo;
constexpr int kStateDestroyed = 1, kStateDead = 2, kStateRespawn = 8, kStateFlying = 0;
constexpr float kBurstReady = 15.f;


struct Event { std::string name; lua::Callback fn; };
std::vector<Event> s_events;

// what the hooks saw this frame
struct Destroyed { u32 cls; bool byPlayer, enemy, friendLost; u32 handle, killer; bool kept = false, scripted = false; };
std::vector<Destroyed> s_destroyed;
u32 s_killsBefore = 0, s_lostBefore = 0, s_destroyingObj = 0;
// every object's class (StatsObjectAdded's level record: word 0's high half) and whether the last
// hit on it was the player's (ObjectDamage), dropped when it is destroyed
std::unordered_map<u32, u32> s_class;
std::unordered_map<u32, bool> s_hitByPlayer;
std::unordered_map<u32, u32> s_lastAttacker;  // (ObjectDamage: the hit's +0x04, the last attacker's handle)
// world.set_keep_on_death (API 2.5, 2026-12-12; was capital_crash.cpp's own hook): objects of these classes / these
// handles stay as a wreck when killed (Killed returns 1), for a Lua mod to finish (crash, sink, explode later)
struct Keep {
    bool skipScripted = false;  // objects whose level record has a death script are not kept
    bool onlyCrash = false;     // only objects whose stats DeathStyle is "crash"
};
std::unordered_map<u32, Keep> s_keepClass, s_keepHandle;
// API 2.0 phase 2 (2026-12-11): object_hit / weapon_fire queued on the game's thread, handed over in frame();
// world.damage requests run in frame(); world.set_invulnerable objects (by handle) take no ObjectDamage
struct Hit { u32 obj, handle, attacker, type, cls; s32 amount, health, ionLeft; bool byPlayer, stunned; };
std::vector<Hit> s_hits;
struct Fire { u32 handle; float pos[3]; bool player, havePos; int weapon; float charge; };
std::vector<Fire> s_fires;
// object_shot (2026-12-20, scorch marks): where a shot struck an object (HitSound? 7FD50AFC's hit record)
struct Shot { u32 handle, attacker, type; s32 amount; float pos[3], normal[3]; bool byPlayer; };
std::vector<Shot> s_shots;
bool s_wantShots = false;
struct DamageReq { u32 handle, attacker; s32 amount; bool ion, shatter; };
std::vector<DamageReq> s_damageReqs;
std::unordered_map<u32, u32> s_invulnerable;  // object -> its handle (+0x14) when it was set (a reused address is not it)
// world.set_min_health (2026-12-19, objective cards' MUST SURVIVE): object -> {its handle when set, the health no hit
// takes it below}
struct MinHealth { u32 handle; s32 hp; };
std::unordered_map<u32, MinHealth> s_minHealth;
// world.set_speed_scale (G8): object -> {its handle when set, scale}
struct SpeedScale { u32 handle; float k; };
std::unordered_map<u32, SpeedScale> s_speedScale;
// world.set_weapons_on (2026-12-12, in place of AI ammo: the game counts none): owner handle -> its blocked weapon kinds
// (bit 1 << kFireLaser / Missile / Bomb / Ion). The AI fire hooks skip a blocked shot (weaponsOff)
std::unordered_map<u32, u32> s_gunsOff;
constexpr u32 kAllWeapons = 0xF;
// world.get_max_health (G5): an AI object's full health = the most it had since ObjectBaseInit set it (objects.cpp
// hleObjectBaseInit -> noteBaseHealth; WingmanRegister and a falling AT-AT note theirs again, and world.set_health
// raises it). The game keeps no max for AI objects, except a wingman's (objects::wingmanMaxHealth, G13). A reused
// address starts over at its next init.
std::unordered_map<u32, s32> s_maxHp;
bool s_wantHits = false, s_wantFires = false;  // (a handler is there: nothing is queued otherwise)
constexpr size_t kMaxTracked = 16384;
struct Weapon { u32 craft, weapon; };
std::vector<Weapon> s_weapons;

// the wingmen (the manager 0x7FDF80B0 +0x18 / +0x1C: their handles, -1 empty). A handle is found
// among the objects StatsObjectAdded saw (each object keeps its own handle at +0xC).
struct Wing {
    u32 handle = 0xFFFFFFFFu, obj = 0;
    float hp = 0, maxSeen = 0;
    bool alive = false;
};
Wing s_wing[2 + ::rt::wingext::kMaxExtras];  // the game's two, then the extras (wingmen_ext.cpp)

// the last frame's
u32 s_craft = 0;
// the craft's vtable (+0x80): a ship swap (craft_swap.cpp) puts the new craft in the old one's object, so the address
// alone does not change (2026-12-09: the health jump X-wing 180 -> A-wing 90 came out as a player_hit, and
// rs_damage_fire popped a fireball behind the new craft)
u32 s_craftVt = 0;
int s_state = -1;
float s_health = 0, s_maxSeen = 0;
int s_lives = -1;
bool s_was = false;
float s_speed = 0;
float s_pos[3] = {};
bool s_posValid = false;

u32 craftNow() {
    const u32 c = pk32(kPlayer);
    return guestPtr(c) ? c : 0;
}

template <class... A>
void emit(const char* name, A&&... args) {
    for (size_t i = 0; i < s_events.size(); i++)  // (by index: a handler may add handlers)
        if (s_events[i].name == name) {
            const lua::Callback cb = s_events[i].fn;  // (copied: the call may change the list)
            lua::call(cb, args...);
        }
}

// handle -> object through the game's own HandleToObject 7FC0CCD8 (0 when gone)
u32 objectOfHandle(Ctx& c, u32 handle) {
    if (handle == 0xFFFFFFFFu || handle == 0) return 0;
    const u32 obj = ::rt::control::guestCall(c, gfn::HandleToObject, handle);
    return guestPtr(obj) ? obj : 0;
}

// medals (API 2.5, decode-1212 section 6): the game's medalreqs table (MedalRank 7FD765F4 compares a results row
// from MissionResults 7FD76514 with it: time <= max, kills >= min, accuracy >= min, friendlies lost <= max (Endurance,
// mission 15: stats +0x54 >= min instead), lives lost <= max, targeting >= min). -1: not checked.
struct MedalReq { int maxSeconds, minKills, minAccuracy, maxFriendliesLost, minEndurance, maxLivesLost; float minTargeting; };
constexpr MedalReq kMedals[18][3] = {  // medalreqs (data.dat frontend), decode-1212 medalreqs.json: bronze, silver, gold
    {{600, 20, 16, 0, -1, 2, 0.0f}, {480, 40, 28, 0, -1, 2, 0.0f}, {360, 60, 40, 0, -1, 2, 0.0f}},  // 0
    {{558, 21, 11, 1, -1, 2, 10.0f}, {427, 52, 19, 0, -1, 1, 40.0f}, {363, 91, 39, 0, -1, 0, 100.0f}},  // 1
    {{431, 26, 3, 4, -1, 2, 10.0f}, {310, 32, 7, 3, -1, 1, 27.0f}, {247, 40, 19, 2, -1, 0, 72.0f}},  // 2
    {{573, 18, 17, 32, -1, 2, 15.0f}, {426, 30, 28, 27, -1, 1, 55.0f}, {300, 43, 53, 22, -1, 0, 100.0f}},  // 3
    {{729, 30, 11, 5, -1, 2, 10.0f}, {627, 46, 38, 3, -1, 2, 38.0f}, {552, 63, 75, 2, -1, 1, 75.0f}},  // 4
    {{258, 10, 8, 4, -1, 2, 10.0f}, {155, 10, 20, 2, -1, 2, 50.0f}, {71, 10, 60, 0, -1, 1, 85.0f}},  // 5
    {{780, 45, 7, 4, -1, 2, 12.0f}, {678, 75, 14, 3, -1, 1, 42.0f}, {573, 100, 27, 2, -1, 0, 85.0f}},  // 6
    {{432, 15, 7, 0, -1, 2, 15.0f}, {363, 29, 25, 0, -1, 1, 45.0f}, {247, 51, 49, 0, -1, 0, 100.0f}},  // 7
    {{660, 45, 12, 41, -1, 2, 10.0f}, {513, 75, 30, 32, -1, 1, 32.0f}, {384, 110, 65, 29, -1, 0, 72.0f}},  // 8
    {{780, 31, 8, 10, -1, 2, 10.0f}, {672, 46, 20, 9, -1, 2, 40.0f}, {600, 60, 31, 6, -1, 1, 80.0f}},  // 9
    {{420, 29, 10, 0, -1, 2, 20.0f}, {369, 36, 21, 0, -1, 2, 45.0f}, {303, 41, 32, 0, -1, 1, 95.0f}},  // 10
    {{147, 34, 4, 0, -1, 0, 100.0f}, {124, 34, 9, 0, -1, 0, 100.0f}, {72, 35, 16, 0, -1, 0, 100.0f}},  // 11
    {{360, 25, 2, 0, -1, 2, 10.0f}, {315, 37, 5, 0, -1, 2, 30.0f}, {261, 50, 10, 0, -1, 1, 75.0f}},  // 12
    {{600, 20, 1, 0, -1, 1, 10.0f}, {480, 40, 5, 0, -1, 2, 5.0f}, {360, 60, 10, 0, -1, 3, 0.0f}},  // 13
    {{600, 20, 1, 0, -1, 1, 10.0f}, {480, 40, 5, 0, -1, 2, 5.0f}, {360, 60, 10, 0, -1, 3, 0.0f}},  // 14
    {{24000, 80, 4, -1, 25, 12, 0.0f}, {24000, 400, 6, -1, 50, 12, 0.0f}, {24000, 1300, 8, -1, 99, 12, 0.0f}},  // 15
    {{480, 18, 12, 5, -1, 2, 100.0f}, {360, 23, 20, 4, -1, 1, 100.0f}, {240, 32, 35, 3, -1, 0, 100.0f}},  // 16
    {{447, 15, 24, 23, -1, 2, 100.0f}, {378, 22, 45, 19, -1, 1, 100.0f}, {260, 36, 65, 15, -1, 0, 100.0f}},  // 17
};
const char* const kMedalNames[3] = {"bronze", "silver", "gold"};
// the mission's row in medalreqs = the level being played (gaddr::kCurrentLevel: l00-l11, 12 asteroid chase, 15
// Endurance, 16-17 Vader; 13/14 placeholder rows). (The menu's byte 0x800962EC only holds it in the front end.)
int medalMission() { return int(pk32(gaddr::kCurrentLevel)); }
struct MedalNow { double time; int kills, accuracy, friendliesLost, endurance, livesLost; double targeting; };
MedalNow medalNow() {
    MedalNow m{};
    const float time = pkf(kStats + 0x24);
    m.time = std::isfinite(time) ? double(time) : 0.0;
    m.kills = int(pk32(kStats + 0x14));
    const u32 shots = pk32(kStats + 0x00) + pk32(kStats + 0x04), hits = pk32(kStats + 0x0C);
    m.accuracy = shots ? int(100.0 * hits / double(shots)) : 0;  // (StatsAccuracy 7FC46644: whole percent?)
    m.friendliesLost = int(pk32(kStats + 0x1C));
    m.endurance = int(pk32(kStats + 0x54));
    m.livesLost = int(pk32(kStats + 0x20));
    const float tcs = pkf(kStats + 0x2C);  // StatsTargeting 7FC467C0: max(0, 100 - 0.5 x uses - 100 x seconds / 60)
    m.targeting = std::max(0.0, 100.0 - 0.5 * double(pk32(kStats + 0x28)) - 100.0 * (std::isfinite(tcs) ? double(tcs) : 0.0) / 60.0);
    return m;
}
// the requirements this medal misses (empty: earned)
std::vector<const char*> medalMisses(const MedalReq& r, const MedalNow& m, bool endurance) {
    std::vector<const char*> v;
    if (r.maxSeconds >= 0 && m.time > r.maxSeconds) v.push_back("time");
    if (r.minKills >= 0 && m.kills < r.minKills) v.push_back("kills");
    if (r.minAccuracy >= 0 && m.accuracy < r.minAccuracy) v.push_back("accuracy");
    if (endurance) {
        if (r.minEndurance >= 0 && m.endurance < r.minEndurance) v.push_back("endurance");
    } else if (r.maxFriendliesLost >= 0 && m.friendliesLost > r.maxFriendliesLost) {
        v.push_back("friendlies_lost");
    }
    if (r.maxLivesLost >= 0 && m.livesLost > r.maxLivesLost) v.push_back("lives_lost");
    if (m.targeting + 1e-6 < r.minTargeting) v.push_back("targeting");
    return v;
}
sol::table medalReqTable(sol::state_view lv, const MedalReq& r) {
    sol::table t = lv.create_table();
    t["time"] = r.maxSeconds, t["kills"] = r.minKills, t["accuracy"] = r.minAccuracy;
    if (r.maxFriendliesLost >= 0) t["friendlies_lost"] = r.maxFriendliesLost;
    if (r.minEndurance >= 0) t["endurance"] = r.minEndurance;
    t["lives_lost"] = r.maxLivesLost, t["targeting"] = double(r.minTargeting);
    return t;
}

// The original missions' script (API 2.5): 128 flags at gaddr::kScriptFlags (flag f = bit f & 31 of word f >> 5;
// triggers set them with action 0x54, test them with condition 0x14) and the part the overlay counts
// (track::scriptPart, from ScriptRun's part setup lists). Names: debug\events.txt.
constexpr gaddr::GameAddr kScriptFlags = gaddr::kScriptFlags;
bool scriptFlag(int f) { return (pk32(kScriptFlags + u32(f >> 5) * 4) >> (f & 31)) & 1; }
bool originalMission() { return craftNow() && rt::level::currentId().empty(); }
// a flag given as a number 0..127 or by its events.txt name (this level's)
int flagArg(const sol::object& o, std::string& why) {
    if (o.is<double>()) {
        const double d = o.as<double>();
        if (d >= 0 && d < 128 && d == std::floor(d)) return int(d);
        why = "a flag is 0 to 127";
        return -1;
    }
    if (o.is<std::string>()) {
        const std::string name = o.as<std::string>();
        for (int f = 0; f < 128; f++)
            if (::rt::track::flagName(discLevel(), f) == name) return f;
        why = "no flag named \"" + name + "\" on this level (debug\\events.txt)";
        return -1;
    }
    why = "a flag number or name";
    return -1;
}
int s_scriptLevel = -100, s_scriptPart = 0;
u32 s_scriptWords[4] = {};
// once a frame: "mission_part" / "mission_flag" for what the script changed since last frame
void scriptFrame() {
    if (!originalMission()) {
        s_scriptLevel = -100;
        return;
    }
    const int lv = discLevel(), part = ::rt::track::scriptPart();
    u32 words[4];
    for (int k = 0; k < 4; k++) words[k] = pk32(kScriptFlags + u32(k) * 4);
    if (lv != s_scriptLevel) {  // (a new mission: what it starts with is no change)
        s_scriptLevel = lv, s_scriptPart = part;
        std::copy(words, words + 4, s_scriptWords);
        return;
    }
    sol::state_view lv2(state());
    char lname[8];
    snprintf(lname, sizeof lname, "l%02d", lv);
    if (part != s_scriptPart) {
        const int old = s_scriptPart;
        s_scriptPart = part;
        sol::table e = lv2.create_table();
        e["part"] = part, e["old"] = old, e["level"] = lname;
        if (const std::string n = ::rt::track::partName(lv, part); !n.empty()) e["name"] = n;
        emit("mission_part", e);
    }
    for (int k = 0; k < 4; k++) {
        const u32 diff = words[k] ^ s_scriptWords[k];
        if (!diff) continue;
        for (int b = 0; b < 32; b++) {
            if (!((diff >> b) & 1)) continue;
            const int f = k * 32 + b;
            sol::table e = lv2.create_table();
            e["flag"] = f, e["on"] = bool((words[k] >> b) & 1), e["level"] = lname;
            if (const std::string n = ::rt::track::flagName(lv, f); !n.empty()) e["name"] = n;
            emit("mission_flag", e);
        }
        s_scriptWords[k] = words[k];
    }
}

// does the object's level record have a death script (RecordInfo 7FC21410 +0x18: most objective ships)
bool hasDeathScript(Ctx& c, u32 obj) {
    const u32 rec = pk32(obj + 0xEC);
    if (!guestPtr(rec)) return false;
    const u32 info = ::rt::control::guestCall(c, gfn::RecordInfo, rec);
    return guestPtr(info) && pk32(info + 0x18) != 0;
}

float objectHealth(u32 obj) {
    if (track::isCraft(obj)) {
        const float hp = pkf(obj + 0x6F4);
        return std::isfinite(hp) ? hp : 0.f;
    }
    return float(s32(pk32(obj + 0xE4)));
}

u32 classOf(u32 obj) {
    const auto c = s_class.find(obj);
    return c != s_class.end() ? c->second : track::objectClass(obj);
}

float healthMax(u32 craft) {
    float m = 0;
    if (const u32 cfg = pk32(craft + 0x37C); guestPtr(cfg)) m = pkf(cfg + 0xF4);
    if (craft == s_craft && pk32(craft + 0x80) == s_craftVt) m = std::max(m, s_maxSeen);
    return std::isfinite(m) ? m : 0.f;
}

sol::object nilOf(sol::this_state ts) { return sol::make_object(ts, sol::lua_nil); }

void raiseMax(u32 obj, s32 hp) {
    if (s_maxHp.size() >= kMaxTracked) s_maxHp.clear();
    s32& m = s_maxHp[obj];
    m = std::max(m, hp);
}
s32 maxHpOf(u32 obj) {
    s32 m = std::max(s32(pk32(obj + 0xE4)), ::rt::objects::wingmanMaxHealth(obj));
    if (const auto it = s_maxHp.find(obj); it != s_maxHp.end()) m = std::max(m, it->second);
    return m;
}
// world.get_* / set_*: the object a handle (or an object address) names, and whether it is your craft
u32 objectArg(double hd, bool* isCraft) {
    const u32 obj = ::rt::worldspawn::anyObject(hd);
    *isCraft = obj != 0 && obj == craftNow();
    return obj;
}
using Pair = std::tuple<sol::object, sol::object>;
// world.get_ion & co.: a flight group (class 0x87, what FLY makes of a placed fighter) means its first fighter
u32 ionObject(u32 obj) {
    if (const std::vector<u32> m = ::rt::worldspawn::flockMembers(obj); !m.empty()) return m.front();
    return obj;
}
Pair noObject(sol::this_state ts) { return {nilOf(ts), sol::make_object(ts, "no such object")}; }
float finite0(float v) { return std::isfinite(v) ? v : 0.f; }
// The charged ion shot (Y-wing, B-wing, T-16; API 2.0, 2026-12-12). Its weapon block (WeaponInit, s_weapons) has +0x51C
// set (can charge?); SecondaryChargeUpdate? 7FC397D4 counts the hold in +0x10 (s) and past 0.3 s sets +0x0E
// (charging); on release +0x518 = the hold - 0.3 = the charge time the shot is made with (ChargedShotParams 7FC68F98:
// full at the craft config's +0x188, the laser file's ChargeTime, 1.5 s)
// (2026-12-20: ChargeStart / ChargeTime are the craft file's, any craft: charged_shot.cpp)
u32 chargeBlock(u32 craft) {
    for (const Weapon& w : s_weapons)
        if (w.craft == craft && guestPtr(w.weapon) && pk8(w.weapon + 0x51C) != 0) return w.weapon;
    return 0;
}
float chargeFull(u32 craft) {
    const float t = float(::rt::charged::chargeTime(craft));
    return std::isfinite(t) && t > 0.01f ? t : 1.5f;
}
float chargeStartOf(u32 craft) { return float(::rt::charged::chargeStart(craft)); }

const char* const kEvents[] = {"player_hit", "player_died", "player_respawn", "player_state", "lives_changed", "object_destroyed",
                               "wingman_hit", "wingman_died", "mission_pick", "object_hit", "weapon_fire", "player_ion",
                               "player_collide", "object_crash", "mission_part", "mission_flag", "model_hit", "model_destroyed",
                               "charge_start", "charge", "charge_release", "object_shot"};

}  // namespace

void bind(sol::state& lua) {
    sol::object po = lua["player"];
    sol::table player = po.is<sol::table>() ? po.as<sol::table>() : lua.create_named_table("player");

    // ---- objects in combat (API 2.0 phase 2, 2026-12-11) ----
    sol::table world = ::rt::lua::apiTable(lua.lua_state(), "world");
    // world.damage(h, amount [, attacker]) -> true, or false and why: the object takes the hit at the next frame as from
    // a shot (ObjectDamageByHandle? 7FCDD6B4: HitObject?, then its class's own Damage: sparks, its death, the kill
    // counted for the attacker). h / attacker: world.spawn handles, game handles or objects (world.info's handle).
    world["damage"] = [](double hd, double amount, sol::optional<double> by, sol::optional<std::string> kind) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (!std::isfinite(amount) || amount <= 0) return {false, "the amount must be above 0"};
        if (kind && *kind != "ion" && *kind != "shatter" && *kind != "normal")
            return {false, "the kind is \"normal\", \"ion\" or \"shatter\""};
        u32 attacker = 0xFFFFFFFFu;
        if (by && *by >= 0)
            if (const u32 a = ::rt::worldspawn::anyObject(*by)) attacker = pk32(a + 0x14);
        if (s_damageReqs.size() >= 256) return {false, "too many waiting (256 a frame)"};
        const bool ion = kind && *kind == "ion";
        const u32 target = ion ? ionObject(obj) : obj;  // (ion: a flight group's first fighter, as world.get_ion)
        s_damageReqs.push_back({pk32(target + 0x14), attacker, s32(std::min(amount, 1e9)), ion, kind && *kind == "shatter"});
        return {true, ""};
    };
    // world.set_invulnerable(h [, on = true]) / world.is_invulnerable(h): no hit lowers its health (the game's
    // ObjectDamage gets amount 0). Objects whose class never calls ObjectDamage (the player's craft: the cheats'
    // invulnerability; Star Destroyers: never hurt) are not changed. Until it dies, the mission ends or Lua reloads.
    world["set_invulnerable"] = [](double hd, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (on.value_or(true)) {
            if (s_invulnerable.size() >= 4096) return {false, "too many (4096)"};
            s_invulnerable[obj] = pk32(obj + 0x14);
        } else {
            s_invulnerable.erase(obj);
        }
        return {true, ""};
    };
    world["is_invulnerable"] = [](double hd) {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        return obj != 0 && invulnerable(obj);
    };
    // world.set_min_health(h, hp | nil) / world.get_min_health(h): a health floor. No hit takes it below hp (the
    // game's ObjectDamage gets a smaller amount, and its health is put back up after), so it never dies from hits:
    // the objective cards' MUST SURVIVE holds a target there and fails the mission instead (2026-12-19). nil / 0 clears.
    // Like world.set_invulnerable: classes that never call ObjectDamage are not changed; a scripted kill (an amount of
    // 1000000 or more: world.destroy, the cheats) still kills. Until it dies, the mission ends or Lua reloads.
    world["set_min_health"] = [](double hd, sol::optional<double> hp) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (hp && *hp >= 1.0) {
            if (s_minHealth.size() >= 4096 && !s_minHealth.count(obj)) return {false, "too many (4096)"};
            s_minHealth[obj] = {pk32(obj + 0x14), s32(std::min(*hp, 1e9))};
        } else {
            s_minHealth.erase(obj);
        }
        return {true, ""};
    };
    world["get_min_health"] = [](double hd) -> sol::optional<double> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        s32 hp = 0;
        if (!obj || !minHealth(obj, hp)) return sol::nullopt;
        return double(hp);
    };
    // world.set_keep_on_death(h or {class = id}, on [, {skip_scripted = false, only_crash = false}]) (API 2.5): when
    // killed, the object is not removed: it stays (health 0, no explosion) for a Lua mod to finish (world.set_puppet,
    // set_rotation, set_velocity, then world.explode / world.remove). object_destroyed still comes (its 6th value
    // `kept` true, 7th `scripted`). skip_scripted: objects whose level record has a death script (most objective
    // ships) die the game's way. only_crash: only objects whose stats DeathStyle is "crash". DeathStyle "explode" is
    // never kept; "crash" is kept by any rule (skip_scripted too). Capital ships (0x64..0x6A, their shared Killed
    // 7FD079B4) for now. Until Lua reloads.
    world["set_keep_on_death"] = [](sol::object target, bool on, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        Keep rule;
        rule.skipScripted = opts && opts->get_or("skip_scripted", false);
        rule.onlyCrash = opts && opts->get_or("only_crash", false);
        std::unordered_map<u32, Keep>* m = nullptr;
        u32 key = 0;
        if (target.is<sol::table>()) {
            const sol::optional<double> cls = target.as<sol::table>()["class"];
            if (!cls || *cls < 0 || *cls > 0xFFFF) return {false, "{class = an objects id}"};
            m = &s_keepClass, key = u32(*cls);
        } else if (target.is<double>()) {
            const u32 obj = ::rt::worldspawn::anyObject(target.as<double>());
            if (!obj) return {false, "no such object"};
            m = &s_keepHandle, key = pk32(obj + 0x14);
        } else {
            return {false, "a handle or {class = id}"};
        }
        if (!on) {
            m->erase(key);
            return {true, ""};
        }
        if (m->size() >= 4096) return {false, "too many (4096)"};
        (*m)[key] = rule;
        return {true, ""};
    };

    // ---- ion (API 2.0 G14, 2026-12-11). Every AI object has an ion meter, obj+0x100 (s32 points: ObjectBaseInit
    // sets the level record's info +0x1C, 0 without one). An ion hit (hit type 2) takes its amount off the meter
    // and never health; at 0 ObjectDamage? 7FCDCD14 stuns it: stun timer +0x104 (f32 s) = info +0x24 (0 there =
    // 1e8: disabled for good; 0.25 without a record), meter back to info +0x1C (150), the record's "disabled" script
    // (info +0x20), vt+0x60, ion sparks. While +0x104 > 0 OBJsimpleAI+::WeaponsUpdate? 7FCDCAA0 counts it down and
    // runs no gun, and moving objects skip their AI's vt+0x84 (they keep to their path); at 0 vt+0x64 and the
    // "recovered" script (info +0x28). The player's craft has none of this.
    // world.get_ion(h) -> ion points left, stun seconds left (0: not stunned); nil, why
    world["get_ion"] = [](double hd, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = ionObject(objectArg(hd, &craft));
        if (!obj) return noObject(ts);
        if (craft) return {nilOf(ts), sol::make_object(ts, "your craft has no ion meter")};
        const float stun = pkf(obj + 0x104);
        return {sol::make_object(ts, double(s32(pk32(obj + 0x100)))),
                sol::make_object(ts, std::isfinite(stun) && stun > 0 ? double(stun) : 0.0)};
    };
    // world.set_ion(h, points): its ion meter now (0 or more: the next ion hit stuns it). true, or false and why
    world["set_ion"] = [](double hd, double pts) -> std::tuple<bool, std::string> {
        bool craft = false;
        const u32 obj = ionObject(objectArg(hd, &craft));
        if (!obj) return {false, "no such object"};
        if (craft) return {false, "your craft has no ion meter"};
        if (!std::isfinite(pts) || pts < 0) return {false, "points must be 0 or more"};
        wr32(obj + 0x100, u32(s32(std::lround(std::min(pts, 1e9)))));
        return {true, ""};
    };
    // world.set_stunned(h, seconds): stunned for that long from now (guns off, its AI waits); "forever" = disabled
    // for good (as a record with stun time 0); 0 ends a stun: it recovers the game's way on its next update.
    world["set_stunned"] = [](double hd, sol::object secs) -> std::tuple<bool, std::string> {
        bool craft = false;
        const u32 obj = ionObject(objectArg(hd, &craft));
        if (!obj) return {false, "no such object"};
        if (craft) return {false, "your craft can't be stunned"};
        float t;
        if (secs.is<std::string>() && secs.as<std::string>() == "forever") {
            t = 1e8f;
        } else if (secs.is<double>() && std::isfinite(secs.as<double>()) && secs.as<double>() >= 0) {
            const double d = secs.as<double>();
            if (d == 0 && !(pkf(obj + 0x104) > 0)) return {true, ""};  // (not stunned)
            t = d == 0 ? 1e-4f : float(std::min(d, 1e7));  // (just above 0: its update runs the recovery)
        } else {
            return {false, "seconds is a number, 0 or more, or \"forever\""};
        }
        wr32(obj + 0x104, std::bit_cast<u32>(t));
        return {true, ""};
    };
    world["is_stunned"] = [](double hd) {
        bool craft = false;
        const u32 obj = ionObject(objectArg(hd, &craft));
        return obj != 0 && !craft && pkf(obj + 0x104) > 0;
    };

    // ---- health and speed of any object (API 2.0 phase 2, G5-G7, 2026-12-11) ----
    // h: a handle (world.spawn's, a game handle: object_hit's, weapon_fire's) or an object address; your craft too.
    // AI objects: health obj+0xE4 (s32), speed +0xC0 and velocity +0xB4 (world units a second, AiSetSpeed? /
    // AiApplyVelocity?). Your craft: health +0x6F4 (float), its full health from its config (+0x37C)+0xF4.
    world["get_health"] = [](double hd, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return noObject(ts);
        if (craft) return {sol::make_object(ts, double(finite0(pkf(obj + 0x6F4)))), nilOf(ts)};
        return {sol::make_object(ts, double(s32(pk32(obj + 0xE4)))), nilOf(ts)};
    };
    world["get_max_health"] = [](double hd, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return noObject(ts);
        if (craft) return {sol::make_object(ts, double(healthMax(obj))), nilOf(ts)};
        return {sol::make_object(ts, double(maxHpOf(obj))), nilOf(ts)};
    };
    // world.set_health(h, hp): health now (above 0; to kill use world.damage or world.destroy, so it dies its own way).
    // Above its full health raises world.get_max_health with it. true, or false and why
    world["set_health"] = [](double hd, double hp) -> std::tuple<bool, std::string> {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return {false, "no such object"};
        if (!std::isfinite(hp) || hp <= 0) return {false, "health must be above 0 (world.damage or world.destroy kill it)"};
        hp = std::min(hp, 1e6);
        if (craft) {
            wr32(obj + 0x6F4, std::bit_cast<u32>(float(hp)));
            return {true, ""};
        }
        const s32 v = s32(std::lround(std::max(1.0, hp)));
        raiseMax(obj, maxHpOf(obj));  // (its full health before the change stays known)
        wr32(obj + 0xE4, u32(v));
        raiseMax(obj, v);
        if (::rt::objects::wingmanMaxHealth(obj) > 0)  // (a wingman: the game's own full health too, G13)
            ::rt::objects::setWingmanMaxHealth(obj, maxHpOf(obj));
        return {true, ""};
    };
    world["get_speed"] = [](double hd, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return noObject(ts);
        return {sol::make_object(ts, double(craft ? s_speed : finite0(pkf(obj + 0xC0)))), nilOf(ts)};
    };
    // world.set_speed_scale(h, k) / world.get_speed_scale(h) (G8): an AI object's movement runs k times as fast
    // (0.1 to 10; 1 = normal): it flies, turns and speeds up k times as fast, so it keeps its turns' size. The game's own
    // speed values are not changed (world.get_speed reads its unscaled speed). A flight group's handle scales the group
    // (its OBJflock::Update) and its members; a path rider (path.follow) rides k times as fast. Not your craft. Until it
    // dies, the mission ends or Lua reloads. true, or false and why
    world["set_speed_scale"] = [](double hd, double k) -> std::tuple<bool, std::string> {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return {false, "no such object"};
        if (craft) return {false, "not your craft (AI objects only)"};
        if (!std::isfinite(k) || k < 0.1 || k > 10.0) return {false, "scale must be 0.1 to 10"};
        std::vector<u32> all = ::rt::worldspawn::flockMembers(obj);  // (a flight group: its leader and every member)
        all.push_back(obj);
        if (k != 1.0 && s_speedScale.size() + all.size() > 4096) return {false, "too many (4096)"};
        for (const u32 o : all) {
            if (k == 1.0) s_speedScale.erase(o);
            else s_speedScale[o] = {pk32(o + 0x14), float(k)};
        }
        return {true, ""};
    };
    world["get_speed_scale"] = [](double hd, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return noObject(ts);
        return {sol::make_object(ts, double(speedScale(obj))), nilOf(ts)};
    };
    // world.set_weapons_on(h, on [, kind]) / world.is_weapons_on(h [, kind]): an AI object stops firing (false) or fires
    // again (true). kind "laser", "ion", "missile" or "bomb" (none = all of them). Every shot of the game's own AI is
    // stopped, and weapon.launch's; Lua's weapon.fire / weapon.auto shots still go (API 2.5); its fire sound may play. A flight group's handle sets the group's
    // members too. Not your craft (player.set_ammo). Until it dies, the mission ends or Lua reloads. A script that
    // counts weapon_fire and turns the weapon off at its limit gives an object ammo (the game's AI has none)
    auto weaponBits = [](const sol::optional<std::string>& kind, u32* bits) {
        if (!kind) return *bits = kAllWeapons, true;
        if (*kind == "laser") return *bits = 1u << kFireLaser, true;
        if (*kind == "ion") return *bits = 1u << kFireIon, true;
        if (*kind == "missile") return *bits = 1u << kFireMissile, true;
        if (*kind == "bomb") return *bits = 1u << kFireBomb, true;
        return false;
    };
    world["set_weapons_on"] = [weaponBits](double hd, bool on, sol::optional<std::string> kind) -> std::tuple<bool, std::string> {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return {false, "no such object"};
        if (craft) return {false, "not your craft (player.set_ammo)"};
        u32 bits = 0;
        if (!weaponBits(kind, &bits)) return {false, "kind must be laser, ion, missile or bomb"};
        std::vector<u32> all = ::rt::worldspawn::flockMembers(obj);  // (a flight group: its leader and every member)
        all.push_back(obj);
        for (const auto& [g, owner] : ::rt::objects::gunsOf(obj))  // (a blockade runner: its gun mounts, own objects)
            if (std::find(all.begin(), all.end(), owner) == all.end()) all.push_back(owner);
        if (!on && s_gunsOff.size() + all.size() > 4096) return {false, "too many (4096)"};
        for (const u32 o : all) {
            const u32 h = pk32(o + 0x14);
            if (!on) s_gunsOff[h] |= bits;
            else if (const auto it = s_gunsOff.find(h); it != s_gunsOff.end() && !(it->second &= ~bits)) s_gunsOff.erase(it);
        }
        return {true, ""};
    };
    // weapon.get_gun_stats(h [, index]) / weapon.set_gun_stats(h, index or nil, {...}) (phase 3, 2026-12-12): an
    // object's AI guns (obj +0xE8 list, guns.h). Each gun block (AiGunInit? 7FCDE874, from the level record's gun block,
    // RecordTargetConfig? 7FC219E8): range +0x8C, aim cone +0x88 (cos of the angle off its aim it still fires at), burst
    // +0x94 (u8 shots), shot gap +0x9C / burst gap +0xA0 (s; the profile flag +0x658 bit 0x200 made them x0.33), random
    // extra wait +0xA4 (x gap x 0..1), ammo +0x98 (s16: -1 unlimited; AiGunFire? 7FCDEF58 counts it down per shot, 0 =
    // no fire). A flight group's handle: its members' guns; a blockade runner's: its two gun mounts' (runner +0x454 /
    // +0x458 handles, OBJblockadeRunnerSlaveGun). Aim: gun +0xB0 = how far AiGunAimFix? 7FCDF0E8 bends a shot toward
    // its target (rad, record gun block +0x20); a turret's lead +0x230 = the bolt speed TurretUpdate aims ahead with
    // (LeadPoint? 7FC0BBE4; 0 = aims where the target is now: the runner's guns, 7FD95E1C never sets it).
    // Written at once, kept until the object dies.
    // (objects.h gunStat / setGunStat / gunsOf: the same numbers the Gun* stats keys and EDIT STATS use)
    namespace ob = ::rt::objects;
    // the objects whose guns a handle means: a flight group's members, else itself
    auto gunTargets = [](double hd, bool* flock) {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        std::vector<u32> all;
        if (!obj || craft) return all;
        all = ::rt::worldspawn::flockMembers(obj);
        *flock = !all.empty();
        if (all.empty()) all.push_back(obj);
        return all;
    };
    auto gunTable = [](sol::state_view lv, u32 g, int index, u32 owner) {
        sol::table t = lv.create_table();
        t["index"] = index;
        for (int k = 0; k < ob::kGunStatN; k++) {
            if (k == ob::kGunLead && !::rt::turret::isTurret(owner)) continue;  // (turrets only)
            const double v = ob::gunStat(g, owner, k);
            if (k == ob::kGunBurst || k == ob::kGunAmmo) t[ob::kGunStatNames[k]] = int(v);
            else t[ob::kGunStatNames[k]] = v;
        }
        return t;
    };
    sol::table weapon = ::rt::lua::apiTable(lua.lua_state(), "weapon");
    weapon["get_gun_stats"] = [gunTargets, gunTable](double hd, sol::optional<int> index, sol::this_state ts) -> Pair {
        sol::state_view lv(ts);
        bool flock = false;
        const std::vector<u32> targets = gunTargets(hd, &flock);
        if (targets.empty()) return {nilOf(ts), sol::make_object(ts, "no such AI object")};
        // (a flight group: its first member's guns; a runner: its gun mounts' after its own, numbered on)
        const std::vector<std::pair<u32, u32>> guns = ob::gunsOf(targets.front());
        if (guns.empty()) return {nilOf(ts), sol::make_object(ts, "it has no AI guns")};
        if (index) {
            if (*index < 1 || *index > int(guns.size())) return {nilOf(ts), sol::make_object(ts, "no such gun")};
            return {sol::make_object(ts, gunTable(lv, guns[*index - 1].first, *index, guns[*index - 1].second)), nilOf(ts)};
        }
        sol::table out = lv.create_table();
        for (int i = 0; i < int(guns.size()); i++) out[i + 1] = gunTable(lv, guns[i].first, i + 1, guns[i].second);
        return {sol::make_object(ts, out), nilOf(ts)};
    };
    weapon["set_gun_stats"] = [gunTargets](double hd, sol::object index, sol::table t) -> std::tuple<bool, std::string> {
        bool flock = false;
        const std::vector<u32> targets = gunTargets(hd, &flock);
        if (targets.empty()) return {false, "no such AI object (not your craft)"};
        int only = 0;
        if (index.is<int>()) only = index.as<int>();
        else if (index.valid() && index.get_type() != sol::type::lua_nil) return {false, "index must be a number or nil (all guns)"};
        static const double kLo[ob::kGunStatN] = {0, 0, 1, 0, 0, 0, -1, 0, 0};
        static const double kHi[ob::kGunStatN] = {1e6, 180, 255, 600, 600, 10, 32767, 180, 100000};
        bool has[ob::kGunStatN] = {};
        double val[ob::kGunStatN] = {};
        for (int k = 0; k < ob::kGunStatN; k++) {
            const char* name = ob::kGunStatNames[k];
            const sol::object o = t[name];
            if (!o.valid() || o.get_type() == sol::type::lua_nil) continue;
            if (!o.is<double>()) return {false, std::string(name) + " must be a number"};
            val[k] = o.as<double>();
            if (!std::isfinite(val[k]) || val[k] < kLo[k] || val[k] > kHi[k]) return {false, std::string(name) + " out of range"};
            has[k] = true;
        }
        // (gun numbers as weapon.get_gun_stats gives them: a runner's mounts numbered on after its own; every member of
        // a flight group numbers its own guns from 1)
        int n = 0;
        for (const u32 o : targets) {
            const std::vector<std::pair<u32, u32>> guns = ob::gunsOf(o);
            for (int i = 0; i < int(guns.size()); i++) {
                if (only && i + 1 != only) continue;
                for (int k = 0; k < ob::kGunStatN; k++)
                    if (has[k]) ob::setGunStat(guns[i].first, guns[i].second, k, val[k]);
                n++;
            }
        }
        if (!n) return {false, only ? "no such gun" : "it has no AI guns"};
        return {true, ""};
    };
    // weapon.set_gun_fire(h, kind [, {index, damage, sound}]) / weapon.get_gun_fire(h [, index]) (2026-12-15, research
    // TURRET-GUNS.md 5B): an AI gun launches a homing missile ("homing", at its own target), torpedo ("proton"),
    // cluster missile ("cluster"), bomb ("bomb") or ion bolt ("ion") from its muzzle instead of its own shot; "laser"
    // = its own again. Its aim, targets, range and burst timing stay the gun's (weapon.set_gun_stats). Until the mission
    // ends. (guns.h GunLaunch, hardpoints.cpp gunLaunch, world_spawn.cpp hle_AiGunFire)
    weapon["set_gun_fire"] = [gunTargets](double hd, const std::string& kind, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        namespace gn = ::rt::guns;
        gn::GunLaunch l;
        static const std::pair<const char*, gn::Launch> kKinds[] = {{"laser", gn::Launch::Own}, {"homing", gn::Launch::Homing},
                                                                    {"proton", gn::Launch::Proton}, {"cluster", gn::Launch::Cluster},
                                                                    {"bomb", gn::Launch::Bomb}, {"ion", gn::Launch::Ion}};
        bool known = false;
        for (const auto& [n, k] : kKinds)
            if (kind == n) l.kind = k, known = true;
        if (!known) return {false, "kind: laser, homing, proton, cluster, bomb or ion"};
        int only = 0;
        if (opts) {
            only = opts->get_or("index", 0);
            const double dmg = opts->get_or("damage", 0.0);
            if (!std::isfinite(dmg) || dmg < 0 || dmg > 100000) return {false, "damage out of range"};
            l.damage = int(dmg);
            const double snd = opts->get_or("sound", -1.0);
            if (snd >= 0 && snd < 0x10000) l.sound = u32(snd);
            // (bolts can shoot its missiles down: shoot_down.h, as a weapon file's Destroyable / MissileHealth / HitRadius)
            l.shootDown.on = opts->get_or("destroyable", false);
            const double hp = opts->get_or("missile_health", l.shootDown.health), r = opts->get_or("hit_radius", l.shootDown.radius);
            if (!std::isfinite(hp) || hp <= 0 || hp > 100000) return {false, "missile_health out of range"};
            if (!std::isfinite(r) || r <= 0 || r > 1000) return {false, "hit_radius out of range"};
            l.shootDown.health = hp, l.shootDown.radius = r;
        }
        bool flock = false;
        const std::vector<u32> targets = gunTargets(hd, &flock);
        if (targets.empty()) return {false, "no such AI object (not your craft)"};
        int n = 0;
        for (const u32 o : targets) {
            const std::vector<std::pair<u32, u32>> guns = ob::gunsOf(o);
            for (int i = 0; i < int(guns.size()); i++)
                if (!only || i + 1 == only) gn::setLaunch(guns[i].first, guns[i].second, l), n++;
        }
        if (!n) return {false, only ? "no such gun" : "it has no AI guns"};
        return {true, ""};
    };
    weapon["get_gun_fire"] = [gunTargets](double hd, sol::optional<int> index, sol::this_state ts) -> Pair {
        bool flock = false;
        const std::vector<u32> targets = gunTargets(hd, &flock);
        if (targets.empty()) return {nilOf(ts), sol::make_object(ts, "no such AI object")};
        const std::vector<std::pair<u32, u32>> guns = ob::gunsOf(targets.front());
        const int i = index.value_or(1);
        if (i < 1 || i > int(guns.size())) return {nilOf(ts), sol::make_object(ts, guns.empty() ? "it has no AI guns" : "no such gun")};
        return {sol::make_object(ts, ::rt::guns::launchName(::rt::guns::launchOf(guns[size_t(i - 1)].first).kind)), nilOf(ts)};
    };
    world["is_weapons_on"] = [weaponBits](double hd, sol::optional<std::string> kind, sol::this_state ts) -> Pair {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return noObject(ts);
        u32 bits = 0;
        if (!weaponBits(kind, &bits)) return {nilOf(ts), sol::make_object(ts, "kind must be laser, ion, missile or bomb")};
        const auto it = s_gunsOff.find(pk32(obj + 0x14));
        return {sol::make_object(ts, it == s_gunsOff.end() || !(it->second & bits)), nilOf(ts)};
    };
    // world.get_velocity(h) -> x, y, z (world units a second), or nil and why
    world["get_velocity"] = [](double hd, sol::this_state ts) -> std::tuple<sol::object, sol::object, sol::object> {
        bool craft = false;
        const u32 obj = objectArg(hd, &craft);
        if (!obj) return {nilOf(ts), sol::make_object(ts, "no such object"), nilOf(ts)};
        return {sol::make_object(ts, double(finite0(pkf(obj + 0xB4)))), sol::make_object(ts, double(finite0(pkf(obj + 0xB8)))),
                sol::make_object(ts, double(finite0(pkf(obj + 0xBC))))};
    };

    player["get_health"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 craft = craftNow();
        if (!craft) return {nilOf(ts), nilOf(ts)};
        const float hp = pkf(craft + 0x6F4);
        return {sol::make_object(ts, std::isfinite(hp) ? double(hp) : 0.0), sol::make_object(ts, double(healthMax(craft)))};
    };
    // player.set_health(hp): your craft's health now (above 0, at most 10 x its full health). true, or false and why
    player["set_health"] = [](double hp) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "not in a mission"};
        if (!std::isfinite(hp) || hp <= 0) return {false, "health must be above 0 (player.destroy blows the craft up)"};
        const float full = healthMax(craft);
        wr32(craft + 0x6F4, std::bit_cast<u32>(float(std::min(hp, full > 0 ? 10.0 * full : 1e6))));
        return {true, ""};
    };
    // player.destroy(): your craft blows up on the spot, its own way (CraftDestroy, as the debug Destroy;
    // 2026-12-05: trigger zones such as "Death Star fire" that hit you instantly). true, or false with no craft
    player["destroy"] = [] {
        const u32 craft = craftNow();
        if (!craft) return false;
        rt::track::destroyObject(craft, rt::track::DestroyMode::Instant);
        return true;
    };
    // player.set_lives(n): the lives counter now (1-9; a death at 1 ends the game, as the game's own last life).
    // Original missions only (a custom level respawns you anyway). true, or false and why
    player["set_lives"] = [](int n, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!craftNow()) return {false, sol::make_object(ts, "not in a mission")};
        if (!rt::level::currentId().empty()) return {false, sol::make_object(ts, "a custom level: lives don't count there")};
        n = std::clamp(n, 1, 9);
        wr8(kLives, u32(n));
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    player["get_lives"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        return sol::make_object(ts, int(pk8(kLives)));
    };
    player["get_state"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return nilOf(ts);
        return sol::make_object(ts, int(pk32(craft + 0x370)));
    };
    player["get_speed"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        return sol::make_object(ts, double(s_speed));
    };
    player["get_boost"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        const float mult = pkf(craft + 0x484);
        t["multiplier"] = std::isfinite(mult) ? double(mult) : 1.0;
        float timer = -1;
        switch (int(pk32(craft + 0x368))) {
        case pc::AWING: timer = pkf(craft + 0x9F0); break;
        case pc::SNOWSPEEDER: timer = pkf(craft + 0xE48); break;
        case pc::T16_SKYHOPPER: timer = pkf(craft + 0xF50); break;
        default: break;
        }
        if (std::isfinite(timer) && timer >= 0.f && timer < 1e6f) {
            t["seconds"] = double(std::min(timer, kBurstReady));
            t["ready"] = timer >= kBurstReady;
        }
        return t;
    };
    player["is_wings_closed"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return nilOf(ts);
        switch (int(pk32(craft + 0x368))) {
        case pc::XWING: return sol::make_object(ts, pk8(craft + 0xC44) != 0);
        case pc::BWING: return sol::make_object(ts, pk8(craft + 0x9F0) != 0);
        case pc::RUDI: return sol::make_object(ts, pk8(craft + 0xA14) != 0);
        default: return nilOf(ts);
        }
    };
    player["is_guns_on"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return nilOf(ts);
        return sol::make_object(ts, pk8(craft + 0x6FB) != 0);
    };
    player["get_ammo"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 craft = craftNow();
        if (!craft) return {nilOf(ts), nilOf(ts)};
        for (const Weapon& w : s_weapons) {
            if (w.craft != craft || !guestPtr(w.weapon)) continue;
            const u32 max = pk32(w.weapon + 4);
            if (max == 0 || max > 1000) continue;  // (unlimited: the lasers)
            return {sol::make_object(ts, int(pk32(w.weapon))), sol::make_object(ts, int(max))};
        }
        return {nilOf(ts), nilOf(ts)};
    };
    // player.set_ammo(n): the secondary weapon's count now (0 to its max; the lasers are unlimited). true, or false and why
    player["set_ammo"] = [](double n) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow();
        if (!craft) return {false, "not in a mission"};
        if (!std::isfinite(n)) return {false, "not a number"};
        for (const Weapon& w : s_weapons) {
            if (w.craft != craft || !guestPtr(w.weapon)) continue;
            const u32 max = pk32(w.weapon + 4);
            if (max == 0 || max > 1000) continue;
            wr32(w.weapon, u32(std::clamp(std::lround(n), 0L, long(max))));
            return {true, ""};
        }
        return {false, "the craft has no secondary weapon with ammo"};
    };
    // player.get_laser_power() -> 0..1: the laser power bar (charge; a shot at 1 is a full-power shot), nil without a craft
    // that has lasers. player.set_laser_power(x): sets it (0..1). (LaserChargeUpdate 7FC39198, objects.cpp)
    player["get_laser_power"] = [](sol::this_state ts) -> sol::object {
        const u32 b = craftNow() ? ::rt::objects::playerLaserBlock() : 0;
        if (!b) return nilOf(ts);
        return sol::make_object(ts, double(std::clamp(finite0(pkf(b + 0x14)), 0.f, 1.f)));
    };
    player["set_laser_power"] = [](double x) -> std::tuple<bool, std::string> {
        const u32 b = craftNow() ? ::rt::objects::playerLaserBlock() : 0;
        if (!b) return {false, "no craft with lasers"};
        if (!std::isfinite(x)) return {false, "not a number"};
        wr32(b + 0x14, std::bit_cast<u32>(float(std::clamp(x, 0.0, 1.0))));
        return {true, ""};
    };
    // player.get_ion_charge() -> charge 0..1 (1 = a full charge; 0 when the button isn't held past the start), and
    // whether it is charging now; nil for a craft with no charged shot. player.set_ion_charge(x): while charging, the
    // charge now (0..1: a mod can fill it at once or hold it back). true, or false and why
    player["get_ion_charge"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 craft = craftNow(), b = craft ? chargeBlock(craft) : 0;
        if (!b) return {nilOf(ts), nilOf(ts)};
        const bool charging = pk8(b + 0x0E) != 0;
        const float x = charging ? (finite0(pkf(b + 0x10)) - chargeStartOf(craft)) / chargeFull(craft) : 0.f;
        return {sol::make_object(ts, double(std::clamp(x, 0.f, 1.f))), sol::make_object(ts, charging)};
    };
    player["set_ion_charge"] = [](double x) -> std::tuple<bool, std::string> {
        const u32 craft = craftNow(), b = craft ? chargeBlock(craft) : 0;
        if (!b) return {false, "the craft has no charged shot"};
        if (!std::isfinite(x)) return {false, "not a number"};
        if (pk8(b + 0x0E) == 0) return {false, "not charging (hold the fire button)"};
        wr32(b + 0x10, std::bit_cast<u32>(float(chargeStartOf(craft) + std::clamp(x, 0.0, 1.0) * chargeFull(craft))));
        return {true, ""};
    };
    // player.set_charged_shot(mode [, hum = true]) (2026-12-20, CHARGED-SHOT.md): what holding the secondary (B) does
    // on your craft, over its file's "ChargedShot", until Lua reloads: "native" / "ion" (the ion crafts' own cannon,
    // any other craft a generic charged ion shot), "none" (a hold is a tap), "lua" (it charges, nothing fires: your
    // mod acts on charge_release), nil = the file's again. hum false: no charge hum (the mod plays its own).
    // player.get_charged_shot() -> the mode in use, nil without a craft. Events: charge_start, charge (every charging
    // frame: e.charge 0..1, e.time s, e.full), charge_release (e.charge, e.time, e.full, e.fired, e.mode)
    player["set_charged_shot"] = [](sol::optional<std::string> mode, sol::optional<bool> hum) -> std::tuple<bool, std::string> {
        if (!::rt::charged::setMode(mode.value_or(""), hum.value_or(true)))
            return {false, "the mode is \"native\", \"ion\", \"none\" or \"lua\" (nil: the craft file's)"};
        return {true, ""};
    };
    player["get_charged_shot"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        const std::string m = craft ? ::rt::charged::modeName(craft) : std::string();
        return m.empty() ? nilOf(ts) : sol::make_object(ts, m);
    };
    player["is_cockpit"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        if (!guestPtr(pk32(kCameraPtr))) return nilOf(ts);
        return sol::make_object(ts, cam::cockpitView());
    };
    // ---- player skin (weapon_models attachPlayer; thread "RS1 craft swap mod", 2026-12-08) -------------------------
    // player.skin{ model = "rs1_xwing", scale = 1, rotate = {x, y, z}, offset = {left, up, forward} }: that model
    // (objects\models\<model>.glb or one rs1.import made) drawn instead of your craft, outside the cockpit view.
    // player.skin(nil): your craft again. Dropped by itself when your craft changes (swap, respawn): put it on again.
    // true, or false and why
    player["skin"] = [](sol::object spec, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (!spec.valid() || spec.get_type() == sol::type::lua_nil || (spec.is<bool>() && !spec.as<bool>())) {
            wmodels::detachPlayer();
            return {true, nilOf(ts)};
        }
        if (!spec.is<sol::table>()) return {false, sol::make_object(ts, "player.skin wants a table or nil")};
        const u32 craft = craftNow();
        if (!craft) return {false, sol::make_object(ts, "no player craft")};
        sol::table t = spec.as<sol::table>();
        rt::objects::ModelRef m;
        m.name = t.get_or<std::string>("model", "");
        if (m.name.empty()) return {false, sol::make_object(ts, "player.skin: no model")};
        m.scale = t.get_or("scale", 1.0);
        if (!std::isfinite(m.scale) || m.scale <= 0) m.scale = 1;
        const auto vec3 = [&](const char* key, double out[3]) {
            const sol::object o = t[key];
            if (!o.is<sol::table>()) return;
            const sol::table v = o.as<sol::table>();
            for (int i = 0; i < 3; i++) {
                const double d = v.get_or(i + 1, 0.0);
                out[i] = std::isfinite(d) ? d : 0.0;
            }
        };
        vec3("rotate", m.rot);
        vec3("offset", m.offset);
        if (!wmodels::attachPlayer(craft, m)) return {false, sol::make_object(ts, "no model " + m.name + " (or it could not be read)")};
        return {true, nilOf(ts)};
    };
    // player.is_skinned(): a skin is on your craft now
    player["is_skinned"] = [] {
        const u32 craft = craftNow();
        return craft != 0 && wmodels::playerSkinned(craft);
    };

    // ---- rs1: Rogue Squadron 3D (PC) crafts from the player's own install (rs1_import.cpp) -----------------------------
    // rs1.import(): reads DATA.HDR / DATA.DAT from the Rogue Squadron 3D folder chosen in the launcher (GAME > Game
    // paths; game_paths.h), makes the .glb files in <user folder>\imported\rs1\ (once: kept until DATA.DAT changes) and
    // registers them as models. -> true, { [craft id] = model name, ... }  or  false, why
    // rs1.crafts(): { {id = "xwing", model = "rs1_xwing"}, ... } the crafts it converts
    sol::table rs1 = lua.create_named_table("rs1");
    rs1["import"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string folder = gamepaths::path(gamepaths::Game::Rs1);
        if (folder.empty()) return {false, sol::make_object(ts, std::string("no Rogue Squadron 3D folder set (launcher GAME > Game paths)"))};
        const rs1import::Result r = rs1import::ensure(folder);
        if (!r.ok) return {false, sol::make_object(ts, r.why)};
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        for (const std::string& id : r.models)
            for (const rs1import::Craft& c : rs1import::crafts())
                if (id == c.id) t[id] = std::string(c.model);
        return {true, t};
    };
    rs1["crafts"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        int n = 0;
        for (const rs1import::Craft& c : rs1import::crafts()) {
            sol::table e = lv.create_table();
            e["id"] = std::string(c.id), e["model"] = std::string(c.model);
            t[++n] = e;
        }
        return t;
    };

    // ---- games: other games' files chosen in the launcher (GAME > Game paths; game_paths.h) ----------------------------
    // games.available(id) -> true  or  false, why      id: "rebel_strike" or "rs1"
    // games.list() -> { {id = "rebel_strike", title = "Rebel Strike", available = true, what = "..."}, ... }
    // Mods never see the paths themselves; mod.json "needs": ["rebel_strike"] keeps a mod off until its game is set.
    sol::table games = lua.create_named_table("games");
    games["available"] = [](const std::string& name) -> std::tuple<bool, sol::optional<std::string>> {
        gamepaths::Game g;
        if (!gamepaths::fromId(name, g)) return {false, std::string("unknown game \"" + name + "\" (rebel_strike, rs1)")};
        std::string why;
        if (gamepaths::available(g, &why)) return {true, sol::nullopt};
        return {false, why};
    };
    games["list"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        for (int i = 0; i < int(gamepaths::Game::Count); i++) {
            const auto g = gamepaths::Game(i);
            std::string why, what;
            sol::table e = lv.create_table();
            e["id"] = std::string(gamepaths::id(g));
            e["title"] = std::string(gamepaths::title(g));
            e["available"] = gamepaths::available(g, &why, &what);
            e["what"] = what;
            t[i + 1] = e;
        }
        return t;
    };
    // rs: the Rebel Strike disc chosen in the launcher
    // rs.available() -> true  or  false, why
    // rs.files([prefix]) -> { "Rogue3/data.dat", ... } the disc's file names (starting with prefix, any case)  or  nil, why
    // rs.exists(name) -> bool
    sol::table rs = lua.create_named_table("rs");
    rs["available"] = []() -> std::tuple<bool, sol::optional<std::string>> {
        std::string why;
        if (gamepaths::available(gamepaths::Game::RebelStrike, &why)) return {true, sol::nullopt};
        return {false, why};
    };
    rs["files"] = [](sol::optional<std::string> prefix, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::vector<std::string> names;
        std::string why;
        if (!gamepaths::rsFiles(names, why)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        std::string pre = prefix.value_or("");
        for (char& c : pre) c = char(tolower(static_cast<unsigned char>(c)));
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        int n = 0;
        for (const std::string& name : names) {
            if (!pre.empty()) {
                if (name.size() < pre.size()) continue;
                bool ok = true;
                for (size_t k = 0; k < pre.size() && ok; k++) ok = char(tolower(static_cast<unsigned char>(name[k]))) == pre[k];
                if (!ok) continue;
            }
            t[++n] = name;
        }
        return {sol::make_object(ts, t), sol::make_object(ts, sol::lua_nil)};
    };
    rs["exists"] = [](const std::string& name) {
        uint64_t size = 0;
        return gamepaths::rsFileSize(name, size);
    };
    // rs.import(name) -> "rs:<name>", "model" / "sound"  or  nil, why: makes a Rebel Strike model ("SFXSonicMine") or sound
    // event ("player_jsf_sonic_mine_xplo") from the disc into <user folder>\imported\rebel_strike\ (once; rs_import.h)
    // and registers it: "rs:<name>" then works as a model / sound file name. Object files naming "rs:<name>" need no call.
    // rs.models() / rs.sounds() -> { name, ... }  or  nil, why: every model / sound event name on the disc
    rs["import"] = [](const std::string& name, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const rsimport::Made m = rsimport::import(name);
        if (m.kind == rsimport::Kind::None) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, m.why)};
        return {sol::make_object(ts, "rs:" + name), sol::make_object(ts, std::string(m.kind == rsimport::Kind::Model ? "model" : m.kind == rsimport::Kind::Texture ? "texture" : "sound"))};
    };
    auto rsList = [](bool models, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::vector<std::string> names;
        std::string why;
        const std::filesystem::path dir = rsimport::cacheDir();
        const bool ok = models ? (!dir.empty() && rsimport::modelNames(dir, names, why)) : rsimport::soundNames(names, why);
        if (!ok) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why.empty() ? std::string("no user folder") : why)};
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        for (size_t i = 0; i < names.size(); i++) t[i + 1] = names[i];
        return {sol::make_object(ts, t), sol::make_object(ts, sol::lua_nil)};
    };
    rs["models"] = [rsList](sol::this_state ts) { return rsList(true, ts); };
    rs["sounds"] = [rsList](sol::this_state ts) { return rsList(false, ts); };

    sol::table wingmen = lua.create_named_table("wingmen");
    wingmen["list"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        int n = 0;
        for (int i = 0; i < int(std::size(s_wing)); i++) {
            const Wing& w = s_wing[i];
            if (!w.obj) continue;
            sol::table e = lv.create_table();
            e["slot"] = i + 1;
            e["handle"] = double(w.handle);
            e["extra"] = i >= 2;
            e["class"] = int(classOf(w.obj));
            e["health"] = double(w.hp);
            e["max"] = double(w.maxSeen);
            e["alive"] = w.alive;
            t[++n] = e;
        }
        return t;
    };

    sol::table mission = lua.create_named_table("mission");
    mission["stats"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        const u32 shots = pk32(kStats + 0x00), shots2 = pk32(kStats + 0x04), hits = pk32(kStats + 0x0C);
        const float time = pkf(kStats + 0x24);
        t["time"] = std::isfinite(time) ? double(time) : 0.0;
        t["shots"] = int(shots), t["other_shots"] = int(shots2), t["hits"] = int(hits);
        t["accuracy"] = shots + shots2 ? 100.0 * hits / double(shots + shots2) : 0.0;
        t["enemies"] = int(pk32(kStats + 0x10)), t["kills"] = int(pk32(kStats + 0x14));
        t["friendlies"] = int(pk32(kStats + 0x18)), t["friendlies_lost"] = int(pk32(kStats + 0x1C));
        t["lives_lost"] = int(pk32(kStats + 0x20));
        const float tcs = pkf(kStats + 0x2C);
        t["targeting_uses"] = int(pk32(kStats + 0x28)), t["targeting_seconds"] = std::isfinite(tcs) ? double(tcs) : 0.0;
        t["targeting"] = medalNow().targeting;            // (API 2.5: the medal score, StatsTargeting)
        t["endurance"] = int(pk32(kStats + 0x54));         // (API 2.5: Endurance's medal count, stats +0x54)
        return t;
    };
    // mission.get_medal_requirements([mission]) (API 2.5): { bronze = {time, kills, accuracy, friendlies_lost or
    // endurance, lives_lost, targeting}, silver, gold } for mission 0..17 (default: the one being played): time =
    // most seconds, kills / accuracy (%) / targeting (score) / endurance = least, friendlies_lost / lives_lost = most.
    // nil, why: no such mission, or a custom level (no medals)
    mission["get_medal_requirements"] = [](sol::optional<int> which, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        int m = which.value_or(-1);
        if (!which) {
            if (!rt::level::currentId().empty()) return {nilOf(ts), sol::make_object(ts, "a custom level has no medals")};
            m = medalMission();
        }
        if (m < 0 || m >= 18) return {nilOf(ts), sol::make_object(ts, "mission 0..17")};
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        for (int k = 0; k < 3; k++) t[kMedalNames[k]] = medalReqTable(lv, kMedals[m][k]);
        t["mission"] = m;
        return {sol::make_object(ts, t), nilOf(ts)};
    };
    // mission.get_medal_progress() (API 2.5): the medal your stats earn now, as the results screen would give it:
    // { medal = "gold" / "silver" / "bronze" / nil, mission, time, kills, accuracy, friendlies_lost, endurance,
    // lives_lost, targeting, next = the next better medal's name or nil, missing = { "time", "kills", ... } what that
    // one still needs (time / lives / friendlies: already over its limit) }. nil, why: not in an original mission
    mission["get_medal_progress"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (!craftNow()) return {nilOf(ts), sol::make_object(ts, "not in a mission")};
        if (!rt::level::currentId().empty()) return {nilOf(ts), sol::make_object(ts, "a custom level has no medals")};
        const int m = medalMission();
        if (m < 0 || m >= 18) return {nilOf(ts), sol::make_object(ts, "no medals for this mission")};
        const MedalNow now = medalNow();
        const bool endurance = m == 15;
        int got = -1;
        for (int k = 2; k >= 0 && got < 0; k--)
            if (medalMisses(kMedals[m][k], now, endurance).empty()) got = k;
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        if (got >= 0) t["medal"] = kMedalNames[got];
        t["mission"] = m;
        t["time"] = now.time, t["kills"] = now.kills, t["accuracy"] = now.accuracy;
        t["friendlies_lost"] = now.friendliesLost, t["endurance"] = now.endurance;
        t["lives_lost"] = now.livesLost, t["targeting"] = now.targeting;
        if (got < 2) {
            t["next"] = kMedalNames[got + 1];
            sol::table miss = lv.create_table();
            int n = 0;
            for (const char* what : medalMisses(kMedals[m][got + 1], now, endurance)) miss[++n] = what;
            t["missing"] = miss;
        }
        return {sol::make_object(ts, t), nilOf(ts)};
    };
    // mission.fail(): an original mission ends lost: your last life goes (lives 1, your craft destroyed), so the game
    // shows its own game over. The infinite lives cheat stops it. Custom levels: level.lose. true, or false and why
    // mission.get_part() (API 2.5): the original mission's script part now (as the debug overlay counts them, 1, 2, ...)
    // and its name from debug\events.txt (nil: unnamed). nil, why outside an original mission
    mission["get_part"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (!originalMission()) return {nilOf(ts), sol::make_object(ts, "not in an original mission")};
        const int part = ::rt::track::scriptPart();
        const std::string n = ::rt::track::partName(discLevel(), part);
        return {sol::make_object(ts, part), n.empty() ? nilOf(ts) : sol::make_object(ts, n)};
    };
    // mission.get_flag(n or name) -> on, its name; mission.set_flag(n or name, on) -> true, or false and why;
    // mission.get_flags() -> { {flag, name}, ... } the flags on now. Flags 0..127 or names from debug\events.txt
    mission["get_flag"] = [](sol::object which, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (!originalMission()) return {nilOf(ts), sol::make_object(ts, "not in an original mission")};
        std::string why;
        const int f = flagArg(which, why);
        if (f < 0) return {nilOf(ts), sol::make_object(ts, why)};
        const std::string n = ::rt::track::flagName(discLevel(), f);
        return {sol::make_object(ts, scriptFlag(f)), n.empty() ? nilOf(ts) : sol::make_object(ts, n)};
    };
    mission["set_flag"] = [](sol::object which, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        if (!originalMission()) return {false, "not in an original mission"};
        std::string why;
        const int f = flagArg(which, why);
        if (f < 0) return {false, why};
        const u32 a = kScriptFlags + u32(f >> 5) * 4, bit = 1u << (f & 31);
        wr32(a, on.value_or(true) ? (pk32(a) | bit) : (pk32(a) & ~bit));
        return {true, ""};
    };
    mission["get_flags"] = [](sol::this_state ts) -> sol::object {
        if (!originalMission()) return nilOf(ts);
        sol::table t = sol::state_view(ts).create_table();
        int n = 0;
        for (int f = 0; f < 128; f++) {
            if (!scriptFlag(f)) continue;
            sol::table e = sol::state_view(ts).create_table();
            e["flag"] = f;
            if (const std::string nm = ::rt::track::flagName(discLevel(), f); !nm.empty()) e["name"] = nm;
            t[++n] = e;
        }
        return t;
    };
    mission["fail"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const u32 craft = craftNow();
        if (!craft) return {false, sol::make_object(ts, "not in a mission")};
        if (!rt::level::currentId().empty()) return {false, sol::make_object(ts, "a custom level: use level.lose")};
        wr8(kLives, 1);
        rt::track::destroyObject(craft, rt::track::DestroyMode::Instant);
        logf("lua", "mission.fail: lives 1, craft destroyed");
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // mission.default_craft(): the craft the loaded original mission starts in ("xwing", ...; MissionDefaultCraft?
    // 7FC45F54 for the mission picked, 0x7FDE8258), or nil (custom levels, missions past 16)
    mission["default_craft"] = [](sol::this_state ts) -> sol::object {
        if (!rt::level::currentId().empty()) return nilOf(ts);
        const u32 m = pk32(GA(0x7FDE8258u));  // (the mission picked: MissionSelectUpdate writes it at launch)
        if (m > 16) return nilOf(ts);
        const u32 part = pk32(GA(0x7FDE8230u));  // (what 7 and 10 ask: a mission part?)
        u32 idx;
        if (m == 7) idx = part == 1 ? 5 : 4;
        else if (m == 10) idx = part <= 1 ? 0 : 6;
        else idx = pk32(GA(0x7FDBEA10u) + m * 4);
        if (idx >= u32(rt::craftswap::kCount)) return nilOf(ts);
        return sol::make_object(ts, rt::craftswap::luaName(int(idx)));
    };
    // ---- play modes on the game's mission select (mission_select.h; 2026-12-05) ----------------------------------
    // missions.add_mode{ id, text, hangar = true }: with any mode added, A on a mission picture asks first
    // ("mission_pick" event; menus\mission_modes.lua shows PLAY NORMAL + the modes). hangar = false: no hangar, the
    // mission's own craft (the game's L+R+A)
    sol::object mo = lua["missions"];
    sol::table missions = mo.is<sol::table>() ? mo.as<sol::table>() : lua.create_named_table("missions");
    missions["add_mode"] = [](sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::missionsel::PlayMode m;
        m.id = t.get_or("id", std::string());
        m.text = t.get_or("text", std::string());
        m.hangar = t.get_or("hangar", true);
        for (char& ch : m.text) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        const std::string why = rt::missionsel::addMode(m);
        if (!why.empty()) return {false, sol::make_object(ts, why)};
        return {true, nilOf(ts)};
    };
    missions["remove_mode"] = [](const std::string& id) { return rt::missionsel::removeMode(id); };
    missions["modes"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        int n = 0;
        for (const auto& m : rt::missionsel::modes()) {
            sol::table e = lv.create_table();
            e["id"] = m.id, e["text"] = m.text, e["hangar"] = m.hangar;
            t[++n] = e;
        }
        return t;
    };
    // missions.start([mode]): the picked mission starts (no mode: PLAY NORMAL). true, or false and why
    missions["start"] = [](sol::optional<std::string> mode, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = rt::missionsel::play(mode.value_or(""));
        if (!why.empty()) return {false, sol::make_object(ts, why)};
        return {true, nilOf(ts)};
    };
    missions["cancel"] = [] { rt::missionsel::cancel(); };          // back to the mission select, nothing started
    missions["prompting"] = [] { return rt::missionsel::prompting(); };
    // missions.mode(): the play mode the mission running was started in, nil when normal
    missions["mode"] = [](sol::this_state ts) -> sol::object {
        const std::string& m = rt::missionsel::activeMode();
        return m.empty() ? nilOf(ts) : sol::make_object(ts, m);
    };
    mission["timers"] = [](sol::this_state ts) -> sol::object {
        if (!craftNow()) return nilOf(ts);
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        const u64 run = (u64(pk32(kTimerRunHi)) << 32) | pk32(kTimerRunLo);
        int n = 0;
        for (int i = 0; i < 64; i++) {
            if (!(run >> i & 1)) continue;
            const float left = pkf(kScriptTimers + u32(i) * 4);
            if (!std::isfinite(left)) continue;
            sol::table e = lv.create_table();
            e["id"] = i, e["seconds_left"] = double(left);
            t[++n] = e;
        }
        return t;
    };
}

void reset() {
    s_wantHits = false, s_wantFires = false;
    ::rt::lua::collide::reset();
    s_wantShots = false, s_shots.clear();
    s_hits.clear(), s_fires.clear(), s_damageReqs.clear(), s_invulnerable.clear(), s_minHealth.clear(), s_speedScale.clear(), s_gunsOff.clear();
    s_keepClass.clear(), s_keepHandle.clear();
    rt::missionsel::clearModes();  // (the mods add them again as they load)
    s_events.clear();
    s_destroyed.clear();
    ::rt::charged::reset();
}

bool isEvent(const std::string& name) {
    for (const char* e : kEvents)
        if (name == e) return true;
    return false;
}
void addEvent(const std::string& name, const Callback& fn) {
    if (name == "object_hit") s_wantHits = true;
    if (name == "object_shot") s_wantShots = true;
    if (name == "weapon_fire") s_wantFires = true;
    ::rt::lua::collide::want(name == "player_collide", name == "object_crash");  // (collide_events.cpp)
    s_events.push_back({name, fn});
}

void noteWeapon(u32 craft, u32 weapon) {
    for (Weapon& w : s_weapons)
        if (w.weapon == weapon) return void(w.craft = craft);
    if (s_weapons.size() >= 512) s_weapons.erase(s_weapons.begin(), s_weapons.begin() + 256);
    s_weapons.push_back({craft, weapon});
}

void noteAdded(u32 obj, u32 record) {
    if (!guestPtr(obj) || !guestPtr(record)) return;
    if (s_class.size() >= kMaxTracked) s_class.clear();
    s_class[obj] = pk32(record) >> 16;
}

void noteDamage(u32 obj, bool byPlayer, u32 attacker) {
    if (!guestPtr(obj)) return;
    if (s_hitByPlayer.size() >= kMaxTracked) s_hitByPlayer.clear();
    if (s_lastAttacker.size() >= kMaxTracked) s_lastAttacker.clear();
    s_hitByPlayer[obj] = byPlayer;
    if (attacker != 0xFFFFFFFFu && attacker != 0) s_lastAttacker[obj] = attacker;
}

bool invulnerable(u32 obj) {
    const auto it = s_invulnerable.find(obj);
    return it != s_invulnerable.end() && it->second == pk32(obj + 0x14);
}
bool minHealth(u32 obj, s32& hp) {
    if (s_minHealth.empty()) return false;
    const auto it = s_minHealth.find(obj);
    if (it == s_minHealth.end() || it->second.handle != pk32(obj + 0x14)) return false;
    hp = it->second.hp;
    return true;
}
bool weaponsOff(u32 handle, int weapon) {
    // (Lua's own shots go through: weapon.fire, weapon.auto. API 2.5: world.set_weapons_on replaced weapon.set_ai_fire)
    if (s_gunsOff.empty() || ::rt::worldspawn::firingOnPurposeNow()) return false;
    const auto it = s_gunsOff.find(handle);
    return it != s_gunsOff.end() && (it->second & (1u << weapon));
}
float speedScale(u32 obj) {
    if (s_speedScale.empty()) return 1.f;
    const auto it = s_speedScale.find(obj);
    return it != s_speedScale.end() && it->second.handle == pk32(obj + 0x14) ? it->second.k : 1.f;
}

void noteBaseHealth(u32 obj) {
    if (!guestPtr(obj)) return;
    if (s_maxHp.size() >= kMaxTracked) s_maxHp.clear();
    s_maxHp[obj] = s32(pk32(obj + 0xE4));  // (a new object: what the address held before is gone)
}

void noteHit(u32 obj, u32 attacker, u32 type, s32 before, bool byPlayer, bool stunned) {
    if (guestPtr(obj) && before > 0) raiseMax(obj, before);  // (world.get_max_health: a health set without our notes)
    if (!s_wantHits || !guestPtr(obj) || s_hits.size() >= 512) return;
    Hit h;
    h.obj = obj, h.handle = pk32(obj + 0x14), h.attacker = attacker, h.type = type, h.byPlayer = byPlayer;
    h.health = s32(pk32(obj + 0xE4));
    h.amount = std::max<s32>(0, before - h.health);
    h.ionLeft = s32(pk32(obj + 0x100)), h.stunned = stunned;
    h.cls = classOf(obj);
    s_hits.push_back(h);
}

void noteShot(u32 hit) {
    if (!guestPtr(hit)) return;
    // the collision record: in main memory, or for a laser bolt in the locked cache (LaserBoltsUpdate? runs the bolts
    // there: 0xE000xxxx, which pk32 reads as 0; BUGS-AND-FIXES "object_shot: laser bolts' hit records")
    const u32 rec = pk32(hit + 0x18);
    const bool inCache = rec >= kLockedCache && rec + 0x60 <= kLockedCache + kLockedCacheSize && (rec & 3) == 0;
    if (!guestPtr(rec) && !inCache) return;  // (no record)
    const auto r32 = [&](u32 off) { return inCache ? rd32(rec + off) : pk32(rec + off); };
    if (r32(0x4C) != 0) return;  // (it struck the ground / water, not an object)
    Shot s;
    s.handle = r32(0x58);
    if (s.handle == 0 || s.handle == 0xFFFFFFFFu) return;
    ::rt::boltend::struck(s.handle);
    if (!s_wantShots || s_shots.size() >= 512) return;
    s.attacker = pk32(hit + 4), s.type = pk32(hit + 0xC), s.amount = s32(pk32(hit + 0x10));
    for (u32 k = 0; k < 3; k++) s.pos[k] = bflt(r32(4 * k)), s.normal[k] = bflt(r32(0x24 + 4 * k));
    for (int k = 0; k < 3; k++)
        if (!std::isfinite(s.pos[k]) || !std::isfinite(s.normal[k])) return;
    const u32 craft = craftNow();
    s.byPlayer = craft && s.attacker != 0xFFFFFFFFu && s.attacker == pk32(craft + 0x14);
    s_shots.push_back(s);
}

int s_nextFire = -1;  // (nextFireIs; game thread)
void nextFireIs(int weapon) { s_nextFire = weapon; }

void noteFire(u32 handle, u32 mtx, bool byPlayer, int weapon) {
    if (s_nextFire >= 0) weapon = s_nextFire, s_nextFire = -1;
    if (weapon == kFireLaser || weapon == kFireIon) shipparts::fired(handle, mtx);  // (a custom ship's gun smoke)
    if (!s_wantFires || s_fires.size() >= 512) return;
    Fire f{};
    f.handle = handle, f.player = byPlayer, f.weapon = weapon, f.charge = -1.f;
    if (weapon == kFireIon && byPlayer)  // (your charged ion shot: how charged it was, 0..1)
        if (const u32 craft = craftNow(), b = craft ? chargeBlock(craft) : 0; b)
            f.charge = std::clamp(finite0(pkf(b + 0x518)) / chargeFull(craft), 0.f, 1.f);
    const u32 at = guestPtr(mtx) ? mtx + 0x24 : (byPlayer && craftNow() ? craftNow() + 0xA8 : 0);  // (the player's: its craft)
    if (at) {
        for (int k = 0; k < 3; k++) f.pos[k] = pkf(at + 4 * k);
        f.havePos = std::isfinite(f.pos[0]) && std::isfinite(f.pos[1]) && std::isfinite(f.pos[2]);
    }
    s_fires.push_back(f);
}

void beforeDestroyed(u32 obj) {
    s_destroyingObj = obj;
    s_killsBefore = pk32(kStats + 0x14);
    s_lostBefore = pk32(kStats + 0x1C);
}

bool keepOnDeath(Ctx& c, u32 obj) {
    if (!guestPtr(obj) || (s_keepClass.empty() && s_keepHandle.empty())) return false;
    const int style = ::rt::objects::deathStyle(obj);  // (stats DeathStyle: 1 "explode" never kept, 2 "crash" kept by any rule)
    if (style == 1) return false;
    const u32 handle = pk32(obj + 0x14);
    // its object_destroyed, queued just before (the game counts the kill, StatsObjectDestroyed, then calls Killed)
    Destroyed* queued = nullptr;
    for (auto it = s_destroyed.rbegin(); it != s_destroyed.rend(); ++it)
        if (it->handle == handle) {
            queued = &*it;
            break;
        }
    // its class: the queued kill's (the tracker already counts it destroyed here and answers 0: every capital ship
    // blew up the old way, 2026-12-13), else the tracker's
    const u32 cls = queued && queued->cls ? queued->cls : track::objectClass(obj);
    const Keep* rule = nullptr;
    if (const auto it = s_keepHandle.find(handle); it != s_keepHandle.end()) rule = &it->second;
    else if (const auto k = s_keepClass.find(cls); k != s_keepClass.end()) rule = &k->second;
    if (!rule || (rule->onlyCrash && style != 2)) return false;
    const bool scripted = hasDeathScript(c, obj);
    if (rule->skipScripted && scripted && style != 2) return false;
    if (queued) queued->kept = true, queued->scripted = scripted;
    return true;
}

void afterDestroyed(u32 obj) {
    if (obj != s_destroyingObj || !guestPtr(obj)) return;
    s_destroyingObj = 0;
    const u32 craft = craftNow();
    if (!craft || s_destroyed.size() >= 256) return;
    const u32 team = pk32(obj + 8), mine = pk32(craft + 8);
    Destroyed d;
    const auto c = s_class.find(obj);
    d.cls = c != s_class.end() ? c->second : track::objectClass(obj);
    const auto h = s_hitByPlayer.find(obj);
    d.byPlayer = pk32(kStats + 0x14) > s_killsBefore || (h != s_hitByPlayer.end() && h->second);
    if (c != s_class.end()) s_class.erase(c);
    if (h != s_hitByPlayer.end()) s_hitByPlayer.erase(h);
    d.handle = pk32(obj + 0x14);
    s_gunsOff.erase(d.handle);
    const auto k = s_lastAttacker.find(obj);
    d.killer = k != s_lastAttacker.end() ? k->second : 0xFFFFFFFFu;
    if (k != s_lastAttacker.end()) s_lastAttacker.erase(k);
    s_invulnerable.erase(obj);
    d.friendLost = pk32(kStats + 0x1C) > s_lostBefore;
    d.enemy = (team == 1 || team == 2) && (mine == 1 || mine == 2) && team != mine;
    s_destroyed.push_back(d);
}

// world.damage requests, then the queued object_hit / weapon_fire events (game thread, once a frame)
static void combatFrame(Ctx& c, bool inMission) {
    std::vector<DamageReq> reqs;
    reqs.swap(s_damageReqs);
    std::vector<Hit> hits;
    hits.swap(s_hits);
    std::vector<Fire> fires;
    fires.swap(s_fires);
    std::vector<Shot> shots;
    shots.swap(s_shots);
    if (!inMission) {
        s_invulnerable.clear(), s_lastAttacker.clear(), s_gunsOff.clear();
        return;
    }
    for (const DamageReq& r : reqs) {
        if (!objectOfHandle(c, r.handle)) continue;  // (gone since)
        if (r.ion) {  // (as ObjectDamageByHandle? builds its hit, with type 2: ion)
            const u32 obj = objectOfHandle(c, r.handle), hit = ::rt::control::guestScratch(c);
            const u32 words[7] = {r.attacker, r.attacker, 0, 2, u32(r.amount), 0, 0};
            for (int i = 0; i < 7; i++) wr32(hit + 4 * i, words[i]);
            ::rt::control::guestCall(c, gfn::HitObject, hit, obj);  // HitObject? (hit, object) -> its Damage
        } else {
            if (r.shatter) ::rt::spacedebris::breakApart(c, objectOfHandle(c, r.handle));  // (a TIE's wreck pieces first)
            // ObjectDamageByHandle? (handle, amount, attacker): a hit {attacker, ..., amount} through HitObject?
            ::rt::control::guestCall(c, gfn::ObjectDamageByHandle, r.handle, u32(r.amount), r.attacker);
        }
    }
    sol::state_view lv(state());
    for (const Hit& h : hits) {
        sol::table e = lv.create_table();
        e["handle"] = double(h.handle);
        e["attacker"] = h.attacker == 0xFFFFFFFFu ? -1.0 : double(h.attacker);
        e["amount"] = h.amount;
        e["health"] = h.health;
        e["type"] = int(h.type);
        e["class"] = int(h.cls);
        e["by_player"] = h.byPlayer;
        if (h.type == 2) e["ion"] = true, e["ion_left"] = h.ionLeft, e["stunned"] = h.stunned;
        emit("object_hit", e);
    }
    for (const Fire& f : fires) {
        sol::table e = lv.create_table();
        e["handle"] = double(f.handle);
        e["player"] = f.player;
        e["weapon"] = f.weapon == kFireMissile ? "missile" : f.weapon == kFireBomb ? "bomb" : f.weapon == kFireIon ? "ion" : "laser";
        if (f.havePos) e["x"] = f.pos[0], e["y"] = f.pos[1], e["z"] = f.pos[2];
        if (f.charge >= 0) e["charge"] = double(f.charge);
        emit("weapon_fire", e);
    }
    for (const Shot& s : shots) {
        const u32 obj = objectOfHandle(c, s.handle);
        if (!obj) continue;  // (gone since)
        sol::table e = lv.create_table();
        e["handle"] = double(s.handle);
        e["attacker"] = s.attacker == 0xFFFFFFFFu ? -1.0 : double(s.attacker);
        e["x"] = s.pos[0], e["y"] = s.pos[1], e["z"] = s.pos[2];
        e["nx"] = s.normal[0], e["ny"] = s.normal[1], e["nz"] = s.normal[2];
        e["type"] = int(s.type);
        e["amount"] = s.amount;
        e["class"] = int(classOf(obj));
        e["by_player"] = s.byPlayer;
        emit("object_shot", e);
    }
}

void frame(Ctx& c, bool inMission, double game) {
    if (int level; rt::missionsel::takePick(level)) emit("mission_pick", level);  // (menus: the mission select)
    combatFrame(c, inMission);  // world.damage, object_hit, weapon_fire (with or without a craft: the editor's play)
    ::rt::charged::frame(c);  // (a charge hum of ours left playing stops)
    if (std::vector<::rt::charged::Event> ce = ::rt::charged::takeEvents(); !ce.empty() && inMission) {
        sol::state_view lv(state());  // "charge_start" / "charge" / "charge_release" (charged_shot.cpp)
        for (const ::rt::charged::Event& ev : ce) {
            sol::table e = lv.create_table();
            e["charge"] = double(ev.charge), e["time"] = double(ev.time), e["full"] = ev.full, e["mode"] = ev.mode;
            if (ev.kind == ::rt::charged::kRelease) e["fired"] = ev.fired;
            emit(ev.kind == ::rt::charged::kStart ? "charge_start" : ev.kind == ::rt::charged::kTick ? "charge" : "charge_release", e);
        }
    }
    if (std::vector<::rt::lua::playerion::Hit> ion = ::rt::lua::playerion::takeHits(); !ion.empty()) {
        sol::state_view lv(state());  // "player_ion" (player_ion.cpp: player.set_ion_stun)
        for (const auto& h : ion) {
            sol::table e = lv.create_table();
            e["amount"] = h.amount, e["ion_left"] = h.left, e["stunned"] = h.stunned;
            e["attacker"] = h.attacker == 0xFFFFFFFFu ? -1.0 : double(h.attacker);
            emit("player_ion", e);
        }
    }
    scriptFrame();  // "mission_part" / "mission_flag" (the original missions' script)
    {  // "player_collide" / "object_crash" (collide_events.cpp)
        namespace col = ::rt::lua::collide;
        const std::vector<col::PlayerHit> ph = col::takePlayerHits();
        const std::vector<col::ObjectCrash> oc = col::takeObjectCrashes();
        if (!ph.empty() || !oc.empty()) {
            sol::state_view lv(state());
            for (const col::PlayerHit& h : ph) {
                sol::table e = lv.create_table();
                e["surface"] = h.surface == 0 ? "object" : h.surface == 3 ? "ground" : h.surface == 4 ? "water" : "world";
                if (h.handle != 0xFFFFFFFFu) e["object"] = double(h.handle);
                e["x"] = h.point[0], e["y"] = h.point[1], e["z"] = h.point[2];
                e["nx"] = h.normal[0], e["ny"] = h.normal[1], e["nz"] = h.normal[2];
                e["damage"] = h.damage, e["hard"] = h.hard;
                emit("player_collide", e);
            }
            for (const col::ObjectCrash& o : oc) {
                sol::table e = lv.create_table();
                e["handle"] = double(o.handle), e["class"] = int(o.cls);
                e["x"] = o.pos[0], e["y"] = o.pos[1], e["z"] = o.pos[2];
                e["damage"] = o.damage, e["destroyed"] = o.destroyed;
                emit("object_crash", e);
            }
        }
    }
    {  // "model_hit" / "model_destroyed": destroyable placed custom models (model_damage.cpp)
        const std::vector<::rt::mdamage::Event> me = ::rt::mdamage::takeEvents();
        if (!me.empty()) {
            sol::state_view lv(state());
            for (const ::rt::mdamage::Event& m : me) {
                sol::table e = lv.create_table();
                e["id"] = m.id, e["model"] = m.model, e["by_player"] = m.byPlayer;
                e["x"] = m.pos[0], e["y"] = m.pos[1], e["z"] = m.pos[2];
                if (m.destroyed) {
                    emit("model_destroyed", e);
                } else {
                    e["damage"] = m.damage, e["health"] = m.health;
                    emit("model_hit", e);
                }
            }
        }
    }
    const u32 craft = inMission ? craftNow() : 0;
    if (!craft) {
        for (Wing& w : s_wing) w = Wing{};
        s_was = false, s_craft = 0, s_state = -1, s_lives = -1, s_posValid = false, s_speed = 0;
        s_destroyed.clear();
        return;
    }
    const int state = int(pk32(craft + 0x370));
    const u32 vt = pk32(craft + 0x80);
    const bool newCraft = craft != s_craft || vt != s_craftVt;  // (another object, or a swap into the same one)
    float hp = pkf(craft + 0x6F4);
    if (!std::isfinite(hp)) hp = 0;
    const int lives = int(pk8(kLives));
    const float pos[3] = {pkf(craft + 0xA8), pkf(craft + 0xAC), pkf(craft + 0xB0)};
    const bool posValid = std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]);

    // speed: the position's change over game time, smoothed over a few frames
    if (posValid && s_posValid && !newCraft && game > 1e-4) {
        const float d = std::sqrt((pos[0] - s_pos[0]) * (pos[0] - s_pos[0]) + (pos[1] - s_pos[1]) * (pos[1] - s_pos[1]) +
                                  (pos[2] - s_pos[2]) * (pos[2] - s_pos[2]));
        s_speed = s_speed * 0.8f + float(d / game) * 0.2f;
    } else if (newCraft) {
        s_speed = 0;
    }
    std::copy(pos, pos + 3, s_pos);
    s_posValid = posValid;

    if (!s_was || newCraft) {
        // a new mission, or a new craft (a swap, a respawn into a new object): no events for the jump (mods hear of a
        // swap from lua_play.cpp's craft_swapped)
        if (newCraft) s_maxSeen = 0;
        s_was = true, s_craft = craft, s_craftVt = vt, s_state = state, s_health = hp, s_lives = lives;
        s_maxSeen = std::max(s_maxSeen, hp);
        s_destroyed.clear();
        return;
    }
    s_maxSeen = std::max(s_maxSeen, hp);

    // hand the frame's events to Lua (the values first, so a handler reads what the event says)
    const int oldState = s_state, oldLives = s_lives;
    const float oldHp = s_health;
    s_state = state, s_health = hp, s_lives = lives;
    std::vector<Destroyed> destroyed;
    destroyed.swap(s_destroyed);

    if (hp < oldHp - 0.001f && oldState != kStateDestroyed && oldState != kStateDead)
        emit("player_hit", double(oldHp - hp), double(hp));
    if (state != oldState) {
        emit("player_state", state, oldState);
        if (state == kStateDestroyed && oldState != kStateDead) emit("player_died", lives);
        if (state == kStateFlying && (oldState == kStateRespawn || oldState == kStateDead)) emit("player_respawn");
    }
    if (lives != oldLives) emit("lives_changed", lives, oldLives);
    for (const Destroyed& d : destroyed)
        emit("object_destroyed", int(d.cls), d.byPlayer, d.enemy, double(d.handle), d.killer == 0xFFFFFFFFu ? -1.0 : double(d.killer),
             d.kept, d.scripted);

    // the wingmen: hits and deaths by slot (1, 2 the game's; 3 .. 9 the extras, wingmen_ext.cpp)
    for (int i = 0; i < int(std::size(s_wing)); i++) {
        Wing& w = s_wing[i];
        const u32 handle = ::rt::wingext::handleAt(i);
        const u32 obj = objectOfHandle(c, handle);
        if (handle != w.handle || obj != w.obj) {
            // a new wingman in the slot (or it is gone): a death if the old one was still alive
            if (w.alive && w.obj && !obj) emit("wingman_died", i + 1, int(classOf(w.obj)));
            w = Wing{};
            w.handle = handle, w.obj = obj;
            if (obj) w.hp = w.maxSeen = objectHealth(obj), w.alive = w.hp > 0;
            continue;
        }
        if (!obj) continue;
        const float hp = objectHealth(obj);
        w.maxSeen = std::max(w.maxSeen, hp);
        const float old = w.hp;
        w.hp = hp;
        if (!w.alive) continue;
        if (hp < old - 0.001f) emit("wingman_hit", i + 1, double(old - hp), double(hp), int(classOf(obj)));
        if (hp <= 0) {
            w.alive = false;
            emit("wingman_died", i + 1, int(classOf(obj)));
        }
    }
}

}  // namespace rt::lua::player
