// Object tracking, the mission script's parts and the kill queue (object_track.h has the overview).
//
//   player craft      [0x7FDEFE14], a craft when its vtable (+0x80) holds CraftDestroy (0x7FC3E528)
//   craft state       +0x370 (0 flying, 1 exploding, 2 dead), health +0x6F4 (f32); other objects' health +0xE4
//   level records     [[0x7FDECF10] + 0x54] (StatsObjectAdded's r5: word 0's high half the class id, word 1's the
//                     script id; RecordInfo 0x7FC21410 gives the class data: +0x18 death script, +0x20 hit script)
//   scripts           ScriptRun (0x7FC94678, trigger list r3); a part's setup list is run from 0x7FC025A4
#include "object_track.h"
#include "control.h"

#include "cheats.h"
#include "custom_level.h"
#include "cutscene.h"
#include "entity_skins.h"
#include "ext.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hardpoints.h"
#include "lang.h"
#include "lua_player.h"
#include "model_bounds.h"
#include "mods.h"
#include "objects.h"
#include "runtime.h"
#include "settings.h"
#include "sfx_event.h"
#include "wingman_tune.h"
#include "world_spawn.h"
#include "hook_chain.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace rt {
namespace gfx {
void toast(const std::string& text);
}
namespace level {
bool emptyHost();  // custom_level.h (not included here: it brings in sol2)
}

