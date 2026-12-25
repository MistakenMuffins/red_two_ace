// Lua mods' per-frame code, timers and the frame-time budget. See lua_update.h and API\LUA-API.md
// ("Every frame and timers").
//
// update: events.on("update", fn(dt, real_dt)) runs every game frame, in the front-end menus and in a
//   mission. dt is game seconds in a mission (slowed by game.set_speed and the game_speed cheat, 0 while the
//   game is paused, next to nothing while a mod holds it) and real seconds in the menus; real_dt is
//   always real seconds (at most 0.25: a long frame, such as a level loading, is cut there).
// timers: timer.after / timer.every. A timer made in a mission runs on game time and is dropped when
//   the mission ends (mission_end) unless it was made with keep = true; one made in the menus, or with
//   real = true, runs on real time. Each mod has at most kMaxTimers.
// budget: lua_core.cpp measures every call into a mod (callBegin / callEnd, nested calls counted to the
//   mod that runs them, not the caller). Each second the average per frame is checked: over the warn
//   level it is logged (once per 10 s), over the limit for kStrikes seconds in a row the mod is turned
//   off like a mod that errors. R2_LUA_WARN_MS / R2_LUA_LIMIT_MS (0 = never off) change the levels.
//   A single slow frame (a screen built, a file loaded) never turns a mod off.
#include "lua_update.h"
#include "lang.h"
#include "model_nodes.h"
#include "model_damage.h"
#include "liquid.h"
#include "play_mode.h"

#include "lua_config.h"

