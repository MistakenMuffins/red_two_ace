// Player craft swap (craft_swap.h): the swap logo's three steps, on request.
#include "craft_swap.h"
#include "control.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "lang.h"
#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace rt {
namespace gfx {
void toast(const std::string& text);
}

namespace craftswap {
namespace {

constexpr gaddr::GameAddr kPlayer = gaddr::kPlayer;        // the player struct (+0 craft)
constexpr gaddr::GameAddr kGame = gaddr::kGameObject;          // the game object (+0x21B: the logo waits while it is set)
constexpr gaddr::GameAddr kCraftDestroy = gaddr::kCraftDestroyFn;  // in every player craft's vtable
constexpr gaddr::GameAddr kGameState = gaddr::kGameState;     // 0 play, 1 loading / cutscene, 2 paused, 3 front end (object_track.cpp)
constexpr gaddr::GameAddr kCameraPtr = gaddr::kCameraPtr;     // [r13 - 0x4FD8]: the game camera
constexpr gaddr::GameAddr kCameraBlend = gaddr::kSwapCameraBlend;   // [r2 - 0x4B90]: the blend time the swap logo passes
constexpr int kTimeoutFrames = 600;        // 10 s of streaming: give up and load the old craft back

struct Names {
    const char* display;  // logs and name matching (the toast shows menus\text ENG_CRAFT_<LUA NAME>)
    const char* lua;
};
const Names kNames[kCount] = {
    {"X-wing", "xwing"},       {"B-wing", "bwing"},         {"A-wing", "awing"},
    {"Cloud car", "cloudcar"}, {"Snowspeeder", "speeder"},  {"Y-wing", "ywing"},
    {"Millennium Falcon", "falcon"}, {"Falcon gun turret", "falcongun"}, {"TIE fighter", "tie"},
    {"Vader's TIE", "vader"},  {"T-16 skyhopper", "t16"},   {"Imperial shuttle", "shuttle"},
    {"Slave I", "slave1"},     {"Naboo starfighter", "nsf"}, {"Rudi's car", "rudi"},
};


// the player's craft object, 0 when there is none (or it is not a player craft yet)
u32 playerCraft() {
    const u32 p = pk32(kPlayer);
    if (!guestPtr(p)) return 0;
    const u32 vt = pk32(p + 0x80);
    if (vt < 0x7F000000u || vt >= kGuestRamEnd) return 0;
    static u32 lastVt = 0;
    static bool lastCraft = false;
    if (vt != lastVt) {
        lastVt = vt, lastCraft = false;
        for (u32 o = 0; o < 0x400 && !lastCraft; o += 4) lastCraft = pk32(vt + o) == kCraftDestroy;
    }
    return lastCraft ? p : 0;
}
int craftIndex(u32 craft) {
    const u32 i = pk32(craft + 0x368);
    return i < u32(kCount) ? int(i) : -1;
}
float maxHealth(u32 craft) {  // its PLAYERconfigEntry (+0x37C) +0xF4
    const u32 cfg = pk32(craft + 0x37C);
    return guestPtr(cfg) ? pkf(cfg + 0xF4) : 0.f;
}


enum class Phase { Idle, Loading };
Phase s_phase = Phase::Idle;
std::atomic<int> s_request{-1};
std::atomic<int> s_wingAfter{kWingKeep};  // the wingmen with the next swap: kWingKeep, kWingMatch or a craft
std::atomic<int> s_wingRequest{kWingKeep};  // the wingmen alone (no player swap), a craft index
std::atomic<bool> s_keepHealth{true}, s_busy{false};
std::atomic<int> s_current{-1};
int s_target = -1, s_from = -1, s_frames = 0;
u32 s_craftAtStart = 0;
float s_healthShare = 1.f;
bool s_keep = true;

std::mutex s_mu;
std::string s_status = "ready";
void setStatus(const std::string& s) {
    std::lock_guard lk(s_mu);
    s_status = s;
}
void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    setStatus(b);
    logf("swap", "%s", b);
}

Result s_result;  // (guest thread)
void report(bool ok, int from, int to, const std::string& why) {
    s_result.serial++;
    s_result.ok = ok, s_result.from = from, s_result.to = to, s_result.why = why;
}

// the game is somewhere a swap can happen: a flying craft, no pause / cutscene flag
constexpr u32 kLanded = 5;          // craft state 5: landed (LandStop? 7FC35D04, the craft's vt +0x1F0)
constexpr u32 kVtLandStop = 0x1F0;
bool canSwapNow(u32 craft) {
    if (!craft) return false;
    if (pk32(kGameState) != 0) return false;               // paused (the pause menu swaps the craft's textures: crash)
    if (peekGuest32(kGame + 0x218) & 0xFF) return false;  // byte +0x21B (the swap logo's own check)
    // state 0 flying, or 5 landed (player.land, a swap cone's parking: the game's own swap switches there too); not
    // docking, dead, a cutscene
    const u32 st = pk32(craft + 0x370);
    return st == 0 || st == kLanded;
}

constexpr gaddr::GameAddr kLevelTables = gaddr::kLevelTables;

void start(Ctx& c, int index, bool keepHealth) {
    const u32 craft = playerCraft();
    if (!craft) {
        say("no player craft (start a mission and fly first)");
        report(false, -1, index, "no craft");
        return;
    }
    const int from = craftIndex(craft);
    if (from == index) {
        say("already flying the %s", kNames[index].display);
        report(false, from, index, "already flying it");
        return;
    }
    if (!canSwapNow(craft)) {
        say("can't swap now (craft state %u: only while flying, not paused or in a cutscene; game state %u)", pk32(craft + 0x370),
            pk32(kGameState));
        report(false, from, index, "not flying");
        return;
    }
    const float mx = maxHealth(craft);
    s_healthShare = mx > 0.f ? pkf(craft + 0x6F4) / mx : 1.f;
    s_keep = keepHealth;
    s_target = index, s_from = from, s_frames = 0, s_craftAtStart = craft;
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = u32(index); }, gfn::CraftReadAhead);  // free old, queue new files
    s_phase = Phase::Loading;
    s_busy = true;
    say("loading %s (from %s, health %.0f%%)", kNames[index].display, from >= 0 ? kNames[from].display : "?", s_healthShare * 100.f);
}