namespace track {
namespace {

// --- guest memory, read without faulting ---

constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer, kCraftDestroy = gaddr::kCraftDestroyFn;

double s_realSec = 0;  // seconds since the first game frame

// --- tracked objects ---
std::unordered_map<u32, bool> s_craftVt;  // vtables that hold CraftDestroy (as hle_game.cpp's playerCraft tests)
std::map<u32, Tracked> s_objs;

void track(u32 p, const char* source) {
    if (!looksLikeObject(p)) return;
    const u32 vt = pk32(p + 0x80);
    auto it = s_objs.find(p);
    if (it != s_objs.end() && it->second.vtable == vt) return;
    if (s_objs.size() >= 1024) {  // drop the oldest destroyed ones first, else the oldest
        auto victim = s_objs.begin();
        for (auto i = s_objs.begin(); i != s_objs.end(); ++i)
            if (i->second.destroyed) {
                victim = i;
                break;
            }
        s_objs.erase(victim);
    }
    Tracked& no = s_objs[p];
    no = Tracked{};
    no.vtable = vt, no.source = source, no.firstSec = s_realSec;
}

// the level record's class data (0x7FC21410: record + 0x50..0x5C by the class id, 0 none);
// it only reads the record's first half word and adds, so it is called on a copy of the registers
u32 recordInfo(Ctx& c, u32 record) {
    Ctx t = c;
    t.r[3] = record;
    gfn::RecordInfo(t);
    return guestPtr(t.r[3]) ? t.r[3] : 0;
}

// --- the mission script ---
struct ScriptList {
    u64 calls = 0;
    double lastCallSec = 0, lastStorySec = -1;  // last run; last trigger fired that moves the mission on
};
std::unordered_map<u32, ScriptList> s_scripts;
// A list can be long: Strike at the Core's part 1 main list is 84 triggers in 0xC2A0 bytes (a 0x4000 cap until
// 2026-12-09 lost its later triggers, cutscene 6 among them: the cheats' NEXT CUTSCENE found none).
constexpr u32 kListMaxBytes = 0x40000, kListMaxTriggers = 4096;

// debug\events.txt's names (read again when the file changes): (level, part, cutscene or -1), flags as (level, -2, flag)
std::map<std::tuple<int, int, int>, std::string> s_seqNames;
std::mutex s_namesMu;  // (Lua reads them on the guest thread too, but the file is read in frame)
void namesPoll() {
    static double lastCheck = -10;
    static std::filesystem::file_time_type lastTime{};
    if (s_realSec - lastCheck < 2.0) return;
    lastCheck = s_realSec;
    const std::string path = mods::debugDir() + "events.txt";
    const std::filesystem::path fp(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    auto t = std::filesystem::last_write_time(fp, ec);
    if (ec) t = {};
    if (t == lastTime) return;
    lastTime = t;
    std::map<std::tuple<int, int, int>, std::string> names;
    if (FILE* f = fopen(path.c_str(), "r")) {
        char buf[512];
        while (fgets(buf, sizeof buf, f)) {
            std::string line(buf);
            if (const size_t h = line.find('#'); h != std::string::npos) line.erase(h);
            const size_t i = line.find_first_not_of(" \t");
            if (i == std::string::npos || line.compare(i, 3, "seq") != 0) continue;
            int lv = -1, part = -1, cs = -1, used = 0;
            const char* q = line.c_str() + i + 3;
            unsigned fl = 0;
            if (sscanf(q, " l%d flag %x%n", &lv, &fl, &used) == 2) {
                part = -2, cs = int(fl);
            } else if (sscanf(q, " l%d part %d cutscene %d%n", &lv, &part, &cs, &used) < 3) {
                cs = -1, used = 0;
                if (sscanf(q, " l%d part %d%n", &lv, &part, &used) < 2) continue;
            }
            std::string nm(q + used);
            const size_t n0 = nm.find_first_not_of(" \t?=:");
            nm = n0 == std::string::npos ? "" : nm.substr(n0);
            while (!nm.empty() && (nm.back() == '\n' || nm.back() == '\r' || nm.back() == ' ' || nm.back() == '\t')) nm.pop_back();
            if (!nm.empty()) names[{lv, part, cs}] = nm;
        }
        fclose(f);
        logf("track", "%zu part / flag names from %s", names.size(), path.c_str());
    }
    std::lock_guard lk(s_namesMu);
    s_seqNames = std::move(names);
}
std::string seqLookup(int lv, int part, int cs) {
    std::lock_guard lk(s_namesMu);
    const auto it = s_seqNames.find({lv, part, cs});
    return it != s_seqNames.end() ? it->second : "";
}

// The mission's parts: each starts with a setup list run from 0x7FC025A4 (the level's start and each end-of-mission
// action 2F 01 00 nn that goes on: Ison Corridor's 8136069C, then 813CBB04). A part's number belongs to its setup
// list (numbered by first sight in this session, per level), so a restart or a checkpoint gets the same number again.
int s_part = 0, s_partLevel = -100;
std::map<std::pair<int, u32>, int> s_partOf;
std::map<int, int> s_partsSeen;
// WIN in a mission in parts wins each part in turn until the whole mission is won (2026-12-09: a part's win alone
// only went on to the next part): s_winChainLevel is the level being won, s_winChainAt when the next part's win is
// due (once its lists run and the player flies).
int s_winChainLevel = -100, s_winChainParts = 0;
double s_winChainAt = 0;
constexpr double kWinChainDelay = 1.5;
constexpr int kWinChainMaxParts = 8;
void levelChanged() {
    s_part = 0, s_partLevel = discLevel();
    if (s_winChainLevel != s_partLevel) s_winChainLevel = -100, s_winChainAt = 0;
}
void notePart(u32 list) {
    const int lv = discLevel();
    if (lv != s_partLevel) levelChanged();
    auto [it, fresh] = s_partOf.insert({{lv, list}, 0});
    if (fresh) it->second = ++s_partsSeen[lv];
    const int before = s_part;
    s_part = it->second;
    logf("track", "part %d of l%02d begins (setup list %08X)", s_part, lv, list);
    if (s_winChainLevel == lv && s_part > before) s_winChainAt = s_realSec + kWinChainDelay;
    else s_winChainLevel = -100, s_winChainAt = 0;  // (a restart or checkpoint: the chain stops)
}

// The cheats' story actions (cheats.cpp: 1 next cutscene, 2 next objective, 3 win): the script lists are watched
// from the request on (hle_ScriptRun), and a second later the waiting trigger is forced.
int s_cheatStory = 0;
double s_cheatStoryAt = 0;

// destroyObject -> guestActions (the guest thread, with a Ctx to call the game): every one asked for since the last
// frame (one slot lost all but the last: a flight group's Destroy left a TIE floating, 2026-12-07)
struct KillReq {
    u32 obj = 0;
    DestroyMode how = DestroyMode::Instant;
};
std::vector<KillReq> s_kills;
std::mutex s_killMu;  // (destroyObject: the ImGui frame or the game thread)
// The AT-ST's death roll (OBJatst::Damage 7FD15274 calls RandomUpTo(100) from 0x7FD15408): below 35 it explodes,
// else LegsWreck 7FD15954 plays the leg fall. -1: no roll forced (the game's own random).
constexpr gaddr::GameAddr kAiFighterDamage{0x7FCDF6B0u}, kAtstDamage{0x7FD15274u}, kAtstDeathRollRet{0x7FD1540Cu};
// A TIE's (OBJtie*::Damage 7FCF70A4, its RandomUpTo(100) returns here; 0 whatever the roll at a speed +0xC0 under 0.5).
// The mission's flag +0x2EC, written just before the roll, picks the table. Set: < 40 explodes, < 55 breaks apart in a
// fireball, < 70 breaks apart, else spirals. Clear: < 30, < 40, < 50 the same, < 80 spirals, else falls to the ground.
// The first and third of each also throw 20 to 30 pieces at the camera
constexpr gaddr::GameAddr kTieDamage{0x7FCF70A4u}, kTieDeathRollRet{0x7FCF71B0u};
int s_forcedRoll = -1;
u32 s_tieKilled = 0;  // the TIE destroyObject is killing (tieRoll), 0 none
DestroyMode s_tieHow = DestroyMode::Instant;
// Instant: apart in a fireball. Crash: the fall (a custom level on the ground: always; an original one: where its
// flag has it, else the spiral), the spiral in a custom level that is all space
int tieRoll() {
    if (s_tieHow == DestroyMode::Instant) return pk8(s_tieKilled + 0x2EC) ? 47 : 35;
    if (level::spaceWorld()) return 75;
    if (level::launchHost() >= 0) wr8(s_tieKilled + 0x2EC, 0);
    return 90;
}
// A fighter falls along its velocity +0xB4, and one with no speed only blows up: given some along its nose
void crashSpeed(u32 obj) {
    constexpr double kSpeed = 100.0;
    double v = 0;
    for (u32 i = 0; i < 12; i += 4) v += double(pkf(obj + 0xB4 + i)) * pkf(obj + 0xB4 + i);
    if (v < 1.0) {
        for (u32 i = 0; i < 12; i += 4) wrf(obj + 0xB4 + i, pkf(obj + 0x9C + i) * kSpeed);
        v = kSpeed * kSpeed;
    }
    if (pkf(obj + 0xC0) < 1.0f) wrf(obj + 0xC0, std::sqrt(v));
}
int s_styleRoll = -1;  // (DeathStyle, API 2.0 G12: hle_ObjectDamage sets it at an object's killing hit; the next death roll uses it)

// Win now, the mission's own way (each part in turn, in a mission in parts: see s_winChainLevel), first that works:
// 1. a waiting winning trigger (end-mission action 0x2F with rr 00) of the running lists is forced;
// 2. the object whose own death script wins (often the last target: Strike at the Core's end-of-part scene
//    A1D, then A2F) is destroyed, and its death script runs;
// 3. what action 0x2F does (ScriptRun's case 7FC96128, game object 0x7FDE8000): +0x271 = 1 (success, rr 00),
//    +0x274 = nn + 1 (1), +0x21A = 1 (ended), unless the mission already ended. No end-of-part scene then.
constexpr gaddr::GameAddr kGameEnded{gaddr::kGameObject.usa, 0x21A}, kGameSuccess{gaddr::kGameObject.usa, 0x271},
    kGameEndReason{gaddr::kGameObject.usa, 0x274};
void doWin() {
    if (const int lv = discLevel(); s_winChainLevel != lv) s_winChainLevel = lv, s_winChainParts = 0;
    if (++s_winChainParts > kWinChainMaxParts) s_winChainLevel = -100;  // (a safety stop)
    s_winChainAt = 0;
    const std::vector<WaitingEvent> pick = waitingEvents();
    for (const WaitingEvent& it : pick)
        if (it.win && !it.obj && forceTrigger(it.list, it.off, "WIN")) {
            logf("track", "WIN: %s", it.text.c_str());
            gfx::toast(lang::text("CHEAT_WIN_TRIGGERED"));
            return;
        }
    for (const WaitingEvent& it : pick)
        if (it.win && it.obj) {
            destroyObject(it.obj, DestroyMode::Instant);
            logf("track", "WIN: destroyed %s", it.text.c_str());
            gfx::toast(lang::text("CHEAT_WIN_TRIGGERED"));
            return;
        }
    if (pk8(kGameEnded)) {
        s_winChainLevel = -100;
        logf("track", "WIN: the mission already ended");
        gfx::toast(lang::text("CHEAT_MISSION_ENDED"));
        return;
    }
    wr8(kGameSuccess, 1);
    wr32(kGameEndReason, 1);
    wr8(kGameEnded, 1);
    logf("track", "WIN: no win trigger waiting: ended as action 2F(0000) does");
    gfx::toast(lang::text("CHEAT_WIN_TRIGGERED"));
}

// The cheats' next_cutscene (kind 1) and next_objective (kind 2): the first waiting story trigger (one that plays a
// cutscene, for kind 1) of the running lists, newest story first, is forced.
void doCheatStory(int kind) {
    if (kind == 3) return doWin();
    const std::vector<WaitingEvent> pick = waitingEvents();
    for (const WaitingEvent& it : pick) {
        if (it.obj) continue;
        if (kind == 1 && it.text.find("[CUTSCENE") == std::string::npos) continue;
        if (forceTrigger(it.list, it.off, kind == 1 ? "NEXT CUTSCENE (cheat)" : "NEXT OBJECTIVE (cheat)")) {
            gfx::toast(lang::text(kind == 1 ? "CHEAT_NEXT_CUTSCENE_COMING" : "CHEAT_NEXT_OBJECTIVE_FIRED"));
            return;
        }
    }
    // a cutscene that only an object's death plays (its own death script): that object is destroyed
    for (const WaitingEvent& it : pick) {
        if (kind != 1 || !it.obj || it.text.find("[CUTSCENE") == std::string::npos) continue;
        destroyObject(it.obj, DestroyMode::Instant);
        logf("track", "NEXT CUTSCENE: destroyed %s", it.text.c_str());
        gfx::toast(lang::text("CHEAT_NEXT_CUTSCENE_COMING"));
        return;
    }
    logf("track", "%s: no waiting trigger found in the running script lists", kind == 1 ? "NEXT CUTSCENE" : "NEXT OBJECTIVE");
    gfx::toast(lang::text(kind == 1 ? "CHEAT_NO_CUTSCENE_WAITING" : "CHEAT_NO_OBJECTIVE_WAITING"));
}

// a collision record (CollisionSweep's layout, 0x60 bytes) at rec for a hit on obj that has none: death effects read it
// without looking (the AT-PT's HitEffectMatrix? 7FC740DC reads its normal +0x24 and its point: a null record crashed at
// address 0x24). Its point: the object's position; normal (0, 1, 0); part node 0
void hitRecord(u32 rec, u32 obj) {
    for (u32 k = 0; k < 0x60; k += 4) wr32(rec + k, 0);
    for (u32 k = 0; k < 12; k += 4) wr32(rec + k, pk32(obj + 0xA8 + k));
    wr32(rec + 0x28, 0x3F800000u);
}

// one object destroyed (guestActions)
void killObject(Ctx& c, u32 obj, DestroyMode how) {
    if (!obj || !looksLikeObject(obj)) return;
    const u32 damageFn = pk32(pk32(obj + 0x80) + 0x18);
    // AI fighters: hit type 8 = explode on the spot, 9 = dive down burning (type 7 picks one at random, 2 in 3 dive)
    const u32 hitType = damageFn == kAiFighterDamage ? (how == DestroyMode::Crash ? 9u : 8u) : 7u;
    const u32 hit = (c.r[1] - 0x1000u) & ~0xFu, rec = hit + 0x40;  // below the stack pointer, above the call's frames
    for (u32 k = 0; k < 0xA0; k += 4) wr32(hit + k, 0);
    wr32(hit + 0x0, 0xFFFFFFFFu);
    wr32(hit + 0x4, 0xFFFFFFFFu);  // no attacker: no team check, no player stats
    wr32(hit + 0x8, 0);
    wr32(hit + 0xC, hitType);
    wr32(hit + 0x10, 1000000u);  // (an amount too, for classes that subtract it whatever the type)
    wr32(hit + 0x18, rec);  // (its collision record: hitRecord)
    hitRecord(rec, obj);
    const auto setup = [&](Ctx& t) { t.r[1] = hit - 0x100u, t.r[3] = obj, t.r[4] = hit; };
    const u32 vt = pk32(obj + 0x80);
    const int32_t before = int32_t(pk32(obj + 0xE4));
    if (isCraftVtable(vt)) {
        // a craft (TIE, X-wing, ...): a hit with no attacker does it no harm (CraftHitIgnored), and
        // ObjectDamage's +0xE4 is not its health (+0x6F4): its own CraftDestroy starts the explosion
        const float hp = pkf(obj + 0x6F4);
        ::rt::control::guestCall(c, setup, gfn::CraftDestroy);
        logf("track", "destroy: craft %08X (vt %08X) CraftDestroy, hp %.0f, state now %u", obj, vt, hp, pk32(obj + 0x370));
    } else {
        // its own Damage method (vtable +0x18; the class overrides call ObjectDamage), not only the base
        const u32 damage = pk32(vt + 0x18);
        // the AT-ST: its death roll forced (0 explodes, 99 falls over on its legs)
        if (damage == kAtstDamage) s_forcedRoll = how == DestroyMode::Crash ? 99 : 0;
        if (damage == kTieDamage) {
            s_tieKilled = obj, s_tieHow = how;
            if (pkf(obj + 0xC0) < 1.0f) wrf(obj + 0xC0, 1.0);  // (its roll counts)
        }
        if (how == DestroyMode::Crash && (damage == kTieDamage || damage == kAiFighterDamage)) crashSpeed(obj);
        if (damage >= 0x7FC00000u && damage < 0x7FF00000u)
            ::rt::control::guestCall(c, [&](Ctx& t) { setup(t), t.ctr = damage; }, [](Ctx& t) { dispatch(t, t.ctr); });
        else ::rt::control::guestCall(c, setup, gfn::ObjectDamage);
        s_forcedRoll = -1, s_tieKilled = 0;
        logf("track", "destroy: object %08X (vt %08X) Damage %08X type %u (%s), hp %d -> %d", obj, vt, damage, hitType,
             how == DestroyMode::Crash ? "crash" : "instant", before, int32_t(pk32(obj + 0xE4)));
    }
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------
void frame(double dt) {
    (void)dt;
    const u64 tb = tbNow();
    static const u64 t0 = tb;
    s_realSec = double(tb - t0) / double(kTbClock);
    namesPoll();
    static int lastLevel = -2;
    if (const int lv = discLevel(); lv != lastLevel) {
        lastLevel = lv;
        if (s_partLevel != lv) levelChanged();  // (a restart starts over; not when the new level's setup list already
                                                // ran: its part 1 stays)
        s_scripts.clear();  // (lists of the level before)
    }
    if (const int req = cheats::takeStoryRequest()) s_cheatStory = req, s_cheatStoryAt = s_realSec + 1.2;
    if (s_cheatStory && s_realSec >= s_cheatStoryAt) {
        const int kind = s_cheatStory;
        s_cheatStory = 0;
        doCheatStory(kind);
    }
    if (s_winChainAt && s_realSec >= s_winChainAt) {  // the next part of a mission being won
        const u32 cr = pk32(kPlayerPtr);
        if (s_winChainLevel != discLevel()) s_winChainLevel = -100, s_winChainAt = 0;
        else if (guestPtr(cr) && pk32(cr + 0x370) == 0 && !pk8(kGameEnded)) {
            logf("track", "WIN: part %d of a mission being won", s_part);
            doWin();
        }
    }
    // the player's craft, and the objects freed or reused since (once a second)
    if (const u32 cr = pk32(kPlayerPtr); guestPtr(cr) && isCraftVtable(pk32(cr + 0x80))) track(cr, "player");
    static double lastPrune = 0;
    if (s_realSec - lastPrune >= 1.0) {
        lastPrune = s_realSec;
        for (auto it = s_objs.begin(); it != s_objs.end();) it = pk32(it->first + 0x80) != it->second.vtable ? s_objs.erase(it) : ++it;
    }
}

void guestActions(Ctx& c) {
    std::vector<KillReq> kills;
    {
        std::lock_guard lk(s_killMu);
        kills.swap(s_kills);
    }
    for (const KillReq& k : kills) killObject(c, k.obj, k.how);
}

void noteCraft(u32 craft, const char* source) { track(craft, source); }
void noteObject(u32 obj, u32 cls, const char* source) {
    track(obj, source);
    if (auto it = s_objs.find(obj); it != s_objs.end()) {
        if (it->second.destroyed) it->second.destroyed = false, it->second.cls = cls;  // (a dead one's memory, reused)
        else if (!it->second.cls) it->second.cls = cls;
    }
}
void noteCraftDestroy(u32 craft) {
    track(craft, "CraftDestroy");
    ext::craftDestroy(craft);
    if (auto it = s_objs.find(craft); it != s_objs.end()) it->second.destroyed = true;
}
void afterStateLoad() { s_objs.clear(); }

namespace {
bool liveTracked(u32 p, const Tracked& o) { return !o.destroyed && looksLikeObject(p) && pk32(p + 0x80) == o.vtable; }
ObjectInfo infoOf(u32 p, const Tracked& o) {
    ObjectInfo i;
    i.ptr = p, i.vtable = o.vtable, i.cls = o.cls, i.scriptId = o.scriptId;
    i.craft = isCraftVtable(o.vtable);
    i.name = skins::nameOf(p);  // (a custom entity: its model's name, not its host class's)
    if (i.name.empty()) i.name = ext::objectName(o.vtable, o.cls);
    return i;
}
}  // namespace

std::vector<ObjectInfo> trackedObjects() {
    std::vector<ObjectInfo> out;
    out.reserve(s_objs.size());
    for (const auto& [p, o] : s_objs)
        if (liveTracked(p, o)) out.push_back(infoOf(p, o));
    return out;
}
bool trackedObject(u32 obj, ObjectInfo& out, u32 handle) {
    if (handle) {
        for (const auto& [p, o] : s_objs)
            if (guestPtr(p) && pk32(p + 0x14) == handle && liveTracked(p, o)) return out = infoOf(p, o), true;
        return false;
    }
    const auto it = s_objs.find(obj);
    if (it == s_objs.end() || !liveTracked(it->first, it->second)) return false;
    out = infoOf(it->first, it->second);
    return true;
}
const std::map<u32, Tracked>& objects() { return s_objs; }

u32 objectClass(u32 obj) {
    auto it = s_objs.find(obj);
    return it != s_objs.end() && !it->second.destroyed && it->second.vtable == pk32(obj + 0x80) ? it->second.cls : 0;
}
bool isCraft(u32 obj) { return guestPtr(obj) && isCraftVtable(pk32(obj + 0x80)); }
bool isCraftVtable(u32 vt) {
    if (vt < 0x7F000000u || vt >= kGuestRamEnd) return false;
    auto it = s_craftVt.find(vt);
    if (it != s_craftVt.end()) return it->second;
    bool yes = false;
    for (u32 o = 0; o < 0x400 && !yes; o += 4) yes = pk32(vt + o) == kCraftDestroy;
    if (s_craftVt.size() < 4096) s_craftVt[vt] = yes;
    return yes;
}
bool looksLikeObject(u32 p) {
    if (!guestPtr(p)) return false;
    const u32 vt = pk32(p + 0x80);
    if (vt >= 0x7FC00000u && vt < 0x7FF00000u && (vt & 3) == 0) return true;
    // a world.spawn _custom copy's vtable is a clone in the level's memory (world_spawn.cpp kCustomCopies): its slots
    // +0x08 / +0x0C still point into the game's code (2026-12-06 16:36: the AT-ST dropship copy couldn't be picked)
    auto code = [](u32 f) { return inGameCode(f) && (f & 3) == 0; };
    return guestPtr(vt) && vt >= 0x80000000u && code(pk32(vt + 0x08)) && code(pk32(vt + 0x0C));
}

void destroyObject(u32 obj, DestroyMode how) {
    std::lock_guard lk(s_killMu);
    if (!obj || s_kills.size() >= 256) return;
    for (KillReq& k : s_kills)
        if (k.obj == obj) return void(k = KillReq{obj, how});
    s_kills.push_back(KillReq{obj, how});
}
bool forcedDeathRoll(u32 lr, u32 n, u32& roll) {
    if (lr == kTieDeathRollRet && s_tieKilled) {
        s_styleRoll = -1;
        roll = u32(tieRoll());
        return true;
    }
    if (lr != kAtstDeathRollRet) return false;
    const int want = s_forcedRoll >= 0 ? s_forcedRoll : s_styleRoll;
    s_styleRoll = -1;
    if (want < 0 || n < u32(want)) return false;
    roll = u32(want);
    return true;
}

int scriptPart() { return s_partLevel == discLevel() ? s_part : 0; }
std::string partName(int level, int part) { return seqLookup(level, part, -1); }
std::string flagName(int level, int flag) { return seqLookup(level, -2, flag); }
std::string seqName(int level, int part, int cutscene) {
    if (std::string nm = seqLookup(level, part, cutscene); !nm.empty()) return nm;
    return seqLookup(level, part, -1);
}

std::vector<TrigInfo> walkTriggers(u32 list) {
    std::vector<TrigInfo> out;
    for (u32 off = 0, n = 0; off < kListMaxBytes && n < kListMaxTriggers; n++) {
        const u32 h = pk32(list + off), w2 = pk32(list + off + 4);
        if ((h >> 24) > 1 || (h & 0xFF) || (w2 & 0xFFFF) || (w2 >> 16) > 512 || (w2 >> 16) == 0) break;
        TrigInfo t{off, (h >> 16) & 0xFF, (h >> 8) & 0xFF, w2 >> 16, (h >> 24) == 1};
        u32 w = 0;
        for (u32 r = 0; r < t.conds + t.acts && w < t.words; r++) {
            const u32 first = pk32(list + off + 8 + w * 4);
            const u32 op = first >> 24, sz = std::max<u32>(1, (first >> 16) & 0xFF);
            if (r >= t.conds) {
                if (op == 0x1E || (op == 0x54 && ((first >> 8) & 0xFF) == 1)) t.story = true;
                if (op == 0x2F) t.endsMission = true;
            }
            w += sz;
        }
        out.push_back(t);
        off += 8 + t.words * 4;
    }
    return out;
}
u32 conditionWords(u32 at, u32 conds, u32 words) {
    u32 w = 0;
    for (u32 r = 0; r < conds && w < words; r++) w += std::max<u32>(1, (pk32(at + 8 + w * 4) >> 16) & 0xFF);
    return w;
}
std::string describe(u32 list, const TrigInfo& t, std::string* tags) {
    const u32 at = list + t.off;
    std::string rec;
    u32 w = 0;
    for (u32 r = 0; r < t.conds + t.acts && w < t.words; r++) {
        const u32 first = pk32(at + 8 + w * 4);
        const u32 op = first >> 24, sz = std::max<u32>(1, (first >> 16) & 0xFF);
        char b[40];
        snprintf(b, sizeof b, "%s%s%02X(%04X", r == t.conds ? " |" : "", r < t.conds ? " C" : " A", op, first & 0xFFFF);
        rec += b;
        if (sz > 1) rec += " ..";
        rec += ")";
        if (tags && r >= t.conds) {
            if (op == 0x1E) snprintf(b, sizeof b, "[CUTSCENE %u] ", first & 0xFFFF), *tags += b;
            if (op == 0x2F) *tags += ((first >> 8) & 0xFF) == 0 ? "[WIN] " : "[FAIL] ";
            if (op == 0x51) *tags += "[COUNTER] ";
        }
        w += sz;
    }
    return rec;
}
std::vector<u32> runningLists() {
    std::vector<std::pair<double, u32>> lists;
    for (const auto& [list, sl] : s_scripts)
        if (s_realSec - sl.lastCallSec <= 1.0) lists.push_back({sl.lastStorySec, list});
    std::sort(lists.begin(), lists.end(), [](const auto& x, const auto& y) { return x.first != y.first ? x.first > y.first : x.second < y.second; });
    std::vector<u32> out;
    for (const auto& l : lists) out.push_back(l.second);
    return out;
}
std::vector<WaitingEvent> waitingEvents(const std::set<std::pair<u32, u32>>* held) {
    std::vector<WaitingEvent> out;
    for (const u32 list : runningLists()) {
        const std::vector<TrigInfo> trigs = walkTriggers(list);
        for (size_t i = 0; i < trigs.size(); i++) {
            const TrigInfo& t = trigs[i];
            const bool isHeld = held && held->count({list, t.off}) != 0;
            if (!isHeld && (!t.enabled || t.conds == 0 || !(t.story || t.endsMission))) continue;
            std::string tags;
            const std::string rec = describe(list, t, &tags);
            char head[48];
            snprintf(head, sizeof head, "%s%08X #%zu ", isHeld ? "[HELD] " : "", list, i);
            out.push_back({list, t.off, i, head + tags + rec, tags.find("[WIN]") != std::string::npos});
        }
    }
    // objects whose own death script moves the mission on or ends it: destroying one is an event too
    for (const auto& [p, o] : s_objs) {
        if (!o.deathList || o.destroyed || pk32(p + 0x80) != o.vtable || int32_t(pk32(p + 0xE4)) <= 0) continue;
        std::string tags, rec;
        bool matters = false;
        for (const TrigInfo& t : walkTriggers(o.deathList)) {
            if (!t.enabled) continue;
            matters |= t.story || t.endsMission;
            rec += describe(o.deathList, t, &tags);
        }
        if (!matters) continue;
        const std::string nm = ext::objectName(o.vtable, o.cls);
        char head[96];
        snprintf(head, sizeof head, "[DEATH] %s #%02X %08X ", nm.empty() ? "object" : nm.c_str(), o.scriptId, p);
        out.push_back({o.deathList, 0, 0, head + tags + rec, tags.find("[WIN]") != std::string::npos, p});
    }
    return out;
}
// The trigger's actions move to the front of its records and its condition count becomes 0, so it fires the next
// time its list runs (a trigger without conditions does). Restarting the mission restores it.
bool forceTrigger(u32 list, u32 off, const char* why) {
    const u32 at = list + off;
    const u32 h = pk32(at);
    if ((h >> 24) != 1) return false;  // fired meanwhile
    const u32 conds = (h >> 16) & 0xFF, words = pk32(at + 4) >> 16;
    const u32 cw = conditionWords(at, conds, words);
    if (cw >= words) return false;
    std::vector<u32> acts;
    for (u32 w = cw; w < words; w++) acts.push_back(rd32(at + 8 + w * 4));
    for (u32 w = 0; w < acts.size(); w++) wr32(at + 8 + w * 4, acts[w]);
    wr32(at, rd32(at) & 0xFF00FFFFu);
    logf("track", "%s: forced list %08X trigger +%X (%u conditions dropped)", why, list, off, conds);
    return true;
}
void win() { doWin(); }

}  // namespace track

// --- hooks (hooks.txt): the game's own function runs, the engine's changes around it, tools observe -------------------

// ScriptRun (0x7FC94678; trigger list r3, enabled-after-firing r4): each list's runs are counted (the parts, the
// cheats' story actions); while a tool watches the scripts or a cheat's story action waits, the triggers that fired
// are found (their enabled byte went 1 -> 0).
void hle_ScriptRun(Ctx& c) {
    using namespace track;
    if (level::emptyHost()) {  // a custom level's host runs none of its own mission scripts (custom_level.cpp)
        c.r[3] = 0;  // (as an idle run's; the callers don't use it)
        return;
    }
    const u32 list = c.r[3], r4 = c.r[4], r5 = c.r[5], r6 = c.r[6], lr = c.lr;
    if (auto it = s_scripts.find(list); it != s_scripts.end() && it->second.calls > 0 && ext::holdScript(list)) {
        it->second.lastCallSec = s_realSec;  // (a tool paused the scripts: a list that ran before waits, r3 = 0)
        c.r[3] = 0;
        return;
    }
    ScriptList& sl = s_scripts[list];
    sl.lastCallSec = s_realSec;
    const bool first = sl.calls++ == 0;
    if (first && lr == gaddr::kRetScriptRunPart) notePart(list);
    const bool watched = ext::watchingScripts();
    if ((!watched && s_cheatStory == 0) || !guestPtr(list)) {
        gfn::ScriptRun_orig(c);
        return;
    }
    u32 before[ext::kScriptWords];
    for (int i = 0; i < ext::kScriptWords; i++) before[i] = pk32(list + u32(i) * 4);
    struct Trig {
        u32 off;
        u8 enabled;
    };
    std::vector<Trig> mine;
    for (u32 off = 0, n = 0; off < kListMaxBytes && n < kListMaxTriggers; n++) {
        const u32 h = pk32(list + off), w2 = pk32(list + off + 4);
        if ((h >> 24) > 1 || (h & 0xFF) || (w2 & 0xFFFF) || (w2 >> 16) > 512 || (w2 >> 16) == 0) break;
        mine.push_back({off, u8(h >> 24)});
        off += 8 + (w2 >> 16) * 4;
    }
    gfn::ScriptRun_orig(c);
    // a trigger whose enabled byte went 1 -> 0 fired: its records
    std::vector<ext::FiredTrigger> fired;
    for (size_t t = 0; t < mine.size(); t++) {
        const u32 at = list + mine[t].off;
        const u32 h = pk32(at);
        if (mine[t].enabled != 1 || (h >> 24) != 0) continue;
        const u32 conds = (h >> 16) & 0xFF, acts = (h >> 8) & 0xFF, words = pk32(at + 4) >> 16;
        std::string rec;
        u32 w = 0;
        for (u32 r = 0; r < conds + acts && w < words; r++) {
            const u32 word = pk32(at + 8 + w * 4);
            const u32 op = word >> 24, sz = std::max<u32>(1, (word >> 16) & 0xFF);
            char b[32];
            snprintf(b, sizeof b, "%s%s%02X(%04X", r == conds ? " |" : "", r < conds ? " C" : " A", op, word & 0xFFFF);
            rec += b;
            for (u32 k = 1; k < sz && w + k < words; k++) {
                snprintf(b, sizeof b, " %08X", pk32(at + 8 + (w + k) * 4));
                rec += b;
            }
            rec += ")";
            w += sz;
        }
        if (rec.find(" A54(01") != std::string::npos || rec.find(" A1E(") != std::string::npos) sl.lastStorySec = s_realSec;
        fired.push_back({int(t), mine[t].off, std::move(rec)});
    }
    if (watched)
        ext::scriptRun(ext::ScriptRun{list, lr, r4, r5, r6, c.r[3], first, before, fired.data(), int(fired.size())});
}

// VoiceEnqueue (0x7FD52650; voice entry r3 = script id - 1, r4, category r5)
void hle_VoiceEnqueue(Ctx& c) {
    // Read the id and caller before the call: afterwards r3 holds the return value (BUGS-AND-FIXES, voice log).
    const u32 id = c.r[3] + 1, from = c.lr;
    char x[64];
    if (ext::sound) snprintf(x, sizeof x, "(entry %u, r4 %08X, category %u)", c.r[3], c.r[4], c.r[5]);
    gfn::VoiceEnqueue_orig(c);
    if (ext::sound) ext::sound(3, id, from, x);
}

// Sounds and music (named by the sound-naming thread, 2026-11-29; the names are guesses):
//   SfxPlay     0x7FD5123C (sound r3, volume r4): menus, 0x1E1 select / 0x1E2 back / 0x1E5 move
//   SoundPlay   0x7FD512F8 (sound r3, emitter r4): the 3D sound effects (175 callers)
//   SoundPlayAt 0x7FD4EA9C (sound r3, ...): positional ones (bolt ground hits)
//   each looks r3 up in the 12-byte table at [r13 - 0x4B1C] (u16 MusyX id, 0xFFFF none)
//   MusicSet    0x7FD4D264 (track r3, r4, volume f1): track -> u16 song, u16 at 0x7FDDBBC8 + track * 4;
//               script action 0x19 calls it
//   MusicQueue  0x7FD4C6FC (player r3 = 0x7FE1A348, song group r4, song r5, r6, r7, r8, f1): every music
//               command of the music code (6 callers, 0x7FD4CF24 .. 0x7FD4D42C) goes through it
void hle_SfxPlay(Ctx& c) {
    if (ext::sound) ext::sound(0, c.r[3], c.lr, nullptr);
    sfxevent::note(c.r[3], 0, 0, c.lr);
    gfn::SfxPlay_orig(c);
}
void hle_SoundPlay(Ctx& c) {
    if (ext::sound) ext::sound(0, c.r[3], c.lr, nullptr);
    sfxevent::note(c.r[3], 1, c.r[4], c.lr);
    if (hardpoints::quietSound(c.lr)) return;  // (a custom secondary's launch: its own LaunchEffect instead)
    if (hardpoints::muzzleCatching()) return;  // (a swapped gun's own fire sound: its launch plays its own)
    if (objects::fireSound(c, gfn::SoundPlay_orig)) return;  // (an AI gun's shot with a FireSound: objects.h)
    if (worldspawn::mutedAt(c.r[4])) {          // (a muted skin host's own sound, played at its matrix)
        static int s_said = 0;
        if (s_said < 6 && ++s_said) logf("skin", "muted host sound %u (from %08X)", c.r[3], u32(c.lr));
        return;
    }
    gfn::SoundPlay_orig(c);
}
void hle_SoundPlayAt(Ctx& c) {
    if (ext::sound) ext::sound(0, c.r[3], c.lr, nullptr);
    sfxevent::note(c.r[3], 2, 0, c.lr);
    gfn::SoundPlayAt_orig(c);
}
// SoundEmitterStart 0x7FD4DFC8 (emitter r3, id r4, volume r5, r6, r7): every looped sound; it does nothing while the
// emitter plays (byte +0x54 & 4), so only a start is noted
void hle_SoundEmitterStart(Ctx& c) {
    if (guestPtr(c.r[3]) && !(pk8(c.r[3] + 0x54) & 4)) {
        if (ext::sound) ext::sound(0, c.r[4], c.lr, "(loop)");
        sfxevent::note(c.r[4], 3, 0, c.lr);
    }
    gfn::SoundEmitterStart_orig(c);
}
void hle_MusicSet(Ctx& c) {
    if (ext::sound) {
        const u32 e = gaddr::kMusicCueTable + (c.r[3] & 0xFFFF) * 4;
        char x[96];
        snprintf(x, sizeof x, "(song %u, %u; r4 %u, f1 %g)", rd16(e), rd16(e + 2), c.r[4], c.f[1]);
        ext::sound(1, c.r[3], c.lr, x);
    }
    gfn::MusicSet_orig(c);
}
void hle_MusicQueue(Ctx& c) {
    if (ext::sound) {
        char x[96];
        snprintf(x, sizeof x, "(r6 %u, r7 %u, r8 %u, f1 %g)", c.r[6] & 0xFF, c.r[7] & 0xFFFF, c.r[8] & 0xFFFF, c.f[1]);
        ext::sound(2, (c.r[4] & 0xFFFF) << 16 | (c.r[5] & 0xFFFF), c.lr, x);  // group r4 / song r5
    }
    gfn::MusicQueue_orig(c);
}

// StatsObjectAdded / StatsObjectDestroyed (0x7FC468C8 / 0x7FC46840): the object r4; StatsObjectAdded's r5 is its
// level record. The object is tracked with its class, script id and own scripts.
static void statsCall(Ctx& c, bool added) {
    using namespace track;
    const u32 obj = c.r[4];
    if (added && looksLikeObject(obj)) {
        noteCraft(obj, "StatsObjectAdded");
        if (auto it = s_objs.find(obj); it != s_objs.end() && guestPtr(c.r[5])) {
            Tracked& o = it->second;
            o.destroyed = false;  // (a dead one's memory, reused by the same class)
            o.cls = pk32(c.r[5]) >> 16, o.record = c.r[5];
            o.scriptId = pk32(c.r[5] + 4) >> 16;
            // its own scripts: record + [info + 0x18] (death) / + 0x20 (hit); the cheats' WIN / NEXT CUTSCENE can
            // destroy the object that ends the mission
            if (const u32 info = recordInfo(c, c.r[5])) {
                if (const u32 d = pk32(info + 0x18)) o.deathList = c.r[5] + d;
                if (const u32 h = pk32(info + 0x20)) o.hitList = c.r[5] + h;
            }
        }
    } else if (!added && looksLikeObject(obj)) {
        if (auto it = s_objs.find(obj); it != s_objs.end()) it->second.destroyed = true;
    }
    ext::statsObject(c, added);
}
void hle_StatsObjectAdded(Ctx& c) {
    lua::player::noteAdded(c.r[4], c.r[5]);  // the object's class, for object_destroyed (lua_player.cpp)
    statsCall(c, true);
    gfn::StatsObjectAdded_orig(c);
}
// Friendly fire (settings friendly_fire). ObjectDamage (0x7FCDCD14, the base damage method of the
// game's objects, health +0xE4) does nothing when the attacker's team (+0x08: 1 rebel, 2 imperial)
// is the object's. For a hit by the player on the player's own side, the player's craft is
// given team 0 for the call, so the check passes; StatsObjectDestroyed then counts no kill (it
// wants the player 1 and the object 2, or the reverse) and does count a friendly lost.
// CraftHitIgnored (0x7FC3B958, a craft method) answers 0 for the player's hits.
constexpr gaddr::GameAddr kAiFighterDamageRet{0x7FCDF734u};  // (AiGeneric...WithWings+::Damage 7FCDF6B0's ObjectDamage call returns here)
static bool playerHit(u32 hit, u32& craft) {
    craft = pk32(gaddr::kPlayer);
    return craft && rt::guestPtr(hit) && pk32(hit + 4) == pk32(craft + 0x14) && pk32(hit + 4) != 0xFFFFFFFFu;
}
void hle_ObjectDamage(Ctx& c) {
    const u32 obj = c.r[3], hit = c.r[4], lr = c.lr;
    u32 craft = 0;
    const bool mine = playerHit(hit, craft) && obj != craft;
    const s32 before = s32(pk32(obj + 0xE4));
    const u32 objTeam = pk32(obj + 8), myTeam = mine ? pk32(craft + 8) : 0;
    const bool swap = mine && cheats::friendlyFire() && myTeam != 0 && objTeam == myTeam;
    if (mine && myTeam != 0 && objTeam == myTeam) cutscene::friendlyHit(obj);  // (the mission graph's ON FRIENDLY FIRE)
    if (swap) wr32(craft + 8, 0);
    const wtune::DamageToken tune = wtune::damageBefore(obj, hit);  // wingman damage dealt / taken (wingman_tune.cpp)
    // world.set_invulnerable (lua_player.cpp, API 2.0 phase 2): the hit's amount (+0x10) is 0 for the call
    const bool shield = rt::guestPtr(hit) && lua::player::invulnerable(obj);
    const u32 amountWas = shield ? pk32(hit + 0x10) : 0;
    if (shield) wr32(hit + 0x10, 0);
    // world.set_min_health (2026-12-19, MUST SURVIVE): the hit takes it at most down to its floor (a smaller amount for
    // the call; the health is put back up after, for hits the class counts on its own). A scripted kill (1000000+) passes
    s32 floorHp = 0;
    const u32 floorAmount = !shield && rt::guestPtr(hit) ? pk32(hit + 0x10) : 0;
    const bool floored = !shield && rt::guestPtr(hit) && before > 0 && s32(floorAmount) < 1000000 && pk32(hit + 0xC) < 7 &&
                         lua::player::minHealth(obj, floorHp);
    if (floored && s32(floorAmount) > std::max(0, before - floorHp)) wr32(hit + 0x10, u32(std::max(0, before - floorHp)));
    const u32 attacker = rt::guestPtr(hit) ? pk32(hit + 4) : 0xFFFFFFFFu, type = rt::guestPtr(hit) ? pk32(hit + 0xC) : 0;
    const float stunWas = std::bit_cast<float>(pk32(obj + 0x104));  // (ion stun timer, API 2.0 G14)
    gfn::ObjectDamage_orig(c);
    if (shield) wr32(hit + 0x10, amountWas);
    if (floored) {
        wr32(hit + 0x10, floorAmount);
        const s32 keep = std::min(floorHp, before);
        if (s32(pk32(obj + 0xE4)) < keep) wr32(obj + 0xE4, u32(keep));
    }
    wtune::damageAfter(tune);
    lua::player::noteDamage(obj, mine, attacker);  // object_destroyed's by_player and killer (lua_player.cpp)
    // an ion hit (type 2) that emptied its ion meter: stunned now (stats.set_object IonPoints / IonStunTime, objects.cpp)
    const bool stunned = type == 2 && !(stunWas > 0) && std::bit_cast<float>(pk32(obj + 0x104)) > 0;
    if (stunned) objects::ionStunned(obj);
    lua::player::noteHit(obj, attacker, type, before, mine, stunned);  // "object_hit" (lua_player.cpp)
    // stats.set_object DeathStyle (objects.cpp, API 2.0 G12), at the killing hit: AI fighters' Damage 7FCDF6B0 reads the
    // hit's type (+0xC) after this call (8 explodes, 9 dives burning, else 2 in 3 dive); an AT-ST's death roll
    // (RandomUpTo from 0x7FD15408, track::forcedDeathRoll) gets 0 (explodes) or 99 (its legs fall)
    if (before > 0 && s32(pk32(obj + 0xE4)) <= 0) {
        track::s_styleRoll = -1;
        if (const int style = objects::deathStyle(obj); style == 1 || style == 2) {
            if (lr == kAiFighterDamageRet && rt::guestPtr(hit)) wr32(hit + 0xC, style == 1 ? 8u : 9u);
            track::s_styleRoll = style == 1 ? 0 : 99;
        }
    }
    if (swap && pk32(craft + 8) == 0) wr32(craft + 8, myTeam);
    if (mine && ext::playerHit)
        ext::playerHit(ext::PlayerHit{obj, hit, objTeam, myTeam, before, s32(pk32(obj + 0xE4)), s32(c.r[3]), false, swap});
}
// HitObject 7FC6D64C (hle; hit r3, object r4): every hit on its way to the object's class Damage (vt +0x18).
// world.set_min_health (2026-12-19, MUST SURVIVE): the amount is cut so the hit leaves the floor, and the health is put
// back up to it after, for the classes whose Damage never calls ObjectDamage (the Hoth cannon 0x3F, turrets, ...).
// Scripted kills (type 7+, or 1000000+) pass.
void chain::hitObject(Ctx& c) {
    const u32 hit = c.r[3], obj = c.r[4];
    s32 floorHp = 0;
    if (!rt::guestPtr(hit) || !rt::guestPtr(obj) || !lua::player::minHealth(obj, floorHp)) return gfn::HitObject_orig(c);
    const s32 before = s32(pk32(obj + 0xE4));
    const u32 amount = pk32(hit + 0x10), type = pk32(hit + 0xC);
    if (before <= 0 || type >= 7 || s32(amount) >= 1000000) return gfn::HitObject_orig(c);
    const s32 room = std::max(0, before - floorHp);
    if (s32(amount) > room) wr32(hit + 0x10, u32(room));
    gfn::HitObject_orig(c);
    wr32(hit + 0x10, amount);
    const s32 keep = std::min(floorHp, before);
    if (s32(pk32(obj + 0xE4)) < keep) {
        wr32(obj + 0xE4, u32(keep));
        static int s_said = 0;
        if (s_said < 20 && ++s_said) logf("track", "min health: %08X held at %d (hit type %u, amount %d)", obj, keep, type, s32(amount));
    }
}
// AtptDeathEffect 7FD03D98 (OBJatpt vt +0xC4, hle; atpt r3, hit r4): ExplosionCluster, then HitEffectMatrix? 7FC740DC
// orients the explosion from the hit's collision record (hit +0x18), read without looking. Hits made by
// ObjectDamageByHandle? 7FCDD6B4 carry none (world.damage, torpedo / missile blasts, fx.blast: crash at 0x24,
// 2026-12-17), so a hit without one gets hitRecord's for the call (on the stack below the caller's frame).
void hle_AtptDeathEffect(Ctx& c) {
    const u32 obj = c.r[3], hit = c.r[4];
    if (!rt::guestPtr(hit) || pk32(hit + 0x18) != 0 || !rt::guestPtr(obj)) return gfn::AtptDeathEffect_orig(c);
    const u32 rec = (c.r[1] - 0x400u) & ~0xFu;
    track::hitRecord(rec, obj);
    wr32(hit + 0x18, rec);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[1] = rec - 0x100u, t.r[3] = obj, t.r[4] = hit; }, gfn::AtptDeathEffect_orig);
    wr32(hit + 0x18, 0);
}
// AtptFootStep? 7FD038BC (hle; atpt r3, anim event r4; from AtptAnimEvent? 7FD03654, the walk clip's foot-down events): the
// foot's node matrix, the ground under it, the step sound 0x166 / 0x167 played at that matrix (on the stack, so
// worldspawn::mutedAt can't see whose it is) and the dust. A muted host (a custom entity skin's Quiet: a tank on an
// AT-PT) takes no steps: no sound, no dust.
void hle_AtptFootStep(Ctx& c) {
    if (worldspawn::mutedAt(c.r[3])) {
        static int s_said = 0;
        if (s_said < 3 && ++s_said) logf("skin", "muted host %08X: foot step left out", c.r[3]);
        return;
    }
    gfn::AtptFootStep_orig(c);
}
void hle_CraftHitIgnored(Ctx& c) {
    const u32 obj = c.r[3], hit = c.r[4];
    u32 craft = 0;
    const bool mine = playerHit(hit, craft) && obj != craft;
    if (mine && pk32(craft + 8) != 0 && pk32(obj + 8) == pk32(craft + 8)) cutscene::friendlyHit(obj);
    gfn::CraftHitIgnored_orig(c);
    const bool letThrough = mine && cheats::friendlyFire();
    if (mine && ext::playerHit)
        ext::playerHit(ext::PlayerHit{obj, hit, pk32(obj + 8), pk32(craft + 8), 0, 0, s32(c.r[3]), true, letThrough && c.r[3]});
    if (letThrough) c.r[3] = 0;
}

void chain::statsObjectDestroyed(Ctx& c) {
    // (the object, kept: the game's body reuses r4 when it counts the kill (your kills +0x14, losses +0x1C). Reading
    // c.r[4] after it lost object_destroyed for every counted kill, so a capital ship world.set_keep_on_death kept was
    // never handed to Lua and sat at health 0 forever; 2026-12-12, Endor's rebel fleet)
    const u32 obj = c.r[4];
    statsCall(c, false);
    lua::player::beforeDestroyed(obj);  // object_destroyed for Lua (lua_player.cpp)
    cutscene::objectDestroyed(obj);     // (a playing cutscene stops moving it)
    gfn::StatsObjectDestroyed_orig(c);
    lua::player::afterDestroyed(obj);
}

// AiStunnedUpdate 7FCE0248 (hle, hooks.txt, 2026-12-22): an AI craft's vt+0x84, run instead of its AI while its ion
// stun timer (+0x104) runs: it turns the matrix about its own nose and right axes (a tumble), then moves it on its
// velocity. A capital ship (objects::isCapital) keeps its facing: the turn is undone, the move kept. John: "big
// capital ships, when getting ion'd, they flip like crazy" (on a path: a flip, then a jerk back onto it).
void hle_AiStunnedUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    const bool keep = rt::guestPtr(obj) && objects::isCapital(obj);
    u32 rows[9] = {};
    if (keep)
        for (int i = 0; i < 9; ++i) rows[i] = pk32(obj + 0x84 + 4 * u32(i));
    ORIG(AiStunnedUpdate)(c);
    if (keep && rt::guestPtr(obj))
        for (int i = 0; i < 9; ++i) wr32(obj + 0x84 + 4 * u32(i), rows[i]);
}