#include "craft_swap.h"
#include "lua_player.h"
#include "player_team.h"
#include "player_ion.h"
#include "player_land.h"
#include "trees.h"
#include "wingman_cmd.h"
#include "wingman_tune.h"
#include "wingmen_ext.h"
#include "world_spawn.h"
#include "pickup.h"
#include "bolt_end.h"
#include "distant_fire.h"
#include "sfx_event.h"
#include "game_sky.h"
#include "lua_atat.h"
#include "route.h"
#include "hardpoints.h"
#include "shoot_down.h"
#include "big_bolt.h"
#include "effects.h"
#include "terrain.h"
#include "control.h"
#include "ai_brain.h"
#include "ship_parts.h"
#include "shuttle.h"
#include "attach.h"
#include "spline_path.h"
#include "trigger_zones.h"
#include "group_ctrl.h"
#include "cutscene.h"
#include "lua_hud.h"
#include "hud_text.h"
#include "lua_voice.h"
#include "game_addrs.h"
#include "runtime.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace rt::lua::update {
namespace {

constexpr int kMaxTimers = 256;          // per mod
constexpr double kMaxSeconds = 86400.0;  // a timer's longest wait
constexpr double kMaxRealStep = 0.25;    // real_dt's top (a level loading is one long frame)
constexpr u32 kPaused = 2;               // game_state.PAUSED
constexpr int kStrikes = 3;              // seconds in a row over the limit before a mod is turned off
constexpr double kWarnEvery = 10.0;      // seconds between two warnings for one mod

struct Timer {
    int id = 0;
    Callback fn;
    double due = 0;
    double interval = -1;  // < 0: once
    bool real = false;     // real time (else game time)
    bool mission = false;  // made in a mission: dropped when it ends unless keep
    bool keep = false;
    bool dead = false;
};

struct Budget {
    double used = 0;        // seconds of Lua this window
    double lastMs = 0;      // the last window's average per frame (timer.frame_ms)
    int strikes = 0;
    double lastWarn = -1e9;
};

std::vector<Callback> s_update;
std::vector<Timer> s_timers;
std::vector<Budget> s_budget;
int s_nextId = 1;
int s_budgetGen = -1;
double s_realClock = 0;   // real seconds since Lua started
double s_gameClock = 0;   // game seconds, only advancing in a mission
double s_missionStart = 0;
bool s_inMission = false;
bool s_bound = false;
int s_windowFrames = 0;
double s_windowReal = 0;
std::atomic<double> s_totalSeconds{0};  // every mod's Lua time since the start (totalSeconds: the perf line)
double s_lastTotalWarn = -1e9;

double envMs(const char* name, double def) {
    const char* v = std::getenv(name);
    if (!v || !*v) return def;
    char* end = nullptr;
    const double d = std::strtod(v, &end);
    return end != v && d >= 0 ? d : def;
}
const double kWarnMs = envMs("R2_LUA_WARN_MS", 1.0);
const double kLimitMs = envMs("R2_LUA_LIMIT_MS", 4.0);
const double kTotalWarnMs = 8.0;

int timersOf(int mod) {
    int n = 0;
    for (const Timer& t : s_timers) n += (!t.dead && t.fn.mod == mod);
    return n;
}

int addTimer(double seconds, sol::protected_function fn, sol::optional<sol::table> opts, bool repeat,
             const char* what) {
    if (!(seconds >= 0 && seconds <= kMaxSeconds))
        throw sol::error(std::string(what) + ": seconds must be 0 to 86400");
    Callback cb = makeCallback(std::move(fn));
    if (cb.mod < 0) throw sol::error(std::string(what) + ": only a mod can make a timer");
    if (timersOf(cb.mod) >= kMaxTimers)
        throw sol::error(std::string(what) + ": this mod already has " + std::to_string(kMaxTimers) + " timers");
    Timer t;
    t.id = s_nextId++;
    t.fn = std::move(cb);
    t.interval = repeat ? seconds : -1;
    t.mission = s_inMission;
    t.real = !s_inMission;
    if (opts) {
        if (sol::optional<bool> r = opts->get<sol::optional<bool>>("real")) t.real = *r;
        if (sol::optional<bool> k = opts->get<sol::optional<bool>>("keep")) t.keep = *k;
    }
    t.due = (t.real ? s_realClock : s_gameClock) + seconds;
    s_timers.push_back(std::move(t));
    return s_timers.back().id;
}

void checkBudget(double real) {
    const int gen = generation();
    const int n = modCount();
    if (gen != s_budgetGen || int(s_budget.size()) != n) {
        s_budget.assign(size_t(std::max(n, 0)), Budget{});
        s_budgetGen = gen;
        s_windowFrames = 0;
        s_windowReal = 0;
    }
    for (int m = 0; m < n; m++) {
        const double t = takeModTime(m);
        s_budget[size_t(m)].used += t;
        s_totalSeconds.store(s_totalSeconds.load(std::memory_order_relaxed) + t, std::memory_order_relaxed);  // (one writer)
    }
    s_windowFrames++;
    s_windowReal += real;
    if (s_windowReal < 1.0) return;

    double total = 0;
    for (int m = 0; m < n; m++) {
        Budget& b = s_budget[size_t(m)];
        const double ms = b.used * 1000.0 / s_windowFrames;
        b.used = 0;
        b.lastMs = ms;
        total += ms;
        if (modFailed(m) || modCore(m)) continue;  // (the level editor: a heavy brush stroke is expected, 2026-12-17)
        if (kLimitMs > 0 && ms > kLimitMs) {
            if (++b.strikes >= kStrikes) {
                char used[32], limit[32];
                snprintf(used, sizeof used, "%.1f", ms);
                snprintf(limit, sizeof limit, "%.1f", double(kLimitMs));
                failMod(m, lang::text("MODLIST_OVER_BUDGET", {used, std::to_string(kStrikes), limit}));
                continue;
            }
        } else {
            b.strikes = 0;
        }
        if (ms > kWarnMs && s_realClock - b.lastWarn >= kWarnEvery) {
            b.lastWarn = s_realClock;
            log("mod %s: %.2f ms of Lua a frame (over %.1f ms: the game may stutter)", modName(m), ms, kWarnMs);
        }
    }
    if (total > kTotalWarnMs && s_realClock - s_lastTotalWarn >= kWarnEvery) {
        s_lastTotalWarn = s_realClock;
        log("all mods together: %.2f ms of Lua a frame", total);
    }
    s_windowFrames = 0;
    s_windowReal = 0;
}

void runTimers() {
    const size_t n = s_timers.size();  // (timers made by a timer wait for the next frame)
    for (size_t i = 0; i < n && i < s_timers.size(); i++) {
        if (s_timers[i].dead) continue;
        if (modFailed(s_timers[i].fn.mod)) {
            s_timers[i].dead = true;
            continue;
        }
        const double now = s_timers[i].real ? s_realClock : s_gameClock;
        if (now < s_timers[i].due) continue;
        const bool repeat = s_timers[i].interval >= 0;
        if (repeat) {
            s_timers[i].due += s_timers[i].interval;
            if (s_timers[i].due <= now) s_timers[i].due = now + s_timers[i].interval;  // (no catching up)
        } else {
            s_timers[i].dead = true;
        }
        const Callback cb = s_timers[i].fn;  // (copied: the call may cancel it or add timers)
        const int id = s_timers[i].id;
        sol::object r = call(cb, id);
        if (repeat && r.is<bool>() && !r.as<bool>()) {
            for (Timer& t : s_timers)
                if (t.id == id) t.dead = true;
        }
    }
    s_timers.erase(std::remove_if(s_timers.begin(), s_timers.end(), [](const Timer& t) { return t.dead; }),
                   s_timers.end());
}

}  // namespace

