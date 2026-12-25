// Cheats (cheats.h): the table of cheats, their values, and the hooks that make them work.
//
// Where each one acts (addresses from API\research\hardcoded-values\VALUES.md and the call
// recordings, API\research\function-names\NAMES.md):
//   game_speed           the frame time GameFrameDelta (0x7FD46244) returns, scaled (missions only),
//                        on top of game.set_speed / game.set_hold (lua_play.cpp) and the editor's paused world
//   ship_speed           the player craft's config (craft +0x37C): speeds +0x0C brake, +0x10 cruise,
//                        +0x14 the one between (floats)
//   player_damage        the same config: laser damage +0x118 / upgraded +0x11C, secondary damage
//                        +0x160..+0x16C (ints); the B-wing's charged shot +0x1A4 / +0x1A8 (ints)
//   rapid_fire           the same config: laser repeat / press times +0x110 / +0x114 (floats, divided),
//                        and the craft's laser block, which copies them when the craft is made
//   enemy_fire_*         AiGunUpdate (0x7FCDEB50, gun r3, dt f1): the gun's fire countdown (+0xA8) runs
//                        k times as fast, by the gun owner's (+0x68) group; enemies only (owner team +0x08)
//   enemy_damage         PLAYERcraft::Damage (0x7FC3BD50, obj r3, hit r4): the hit's amount (+0x10)
//                        scaled for the call, then put back
//   no_overheat          the laser block's charge (+0x14 of the block, per class) kept full
//   infinite_boost       the burst crafts' boost timer (A-wing +0x9F0, Snowspeeder +0xE48, T-16 +0xF50)
//                        held at the top of the burst while boost is held, ready again once let go
//   (ship_speed also keeps the chase camera's follow speed up with the craft, cameraFrame)
//   no_bounds            CraftAtEdge (0x7FC40BC8, craft r3; every frame through the craft's vt +0x1B8):
//                        the level's bounds box flag (byte 0x7FDEFF08, box 0x7FDEFF0C / 0x7FDEFF18) reads 0
//                        for the call, so the game takes its in-bounds path and never starts the turn back
//   enemy_health         (original missions only, like enemy_spawns) ObjectBaseInit (objects.cpp hle) queues each new object; a frame later (its team is set
//                        then) an enemy's health +0xE4 is multiplied, unless it was already hit (Rogue Elites)
//   enemy_spawns         the same queue: an enemy fighter (TIE fighter / interceptor / bomber) made by an original
//                        mission gets enemy_spawns - 1 twins beside it, each a world.spawn flight group of one (its
//                        member circles, then chases you; no path, script id or death script: missions never count it)
//   free_cam             the free camera (free_cam.cpp, Ctrl+E): on / off through cam::setEnabled
//   skip_cutscene        the game's own scene skip (hle_game.cpp, as pressing B; in flight: the next cutscene)
//   next_cutscene, next_objective, win   object_track.cpp forces the waiting trigger
//
// The config is a heap record per craft: the values found there are kept as the originals, and
// what is written is always original x multiplier, so turning a cheat off (or to 1) writes the
// originals back. A new craft (a respawn into a new object, a swap, the next mission) starts over.
#include "cheats.h"

#include "craft_swap.h"
#include "custom_level.h"
#include "ext.h"
#include "object_track.h"
#include "camera_api.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "lang.h"
#include "hardpoints.h"
#include "mod_ui.h"
#include "objects.h"
#include "runtime.h"
#include "settings.h"
#include "ship_parts.h"
#include "world_spawn.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <set>