// ObjectAimPoint 7FC0E460 (hle, hooks.txt, 2026-12-22): WObject vt+0x40 (obj r3, part r4, out r5) -> 1, the point AI
// guns, homing missiles, wingmen and the player's target lock aim at. Part 0 is the model's bounding-sphere centre,
// which on the frigates is empty space under the hull: shots went past and the ship hardly took a hit. A capital ship
// (objects::isCapital) gives the middle of its thickest hull instead (aimSpotOf), turned and moved with its matrix.
// Its origin is not touched. Settings fix_capital_aim (F1 ORIGINAL GAME BUGS; off = the game's own point).
namespace {
struct AimSpot {
    bool ok = false;
    float p[3] = {0, 0, 0};  // model space
};
std::mutex s_aimMu;
std::unordered_map<std::string, AimSpot> s_aimSpots;  // model name -> its spot (an entry not ok: being read, or none)

// Of the model's hull points (modelbounds: its vertices, at most 1024), the one with the most others within an
// eighth of its box's diagonal; the spot is the average of those neighbours, inside that part of the hull.
AimSpot findAimSpot(const std::string& model) {
    AimSpot s;
    std::vector<std::array<float, 3>> pts;
    if (!modelbounds::hullPoints(model, pts) || pts.size() < 4) return s;
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (const auto& q : pts)
        for (int k = 0; k < 3; ++k) mn[k] = std::min(mn[k], q[k]), mx[k] = std::max(mx[k], q[k]);
    float d2 = 0;
    for (int k = 0; k < 3; ++k) d2 += (mx[k] - mn[k]) * (mx[k] - mn[k]);
    const float r2 = d2 / 64.0f;
    const auto within = [&](size_t i, size_t j) {
        float e = 0;
        for (int k = 0; k < 3; ++k) e += (pts[i][k] - pts[j][k]) * (pts[i][k] - pts[j][k]);
        return e <= r2;
    };
    size_t best = 0, bestN = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        size_t n = 0;
        for (size_t j = 0; j < pts.size(); ++j) n += within(i, j);
        if (n > bestN) best = i, bestN = n;
    }
    for (size_t j = 0; j < pts.size(); ++j)
        if (within(best, j))
            for (int k = 0; k < 3; ++k) s.p[k] += pts[j][k] / float(bestN);
    s.ok = true;
    return s;
}