// The camera follows the craft it was set up for: CameraModeSet? 0x7FC1A670(camera, mode, f1 blend)
// rebuilds the view from the player's current craft (its vt+0x330 / +0x32C camera points). The
// swap logo calls it with the camera's own mode (camera +0xE20) once the new craft is out of the
// dock; without it the camera stays where the old craft was (the test, 2026-11-29).
void rebindCamera(Ctx& c) {
    const u32 cam = pk32(kCameraPtr);
    if (!guestPtr(cam)) {
        logf("swap", "no camera at [%08X] to re-attach", u32(kCameraPtr));
        return;
    }
    const u32 mode = pk32(cam + 0xE20);
    const double blend = double(pkf(kCameraBlend));
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = cam, t.r[4] = mode, t.f[1] = t.ps1[1] = blend; }, gfn::CameraAttach);
    logf("swap", "camera %08X re-attached to the new craft (mode %u, blend %.2f)", cam, mode, blend);
}

// ---- wingmen ------------------------------------------------------------------------------------
// The swap logo's own wingman change (OBJcraftSelect::Update 7FCFC10C, right after PlayerCraftSwitch):
// 7FCE90E8(kWingmen) -> 7FCE913C(kWingmen, record id, slot) for both: the wingman's transform (0x44
// bytes at obj+0x84) is kept, the object deleted (7FC0CFC8) and a new one made from the level record
// (LevelObjectSpawn 7FC2030C) whose id the new craft's config gives (+0x9C). Only the wingman classes
// 0x77-0x7C register as wingmen (their LevelObjectSpawn case calls 7FCE83E8(kWingmen, obj, obj+0x128)),
// and only a class the level has a record of has its models loaded (the spawn menu crashed / drew a
// glowing TIE otherwise), so a craft without one keeps the old wingmen.
constexpr gaddr::GameAddr kWingmen = gaddr::kWingmen;   // +0x14 the player's object, +0x18 / +0x1C the wingmen's handles
u16 wingmanClass(int index) {  // the wingman class of a craft, 0 none (CLASS-IDS.md)
    switch (index) {
        case 0: return 0x77;  // X-wing
        case 2: return 0x78;  // A-wing
        case 1: return 0x79;  // B-wing
        case 5: return 0x7A;  // Y-wing
        case 4: return 0x7B;  // snowspeeder
        case 8: return 0x7C;  // TIE fighter
        default: return 0;
    }
}
u32 recordClass(u32 rec) { return pk32(rec) >> 16; }
// a level record id as 7FCE913C takes it -> the record, 0 none: low 16 bits = record number from 1
// (0 / 0xFFFF none), bits 16-23 must be 0, and the record's byte +2 must be ZERO (7FCE9188: lbz +2,
// bne -> no record). (Until 2026-11-30 we wanted +2 set, so no record ever matched.)
u32 levelRecordById(u32 id) {
    const u32 n = id & 0xFFFFu;
    if (n == 0 || n == 0xFFFFu || ((id >> 16) & 0xFFu) != 0) return 0;
    const u32 table = pk32(pk32(kLevelTables) + 0x54);
    if (!guestPtr(table)) return 0;
    const u32 rec = pk32(table + (n - 1) * 4);
    if (!guestPtr(rec)) return 0;
    return (pk32(rec) & 0xFF00u) == 0 ? rec : 0;
}
// the record id the game itself uses for the CURRENT player craft's wingmen (7FCE90E8):
// [[[kWingmen + 0x14] + 0xF4] + 0x9C]; 0 none
u32 gameWingmanId() {
    const u32 pl = pk32(kWingmen + 0x14);
    if (!guestPtr(pl)) return 0;
    const u32 cfg = pk32(pl + 0xF4);
    return guestPtr(cfg) ? pk32(cfg + 0x9C) : 0;
}
// the level record to make a craft's wingmen from: for the craft the player flies now, the one the
// game's own logo swap would use (gameWingmanId); else the level's first usable record of the craft's
// wingman class; 0 none
u32 wingmanRecord(int index) {
    const u16 cls = wingmanClass(index);
    if (!cls) return 0;
    const u32 craft = playerCraft();
    if (craft && craftIndex(craft) == index)
        if (const u32 rec = levelRecordById(gameWingmanId()); rec && recordClass(rec) == cls) return rec;
    const u32 table = pk32(pk32(kLevelTables) + 0x54);
    if (!guestPtr(table)) return 0;
    for (u32 i = 0, bad = 0; i < 4096 && bad < 256; i++) {
        const u32 rec = pk32(table + i * 4);
        if (!guestPtr(rec)) {
            bad++;
            continue;
        }
        bad = 0;
        if (recordClass(rec) == cls && (pk32(rec) & 0xFF00u) == 0) return rec;  // (+2 clear: 7FCE913C's check)
    }
    return 0;
}
// the log line when no record is found: which wingman classes the level has (and how many have +2 set)
void logWingmanRecords() {
    const u32 table = pk32(pk32(kLevelTables) + 0x54);
    if (!guestPtr(table)) return;
    int have[6] = {}, flagged[6] = {};
    for (u32 i = 0, bad = 0; i < 4096 && bad < 256; i++) {
        const u32 rec = pk32(table + i * 4);
        if (!guestPtr(rec)) {
            bad++;
            continue;
        }
        bad = 0;
        const u32 cls = recordClass(rec);
        if (cls >= 0x77 && cls <= 0x7C) have[cls - 0x77]++, flagged[cls - 0x77] += (pk32(rec) & 0xFF00u) != 0;
    }
    logf("swap", "wingman records in this level: X %d(%d) A %d(%d) B %d(%d) Y %d(%d) speeder %d(%d) TIE %d(%d) [(n) = +2 set, unusable]; "
         "the game's id for the current craft %08X", have[0], flagged[0], have[1], flagged[1], have[2], flagged[2], have[3], flagged[3],
         have[4], flagged[4], have[5], flagged[5], gameWingmanId());
}
// gives both living wingmen the craft; how many changed (-1: no wingman version in this level)
int swapWingmen(Ctx& c, int index) {
    const u32 rec = wingmanRecord(index);
    if (!rec) {
        say("wingmen keep their craft: this level has no %s wingman", index >= 0 && index < kCount ? kNames[index].display : "?");
        logWingmanRecords();
        return -1;
    }
    int changed = 0;
    for (int slot = 0; slot < 2; slot++) {
        const u32 handle = pk32(kWingmen + 0x18 + u32(slot) * 4);
        const u32 obj = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = handle; }, gfn::HandleToObject);  // handle -> object
        if (!guestPtr(obj)) continue;
        u32 xf[17];
        for (int k = 0; k < 17; k++) xf[k] = pk32(obj + 0x84 + u32(k) * 4);
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = obj; }, gfn::ObjectRemove);  // delete
        const u32 h = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = rec; }, gfn::LevelObjectSpawn);  // LevelObjectSpawn
        if (h == 0xFFFFFFFFu) continue;
        const u32 made = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = h; }, gfn::HandleToObject);
        if (!guestPtr(made)) continue;
        for (int k = 0; k < 17; k++) wr32(made + 0x84 + u32(k) * 4, xf[k]);
        changed++;
    }
    say("%d wingm%s now in the %s (record %08X)", changed, changed == 1 ? "an" : "en", kNames[index].display, rec);
    return changed;
}
int s_wingChanged = 0, s_wingSerial = 0, s_wingCraft = -1;  // (guest thread) the last change: how many (-1 none possible), its number

