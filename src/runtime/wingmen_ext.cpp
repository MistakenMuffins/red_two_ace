// More than two wingmen. See wingmen_ext.h and API\research\wingmen\EXTRA-WINGMEN.md (2026-12-01).
//
// The game (static read of main.dol, WINGMAN-MANAGER.md):
//   WingmanRegister 7FCE83E8 (mgr r3, obj r4), from LevelObjectSpawn for classes 0x77-0x7C: gives the object an
//     AiWingmanMove (operator new 0x114, vtable 0x7FDCD804 at move+0x74, kept at [obj+0x114]+4), health
//     obj+0xE4 = 100, order 4 if the latch mgr+0x11 is set, all BEFORE it looks for a slot. Then the first slot
//     that is -1 (+0x18, else +0x1C) gets the handle obj+0x14, the follow offset move+0xE4/E8/EC = (-x, 0, 52)
//     for slot 0 and (x, 0, 52) for slot 1 (x 11 / 9 / 18 by the level's kind), the object is placed from the
//     formation data mgr+0x24, tagged 0x20, gets vt+0x44(obj, 1, 0, 0, 0) when the cutscene flag mgr+0x10 is
//     set, and the count mgr+0x0C goes up by one. No slot free: none of that, but its AiWingmanMove still flies it
//     to the follow offset it never got (a fresh heap cell's bytes: NaN once, 4.j3); the hook below makes it an extra.
//   WingmanUnregister 7FCE86D4 (mgr, handle), from the AiWingmanMove's destructor: clears the matching slot and
//     takes one off the count EVEN WHEN the handle was in no slot (the count bug: BUGS-AND-FIXES.md).
//   WingmenApplyOrder 7FCE8848 (mgr, order): each slot's mover vt+0x14 (SetOrder) with the order.
//   WingmenAttackTag 7FCE877C (mgr, tag): each slot's mover vt+0x18 (order 3, delay f1 = 0.1 x slot), then when
//     move+0x79 is 3: AiTargetsClear 7FCDE350(obj+0x128) and AiTargetsAddTag 7FCDD99C(obj+0x128, tag).
//   WingmanAimAtTarget 7FCE9250 (mgr, shooter, muzzle mtx), from the 6 wingman Fire functions: turns the shot
//     toward the shared aim target mgr+0x20 when the shooter is in slot 0 or 1.
//
// An extra: we spawn a private copy of the level's wingman record (no script id, no death / hit scripts, as the
// spawn menu does), with both slots made to look taken during LevelObjectSpawn (so the game's two are never
// touched), and the WingmanRegister hook then does for it what the game does for a slotted one (tag 0x20, the
// cutscene call). Its follow offset is ours (a second row and further back: a V, two more on each side), and
// it starts behind the player with the player's heading. The order / attack / aim hooks give the extras what
// the game gives slots 0 and 1. The voice chatter, the stunts and the mission scripts stay with the game's two.
//
// The list: extras are the objects with tag 0x20 (ObjectIterFirst / Next) and an AiWingmanMove that are in
// neither slot, found again each frame (one stays until its object is gone or unregistered) into fixed positions (a gone extra leaves a hole, so the others keep
// their slot numbers and places). Since all of it is in game memory, a savestate takes the extras with it.
#include "wingmen_ext.h"
#include "control.h"
#include "lua_core.h"

#include "craft_swap.h"
#include "player_team.h"
#include "object_track.h"
#include "objects.h"
#include "world_spawn.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <cstdio>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace rt {
namespace gfx {
void toast(const std::string& text);
}