namespace rt {
namespace gfx {
void toast(const std::string& text);
}
namespace lua {
void log(const char* fmt, ...);  // lua_core.h: one line in debug\lua.log (without sol2 here)
}

namespace cheats {
namespace {

constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;
constexpr gaddr::GameAddr kModeAddr = gaddr::kMainMode;  // 6: the front end
constexpr gaddr::GameAddr kCraftDestroy{0x7FC3E528u};

// label / help: menus\text keys (lang::text where shown)
const std::vector<Info> kList = {
    {"game_speed", "CHEAT_GAME_SPEED", "CHEAT_GAME_SPEED_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"ship_speed", "CHEAT_SHIP_SPEED", "CHEAT_SHIP_SPEED_HELP", Kind::Number, 0.5, 4.0, 0.25, 1.0, true},
    {"player_damage", "CHEAT_PLAYER_DAMAGE", "CHEAT_PLAYER_DAMAGE_HELP", Kind::Number, 1.0, 10.0, 0.5, 1.0, true},
    {"enemy_damage", "CHEAT_ENEMY_DAMAGE", "CHEAT_ENEMY_DAMAGE_HELP", Kind::Number, 0.0, 10.0, 0.25, 1.0, true},
    {"rapid_fire", "CHEAT_RAPID_FIRE", "CHEAT_RAPID_FIRE_HELP", Kind::Number, 1.0, 4.0, 0.5, 1.0, true},
    {"enemy_fire_fighters", "CHEAT_ENEMY_FIRE_FIGHTERS", "CHEAT_ENEMY_FIRE_FIGHTERS_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"enemy_fire_turrets", "CHEAT_ENEMY_FIRE_TURRETS", "CHEAT_ENEMY_FIRE_TURRETS_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"enemy_fire_capital", "CHEAT_ENEMY_FIRE_CAPITAL", "CHEAT_ENEMY_FIRE_CAPITAL_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"enemy_fire_walkers", "CHEAT_ENEMY_FIRE_WALKERS", "CHEAT_ENEMY_FIRE_WALKERS_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"enemy_health", "CHEAT_ENEMY_HEALTH", "CHEAT_ENEMY_HEALTH_HELP", Kind::Number, 0.25, 4.0, 0.25, 1.0, true},
    {"enemy_spawns", "CHEAT_ENEMY_SPAWNS", "CHEAT_ENEMY_SPAWNS_HELP", Kind::Number, 1.0, 3.0, 1.0, 1.0, true},
    {"invincible", "CHEAT_INVINCIBLE", "CHEAT_INVINCIBLE_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"infinite_lives", "CHEAT_INFINITE_LIVES", "CHEAT_INFINITE_LIVES_CHEAT_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"infinite_ammo", "CHEAT_INFINITE_AMMO", "CHEAT_INFINITE_AMMO_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"perfect_stats", "CHEAT_PERFECT_STATS", "CHEAT_PERFECT_STATS_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"all_craft", "CHEAT_ALL_CRAFT", "CHEAT_ALL_CRAFT_CHEAT_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"no_overheat", "CHEAT_NO_OVERHEAT", "CHEAT_NO_OVERHEAT_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"friendly_fire", "CHEAT_FRIENDLY_FIRE", "CHEAT_FRIENDLY_FIRE_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"infinite_boost", "CHEAT_INFINITE_BOOST", "CHEAT_INFINITE_BOOST_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"no_bounds", "CHEAT_NO_BOUNDS", "CHEAT_NO_BOUNDS_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"free_cam", "CHEAT_FREE_CAM", "CHEAT_FREE_CAM_HELP", Kind::Toggle, 0, 1, 1, 0, true},
    {"skip_cutscene", "CHEAT_SKIP_CUTSCENE", "CHEAT_SKIP_CUTSCENE_HELP", Kind::Action, 0, 0, 0, 0, true},
    {"next_cutscene", "CHEAT_NEXT_CUTSCENE", "CHEAT_NEXT_CUTSCENE_HELP", Kind::Action, 0, 0, 0, 0, true},
    {"next_objective", "CHEAT_NEXT_OBJECTIVE", "CHEAT_NEXT_OBJECTIVE_HELP", Kind::Action, 0, 0, 0, 0, true},
    {"win", "CHEAT_WIN", "CHEAT_WIN_HELP", Kind::Action, 0, 0, 0, 0, true},
};

std::mutex s_mu;
std::map<std::string, double> s_values;  // toggles and numbers (under s_mu)
std::atomic<bool> s_sceneSkip{false};
std::atomic<int> s_story{0};

// fast copies for the hooks (written under s_mu by set)
std::atomic<double> s_gameSpeed{1.0}, s_shipSpeed{1.0}, s_playerDamage{1.0}, s_enemyDamage{1.0}, s_rapidFire{1.0};
std::atomic<bool> s_invincible{false}, s_infLives{false}, s_infAmmo{false}, s_perfect{false}, s_allCraft{false};
std::atomic<bool> s_noOverheat{false}, s_infBoost{false}, s_friendlyFire{false}, s_noBounds{false};
std::atomic<double> s_enemyFire[4] = {1.0, 1.0, 1.0, 1.0};  // fighters, surface guns, capital ships, walkers
std::atomic<double> s_enemyHealth{1.0}, s_enemySpawns{1.0};

void publish() {  // (under s_mu)
    auto v = [](const char* n) { return s_values[n]; };
    s_gameSpeed = v("game_speed"), s_shipSpeed = v("ship_speed"), s_playerDamage = v("player_damage");
    s_enemyDamage = v("enemy_damage"), s_rapidFire = v("rapid_fire");
    s_enemyFire[0] = v("enemy_fire_fighters"), s_enemyFire[1] = v("enemy_fire_turrets");
    s_enemyFire[2] = v("enemy_fire_capital"), s_enemyFire[3] = v("enemy_fire_walkers");
    s_invincible = v("invincible") != 0, s_infLives = v("infinite_lives") != 0, s_infAmmo = v("infinite_ammo") != 0;
    s_perfect = v("perfect_stats") != 0, s_allCraft = v("all_craft") != 0;
    s_noOverheat = v("no_overheat") != 0, s_infBoost = v("infinite_boost") != 0, s_friendlyFire = v("friendly_fire") != 0;
    s_noBounds = v("no_bounds") != 0;
    s_enemyHealth = v("enemy_health"), s_enemySpawns = v("enemy_spawns");
}

void initValues() {  // (under s_mu)
    if (!s_values.empty()) return;
    for (const Info& i : kList)
        if (i.kind != Kind::Action) s_values[i.name] = i.def;
    s_values["friendly_fire"] = settings::get().friendlyFire ? 1.0 : 0.0;  // (the old F1 setting starts it)
    publish();
}


// The player's craft (0x7FDEFE14 in missions), or 0: its vtable (+0x80) has CraftDestroy.
u32 playerCraft() {
    thread_local u32 last = 0;  // (the F1 menu asks from the render thread)
    thread_local bool lastIsCraft = false;
    const u32 p = peekGuest32(kPlayerPtr);
    if (p != last) {
        last = p;
        lastIsCraft = false;
        const u32 vt = guestPtr(p) ? peekGuest32(p + 0x80) : 0;
        if (guestPtr(vt))
            for (u32 o = 0; o < 0x400 && !lastIsCraft; o += 4) lastIsCraft = peekGuest32(vt + o) == kCraftDestroy;
    }
    return lastIsCraft ? p : 0;
}
bool inMission() { return playerCraft() != 0 && peekGuest32(kModeAddr) != 6; }


// ---- config multipliers ----------------------------------------------------------------------------
enum Which { Ship, Damage, Charged, Refire };
struct Field {
    u32 off;
    bool isFloat;
    Which which;
};
constexpr Field kFields[] = {
    {0x0C, true, Ship},     {0x10, true, Ship},     {0x14, true, Ship},
    {0x118, false, Damage}, {0x11C, false, Damage}, {0x160, false, Damage}, {0x164, false, Damage},
    {0x168, false, Damage}, {0x16C, false, Damage}, {0x1A4, false, Charged}, {0x1A8, false, Charged},
    {0x110, true, Refire},  {0x114, true, Refire},
};
struct Tracked {
    u32 orig = 0, last = 0;
    std::set<u32> written;  // values this module wrote (a save state may bring one back)
};
std::map<u32, Tracked> s_tracked;  // by address

// the value a field should hold for its original (original kept when it looks like no such field)
u32 desired(const Field& f, u32 orig, int craftIndex) {
    double m = 1.0;
    switch (f.which) {
    case Ship: m = s_shipSpeed; break;
    case Damage: m = s_playerDamage; break;
    case Charged: m = craftIndex == 1 ? s_playerDamage.load() : 1.0; break;  // (B-wing only: other crafts keep other data there)
    case Refire: m = s_rapidFire; break;
    }
    if (m == 1.0) return orig;
    if (f.isFloat) {
        const double v = s2d(orig);
        if (!(v > 0.0 && v < 100000.0)) return orig;
        if (f.which == Refire) return v < 2.0 ? d2s(rsingle(v / m)) : orig;
        return d2s(rsingle(v * m));
    }
    const s32 v = s32(orig);
    if (v <= 0 || v > 100000) return orig;  // unused slot (0) or not a damage value
    return u32(s32(std::lround(v * m)));
}

void configFrame() {
    const u32 craft = playerCraft();
    const u32 cfg = craft ? peekGuest32(craft + 0x37C) : 0;
    // Another craft or record (a ship swap, a cutscene's end, the next level): the tracked originals are kept. A record
    // still holding a value this module wrote (the same class flown again) is not taken as a new original, which multiplied
    // the speed again on every change and kept it when the cheat went back to 1. A record the game loads again holds
    // neither the last value nor a written one, so that one becomes the new original.
    // (13 fields a record, a few records a level: the map stays small)
    if (!craft || !guestPtr(cfg)) return;
    const bool any = s_shipSpeed != 1.0 || s_playerDamage != 1.0 || s_rapidFire != 1.0;
    if (!any && s_tracked.empty()) return;  // never touched: nothing to put back
    const int index = int(peekGuest32(craft + 0x368));
    for (const Field& f : kFields) {
        const u32 a = cfg + f.off, cur = rd32(a);
        auto it = s_tracked.find(a);
        if (it == s_tracked.end()) {
            it = s_tracked.emplace(a, Tracked{}).first;
            it->second.orig = it->second.last = cur;
        } else if (cur != it->second.last && !it->second.written.count(cur)) {
            it->second.orig = cur;  // the game wrote it (set up again): the new original
        }
        Tracked& t = it->second;
        const u32 want = desired(f, t.orig, index);
        if (want != cur) {
            wr32(a, want);
            if (want != t.orig && t.written.size() < 64) t.written.insert(want);
        }
        t.last = want;
    }
}

// ---- the laser block, boost and the chase camera (API\research\cheats\CHEATS.md) ----
// Every player craft class keeps one laser block (set up by LaserInit? 7FC3911C from the craft's
// config, run each frame by LaserUpdate? 7FC39198; the craft vtable +0x37C returns its +0x14):
//   +0x00 craft   +0x04 press cooldown left   +0x08 press cooldown (cfg +0x114)
//   +0x0C repeat timer left (fire held)        +0x10 repeat time (cfg +0x110)
//   +0x14 charge (0..1: a press with it full fires the full shot, kind 3, else kind 1; every
//         press empties it, it refills over time)   +0x18 sound   +0x1C held   +0x1D on
// The block is copied from the config only when the craft is made, so rapid_fire writes it too.
// Where the block sits, by the class's charge getter (craft vtable +0x37C):
struct LaserBlock {
    gaddr::GameAddr getter;
    u32 off;
};
constexpr LaserBlock kLaserBlocks[] = {
    {0x7FC4BCC8u, 0x9F8},  // A-wing
    {0x7FC4E790u, 0x9FC},  // B-wing
    {0x7FC4FEFCu, 0x9F0},  // Cloud Car
    {0x7FC52638u, 0x9F8},  // Falcon
    {0x7FC55BA4u, 0x9F0},  // Naboo starfighter
    {0x7FC58070u, 0xA44},  // Rudi
    {0x7FC5A970u, 0xAF4},  // shuttle
    {0x7FC5C318u, 0x9F0},  // T-16
    {0x7FC5EF24u, 0xCE0},  // Slave I
    {0x7FC61984u, 0x764},  // snowspeeder
    {0x7FC62F00u, 0x7CC},  // TIE fighter
    {0x7FC63E80u, 0x7CC},  // TIE advanced
    {0x7FC65FA0u, 0xC50},  // X-wing
    {0x7FC67C78u, 0x9F0},  // Y-wing
};
constexpr u32 kVtCharge = 0x37C;

// the player craft's laser block, or 0 (a class not in the table, or the block does not point back)
u32 laserBlock(u32 craft) {
    const u32 vt = peekGuest32(craft + 0x80);
    if (!guestPtr(vt)) return 0;
    const u32 getter = peekGuest32(vt + kVtCharge);
    for (const LaserBlock& b : kLaserBlocks)
        if (b.getter == getter) return peekGuest32(craft + b.off) == craft ? craft + b.off : 0;
    return 0;
}

// the charge a full laser block has (the game's cap, r2-0x8770; 1 when it does not look like one)
double fullCharge() {
    const double v = s2d(peekGuest32(GA(0x800962B0u) /* r2-0x8770 */));
    return v > 0.0 && v <= 10.0 ? v : 1.0;
}

bool s_laserTouched = false;  // rapid_fire has written a laser block (so turning it off puts it back)

void laserFrame(u32 craft) {
    const u32 blk = laserBlock(craft);
    if (!blk) return;
    const u32 cfg = peekGuest32(craft + 0x37C);
    // rapid_fire: the block's two times follow the config's (configFrame keeps those at original / x)
    if (guestPtr(cfg) && (s_rapidFire != 1.0 || s_laserTouched)) {
        s_laserTouched = s_rapidFire != 1.0;
        const u32 repeat = rd32(cfg + 0x110), cooldown = rd32(cfg + 0x114);
        const double r = s2d(repeat), cd = s2d(cooldown);
        if (r > 0.0 && r < 2.0 && rd32(blk + 0x10) != repeat) {
            wr32(blk + 0x10, repeat);
            if (rdf(blk + 0x0C) > r) wrf(blk + 0x0C, r);
        }
        if (cd > 0.0 && cd < 2.0 && rd32(blk + 0x08) != cooldown) {
            wr32(blk + 0x08, cooldown);
            if (rdf(blk + 0x04) > cd) wrf(blk + 0x04, cd);
        }
    }
    // no_overheat: the charge stays full, so every press fires the full shot
    if (s_noOverheat) {
        const double full = fullCharge();
        if (rdf(blk + 0x14) < full) wrf(blk + 0x14, full);
    }
}

// infinite_boost: the burst crafts' boost timer (float seconds, counts up by the frame time; the
// button works from 15 s and puts it at 0; the speed multiplier ramps x1.0 -> x1.5 over 0-1.5 s,
// holds to 3 s, falls back to x1.0 by 4.5 s). With the cheat on:
//   boost held (craft +0x380 input: +0x04 & the boost mask +0xEC) -> the timer stays at 1.5 s, the top
//     of the ramp, for as long as it is held, and a press while the burst is fading picks it up again;
//   boost let go and the burst over -> the timer goes to 15 s, ready at once.
// The toggle crafts (X-wing, B-wing, Rudi: S-foils / wings / hood closed = x1.5) never run out anyway.
struct BurstTimer {
    int craft;  // craft index (craftswap::currentIndex, VALUES.md's table)
    u32 off;
};
constexpr BurstTimer kBurstTimers[] = {{2, 0x9F0}, {4, 0xE48}, {10, 0xF50}};  // A-wing, Snowspeeder, T-16
constexpr double kBurstTop = 1.5, kBurstLength = 4.5, kBurstCooldown = 15.0;

bool boostHeld(u32 craft) {
    const u32 in = peekGuest32(craft + 0x380);
    if (!guestPtr(in)) return false;
    return (peekGuest32(in + 0x04) & peekGuest32(in + 0xEC)) != 0;
}

void boostFrame(u32 craft) {
    if (!s_infBoost) return;
    const int index = craftswap::currentIndex();
    for (const BurstTimer& b : kBurstTimers)
        if (b.craft == index) {
            const double t = rdf(craft + b.off);
            if (boostHeld(craft)) {
                if (t > kBurstTop && t < kBurstCooldown) wrf(craft + b.off, kBurstTop);
            } else if (t > kBurstLength && t < kBurstCooldown) {
                wrf(craft + b.off, kBurstCooldown);
            }
        }
}

// ship_speed and the chase camera: the camera's settings block (camera [0x80095DC8] +0x704; +0xA84 is
// the one it blends from) has a base follow speed +0x36C (set per view from the craft's camera table,
// 7FC1529C). Every frame the craft (7FC40044 -> 7FC1A75C) sets the follow speed +0x368 = base x the
// craft's vtable +0x308, which is the boost multiplier craft +0x484 for most crafts. So the camera
// keeps up with a boost but not with a faster config: while ship_speed (times the object stat files' MaxSpeed
// change, objects::speedScale) is not 1 the base is kept at
// the game's value x ship_speed, and put back when it goes to 1.
constexpr u32 kCamSettings = 0x704;
constexpr u32 kCamBlocks[] = {0x704};  // (the one in use; +0xA84 is the view it blends from)
constexpr u32 kCamBaseSpeed = 0x36C;
struct CamTracked {
    u32 orig = 0, mine = 0;
    bool active = false;
};
u32 s_camFor = 0;
CamTracked s_camTracked[1];

void cameraCatchUp(u32 cam, double m, double dt);

void cameraFrame(double dt) {
    // Measured 2026-11-30 (cameraLog): +0x3C is the camera's own speed, chasing the craft but never
    // above +0x368 (= base +0x36C x boost multiplier): mode 3 base 312, mode 4 (the far chase view)
    // 273. At ship speed 4x (553/s) it stayed at 270 and fell 2 km behind. The distance it settles at
    // is about 50 (+0x338) x craft speed / +0x368 plus the view's offset, so base x ship_speed keeps
    // the same distance as at 1x.
    constexpr bool kScaleCamera = true;
    const u32 cam = peekGuest32(gaddr::kCameraPtr);
    if (cam != s_camFor) {
        s_camFor = cam;
        for (CamTracked& t : s_camTracked) t = {};
    }
    if (!guestPtr(cam)) return;
    // (a faster MaxSpeed from the object stat files counts as ship speed, objects.cpp)
    const double m = kScaleCamera ? s_shipSpeed.load() * objects::speedScale(playerCraft()) : 1.0;
    for (int i = 0; i < 1; ++i) {
        CamTracked& t = s_camTracked[i];
        const u32 a = cam + kCamBlocks[i] + kCamBaseSpeed, cur = rd32(a);
        if (t.active && cur != t.mine) t.active = false;  // the game set the view up again: its value now
        if (m != 1.0) {
            if (!t.active) {
                const double v = s2d(cur);
                if (!(v > 0.0 && v < 1e6)) continue;  // not a speed (this view has none)
                t.orig = cur;
            }
            const u32 w = d2s(rsingle(s2d(t.orig) * m));
            if (w != cur) wr32(a, w);
            t.mine = w, t.active = true;
        } else if (t.active) {
            wr32(a, t.orig);  // back to the game's own
            t.active = false;
        }
    }
    if (m > 1.0) cameraCatchUp(cam, m, dt);
}

// The camera's own speed (+0x3C) moves toward the speed it wants, min(distance / +0x338, 1) x +0x368,
// by at most frame time x the difference (CameraChase? 7FC18504): a 1 s time constant, whatever
// the speeds. A boost at 4x adds 4x the speed, so the camera fell 4x as far behind (500 m) and then
// shot back (2026-11-30). Here it is moved (ship_speed - 1) times further the same way before
// the game's step, so it reacts ship_speed times faster and falls back as far as at 1x.
void cameraCatchUp(u32 cam, double m, double dt) {
    const u32 b = cam + kCamSettings;
    if (!(dt > 0.0) || dt > 0.1) return;
    auto f = [](u32 a) { return s2d(peekGuest32(a)); };
    const double cap = f(b + 0x368), near = f(b + 0x338), now = f(b + 0x3C);
    if (!(cap > 0.0 && cap < 1e6 && near > 0.0 && now >= 0.0 && now < 1e6)) return;
    const double dx = f(b + 0x2FC) - f(b + 0x24), dy = f(b + 0x300) - f(b + 0x28), dz = f(b + 0x304) - f(b + 0x2C);
    const double want = std::min(std::sqrt(dx * dx + dy * dy + dz * dz) / near, 1.0) * cap;
    const double k = std::min(1.0, (m - 1.0) * dt);
    wrf(b + 0x3C, now + (want - now) * k);
}

// Once a second in flight, the chase camera's numbers to the log (tag "cheatcam"), to find what
// makes it fall behind a faster craft. Block = camera +0x704 (the settings in use). Off unless
// engine_scripts\log.json "cheatcam" is 1 (ext.h logFlag, a developer tool).
double s_camLogAt = 0;
void cameraLog(u32 craft) {
    if (!ext::logFlag("cheatcam")) return;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now < s_camLogAt) return;
    s_camLogAt = now + 1.0;
    const u32 cam = peekGuest32(gaddr::kCameraPtr);
    if (!guestPtr(cam)) return;
    const u32 b = cam + 0x704, cfg = peekGuest32(craft + 0x37C);
    auto f = [](u32 a) { return s2d(peekGuest32(a)); };
    const double dx = f(b + 0x24) - f(craft + 0x84 + 0x24), dy = f(b + 0x28) - f(craft + 0x84 + 0x28),
                 dz = f(b + 0x2C) - f(craft + 0x84 + 0x2C);
    lua::log("cheatcam: "
         "ship x%.2f mult %.3f cfg %.1f/%.1f/%.1f c0 %.1f 6cc %.1f | mode %u flags %08X dist %.1f | 338 %.2f 360 %.2f "
         "368 %.2f 36c %.2f 3c %.2f 374 %.2f | prev 36c %.2f",
         s_shipSpeed.load(), f(craft + 0x484), guestPtr(cfg) ? f(cfg + 0x0C) : 0.0, guestPtr(cfg) ? f(cfg + 0x10) : 0.0,
         guestPtr(cfg) ? f(cfg + 0x14) : 0.0, f(craft + 0xC0), f(craft + 0x6CC), peekGuest32(b + 0x378), peekGuest32(b + 0x26C),
         std::sqrt(dx * dx + dy * dy + dz * dz), f(b + 0x338), f(b + 0x360), f(b + 0x368), f(b + 0x36C), f(b + 0x3C), f(b + 0x374),
         f(cam + 0xA84 + 0x36C));
}

void heatBoostFrame(double dt) {
    const u32 craft = playerCraft();
    if (!craft || rd32(craft + 0x370) != 0) return;  // (flying only: state 0)
    laserFrame(craft);
    boostFrame(craft);
    cameraFrame(dt);
    cameraLog(craft);
}

// ---- enemy_health / enemy_spawns: new objects, looked at a frame after ObjectBaseInit (their team is set then) ----
constexpr u32 kTeamImperial = 2;
constexpr int kMaxTwinsPerMission = 150;
constexpr double kTwinSide = 30.0;  // world units to the original's right
bool twinClass(u32 cls) {
    switch (cls) {
    case 0x23: case 0x24: case 0x25: case 0x26:  // TIE fighter (both), interceptor, bomber
        return true;
    default: return false;  // (not Vader 0x27, shuttles, landers, cloud cars (no flight group template), nor 0x7C: a wingman class)
    }
}
struct NewObj { u32 obj, record, cls; s32 hp; int frames; bool twinOk; int twinsQueued; };
std::vector<NewObj> s_new;  // (game thread)
int s_twinsMade = 0;
bool s_wasInMission = false;

void newObjectsFrame() {
    const bool inMission = guestPtr(peekGuest32(kPlayerPtr));
    if (inMission != s_wasInMission) s_wasInMission = inMission, s_twinsMade = 0;
    if (s_new.empty()) return;
    const double hpMul = s_enemyHealth.load(), twins = s_enemySpawns.load() - 1.0;
    std::vector<NewObj> keep;
    for (NewObj& n : s_new) {
        if (!guestPtr(n.obj) || rd32(n.obj + 0xEC) != n.record) continue;  // (gone, or the block is another object now)
        if (rd32(n.obj + 0x08) != kTeamImperial) continue;
        if (n.frames == 0 && hpMul != 1.0) {
            const s32 hp = s32(rd32(n.obj + 0xE4));
            if (hp == n.hp && hp > 0) wr32(n.obj + 0xE4, u32(std::max<s32>(1, s32(std::lround(hp * hpMul)))));
        }
        if (twins < 1.0 || !n.twinOk || !twinClass(n.cls) || !level::currentId().empty() || s_twinsMade >= kMaxTwinsPerMission) continue;
        // its spot and heading: position +0xA8, forward (row 2 of +0x84) +0x9C
        const double f[3] = {bflt(rd32(n.obj + 0x9C)), bflt(rd32(n.obj + 0xA0)), bflt(rd32(n.obj + 0xA4))};
        const double len = std::hypot(f[0], f[2]);
        const double rx = len > 1e-4 ? f[2] / len : 1.0, rz = len > 1e-4 ? -f[0] / len : 0.0;
        const double yaw = std::atan2(f[0], f[2]) * 180.0 / 3.14159265358979323846;
        bool waiting = false;
        for (int k = n.twinsQueued + 1; k <= int(twins) && !waiting; k++) {
            const double side = (k % 2 ? 1.0 : -1.0) * kTwinSide * ((k + 1) / 2);
            const double at[3] = {bflt(rd32(n.obj + 0xA8)) + rx * side, bflt(rd32(n.obj + 0xAC)),
                                  bflt(rd32(n.obj + 0xB0)) + rz * side};
            std::string why;
            if (worldspawn::queueTwin(n.cls, at, yaw, why)) s_twinsMade++, n.twinsQueued = k;
            else if ((why == "not in a mission" || why == "too many spawns waiting") && n.frames < 3600)
                waiting = true;  // (made at the level load, or a wave: try again next frame, up to a minute)
            else logf("cheats", "enemy_spawns: no twin for class 0x%02X: %s", n.cls, why.c_str());
        }
        if (waiting) n.frames++, n.hp = -1, keep.push_back(n);  // (health done: hp -1 never matches again)
    }
    s_new = std::move(keep);
}

double snap(const Info& i, double v) {
    if (i.kind == Kind::Toggle) return v != 0 ? 1.0 : 0.0;
    if (!std::isfinite(v)) v = i.def;
    v = std::clamp(v, i.min, i.max);
    if (i.step > 0) v = i.min + std::round((v - i.min) / i.step) * i.step;
    return std::clamp(v, i.min, i.max);
}

}  // namespace

// ---- the table ---------------------------------------------------------------------------------------
const std::vector<Info>& list() { return kList; }
const Info* find(const std::string& name) {
    for (const Info& i : kList)
        if (name == i.name) return &i;
    return nullptr;
}

double get(const std::string& name) {
    if (name == "free_cam") return cam::enabled() ? 1 : 0;
    if (name == "invincible") return invincible() ? 1 : 0;
    if (name == "infinite_lives") return infiniteLives() ? 1 : 0;
    if (name == "infinite_ammo") return infiniteAmmo() ? 1 : 0;
    if (name == "perfect_stats") return perfectStats() ? 1 : 0;
    if (name == "all_craft") return allCraft() ? 1 : 0;
    std::lock_guard lk(s_mu);
    initValues();
    const auto it = s_values.find(name);
    return it == s_values.end() ? 0.0 : it->second;
}

bool set(const std::string& name, double value, const char* who) {
    const Info* i = find(name);
    if (!i || !i->available || i->kind == Kind::Action) return false;
    const double v = snap(*i, value);
    if (name == "free_cam") {  // (the free camera keeps its own state)
        if ((v != 0) == cam::enabled()) return true;
        if (v != 0 && !inMission()) {
            gfx::toast(lang::text("CHEAT_FREE_CAM_MISSION_ONLY"));
            return false;
        }
        cam::setEnabled(v != 0);
        logf("cheats", "free_cam %s (by %s)", v != 0 ? "on" : "off", who ? who : "?");
        return true;
    }
    {
        std::lock_guard lk(s_mu);
        initValues();
        if (s_values[name] == v) return true;
        s_values[name] = v;
        publish();
    }
    if (i->kind == Kind::Toggle) logf("cheats", "%s %s (by %s)", name.c_str(), v != 0 ? "on" : "off", who ? who : "?");
    else logf("cheats", "%s = %g (by %s)", name.c_str(), v, who ? who : "?");
    return true;
}

bool run(const std::string& name, const char* who) {
    const Info* i = find(name);
    if (!i || i->kind != Kind::Action) return false;
    if (playerCraft() == 0) {  // (queued from the menus it would fire in the next mission)
        logf("cheats", "%s asked by %s outside a mission: ignored", name.c_str(), who ? who : "?");
        gfx::toast(lang::text("CHEAT_MISSION_ONLY"));
        return false;
    }
    logf("cheats", "%s (by %s)", name.c_str(), who ? who : "?");
    if (name == "skip_cutscene") s_sceneSkip = true;
    else if (name == "next_cutscene") s_story = 1;
    else if (name == "next_objective") s_story = 2;
    else if (name == "win") s_story = 3;
    return true;
}

void resetAll(const char* who) {
    {
        std::lock_guard lk(s_mu);
        s_values.clear();
        initValues();
    }
    if (cam::enabled()) cam::setEnabled(false);
    logf("cheats", "every cheat back to its default (by %s)", who ? who : "?");
}

std::string summary() {
    std::string out;
    for (const Info& i : kList) {
        if (i.kind == Kind::Action || !i.available) continue;
        const double v = get(i.name);
        if (v == i.def) continue;
        char n[32];
        snprintf(n, sizeof n, "%g", v);
        if (!out.empty()) out += ", ";
        out += i.kind == Kind::Toggle ? lang::text(i.label) : lang::text("CHEAT_SUMMARY_NUMBER", {lang::text(i.label), n});
    }
    return out;
}

bool invincible() { return s_invincible || settings::get().invincible; }
bool infiniteLives() { return s_infLives || settings::get().infiniteLives; }
bool infiniteAmmo() { return s_infAmmo || settings::get().infiniteAmmo; }
bool perfectStats() { return s_perfect || settings::get().perfectStats; }
bool allCraft() { return s_allCraft || settings::get().allCraft; }
bool noOverheat() { return s_noOverheat; }
bool friendlyFire() { return s_friendlyFire; }

// ---- hooks -------------------------------------------------------------------------------------------
// game_speed: on top of a mod's game.set_speed / game.set_hold (lua_play.cpp, modui::timeScale) and the editor
// camera's paused world, in the same place (hle_GameFrameDelta) and with the same floor (the hold's step).
void scaleFrameDelta(Ctx& c) {
    const double k = s_gameSpeed.load();
    if (k == 1.0 || craftswap::currentIndex() < 0) return;  // (missions only, as game.set_speed)
    c.f[1] = c.ps1[1] = rsingle(std::max(c.f[1] * k, double(modui::holdStep())));
}

void frame(Ctx& c) {
    (void)c;
    {
        std::lock_guard lk(s_mu);
        initValues();
    }
    configFrame();
    heatBoostFrame(c.f[1]);
    newObjectsFrame();
}

void objectInit(u32 obj, u32 record) {
    if (s_enemyHealth.load() == 1.0 && s_enemySpawns.load() <= 1.0) return;
    if (!level::currentId().empty()) return;  // (original missions only: never in the level editor / custom levels)
    if (!guestPtr(obj) || !record || s_new.size() >= 512) return;
    // world.spawn's own objects (twins too) get the health, never twins of their own
    s_new.push_back({obj, record, u32(rd16(record)), s32(rd32(obj + 0xE4)), 0, !worldspawn::creating(), 0});
}

bool takeSceneSkip() { return s_sceneSkip.exchange(false); }
int takeStoryRequest() { return s_story.exchange(0); }

// PLAYERcraft::Damage (hle_PlayerCraftDamage in hle_game.cpp, after the free camera's parked-player
// check): enemy_damage scales the hit's amount (+0x10) for the call, then puts it back. The amount
// is an int in every hit seen (ObjectDamage's); a float is handled too.
void playerCraftDamage(Ctx& c) {
    const double m = s_enemyDamage;
    const u32 hit = c.r[4];
    if (m == 1.0 || c.r[3] != playerCraft() || !guestPtr(hit)) return gfn::PlayerCraftDamage_orig(c);
    const u32 before = rd32(hit + 0x10);
    u32 scaled = before;
    if (const s32 v = s32(before); v > 0 && v < 1000000) {
        scaled = u32(s32(std::lround(v * m)));
    } else if (const double f = s2d(before); std::isfinite(f) && f > 0.0 && f < 1e6) {
        scaled = d2s(rsingle(f * m));
    }
    wr32(hit + 0x10, scaled);
    gfn::PlayerCraftDamage_orig(c);
    if (rd32(hit + 0x10) == scaled) wr32(hit + 0x10, before);
}

// AI guns (AiGunUpdate 0x7FCDEB50, gun r3, dt f1; one call per gun per frame from
// OBJsimpleAI_WeaponsUpdate). Every shot waits on the countdown +0xA8 (the game takes dt off it and
// fires when it is <= 0; a burst start, 0x7FCDF0A8, sets it). Taking dt x (k - 1) more off it first
// makes the gun fire k times as fast (k < 1: slower). The group is the owner's (+0x68): its class id
// from its level record (debug overlay's tracking), else whether it is a craft. Only the player's
// enemies (owner team +0x08 not the player's) are changed.
int fireGroup(u32 owner) {
    const u32 cls = track::objectClass(owner);
    if ((cls >= 0x23 && cls <= 0x27) || cls == 0x7C || cls == 0x74 || cls == 0x75 || cls == 0xA1 || cls == 0xA2) return 0;
    if ((cls >= 0x28 && cls <= 0x2F) || (cls >= 0x64 && cls <= 0x6A)) return 2;
    if (cls >= 0x9B && cls <= 0x9D) return 3;
    if (cls == 0 && track::isCraft(owner)) return 0;
    return 1;
}
void aiGunUpdate(Ctx& c) {
    const u32 gun = c.r[3];
    const double dt = c.f[1];
    if (guestPtr(gun) && dt > 0.0 && dt < 0.5) {
        const u32 owner = peekGuest32(gun + 0x68), craft = playerCraft();
        const u32 team = guestPtr(owner) ? peekGuest32(owner + 8) : 0;
        const u32 mine = craft ? peekGuest32(craft + 8) : 0;
        if (team != 0 && mine != 0 && team != mine) {
            const double k = s_enemyFire[fireGroup(owner)];
            if (k != 1.0 && k > 0.0) {
                const double t = s2d(rd32(gun + 0xA8));
                if (std::isfinite(t)) wr32(gun + 0xA8, d2s(rsingle(t - dt * (k - 1.0))));
            }
        }
    }
    gfn::AiGunUpdate_orig(c);
}

// CraftAtEdge (0x7FC40BC8, craft r3, returns r3 = 1 while the turn back runs). Each frame it tests the
// craft against the level's bounds box when the box flag (byte [0x7FDEFE14 + 0xF4]) is set; outside, it
// starts the autopilot turn (AutopilotEnter 0x7FC408C0, craft +0x378 bit 4); inside, it ends a finished turn
// and keeps the last in-bounds spot (+0x4E0). no_bounds clears the flag for this call only, so the in-bounds
// path always runs. (CraftAltitudeLimit reads the same flag to skip the ceiling on boxed levels: it keeps
// seeing the real value.)
void outOfBoundsCheck(Ctx& c) {
    constexpr gaddr::GameAddr kBoundsFlag{0x7FDEFF08u};
    // custom levels never turn the craft back: the bounds box is the host level's (Tatooine's), not theirs (
    // 2026-12-06: a test flight started outside it went straight into the letterboxed turn-back and stayed stuck)
    if (!s_noBounds && level::currentId().empty()) {
        gfn::CraftAtEdge_orig(c);
        return;
    }
    const u32 flag = rd8(kBoundsFlag);
    wr8(kBoundsFlag, 0);
    gfn::CraftAtEdge_orig(c);
    wr8(kBoundsFlag, flag);
}

// LaserBoltFire (0x7FC6F1D0): every player laser bolt (all player crafts' fire functions end here) goes to
// LaserBoltSetup (0x7FC6DF58) with f3 = bolt speed (config +0x128) and f4 = the craft's speed now (craft +0xC0).
// The game never adds the craft's speed to a bolt: it flies at f3 alone, and its streak grows from the gun at
// f3 - f4 (bolt +0x54), so the tail stays on the gun only while the craft is slower than its bolts. The game's
// own crafts always are (fastest boost about 415 against bolts of 600 or 750); a craft sped up past its bolts
// left them behind, drawn from behind the gun. The bolt speed is scaled like the chase camera (ship_speed x
// objects::speedScale), and never below the craft's speed + kLaserLead (the game's smallest margin is 185).
// Range is 2 x the speed (LaserBoltSetup), so a faster bolt keeps its 2 s life.
double projectileSpeed(double v, bool lead) {
    constexpr double kLead = 150.0;  // (as the bolts' kLaserLead)
    if (!std::isfinite(v) || !(v > 0.0)) return v;
    const u32 craft = playerCraft();
    const double m = s_shipSpeed.load() * objects::speedScale(craft);
    if (m > 1.0) v *= m;
    if (lead && craft) {
        const double craftSpeed = rdf(craft + 0xC0);
        if (std::isfinite(craftSpeed) && craftSpeed > 0.0 && v < craftSpeed + kLead) v = craftSpeed + kLead;
    }
    return v;
}

void laserBoltFire(Ctx& c) {
    constexpr double kLaserLead = 150.0;
    // (matrix r3, look r4, damage r5, owner r6, player r7; f1 width, f2 length, f3 speed): the player's bolts take
    // their muzzle's look and Hardpoints weapon (objects\ files)
    const bool player = (c.r[7] & 0xFF) != 0;
    const u32 craft = player ? playerCraft() : 0;
    const objects::Shot raw{int(c.r[4]), s32(c.r[5]), c.f[1], c.f[2], c.f[3]};
    // the speed cheats: the bolt keeps ahead of a sped-up craft
    auto speedUp = [&](Ctx& t) {
        const double m = s_shipSpeed.load() * objects::speedScale(craft ? craft : playerCraft());
        double v = t.f[3];
        if (m > 1.0) v *= m;
        const double craftSpeed = t.f[4];
        if (std::isfinite(craftSpeed) && craftSpeed > 0.0 && v < craftSpeed + kLaserLead) v = craftSpeed + kLaserLead;
        if (std::isfinite(v) && v != t.f[3]) t.f[3] = rsingle(v);
    };
    auto put = [](Ctx& t, const objects::Shot& s) {
        if (s.look >= 0) t.r[4] = u32(s.look);
        t.r[5] = u32(s.damage);
        if (s.width != t.f[1]) t.f[1] = rsingle(s.width);
        if (s.length != t.f[2]) t.f[2] = rsingle(s.length);
        if (s.speed != t.f[3]) t.f[3] = rsingle(s.speed);
    };
    // custom weapons C1: a point whose weapon file fires a torpedo / missile / bomb launches that instead of the bolt;
    // C2: Count bolts, each turned up to Spread degrees off the aim (hardpoints::spread)
    const u32 owner = c.r[6];
    auto bolts = [&](Ctx& t, const objects::Shot& s) {
        if (hardpoints::fire(t, craft, t.r[3], s, owner)) return;
        if (s.count <= 1 && !(s.spread > 0)) {
            gfn::BoltFire_orig(t);
            return;
        }
        const Ctx args = t;
        Ctx first = args;
        const u32 mtx = (args.r[1] - 0x140u) & ~0xFu;  // (below an extra point's copy at r1 - 0x100)
        for (int k = 0; k < std::max(1, s.count); k++) {
            t = args;
            hardpoints::spread(args.r[3], mtx, s.spread);
            t.r[1] = (mtx - 0x100u) & ~0xFu;
            t.r[3] = mtx;
            t.lr = 0;
            gfn::BoltFire_orig(t);
            if (!k) first = t;
        }
        t = first;
        t.r[1] = args.r[1];
    };
    objects::Shot main = raw;
    if (player) {
        objects::shapeShot(craft, c.r[3], main);
        put(c, main);
    }
    speedUp(c);
    // Hardpoints H2: the extra points that fire with this gun, each one more bolt from its own spot (the game's aim)
    static std::vector<objects::ExtraShot> extras;
    if (player) objects::extraShots(craft, c.r[3], raw, extras);
    if (!player) {
        gfn::BoltFire_orig(c);
        return;
    }
    const Ctx args = c;
    // LaserMuzzles: from the barrels of the model it wears instead of the base craft's gun (hardpoints.h)
    if (const std::vector<int> from = hardpoints::muzzlesFor(craft, true); !from.empty()) {
        const u32 mtx = (args.r[1] - 0x100u) & ~0xFu;
        for (const int i : from) {
            c = args;
            c.r[1] = (mtx - 0x100u) & ~0xFu;
            c.r[3] = mtx;
            c.lr = 0;
            if (hardpoints::fromMuzzle(craft, i, args.r[3], mtx)) bolts(c, main);
        }
        c = args;
        return;
    }
    shipparts::fired(owner, args.r[3]);  // (its model's gun smoke)
    bolts(c, main);
    if (extras.empty()) return;
    const Ctx after = c;
    for (const objects::ExtraShot& e : extras) {
        c = args;
        const u32 mtx = (args.r[1] - 0x100u) & ~0xFu;  // a copy of the shot's matrix below the caller's frame
        for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, rd32(args.r[3] + k));  // (an object matrix: rows, position +0x24)
        for (u32 k = 0; k < 3; k++) wrf(mtx + 0x24 + 4 * k, e.pos[k]);
        c.r[1] = (mtx - 0x100u) & ~0xFu;
        c.r[3] = mtx;
        c.lr = 0;
        c.f[1] = raw.width, c.f[2] = raw.length, c.f[3] = raw.speed;
        put(c, e.shot);
        speedUp(c);
        bolts(c, e.shot);
    }
    c = after;
}

}  // namespace cheats
}  // namespace rt