// The old craft's handle dies with the swap, but the AI guns a mission script pointed at the player still name it:
// AiSetTarget? 7FCDCFB4 (vt+0x54, script actions A41 / A43) puts up to 4 handles in the object slots (+0x34, 8 bytes
// each, -1 ends) of every gun / seeker block of an object (+0xE8 list, next +0x84). A gun's first target query
// (TargetQueryA? 7FC6D11C) only looks at those, so with a dead handle it finds nothing, ever: the Star Destroyer's
// turbolasers on Razor Rendezvous stopped turning and firing after a swap (BUGS-AND-FIXES 2.78). The game's own swap
// (the logo) comes before any script runs, so it never had to. Every live object's blocks get the new handle.
int retargetGuns(u32 oldHandle, u32 newHandle) {
    const u32 objs = pk32(gaddr::kObjectTable + 0x274), objGens = pk32(gaddr::kObjectTable + 0x27C);
    if (!guestPtr(objs) || objGens <= objs || oldHandle == newHandle) return 0;
    const u32 count = std::min((objGens - objs) / 4, 0x4000u);
    int n = 0;
    for (u32 i = 0; i < count; i++) {
        const u32 obj = pk32(objs + i * 4);
        if (!worldspawn::liveObject(obj)) continue;
        // (AI objects only: their vt+0x54 is AiSetTarget, the one that fills these blocks; +0xE8 is something else
        //  on the rest)
        if (pk32(pk32(obj + 0x80) + 0x54) != GA(0x7FCDCFB4u)) continue;
        u32 blk = pk32(obj + 0xE8);
        for (int k = 0; guestPtr(blk) && k < 64; blk = pk32(blk + 0x84), k++)
            for (u32 s = 0; s < 4; s++) {
                const u32 at = blk + 0x34 + s * 8;
                if (pk32(at) == 0xFFFFFFFFu) break;
                if (pk32(at) == oldHandle) wr32(at, newHandle), n++;
            }
    }
    return n;
}