namespace wingext {
namespace {
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr gaddr::GameAddr kWingmen = gaddr::kWingmen;  // the manager
constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;    // [kPlayer] = the player's craft
constexpr gaddr::GameAddr kLevelTables = gaddr::kLevelTables;
constexpr u32 kWingmanTag = 0x20;
constexpr gaddr::GameAddr kMoverVtable{0x7FDCD804u};  // AiWingmanMove
constexpr u32 kTaken = 0xFFFEFFFFu;       // a slot made to look taken during our LevelObjectSpawn (not -1, no object)
constexpr float kRowX = 18.f, kRowZ = 52.f;  // the game's slot offset when no slot wingman can be read
constexpr double kAddTimeout = 60.0;         // game seconds an add waits for the player to fly (a fly-in, a cutscene)

// the fixed positions (slot 3 .. 9), guest thread; s_fast mirrors them for any thread
std::mutex s_mu;
std::array<u32, kMaxExtras> s_slots;
std::array<std::atomic<u32>, kMaxExtras> s_fast;
// the formation of the extras (wingmen.set_formation), and the positions whose offset a mod set itself (kept)
enum Formation { kV, kFlockBack, kFlockFront };
std::atomic<int> s_formation{kV};
bool s_reapply = false;  // the formation changed: new offsets for the extras at the next frame
std::array<bool, kMaxExtras> s_custom{};

std::map<u32, int> s_dropped;  // unregistered: not taken back in for 2 s of frames (its object may live on a moment;
                               // not for good, so a savestate from before it died brings it back)
bool s_inited = false;
void initSlots() {
    if (s_inited) return;
    s_inited = true;
    s_slots.fill(kNone);
    for (auto& f : s_fast) f = kNone;
}
void publish() {
    for (int i = 0; i < kMaxExtras; i++) s_fast[i] = s_slots[i];
}

// LevelObjectSpawn is ours right now: the WingmanRegister hook makes the object an extra
bool s_making = false;
u32 s_madeExtra = 0;  // the object it made one

// a virtual (an address read from a vtable): r3, r4, ... and f1
u32 callAt(Ctx& c, u32 addr, std::initializer_list<u32> rs, double f1 = 0.0) {
    return ::rt::control::guestCall(
        c,
        [&](Ctx& t) {
            int i = 3;
            for (const u32 v : rs) t.r[i++] = v;
            t.f[1] = t.ps1[1] = rsingle(f1);
            t.ctr = addr;
        },
        [](Ctx& t) { dispatch(t, t.ctr); });
}
u32 objectOf(Ctx& c, u32 h) {
    if (h == kNone || h == kTaken || h == 0) return 0;
    const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, h);
    return guestPtr(o) ? o : 0;
}
// the object's AiWingmanMove, 0 when it has none
u32 moverOf(u32 obj) {
    if (!guestPtr(obj)) return 0;
    const u32 ai = pk32(obj + 0x114);
    if (!guestPtr(ai)) return 0;
    const u32 move = pk32(ai + 4);
    return guestPtr(move) && pk32(move + 0x74) == kMoverVtable ? move : 0;
}
// handle -> object through the object table, without the game's code (as wingman_cmd.cpp resolveHandle; 0 gone)
u32 objectFromTable(u32 h) {
    constexpr gaddr::GameAddr kObjTable{0x7FDE9840u};
    const u32 slot = h & 0xFFFF;
    if (h == kNone || slot == 0xFFFF) return 0;
    const u32 gens = pk32(kObjTable + 0x284), slots = pk32(kObjTable + 0x280);
    const u32 objs = pk32(kObjTable + 0x274), objGens = pk32(kObjTable + 0x27C);
    if (!guestPtr(gens) || !guestPtr(slots) || !guestPtr(objs) || !guestPtr(objGens)) return 0;
    auto pk16 = [](u32 a) { return (pk32(a & ~3u) >> (16 - 8 * (a & 2))) & 0xFFFF; };
    if ((h >> 16) != pk16(gens + slot * 2)) return 0;
    const u32 wd = pk32(slots + slot * 8 + 4), index = wd & 0x3FFF;
    const u32 obj = pk32(objs + index * 4);
    if (!guestPtr(obj) || (wd >> 14) != pk16(objGens + index * 2)) return 0;
    return obj;
}
// a live object: not removed (ObjectRemove 7FC0CFC8 sets bit 4 when it removes one, bit 2 when the removal waits)
bool liveObject(u32 obj) { return guestPtr(obj) && (pk32(obj) & 6) == 0; }
bool inGameSlot(u32 h) { return h != kNone && (h == pk32(kWingmen + 0x18) || h == pk32(kWingmen + 0x1C)); }

// --- the list from the tag ----------------------------------------------------------------------------------
void rebuild(Ctx& c) {
    for (auto it = s_dropped.begin(); it != s_dropped.end();)  // (-1: for the rest of the mission)
        it = it->second >= 0 && --it->second <= 0 ? s_dropped.erase(it) : std::next(it);
    std::vector<u32> found;
    std::array<bool, kMaxExtras> alive{};
    {
        const u32 iter = ::rt::control::guestScratch(c);
        int n = 0;
        for (u32 h = ::rt::control::guestCall(c, gfn::ObjectIterFirst, kWingmanTag, iter); h != kNone && n < 256; n++) {
            if (!inGameSlot(h) && !s_dropped.count(h) && found.size() < size_t(kMaxExtras) * 2)
                if (const u32 o = objectOf(c, h); liveObject(o) && moverOf(o)) found.push_back(h);
            h = ::rt::control::guestCall(c, gfn::ObjectIterNext, iter);
        }
        // An extra we have stays while its object lives, even when the tag or the wingman AI don't show for a while:
        // in a mission cutscene (Hoth's part change to the AT-ATs, the test 2026-12-01) both extras left the list
        // for ~2 s and wingman_died fired for them. It goes only when its object is gone (the handle no longer
        // resolves: destroyed, a new level, a savestate without it) or the game unregistered it (WingmanUnregister).
        for (int i = 0; i < kMaxExtras; i++) {
            const u32 h = s_slots[i];
            alive[i] = h != kNone && !s_dropped.count(h) && !inGameSlot(h) && liveObject(objectOf(c, h));
        }
    }
    std::lock_guard lk(s_mu);
    for (int i = 0; i < kMaxExtras; i++)  // gone ones leave a hole
        if (s_slots[i] != kNone && !alive[i]) s_slots[i] = kNone, s_custom[i] = false;
    for (const u32 h : found) {  // new ones (a savestate's) fill the first hole
        if (std::find(s_slots.begin(), s_slots.end(), h) != s_slots.end()) continue;
        for (u32& s : s_slots)
            if (s == kNone) {
                s = h;
                break;
            }
    }
    publish();
}

int freeSlot() {
    std::lock_guard lk(s_mu);
    for (int i = 0; i < kMaxExtras; i++)
        if (s_slots[i] == kNone) return i;
    return -1;
}
// the follow offset of extra position i (0 = slot 3; even on slot 1's side, odd on slot 2's), row r = 2 + i / 2:
//   V            a wider V, one more each side per row: (+-x r, y, z r)
//   flock back   in line behind each of the game's two, like a flock of birds: (+-x, y, z (2 - r)), the first
//                level with you
//   flock front  in line ahead of each of the game's two: (+-x, y, z r)
// (+z is AHEAD in the follow offset: the test 2026-12-01 showed the first flock directions swapped)
// (x, y, z) = the game's slot offset for this level, read from a living slot wingman, else (18, 0, 52)
void defaultOffset(Ctx& c, int i, float out[3]) {
    float x = kRowX, y = 0.f, z = kRowZ;
    for (int s = 0; s < 2; s++) {  // the game's own numbers for this level, from a living slot wingman
        const u32 move = moverOf(objectOf(c, pk32(kWingmen + 0x18 + u32(s) * 4)));
        if (!move) continue;
        const float mx = pkf(move + 0xE4), my = pkf(move + 0xE8), mz = pkf(move + 0xEC);
        if (std::isfinite(mx) && std::isfinite(my) && std::isfinite(mz) && std::fabs(mx) > 1.f && std::fabs(mx) < 200.f &&
            std::fabs(mz) < 500.f) {
            x = std::fabs(mx), y = my, z = mz;
            break;
        }
    }
    const float row = float(2 + i / 2), side = i % 2 == 0 ? -1.f : 1.f;
    switch (s_formation.load()) {
    case kFlockBack: out[0] = side * x, out[1] = y, out[2] = z * (2.f - row); break;
    case kFlockFront: out[0] = side * x, out[1] = y, out[2] = z * row; break;
    default: out[0] = side * x * row, out[1] = y, out[2] = z * row; break;
    }
}

// --- the level's wingman records ------------------------------------------------------------------------------
u32 recordClass(u32 rec) { return pk32(rec) >> 16; }
bool usable(u32 rec) { return guestPtr(rec) && (pk32(rec) & 0xFF00u) == 0; }  // byte +2 clear (WingmanSlotSet's check)
template <class F>
u32 findRecord(F&& want) {
    const u32 table = pk32(pk32(kLevelTables) + 0x54);
    if (!guestPtr(table)) return 0;
    for (u32 i = 0, bad = 0; i < 4096 && bad < 256; i++) {
        const u32 rec = pk32(table + i * 4);
        if (!guestPtr(rec)) {
            bad++;
            continue;
        }
        bad = 0;
        if (usable(rec) && want(recordClass(rec))) return rec;
    }
    return 0;
}
// cls 0: the record the game itself gives the player's craft's wingmen ([[[mgr+0x14]+0xF4]+0x9C], as
// WingmenFollowPlayer 7FCE90E8), else the level's first wingman-class record
u32 wingmanRecord(Ctx& c, u32 cls) {
    if (cls) return findRecord([&](u32 k) { return k == cls; });
    if (const u32 pl = pk32(kWingmen + 0x14); guestPtr(pl))
        if (const u32 cfg = pk32(pl + 0xF4); guestPtr(cfg)) {
            const u32 id = pk32(cfg + 0x9C), n = id & 0xFFFF;
            if (n && n != 0xFFFF && ((id >> 16) & 0xFF) == 0)
                if (const u32 table = pk32(pk32(kLevelTables) + 0x54); guestPtr(table))
                    if (const u32 rec = pk32(table + (n - 1) * 4); usable(rec) && recordClass(rec) >= 0x77 && recordClass(rec) <= 0x7C)
                        return rec;
        }
    (void)c;
    return findRecord([](u32 k) { return k >= 0x77 && k <= 0x7C; });
}

// --- requests from Lua ---------------------------------------------------------------------------------------
struct AddReq {
    u32 cls = 0;
    bool hasOffset = false, fillSlots = false;
    bool slotsOnly = false;  // giveGameSlots: only into an empty game slot, never an extra
    float side = 1.f;        // giveGameSlots: the side of the player a disc-made one starts on (-1 left, 1 right)
    float offset[3] = {};
    lua::Callback done;
    std::string mod;
    double waited = 0;
};
std::vector<AddReq> s_adds;
std::vector<u32> s_removes;
bool s_inMission = false;

void finish(AddReq& r, u32 handle, const char* why) {
    if (handle != kNone) lua::log("wingmen.add (%s): extra wingman %08X", r.mod.c_str(), handle);
    else lua::log("wingmen.add (%s): %s", r.mod.c_str(), why);
    if (!r.done) return;
    if (handle != kNone) lua::call(r.done, double(handle));
    else lua::call(r.done, sol::lua_nil, std::string(why));
}

// one add; false = not now (the player isn't flying yet), try again next frame
bool doAdd(Ctx& c, AddReq& r) {
    const u32 craft = pk32(kPlayer);
    // (flying: state 0; a custom level's two also in its fly-in, state 8: they fly in with it, custom_level.cpp)
    if (!guestPtr(craft) || (pk32(craft + 0x370) != 0 && !(r.slotsOnly && pk32(craft + 0x370) == 8))) return false;
    const int pos = freeSlot();
    if (pos < 0) {
        finish(r, kNone, "no room: 7 extra wingmen at most");
        return true;
    }
    // (both 0: the level's wingman manager isn't set up yet, as on the first frame of a fly-in: next frame)
    if (r.slotsOnly && pk32(kWingmen + 0x18) == 0 && pk32(kWingmen + 0x1C) == 0) return false;
    if (r.slotsOnly && pk32(kWingmen + 0x18) != kNone && pk32(kWingmen + 0x1C) != kNone) {
        char why[96];
        std::snprintf(why, sizeof why, "both wingman slots are already filled (%08X, %08X)", pk32(kWingmen + 0x18), pk32(kWingmen + 0x1C));
        finish(r, kNone, why);
        return true;
    }
    if (r.slotsOnly) {
        // a custom level's wingmen (2026-12-08: custom missions never use what their host level has): world.spawn
        // makes them from the disc's record, of the player's craft's wingman class (X-wings for crafts with none); its
        // LevelObjectSpawn gives it the free slot
        u32 cls = 0x77;
        switch (::rt::craftswap::currentIndex()) {
        case 2: cls = 0x78; break;  // A-wing
        case 1: cls = 0x79; break;  // B-wing
        case 5: cls = 0x7A; break;  // Y-wing
        case 4: cls = 0x7B; break;  // snowspeeder
        case 8: cls = 0x7C; break;  // TIE fighter
        default: break;
        }
        if (::rt::lua::playerteam::team() == 2) cls = 0x7C;  // an imperial player: TIE wingmen (the Vader levels' own)
        double at[3];
        for (int i = 0; i < 3; i++)
            at[i] = double(pkf(craft + 0xA8 + u32(i) * 4)) - double(pkf(craft + 0x9C + u32(i) * 4)) * 80.0 +
                    double(pkf(craft + 0x84 + u32(i) * 4)) * double(r.side) * 30.0;
        const double yaw = std::atan2(double(pkf(craft + 0x9C)), double(pkf(craft + 0xA4))) * 180.0 / 3.14159265358979;
        const std::string why = ::rt::worldspawn::spawnWingman(cls, at, yaw);
        if (why.empty()) lua::log("wingmen.add (%s): wingman class 0x%X asked of world.spawn (from the disc)", r.mod.c_str(), cls);
        else finish(r, kNone, why.c_str());
        return true;
    }
    const u32 rec = wingmanRecord(c, r.cls);
    if (!rec) {
        finish(r, kNone, r.cls ? "this level has no record of that wingman craft" : "this level has no wingman craft");
        return true;
    }
    // a private copy of the record: no script id, no death / hit scripts
    const u32 s = pk32(rec + 8);
    const u32 size = s >= 0x40 && s <= 0x800 ? (s + 3) & ~3u : 0x100u;
    const u32 copy = ::rt::control::guestCall(c, gfn::ObjectNew, size + 0x20);
    if (!guestPtr(copy)) {
        finish(r, kNone, "the game's heap gave no block");
        return true;
    }
    for (u32 k = 0; k < size; k += 4) wr32(copy + k, pk32(rec + k));
    wr32(copy + 4, 0xFFFF0000u | (pk32(copy + 4) & 0xFFFF));
    if (const u32 info = ::rt::control::guestCall(c, gfn::RecordInfo, copy); guestPtr(info) && info >= copy && info + 0x24 <= copy + size) {
        wr32(info + 0x18, 0);
        wr32(info + 0x20, 0);
    }
    // where: behind the player (its nose is the +0x9C row of its matrix +0x84), the player's heading
    float p[3], fwd[3], right[3];
    for (int i = 0; i < 3; i++) p[i] = pkf(craft + 0xA8 + u32(i) * 4), fwd[i] = pkf(craft + 0x9C + u32(i) * 4),
                                right[i] = pkf(craft + 0x84 + u32(i) * 4);
    float off[3];
    if (r.hasOffset) std::copy(r.offset, r.offset + 3, off);
    else defaultOffset(c, pos, off);
    const float back = 60.f + 25.f * float(pos / 2), side = off[0] >= 0 ? 1.f : -1.f;
    float at[3];
    for (int i = 0; i < 3; i++) at[i] = p[i] - fwd[i] * back + right[i] * side * (20.f + 15.f * float(pos / 2));
    for (int i = 0; i < 3; i++) wrf(copy + 0x10 + u32(i) * 4, at[i]);
    for (int i = 0; i < 3; i++) wrf(copy + 0x1C + u32(i) * 4, 0.f);

    // both slots look taken, so the game's two stay as they are (fill_slots: a free one may be taken)
    const u32 s0 = pk32(kWingmen + 0x18), s1 = pk32(kWingmen + 0x1C);
    if (!r.fillSlots) {
        if (s0 == kNone) wr32(kWingmen + 0x18, kTaken);
        if (s1 == kNone) wr32(kWingmen + 0x1C, kTaken);
    }
    s_making = true;
    s_madeExtra = 0;
    const u32 handle = ::rt::control::guestCall(c, gfn::LevelObjectSpawn, copy);
    s_making = false;
    if (pk32(kWingmen + 0x18) == kTaken) wr32(kWingmen + 0x18, kNone);
    if (pk32(kWingmen + 0x1C) == kTaken) wr32(kWingmen + 0x1C, kNone);
    const u32 obj = (handle >> 16) != 0xFFFF ? objectOf(c, handle) : 0;
    if (!obj) {
        finish(r, kNone, "the game made no object");
        return true;
    }
    const u32 move = moverOf(obj);
    if (!move) {
        finish(r, kNone, "the object has no wingman AI");
        return true;
    }
    // the player's heading and our place (as WingmanSlotSet carries the matrix over to a new craft)
    for (u32 k = 0; k < 0x24; k += 4) wr32(obj + 0x84 + k, pk32(craft + 0x84 + k));
    for (int i = 0; i < 3; i++) wrf(obj + 0xA8 + u32(i) * 4, at[i]);
    if (inGameSlot(handle)) {  // (fill_slots: it took a free game slot; the game placed it in formation)
        finish(r, handle, "");
        return true;
    }
    if (s_madeExtra != obj) {
        finish(r, kNone, "the game didn't register it as a wingman");
        return true;
    }
    for (int i = 0; i < 3; i++) wrf(move + 0xE4 + u32(i) * 4, off[i]);
    {
        std::lock_guard lk(s_mu);
        s_slots[pos] = handle;
        s_custom[pos] = r.hasOffset;
        publish();
    }
    finish(r, handle, "");
    return true;
}

// a new formation: every extra without a mod's own offset gets its place in it
void reapply(Ctx& c) {
    int n = 0;
    for (int i = 0; i < kMaxExtras; i++) {
        if (s_custom[i]) continue;
        const u32 move = moverOf(objectOf(c, s_slots[i]));
        if (!move) continue;
        float off[3];
        defaultOffset(c, i, off);
        for (int k = 0; k < 3; k++) wrf(move + 0xE4 + u32(k) * 4, off[k]);
        n++;
    }
    lua::log("wingmen.set_formation: %s, %d extra(s) moved", s_formation == kFlockBack ? "flock_back" : s_formation == kFlockFront ? "flock_front" : "v", n);
}

void doRemove(Ctx& c, u32 h) {
    if (!isExtra(h)) return;
    if (const u32 obj = objectOf(c, h)) ::rt::control::guestCall(c, gfn::ObjectRemove, obj);
    lua::log("wingmen.remove: %08X", h);
}
}  // namespace