void bind(sol::state& lua) {
    s_bound = true;
    sol::table timer = lua.create_named_table("timer");
    timer["after"] = [](double seconds, sol::protected_function fn, sol::optional<sol::table> opts) {
        return addTimer(seconds, std::move(fn), opts, false, "timer.after");
    };
    timer["every"] = [](double seconds, sol::protected_function fn, sol::optional<sol::table> opts) {
        return addTimer(seconds, std::move(fn), opts, true, "timer.every");
    };
    timer["cancel"] = [](int id) {
        const int mod = currentMod();
        for (Timer& t : s_timers)
            if (t.id == id && !t.dead && t.fn.mod == mod) {
                t.dead = true;
                return true;
            }
        return false;  // (not this mod's, or already done)
    };
    timer["time"] = []() { return s_realClock; };
    timer["game_time"] = [](sol::this_state ts) -> sol::object {
        if (!s_inMission) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, s_gameClock - s_missionStart);
    };
    timer["frame_ms"] = []() {
        const int mod = currentMod();
        return mod >= 0 && size_t(mod) < s_budget.size() ? s_budget[size_t(mod)].lastMs : 0.0;
    };
}

void reset() {
    s_update.clear();
    s_timers.clear();
    s_budget.clear();
    s_budgetGen = -1;
    s_bound = false;
}

bool isEvent(const std::string& name) { return name == "update"; }
void addEvent(const std::string&, const Callback& fn) { s_update.push_back(fn); }