// false until the model's spot is known: the first ask reads its geometry on its own thread (a few hundred ms), the
// game's own point meanwhile. A model that can't be read keeps the game's point.
bool aimSpotOf(const std::string& model, float out[3]) {
    {
        std::lock_guard<std::mutex> lock(s_aimMu);
        if (auto it = s_aimSpots.find(model); it != s_aimSpots.end()) {
            if (!it->second.ok) return false;
            std::copy(it->second.p, it->second.p + 3, out);
            return true;
        }
        s_aimSpots[model] = AimSpot{};
    }
    std::thread([model] {
        const AimSpot s = findAimSpot(model);
        std::lock_guard<std::mutex> lock(s_aimMu);
        s_aimSpots[model] = s;
    }).detach();
    return false;
}
}  // namespace

void hle_ObjectAimPoint(Ctx& c) {
    const u32 obj = c.r[3], part = c.r[4], out = c.r[5];
    ORIG(ObjectAimPoint)(c);
    if (part != 0 || !(c.r[3] & 0xFF) || !settings::get().fixCapitalAim || !rt::guestPtr(out) || !objects::isCapital(obj))
        return;
    const std::string model = worldspawn::objectModel(obj);
    float q[3];
    if (model.empty() || !aimSpotOf(model, q)) return;
    for (int k = 0; k < 3; ++k) {  // place + the spot along its rows (right, up, nose; any scale in them)
        double v = pkf(obj + 0xA8 + 4 * u32(k));
        for (int r = 0; r < 3; ++r) v += q[r] * pkf(obj + 0x84 + 12 * u32(r) + 4 * u32(k));
        wrf(out + 4 * u32(k), v);
    }
}

// RandomUpTo 0x7FC24294 (hle, hooks.txt): (n r3) -> 0..n from the game's LCG (r13-0x4F88). While destroyObject
// destroys an AT-ST, its death roll (called from 0x7FD15408) is forced: SHIP_DESTROY_INSTANT explodes it,
// SHIP_DESTROY_CRASH plays the leg fall (2026-12-02: cutscenes need the fall). A TIE's too (tieRoll). Every other call
// is the game's.
void hle_RandomUpTo(Ctx& c) {
    u32 roll = 0;
    if (track::forcedDeathRoll(c.lr, c.r[3], roll)) {
        c.r[3] = roll;
        return;
    }
    gfn::RandomUpTo_orig(c);
}

}  // namespace rt