// Wingmen fly on the player's side (2026-12-18, thread "Fix Empire-side wingmen in custom levels"). A custom level's
// wingmen are made from a disc record (spawnWingman): an Imperial player's TIE wingmen come from a record that marks
// them by the level they were made for (radar kind 1 green on the Vader levels, where the colours are the game's way
// round; player_team.cpp swaps red / green for an Imperial player elsewhere, so they showed red), and a record's team
// may be the other side's (the Academy's stolen TIEs are rebels). Each wingman (the game's two and the extras) whose
// team is not the player's gets the player's team the game's way (world.set_team's queue: ObjectSetTeam? 7FCDC76C
// and the radar kind with it); one whose radar blip is the wrong colour gets its kind again (ObjectSetRadarKind?
// 7FCDC6A0: kind 0 = tag 0x26 for the imperials outside the Vader levels, 1 = tag 0x25 for the rebels; the rule of
// world.set_team). Nothing changes where they already match (every official mission).
namespace {
std::map<u32, int> s_sideWait;  // wingman object -> frames before it is looked at again (a team change is queued)
void sideFrame(Ctx& c) {
    const u32 craft = pk32(kPlayer);
    const u32 team = guestPtr(craft) ? pk32(craft + 8) : 0;
    for (auto it = s_sideWait.begin(); it != s_sideWait.end();) it = --it->second <= 0 ? s_sideWait.erase(it) : std::next(it);
    if (team != 1 && team != 2) return;
    const u32 level = pk32(gaddr::kCurrentLevel);
    const bool empireLevel = level == 16 || level == 17;
    const u32 wantTag = (team == 2) != empireLevel ? 0x26u : 0x25u, wrongTag = wantTag == 0x26u ? 0x25u : 0x26u;
    for (const u32 h : all()) {
        const u32 obj = objectOf(c, h);
        if (!liveObject(obj) || s_sideWait.count(obj)) continue;
        const u32 was = pk32(obj + 8);
        if (was != team) {
            if (::rt::worldspawn::setTeam(obj, team)) {
                s_sideWait[obj] = 30;
                logf("wingmen", "wingman %08X (class 0x%02X) was team %u: the player's team %u", h, ::rt::track::objectClass(obj), was, team);
            }
            continue;
        }
        // (a blip of the other colour only: no blip, or 0x28 not drawn, stays as it is)
        if ((::rt::control::guestCall(c, gfn::ObjectHasTag, obj, wrongTag) & 0xFF) &&
            !(::rt::control::guestCall(c, gfn::ObjectHasTag, obj, wantTag) & 0xFF)) {
            ::rt::control::guestCall(c, gfn::ObjectSetRadarKind, obj, wantTag == 0x26u ? 0u : 1u);
            s_sideWait[obj] = 30;
            logf("wingmen", "wingman %08X (class 0x%02X): radar kind %u (friendly for team %u)", h, ::rt::track::objectClass(obj),
                 wantTag == 0x26u ? 0u : 1u, team);
        }
    }
}
}  // namespace (side)