void finish(Ctx& c) {
    const u32 oldHandle = pk32(s_craftAtStart + 0x14);
    const bool landed = pk32(s_craftAtStart + 0x370) == kLanded;
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = u32(s_target), t.r[5] = 0; }, gfn::PlayerCraftSwitch);  // PlayerCraftSwitch
    if (playerCraft()) rebindCamera(c);
    const u32 craft = playerCraft();
    // a landed craft's swap stays landed (the new craft is built flying, speed 0): LandStop? (vt +0x1F0) parks it, for
    // player.take_off (the swap cone launches it at once, LaunchStart? vt +0x1EC)
    if (landed && craft && pk32(craft + 0x370) == 0) {
        const u32 fn = pk32(pk32(craft + 0x80) + kVtLandStop);
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = craft, t.ctr = fn; }, [](Ctx& t) { dispatch(t, t.ctr); });
    }
    const int now = craft ? craftIndex(craft) : -1;
    if (now != s_target) {
        say("PlayerCraftSwitch ran but the craft is %d, not %d (%s)", now, s_target, kNames[s_target].display);
        report(false, s_from, s_target, "the game kept another craft");
    } else {
        report(true, s_from, s_target, "");
        const float mx = maxHealth(craft);
        // (PlayerCraftSwitch keeps the old craft's health number: an X-wing's 198 stayed on a 180 snowspeeder. keep_health
        //  false = full health, as documented: written too, 2026-12-22)
        if (mx > 0.f) {
            const float share = !s_keep ? 1.f : s_healthShare > 0.01f ? (s_healthShare < 1.f ? s_healthShare : 1.f) : 0.01f;
            wr32(craft + 0x6F4, fbits(share * mx));
        }
        say("swapped to %s after %d frames of loading (craft %08X, vtable %08X, health %.0f / %.0f)", kNames[s_target].display, s_frames,
            craft, pk32(craft + 0x80), pkf(craft + 0x6F4), mx);
        std::string key = std::string("ENG_CRAFT_") + kNames[s_target].lua;
        for (char& ch : key) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        gfx::toast(lang::text("ENG_CRAFT_SWAPPED", {lang::text(key)}));
        if (const int n = retargetGuns(oldHandle, pk32(craft + 0x14)))
            logf("swap", "%d AI gun target slot%s moved from the old craft (handle %08X) to the new one (%08X)", n, n == 1 ? "" : "s",
                 oldHandle, pk32(craft + 0x14));
        const int wing = s_wingAfter.exchange(kWingKeep);
        const int wingCraft = wing == kWingMatch ? s_target : wing;
        if (wingCraft >= 0) s_wingChanged = swapWingmen(c, wingCraft), s_wingCraft = wingCraft, s_wingSerial++;
    }
    s_phase = Phase::Idle;
    s_busy = false;
}