void frame(Ctx& c, double real, double game) {
    struct LuaCtx {  // (terrain.get_height: Lua calls into the game from this frame only)
        explicit LuaCtx(Ctx& c) { rt::worldspawn::setLuaCtx(&c); }
        ~LuaCtx() { rt::worldspawn::setLuaCtx(nullptr); }
    } luaCtx(c);
    rt::sfxevent::frame();     // "sfx": the sound effects that started (sfx_event.cpp)
    rt::distantfire::frame(c);  // fx.distant_shot, then "distant_fire": background battles' bolts (distant_fire.cpp)
    rt::boltend::frame(c);  // laser bolt ends: the LaserEnd effects (object files), then "bolt_end" (bolt_end.cpp)
    rt::hardpoints::frame(c);  // torpedo / missile blasts (weapon files BlastRadius, custom weapons C2; hardpoints.cpp)
    rt::shootdown::frame(c);   // destroyable missiles shot down by bolts: their effect, then removed (shoot_down.cpp)
    rt::bigbolt::frame(c);     // fx.bolt / fx.blast: fly, land, hurt (big_bolt.cpp; before the effects they play)
    rt::terrain::waterFrame(c);  // spray off a custom level's water under skimming crafts (W4; queues effects)
    rt::mdamage::frame(c);     // placed custom models: whole again in level edit; their light / glow markers (model_damage.cpp)
    rt::liquid::frame(c);      // terrain.set_liquid fades (liquid.cpp)
    rt::atat::frame(c);        // queued AT-AT falls, then "atat_fell" (lua_atat.cpp)
    rt::route::frame(c);       // "route_event" (route.cpp)
    rt::gamesky::frame(c);     // another level's sky chosen: made from the disc (game_sky.cpp)
    rt::effects::frame(c, game);  // effect file layers that are due (E1, effects.cpp; after the blasts that queue them)
    if (!started() || !s_bound) return;
    real = std::clamp(real, 0.0, kMaxRealStep);
    const bool mission = craftswap::currentIndex() >= 0 || rt::playmode::inLevel();  // (a custom level in edit mode has no craft)
    const bool paused = rd32(gaddr::kGameState) == kPaused;
    if (mission && !s_inMission) s_missionStart = s_gameClock;
    if (!mission && s_inMission) {
        // (the mission ended: its timers go, unless made with keep = true)
        for (Timer& t : s_timers)
            if (t.mission && !t.keep) t.dead = true;
    }
    s_inMission = mission;
    const double dt = mission ? (paused ? 0.0 : std::clamp(game, 0.0, kMaxRealStep)) : real;
    s_realClock += real;
    if (mission) s_gameClock += dt;

    player::frame(c, mission, dt);  // gameplay events first (lua_player.cpp), then the mods' update
    playerteam::frame(mission);  // the radar's red / green follow player.set_team (player_team.cpp)
    playerion::frame(c, mission, dt);  // player ion stun: the stun counts down, the meter refills (player_ion.cpp)
    playerland::frame(c, mission);  // player.land / take_off waiting from last frame (player_land.cpp)
    rt::trees::frame(c, mission);  // a custom level's trees: the game's list built again after a change (trees.cpp)
    rt::wingext::frame(c, mission, dt);  // the extra wingmen: the list, then wingmen.add / remove (wingmen_ext.cpp)
    rt::worldspawn::frame(c, mission, dt);  // world.spawn: donor packs, queued spawns / despawns (world_spawn.cpp)
    rt::shipparts::frame(c, mission, dt);  // custom ships: contrails, gun smoke, engine power (ship_parts.cpp)
    rt::pickup::frame(c, mission, dt);  // pickup cones: shown in edit mode, fly-throughs -> "pickup" (pickup.cpp)
    rt::splinepath::frame(c, mission, dt);  // path.follow riders: objects and the camera on spline paths (spline_path.cpp)
    rt::groupctl::frame(c, mission, dt);  // flight groups of placed objects: the controller rides, members follow (group_ctrl.cpp)
    rt::trigzone::frame(c, mission, dt);  // trigger zones the player flew into / out of -> "trigger" (trigger_zones.cpp)
    rt::control::frame(c, mission, dt);  // engine control of walkers / turrets: take / release, the pad (control.cpp)
    rt::aibrain::frame(c, mission, dt);  // Lua-driven AI crafts: gone ones dropped, all at the mission's end (ai_brain.cpp)
    rt::attach::frame(c, mission);  // world.attach: new pairs set up, dead parents / children dropped (attach.cpp)
    rt::shuttle::frame(c, mission, dt);  // _custom landers' gear / hover, ai.park, lander.drop, ai.wings (shuttle.cpp)
    wingcmd::frame(c, mission, dt);  // the wingman orders mods asked for last frame (wingman_cmd.cpp)
    voice::frame(c, mission);  // voice lines started / ended (subtitles) and voice.play (lua_voice.cpp)
    rt::modelnodes::lookFrame(c);  // look points: where a B-wing's body is drawn as its wings move (model_nodes.cpp)
    rt::cutscene::frame(c, mission);  // custom cutscenes: the scenes follow the editor's shots, the player (cutscene.cpp)
    hudtext::frame(c, mission);  // hud.announce / counter: the game's centre and counter texts (hud_text.cpp)
    hudui::frame(mission);  // the mods' HUD panels: shown while the player flies, gone with the mission (lua_hud.cpp)
    rt::wtune::frame(mission);  // wingman speed / aim constants (wingman_tune.cpp)
    for (size_t i = 0; i < s_update.size(); i++) {  // (by index: a handler may add handlers)
        const Callback cb = s_update[i];
        call(cb, dt, real);
    }
    runTimers();
    // (world.attach: the children once more, after every mover of this tick (path riders, cutscenes, control, the
    //  mods' own moves): placed only after the object lists, they slid a frame behind an AT-AT riding a path, 2026-12-16)
    if (rt::attach::any()) rt::attach::place(c);
    config::frame(real);  // config_changed: settings changed in the MODS page (lua_config.cpp)
    checkBudget(real);
}

double totalSeconds() { return s_totalSeconds.load(std::memory_order_relaxed); }

}  // namespace rt::lua::update