void giveGameSlots() {
    for (int i = 0; i < 2; i++) {
        AddReq r;
        r.slotsOnly = true;
        r.side = i == 0 ? -1.f : 1.f;
        r.mod = "custom level";
        s_adds.push_back(std::move(r));
    }
}

std::vector<u32> extras() {
    std::vector<u32> v;
    for (const auto& f : s_fast)
        if (const u32 h = f.load(); h != kNone) v.push_back(h);
    return v;
}
bool isExtra(u32 handle) {
    if (handle == kNone || handle == 0) return false;
    for (const auto& f : s_fast)
        if (f.load() == handle) return true;
    return false;
}
std::vector<u32> all() {
    std::vector<u32> v;
    for (int s = 0; s < 2; s++)
        if (const u32 h = pk32(kWingmen + 0x18 + u32(s) * 4); h != kNone && h != kTaken && h != 0) v.push_back(h);
    for (const u32 h : extras()) v.push_back(h);
    return v;
}
int slotOf(u32 handle) {
    if (handle == kNone || handle == 0) return -1;
    if (handle == pk32(kWingmen + 0x18)) return 0;
    if (handle == pk32(kWingmen + 0x1C)) return 1;
    for (int i = 0; i < kMaxExtras; i++)
        if (s_fast[i].load() == handle) return 2 + i;
    return -1;
}
u32 handleAt(int slot) {
    if (slot == 0 || slot == 1) {
        const u32 h = pk32(kWingmen + 0x18 + u32(slot) * 4);
        return h == kTaken ? kNone : h;
    }
    if (slot >= 2 && slot < 2 + kMaxExtras) return s_fast[slot - 2].load();
    return kNone;
}