void abandon(Ctx& c, const char* why) {
    say("swap to %s abandoned: %s", s_target >= 0 ? kNames[s_target].display : "?", why);
    report(false, s_from, s_target, why);
    // the old craft's files were freed by the request: queue them again (it is still the craft)
    const u32 craft = playerCraft();
    if (craft && craftIndex(craft) >= 0)
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer, t.r[4] = u32(craftIndex(craft)); }, gfn::CraftReadAhead);
    s_phase = Phase::Idle;
    s_busy = false;
}

}  // namespace

const char* displayName(int i) { return i >= 0 && i < kCount ? kNames[i].display : "?"; }
const char* luaName(int i) { return i >= 0 && i < kCount ? kNames[i].lua : "?"; }
int indexOf(const char* name) {
    if (!name || !*name) return -1;
    char* end = nullptr;
    const long n = strtol(name, &end, 10);
    if (end && *end == 0) return n >= 0 && n < kCount ? int(n) : -1;
    auto same = [](const char* a, const char* b) {
        for (; *a && *b; a++, b++)
            if (std::tolower(u8(*a)) != std::tolower(u8(*b))) return false;
        return *a == *b;
    };
    for (int i = 0; i < kCount; i++)
        if (same(name, kNames[i].lua) || same(name, kNames[i].display)) return i;
    return -1;
}
bool swappable(int index) { return index >= 0 && index < kCount && index != 7; }
bool request(int index, bool keepHealth, int wingmen) {
    if (!swappable(index) || s_busy.load()) return false;
    s_keepHealth = keepHealth;
    s_wingAfter = wingmen;
    s_request = index;
    return true;
}
bool busy() { return s_busy.load() || s_request.load() >= 0; }
std::string whyNot() {
    if (busy()) return "loading";
    const u32 craft = playerCraft();
    if (!craft) return "no craft";
    if (pk32(kGameState) == 2) return "paused";
    if (pk32(kGameState) != 0) return "not flying";
    if (peekGuest32(kGame + 0x218) & 0xFF) return "the game is changing craft";
    if (const u32 st = pk32(craft + 0x370); st != 0 && st != kLanded) return "not flying";
    return "";
}
Result lastResult() { return s_result; }
bool requestWingmen(int index) {
    if (!wingmanClass(index)) return false;
    s_wingRequest = index;
    return true;
}
bool wingmanCraft(int index) { return wingmanRecord(index) != 0; }
int wingmenChanged(int* serial, int* craft) {
    if (serial) *serial = s_wingSerial;
    if (craft) *craft = s_wingCraft;
    return s_wingChanged;
}
int currentIndex() { return s_current.load(); }
std::string status() {
    std::lock_guard lk(s_mu);
    return s_status;
}

void frame(Ctx& c) {
    const u32 craft = playerCraft();
    s_current = craft ? craftIndex(craft) : -1;
    if (s_phase == Phase::Idle) {
        if (const int w = s_wingRequest.exchange(kWingKeep); w >= 0 && craft && canSwapNow(craft))
            s_wingChanged = swapWingmen(c, w), s_wingCraft = w, s_wingSerial++;
        const int want = s_request.exchange(-1);
        if (want >= 0) start(c, want, s_keepHealth.load());
        return;
    }
    // loading
    s_frames++;
    if (!craft || craft != s_craftAtStart) {  // mission ended / reloaded under us
        s_phase = Phase::Idle;
        s_busy = false;
        say("swap to %s dropped: the player craft changed while loading", kNames[s_target].display);
        report(false, s_from, s_target, "the mission changed while loading");
        return;
    }
    if (s_frames > kTimeoutFrames) {
        abandon(c, "files still not loaded after 10 s");
        return;
    }
    const bool ready = (::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPlayer; }, gfn::PlayerCraftAssetsReady) & 0xFF) != 0;
    if (!ready) return;
    if (!canSwapNow(craft)) {  // (died or paused while loading: wait until flying again)
        if (s_frames % 120 == 0) setStatus(std::string("loaded ") + kNames[s_target].display + ", waiting until you fly");
        return;
    }
    finish(c);
}

}  // namespace craftswap

}  // namespace rt