void frame(Ctx& c, bool inMission, double dt) {
    initSlots();
    if (!inMission) {
        if (s_inMission) {  // the mission ended: everything goes
            for (AddReq& r : s_adds) finish(r, kNone, "the mission ended");
            s_adds.clear();
            s_removes.clear();
            s_dropped.clear();
            std::lock_guard lk(s_mu);
            s_slots.fill(kNone);
            publish();
        }
        s_sideWait.clear();
        s_inMission = false;
        return;
    }
    if (!guestPtr(pk32(kPlayer))) return;
    s_inMission = true;
    rebuild(c);
    sideFrame(c);  // (every wingman on the player's side: team and radar blip)
    if (s_reapply) {
        s_reapply = false;
        reapply(c);
    }
    std::vector<u32> removes;
    removes.swap(s_removes);
    for (const u32 h : removes) doRemove(c, h);
    if (s_adds.empty()) return;
    std::vector<AddReq> adds;
    adds.swap(s_adds);  // (a done callback may add more: next frame)
    size_t i = 0;
    for (; i < adds.size(); i++) {
        if (doAdd(c, adds[i])) continue;
        adds[i].waited += dt;
        if (adds[i].waited > kAddTimeout) {
            finish(adds[i], kNone, "the player didn't fly in time");
            continue;
        }
        break;  // (in order: the rest wait too)
    }
    for (; i < adds.size(); i++)
        if (adds[i].waited <= kAddTimeout) s_adds.push_back(std::move(adds[i]));
}
}  // namespace wingext

// --- the hooks (hooks.txt; the game's bodies are f_<addr>_orig) ------------------------------------------------
namespace we = wingext;

// WingmanRegister 7FCE83E8 (mgr r3, obj r4, obj+0x128 r5): every wingman gets its class file's health
// (objects.cpp); an object we are making while both slots look taken gets what a slotted wingman gets after its
// slot: tag 0x20 and the cutscene call.
// Any other wingman-class object the game leaves without a slot (both taken: a level's own Y-wing placed as an
// object took one) becomes an extra too. The game gives it its wingman AI but no follow offset (move +0xE4..+0xEC,
// set only with a slot), so it flew to whatever the fresh heap cell held: a hit effect's callback 7FC84F84 read as
// floats made it NaN on its first step, and its terrain sweep hung the game (BUGS-AND-FIXES 4.j3).
void hle_WingmanRegister(Ctx& c) {
    const u32 mgr = c.r[3], obj = c.r[4];
    gfn::WingmanRegister_orig(c);
    objects::wingmanRegistered(obj);  // (the game set health 100: the class file's Health, API 2.0 G13)
    if (!rt::guestPtr(obj)) return;
    const u32 h = pk32(obj + 0x14), move = we::moverOf(obj);
    if (we::inGameSlot(h) || !move) return;
    ::rt::control::guestCall(c, gfn::ObjectTagAdd, obj, we::kWingmanTag);
    if (pk8(mgr + 0x10))
        if (const u32 vt = pk32(obj + 0x80); rt::guestPtr(vt))
            if (const u32 fn = pk32(vt + 0x44); fn) we::callAt(c, fn, {obj, 1, 0, 0, 0});
    if (we::s_making) {
        we::s_madeExtra = obj;
        return;
    }
    we::initSlots();
    const int pos = we::freeSlot();
    float off[3];
    we::defaultOffset(c, pos >= 0 ? pos : we::kMaxExtras - 1, off);
    for (u32 k = 0; k < 3; k++) wrf(move + 0xE4 + 4 * k, off[k]);
    if (pos >= 0) {
        std::lock_guard lk(we::s_mu);
        we::s_slots[pos] = h;
        we::s_custom[pos] = false;
        we::publish();
    }
    logf("wingmen", "wingman %08X (class 0x%02X) got no game slot (%08X, %08X): extra %d, follow offset (%.0f, %.0f, %.0f)", h,
         ::rt::track::objectClass(obj), pk32(mgr + 0x18), pk32(mgr + 0x1C), pos >= 0 ? pos + 3 : -1, off[0], off[1], off[2]);
}

// WingmanUnregister 7FCE86D4 (mgr r3, handle r4): only the game's slots touch the count (an extra, or any
// wingman-class object without a slot, used to take one off it: the count bug)
void hle_WingmanUnregister(Ctx& c) {
    const u32 mgr = c.r[3], h = c.r[4];
    // A wingman of the game's two slots that goes is never an extra afterwards: a ship swap (craft_swap.cpp
    // swapWingmen, WingmanSlotSet) removes the old two and their objects stay a while with the tag, and they were
    // taken in as extras (the Hoth test 2026-12-02: 4 wingmen, after an X-wing swap "4/6, 2 dead"). An extra is
    // kept out for 120 frames only (its object may live on a moment; a savestate from before can bring it back).
    const bool slotted = h != we::kNone && (h == pk32(mgr + 0x18) || h == pk32(mgr + 0x1C));
    if (h != we::kNone) we::s_dropped[h] = slotted ? -1 : 120;
    if (slotted) return gfn::WingmanUnregister_orig(c);
    if (we::isExtra(h)) {
        std::lock_guard lk(we::s_mu);
        for (u32& s : we::s_slots)
            if (s == h) s = we::kNone;
        we::publish();
    }
}

// WingmenApplyOrder 7FCE8848 (mgr r3, order r4): the extras get the order too
void hle_WingmenApplyOrder(Ctx& c) {
    const u32 order = c.r[4];
    gfn::WingmenApplyOrder_orig(c);
    const std::vector<u32> ex = we::extras();
    if (ex.empty()) return;
    for (const u32 h : ex) {
        const u32 move = we::moverOf(we::objectOf(c, h));
        if (!move) continue;
        if (const u32 fn = pk32(pk32(move + 0x74) + 0x14); fn) we::callAt(c, fn, {move, order, 0, 0, 0});
    }
}

// WingmenAttackTag 7FCE877C (mgr r3, tag r4): order 3 and the tag in the target filter for the extras too
void hle_WingmenAttackTag(Ctx& c) {
    const u32 tag = c.r[4];
    gfn::WingmenAttackTag_orig(c);
    const std::vector<u32> ex = we::extras();
    if (ex.empty()) return;
    int i = 2;
    for (const u32 h : ex) {
        const u32 obj = we::objectOf(c, h), move = we::moverOf(obj);
        if (!move) continue;
        if (const u32 fn = pk32(pk32(move + 0x74) + 0x18); fn) we::callAt(c, fn, {move, 3, 0, 0, 0}, 0.1 * i);
        i++;
        if (pk8(move + 0x79) != 3) continue;
        ::rt::control::guestCall(c, gfn::AiTargetsClear, obj + 0x128);       // AiTargetsClear?
        ::rt::control::guestCall(c, gfn::AiTargetsAddTag, obj + 0x128, tag);  // AiTargetsAddTag?
    }
}

// WingmanAimAtTarget 7FCE9250 (mgr r3, shooter r4, muzzle r5): an extra's shot turns toward the aim target too
// (the game's body, with slot 0 holding the extra's handle for the call)
void hle_WingmanAimAtTarget(Ctx& c) {
    const u32 mgr = c.r[3], shooter = c.r[4];
    const u32 h = rt::guestPtr(shooter) ? pk32(shooter + 0x14) : we::kNone;
    if (!we::isExtra(h)) return gfn::WingmanAimAtTarget_orig(c);
    const u32 s0 = pk32(mgr + 0x18);
    wr32(mgr + 0x18, h);
    gfn::WingmanAimAtTarget_orig(c);
    if (pk32(mgr + 0x18) == h) wr32(mgr + 0x18, s0);
}

// --- Lua ------------------------------------------------------------------------------------------------------
namespace lua::wingext {
namespace w = rt::wingext;

void reset() {
    w::s_adds.clear();  // (their callbacks are the old state's)
    w::s_removes.clear();
    if (w::s_formation != w::kV) w::s_formation = w::kV, w::s_reapply = true;  // (the mod that set it may be gone)
}

namespace {
sol::object nilOf(sol::this_state ts) { return sol::make_object(ts, sol::lua_nil); }
const char* modNow() {
    const int m = currentMod();
    return m >= 0 ? modName(m) : "?";
}
bool inMission() { return rt::guestPtr(pk32(w::kPlayer)); }
}  // namespace

void bind(sol::state& lua) {
    sol::object wo = lua["wingmen"];
    sol::table wingmen = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("wingmen");

    // wingmen.add([{ class = objects.XWING, offset = { x, y, z }, fill_slots = false, done = function(handle, why) end }])
    //   -> true, or false and why. The wingman is made at the next frame (once the player flies), behind the player.
    wingmen["add"] = [](sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        if (!inMission()) return {false, "not in a mission"};
        w::AddReq r;
        r.mod = modNow();
        if (opts) {
            const sol::table& o = *opts;
            sol::object cls = o["class"];
            if (cls.get_type() == sol::type::number) {
                const int k = cls.as<int>();
                if (k < 0x77 || k > 0x7C) return {false, "class must be a wingman craft (0x77-0x7C: XWING .. TIE_FIGHTER_SQUADRON)"};
                r.cls = u32(k);
            } else if (cls.get_type() != sol::type::lua_nil) {
                return {false, "class must be a number"};
            }
            sol::object off = o["offset"];
            if (off.is<sol::table>()) {
                sol::table t = off.as<sol::table>();
                for (int i = 0; i < 3; i++) {
                    sol::object v = t[i + 1];
                    if (v.get_type() != sol::type::number) return {false, "offset must be { x, y, z }"};
                    const double d = v.as<double>();
                    if (!std::isfinite(d) || std::fabs(d) > 2000.0) return {false, "offset: each value within +-2000"};
                    r.offset[i] = float(d);
                }
                r.hasOffset = true;
            }
            r.fillSlots = o.get_or("fill_slots", false);
            sol::object done = o["done"];
            if (done.get_type() == sol::type::function) r.done = makeCallback(done.as<sol::protected_function>());
        }
        int room = w::kMaxExtras;
        for (const auto& f : w::s_fast) room -= f.load() != w::kNone;
        if (int(w::s_adds.size()) >= room) return {false, "no room: 7 extra wingmen at most"};
        w::s_adds.push_back(std::move(r));
        return {true, ""};
    };
    // wingmen.remove(handle) -> true, or false and why: an extra wingman leaves (the game's two can't be removed)
    wingmen["remove"] = [](double hd) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!w::isExtra(h)) return {false, "not an extra wingman"};
        w::s_removes.push_back(h);
        return {true, ""};
    };
    // wingmen.extras() -> the extras' handles, slot 3 first
    wingmen["extras"] = [](sol::this_state ts) -> sol::object {
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        int n = 0;
        for (const u32 h : w::extras()) t[++n] = double(h);
        return t;
    };
    // wingmen.count() -> how many wingmen you have now (the game's two and the extras)
    wingmen["count"] = []() { return int(w::all().size()); };
    // wingmen.slot(handle) -> 1, 2 (the game's), 3 .. 9 (extras), or nil
    wingmen["slot"] = [](sol::this_state ts, double hd) -> sol::object {
        const int s = w::slotOf(u32(int64_t(hd)));
        return s < 0 ? nilOf(ts) : sol::make_object(ts, s + 1);
    };
    // wingmen.get_offset(handle) -> x, y, z: where it flies when it follows you (its slot in the formation); nil if none
    wingmen["get_offset"] = [](sol::this_state ts, double hd) -> std::tuple<sol::object, sol::object, sol::object> {
        const u32 h = u32(int64_t(hd));
        if (w::slotOf(h) < 0 || !inMission()) return {nilOf(ts), nilOf(ts), nilOf(ts)};
        const u32 move = w::moverOf(w::objectFromTable(h));
        if (!move) return {nilOf(ts), nilOf(ts), nilOf(ts)};
        return {sol::make_object(ts, double(pkf(move + 0xE4))), sol::make_object(ts, double(pkf(move + 0xE8))),
                sol::make_object(ts, double(pkf(move + 0xEC)))};
    };
    // wingmen.set_formation([name]) -> the formation of the extra wingmen: "v" (default: a wider V, one more each side per
    // row), "flock_back" (in line behind each of the game's two, like a flock of birds), "flock_front" (in line ahead
    // of them). With a name: sets it (the extras move into it at the next frame; offsets a mod set itself are kept)
    // and returns true, or false and why.
    ::rt::lua::getSet(wingmen, "formation", [](sol::this_state ts, sol::optional<std::string> name) -> std::tuple<sol::object, sol::object> {
        static const char* kNames[] = {"v", "flock_back", "flock_front"};
        if (!name) return {sol::make_object(ts, kNames[w::s_formation.load()]), nilOf(ts)};
        for (int i = 0; i < 3; i++)
            if (*name == kNames[i]) {
                if (w::s_formation != i) w::s_formation = i, w::s_reapply = true;
                return {sol::make_object(ts, true), nilOf(ts)};
            }
        return {sol::make_object(ts, false), sol::make_object(ts, std::string("a formation is \"v\", \"flock_back\" or \"flock_front\""))};
    });
    // wingmen.set_offset(handle, x, y, z) -> true, or false and why: its place in the formation (any wingman,
    // the game's two included; the game sets theirs again only when they are made)
    wingmen["set_offset"] = [](double hd, double x, double y, double z) -> std::tuple<bool, std::string> {
        const u32 h = u32(int64_t(hd));
        if (!inMission()) return {false, "not in a mission"};
        if (w::slotOf(h) < 0) return {false, "not a wingman"};
        for (const double d : {x, y, z})
            if (!std::isfinite(d) || std::fabs(d) > 2000.0) return {false, "each value within +-2000"};
        const u32 move = w::moverOf(w::objectFromTable(h));
        if (!move) return {false, "it is gone"};
        wrf(move + 0xE4, float(x)), wrf(move + 0xE8, float(y)), wrf(move + 0xEC, float(z));
        if (const int slot = w::slotOf(h); slot >= 2) w::s_custom[slot - 2] = true;  // (kept when the formation changes)
        return {true, ""};
    };
}
}  // namespace lua::wingext
}  // namespace rt
