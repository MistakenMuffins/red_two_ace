// Laser bolt end effects: see bolt_end.h (and LUA-API.md "Laser bolt ends", API\research\bolt-end\BOLT-END.md).
#include "bolt_end.h"
#include "control.h"
#include "lua_core.h"
#include "bolt_glow.h"
#include "hardpoints.h"
#include "ext.h"
#include "effects.h"
#include "game_addrs.h"
#include "gfx_settings.h"
#include "objects.h"
#include "settings.h"
#include "shoot_down.h"

#include "game_funcs.h"
#include "runtime.h"
#include "sonic_mine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace rt::lua::boltend {
void raiseOne(const sol::table& e);  // (below: events.on("bolt_end") handlers)
bool hasHandlers();
}  // namespace rt::lua::boltend

namespace rt::boltend {
namespace {

// the bolt record (116 bytes, pool of 320; LaserBoltSetup 7FC6DF58 fills it)
constexpr u32 kFlags = 0x02;           // u8: 0x02 hit something (LaserBoltUpdate sets it), 0x04 the player's bolt
constexpr u32 kKind = 0x03;            // u8: 2 = ion
constexpr u32 kOwner = 0x08;           // the shooter's handle
constexpr u32 kPos = 0x1C;             // vec3: the head; the hit point after a hit
constexpr u32 kDir = 0x28;             // vec3: unit direction
constexpr u32 kTexHead = 0x38;         // f32: the texture coordinate at the head (0 = the bolt's whole texture)
constexpr u32 kTexTail = 0x3C;         // f32: the texture coordinate at the tail (1 = whole); the update sets length / full length
constexpr u32 kSpeed = 0x34;           // f32: units a second
constexpr u32 kLength = 0x44;          // f32: the streak's length now
constexpr u32 kStepBoost = 0x70;       // f32: this frame's step is dt x (1 + this); the update zeroes it
constexpr u8 kHitFlag = 0x02, kPlayerFlag = 0x04;
constexpr u8 kIonKind = 2;

// bolt ends kept for next frame (more are dropped) and effects started a frame (bolt ends and fx.effect together):
// 128 / 24 x graphics.json effect_limits (gfx_settings.h)
size_t queueMax() { return size_t(128 * gfxsettings::effectLimits()); }
int maxPerFrame() { return int(24 * gfxsettings::effectLimits()); }
constexpr double kPuffSize = 6.0;      // ExplosionSmall's size at scale 1 (the probe droid uses 2..2.6 x its radius)


struct End {
    double pos[3], dir[3];
    u32 owner;
    u32 target;  // the handle of the object it struck (struck()), -1: none known
    bool player, ion, hit;
    int colour;  // 0xRRGGBB: the bolt's own colour (boltColour), for effect files' "Colour": "bolt"
};

// A bolt's colour from its look (+3), as the bolt lights take it (lighting.cpp boltColourKind): 0 green (TIEs), 1 red
// (X-wing), 2 ion blue, 3 / 4 pink, 5-7 a mod's LaserLooks colour; any other: red for the player's and the wingmen's,
// else green
int boltColour(u8 look, u8 flags, u32 owner) {
    constexpr int kGreen = 0x40FF4D, kRed = 0xFF3826, kIon = 0x5999FF, kPink = 0xFF59CC;
    if (look == 0) return kGreen;
    if (look == 1) return kRed;
    if (look == 2) return kIon;
    if (look == 3 || look == 4) return kPink;
    if (look >= 5 && look <= 7)
        if (const int c = objects::lookColour(look); c >= 0) return c;
    if (flags & kPlayerFlag) return kRed;
    const u32 w1 = rd32(gaddr::kWingmen + 0x18), w2 = rd32(gaddr::kWingmen + 0x1C);
    return owner && (owner == w1 || owner == w2) ? kRed : kGreen;
}
std::vector<End> s_ends;

struct Effect {
    int effect;  // objects::LaserEnd::kPuff | kSpark
    double pos[3], dir[3], scale;
    bool sound;
    std::string file;  // E1: an effect file instead (effects.cpp)
    int tint = -1;     // 0xRRGGBB for the file's "bolt" colours (-1: none)
    u32 ride = 0xFFFFFFFFu;  // the object an effect file is played on: on its drawn hull, moving with it
};
std::vector<Effect> s_effects;  // fx.effect calls for next frame

// LaserEndChance: whether this bolt end plays its effect (random per bolt; 1 always, 0 never)
bool roll(double chance) {
    if (chance >= 1.0) return true;
    if (chance <= 0.0) return false;
    static std::mt19937 rng{std::random_device{}()};
    return std::uniform_real_distribution<double>(0.0, 1.0)(rng) < chance;
}

// what happened, to debug\lua.log every 2 s while bolts end (2026-12-03: nothing showed in game); off unless
// engine_scripts\log.json "bolt_end_stats" is 1 (ext.h logFlag, a developer tool)
struct Stats {
    u32 updates = 0, range = 0, hits = 0, owners = 0, none = 0, played = 0, sparkOff = 0, lua = 0;
    int lastEffect = 0;
    double lastPos[3] = {};
} s_stats;
std::chrono::steady_clock::time_point s_statsAt{};
void logStats() {
    const auto now = std::chrono::steady_clock::now();
    if (now - s_statsAt < std::chrono::seconds(2)) return;
    s_statsAt = now;
    Stats& k = s_stats;
    if (!ext::logFlag("bolt_end_stats")) {
        k = Stats{};
        return;
    }
    if (k.range + k.hits + k.lua > 0)
        rt::lua::log("bolt_end: %u bolt updates, ended %u at range / %u hits; shooter found %u, LaserEnd none %u; effects played "
                     "%u (sparks refused %u, fx.effect %u); last effect %d at %.0f %.0f %.0f",
                     k.updates, k.range, k.hits, k.owners, k.none, k.played, k.sparkOff, k.lua, k.lastEffect, k.lastPos[0],
                     k.lastPos[1], k.lastPos[2]);
    else if (k.updates > 0)
        rt::lua::log("bolt_end: %u bolt updates, none ended", k.updates);
    static bool s_quietLogged = false;
    if (k.updates == 0 && !s_quietLogged)
        s_quietLogged = true, rt::lua::log("bolt_end: running; no LaserBoltUpdate calls in the last 2 s (none flying, or the hook missing)");
    k = Stats{};
}

// one effect at pos; dir = the bolt's direction (the sparks spray back along it): puff = ExplosionSmall 7FC7C844 (with a
// sound 7FC7C878, sound 0x92), spark = HitEffect 7FC85500 (refused while the game's particles are off), or an effect file
void play(Ctx& c, const Effect& e) {
    if (!e.file.empty()) {
        if (!effects::play(e.file, e.pos, e.scale, 1.0, e.dir, e.tint, e.ride, e.ride != 0xFFFFFFFFu)) {
            static std::string s_missing;  // (logged once a name)
            if (s_missing != e.file) s_missing = e.file, rt::lua::log("bolt_end: no effect file effects\\%s.json", e.file.c_str());
            return;
        }
    } else {
        if (!(e.effect & (objects::LaserEnd::kPuff | objects::LaserEnd::kSpark))) return;
        if (e.effect & objects::LaserEnd::kPuff) effects::puffNow(c, e.pos, kPuffSize * e.scale, e.sound);
        if ((e.effect & objects::LaserEnd::kSpark) && !effects::sparkNow(c, e.pos, e.dir, e.scale)) s_stats.sparkOff++;
    }
    s_stats.played++;
    s_stats.lastEffect = e.effect;
    for (int i = 0; i < 3; i++) s_stats.lastPos[i] = e.pos[i];
}

}  // namespace

int colourOf(u8 look, u8 flags, u32 owner) { return boltColour(look, flags, owner); }

void frame(Ctx& c) {
    int budget = maxPerFrame();
    if (!s_ends.empty()) {
        const std::vector<End> ends = std::move(s_ends);
        s_ends.clear();
        const bool lua = rt::lua::boltend::hasHandlers();
        for (const End& b : ends) {
            u32 obj = 0;
            if (b.owner && (b.owner >> 16) != 0xFFFF) {
                obj = ::rt::control::guestCall(c, gfn::HandleToObject, b.owner);  // HandleToObject (0 when gone)
                if (!guestPtr(obj)) obj = 0;
            }
            if (obj) s_stats.owners++;
            const objects::LaserEnd fx = objects::laserEnd(obj, b.player);
            const bool any = fx.effect || !fx.file.empty();
            if (!any) s_stats.none++;
            if (any && (!b.hit || fx.onHit) && budget > 0 && roll(fx.chance)) {
                budget--;
                play(c, {fx.effect, {b.pos[0], b.pos[1], b.pos[2]}, {b.dir[0], b.dir[1], b.dir[2]}, fx.scale, fx.sound, fx.file, b.colour, b.target});
            }
            if (lua) {
                sol::state_view lv(rt::lua::state());
                sol::table e = lv.create_table();
                e["x"] = b.pos[0], e["y"] = b.pos[1], e["z"] = b.pos[2];
                e["dx"] = b.dir[0], e["dy"] = b.dir[1], e["dz"] = b.dir[2];
                e["how"] = b.hit ? "hit" : "range";
                e["owner"] = double(b.owner);
                e["object"] = double(obj);
                e["player"] = b.player;
                e["ion"] = b.ion;
                e["colour"] = b.colour;
                rt::lua::boltend::raiseOne(e);
            }
        }
    }
    if (!s_effects.empty()) {
        const std::vector<Effect> fx = std::move(s_effects);
        s_effects.clear();
        for (const Effect& e : fx)
            if (budget-- > 0) s_stats.lua++, play(c, e);
    }
    logStats();
}

void queueEffect(int effect, const double pos[3], const double dir[3], double scale, bool sound) {
    if (s_effects.size() < queueMax())
        s_effects.push_back({effect, {pos[0], pos[1], pos[2]}, {dir[0], dir[1], dir[2]}, scale, sound});
}
void clearEffects() { s_effects.clear(); }

}  // namespace rt::boltend

namespace rt::boltend {
u32 s_updating = 0;  // the bolt LaserBoltUpdate is running (its locked-cache address), 0 outside
u32 s_struck = 0xFFFFFFFFu;  // what it struck in this update (struck())
void struck(u32 handle) {
    if (s_updating) s_struck = handle;
}
bool updatingBoltAt(float out[3]) {
    if (!s_updating) return false;
    for (u32 i = 0; i < 3; i++) out[i] = bflt(rd32(s_updating + kPos + 4 * i));
    return true;
}
}  // namespace rt::boltend

namespace rt {
// LaserBoltUpdate 0x7FC6E120 (hle, hooks.txt; bolt r3, dt f1) -> 0 when the bolt is to be freed. LaserBoltsUpdate
// copies each block of 32 bolts into the locked cache (0xE0000600 / 0xE0001500, LCLoadData) and runs them there, so
// r3 is a locked-cache address: read with rd8 / rd32 (pk32 / guestPtr only take main memory; that missed every end). A bolt that ran out of
// range returns 0 without the hit flag; a hit sets the flag (and the hit point) the frame it hits.
void hle_LaserBoltUpdate(Ctx& c) {
    namespace b = boltend;
    const u32 bolt = c.r[3];
    const u8 before = bolt ? u8(rd8(bolt + b::kFlags)) : b::kHitFlag;
    // custom colour looks 5-7 (bolt_tex.cpp): the update picks the hit spark from a table of 5 by look, so for the call
    // such a bolt has the red look it was recoloured from; an IonColour look (objects::ionLook) has ion look 2, so its
    // hit is an ion hit (type 2 at 7FC6E5BC: look == 2) and it stuns as the game's blue ion bolt
    const u8 look = bolt ? u8(rd8(bolt + b::kKind)) : 0;
    const u8 stand = objects::ionLook(look) ? 2 : 1;
    if (look >= 5) wr8(bolt + b::kKind, stand);
    // (weapon.shoot bolts also pass through what sits on their shooter: its guns and parts, hardpoints::setShotGroup)
    if (bolt) hardpoints::shotGroupBegin(rd32(bolt + b::kOwner));
    // A hit streak runs into the hit point at the bolt's speed (BUGS-AND-FIXES 2.67). The game's hit ray looks ahead
    // (speed x 1/30 to 0.13 s), and with the head on the hit point it hits again every frame, each time taking the ray's
    // leftover off the length: the streak was gone a frame or two after the hit, cut flat (its texture's head trimmed
    // by +0x38). So the hit frame keeps its length, and after it this does the shrink instead of the game's update.
    const bool runIn = settings::get().fixBoltCutoff;  // (off: the game's own cut, F1 ORIGINAL GAME BUGS)
    if (runIn && bolt && (before & b::kHitFlag)) {
        hardpoints::shotGroupEnd();
        const float boost = bflt(rd32(bolt + b::kStepBoost));
        wr32(bolt + b::kStepBoost, fbits(0.f));
        const float step = bflt(rd32(bolt + b::kSpeed)) * float(c.f[1]) * (1.f + boost);
        const float len = bflt(rd32(bolt + b::kLength)) - std::max(step, 0.f);
        wr32(bolt + b::kLength, fbits(std::max(len, 0.f)));
        c.r[3] = len > 0.f ? 1u : 0u;
        if (look >= 5 && rd8(bolt + b::kKind) == stand) wr8(bolt + b::kKind, look);
        b::s_stats.updates++;
        return;
    }
    const float len0 = bolt ? bflt(rd32(bolt + b::kLength)) : 0.f;
    float from[3];  // (destroyable missiles: the head before the game moves it)
    const bool shootable = bolt && shootdown::any();
    if (shootable)
        for (u32 i = 0; i < 3; i++) from[i] = bflt(rd32(bolt + b::kPos + 4 * i));
    b::s_updating = bolt, b::s_struck = 0xFFFFFFFFu;
    gfn::LaserBoltUpdate_orig(c);
    b::s_updating = 0;
    hardpoints::shotGroupEnd();
    // a destroyable missile on this frame's path (to its new head, or the game's hit point): the bolt ends there
    if (shootable && ((c.r[3] & 0xFF) || (rd8(bolt + b::kFlags) & b::kHitFlag)) && shootdown::boltStep(bolt, from)) c.r[3] = 1;
    if (runIn && bolt && (rd8(bolt + b::kFlags) & b::kHitFlag) && len0 > 0.f) {
        // the hit frame: the head is on the hit point, the streak keeps its length and its whole texture (round ends)
        wr32(bolt + b::kLength, fbits(len0));
        wr32(bolt + b::kTexHead, fbits(0.f));
        c.r[3] = 1;
    }
    // A growing streak keeps its whole texture (round tail). The game maps only length / full length of it (+0x3C) while
    // the streak grows from the gun, so the tail end was a hard flat cut; hidden in the muzzle only while the tail stays
    // on the gun, which it doesn't when the bolt flies off the nose line (mouse aim, turns, convergence) or the craft is
    // slower than when it fired. The game's own code reads it only to draw.
    if (runIn && bolt && (c.r[3] & 0xFF)) wr32(bolt + b::kTexTail, fbits(1.f));
    if (look >= 5 && rd8(bolt + b::kKind) == stand) wr8(bolt + b::kKind, look);
    b::s_stats.updates++;
    if (!bolt) return;
    const u8 after = u8(rd8(bolt + b::kFlags));
    const bool hit = (after & b::kHitFlag) != 0;
    if (!hit && (c.r[3] & 0xFF) != 0) return;  // still flying
    if (b::s_ends.size() >= b::queueMax()) return;
    b::End e;
    for (int i = 0; i < 3; i++) e.pos[i] = double(bflt(rd32(bolt + b::kPos + 4 * u32(i)))), e.dir[i] = double(bflt(rd32(bolt + b::kDir + 4 * u32(i))));
    e.owner = rd32(bolt + b::kOwner);
    e.player = (after & b::kPlayerFlag) != 0;
    e.ion = u8(rd8(bolt + b::kKind)) == b::kIonKind || objects::ionLook(look);
    e.hit = hit, e.target = hit ? b::s_struck : 0xFFFFFFFFu;
    e.colour = b::boltColour(look, after, e.owner);
    (hit ? b::s_stats.hits : b::s_stats.range)++;
    b::s_ends.push_back(e);
}
}  // namespace rt

namespace rt::lua::boltend {
namespace {
std::vector<Callback> s_events;
}

void raiseOne(const sol::table& e) {
    for (size_t i = 0; i < s_events.size(); i++) {  // (by index: a handler may add handlers)
        const Callback cb = s_events[i];
        call(cb, e);
    }
}
bool hasHandlers() { return !s_events.empty(); }
bool isEvent(const std::string& name) { return name == "bolt_end"; }
void addEvent(const std::string&, const Callback& fn) { s_events.push_back(fn); }
void reset() {
    s_events.clear();
    rt::boltend::clearEffects();
    rt::effects::emitterStopAll(0.0);  // (Lua reloads: its emitters go out)
    rt::effects::setExplosionLooks({});
    rt::lua::boltglow::reset();
}

void bind(sol::state& lua) {
    rt::lua::boltglow::bind(lua);  // (fx.bolt_glow, bolt_glow.cpp)
    rt::lua::sonicmine::bind(lua);  // (weapon.sonic_mine, sonic_mine.cpp)
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    // fx.effect(name, x, y, z [, {scale =, time =, sound =, dx =, dy =, dz =, colour =, attach =}]) -> true, or nil and why. name:
    // "puff", "spark", "both", or an effect file (objects\effects\<name>.json, E1; time stretches its delays; colour
    // "#rrggbb" or 0xRRGGBB fills its "bolt" colours; attach: a game handle, its drawn layers move with that object)
    ::rt::lua::apiTable(world.lua_state(), "fx")["effect"] = [](const std::string& name, double x, double y, double z, sol::optional<sol::table> opts,
                         sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        using L = rt::objects::LaserEnd;
        const int effect = name == "puff" ? L::kPuff : name == "spark" ? L::kSpark : name == "both" ? (L::kPuff | L::kSpark) : 0;
        if (!effect && !rt::effects::exists(name))
            return {sol::make_object(ts, sol::lua_nil),
                    sol::make_object(ts, "effect is \"puff\", \"spark\", \"both\" or an effects\\ file, not \"" + name + "\"")};
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("x, y, z are numbers"))};
        double scale = 1.0, time = 1.0, dir[3] = {0, -1, 0};  // (no direction: the sparks go up)
        bool sound = false, onHull = false;
        int tint = -1;
        u32 ride = 0xFFFFFFFFu;
        if (opts) {
            const sol::table& t = *opts;
            if (const sol::optional<double> v = t["scale"]; v && *v > 0.0) scale = std::min(*v, 20.0);
            if (const sol::optional<double> v = t["time"]; v && *v > 0.0) time = std::min(*v, 20.0);
            if (const sol::optional<bool> v = t["sound"]; v) sound = *v;
            if (const sol::optional<double> v = t["attach"]; v && *v >= 0 && *v <= 4294967295.0) ride = u32(*v);
            if (const sol::optional<bool> v = t["on_hull"]; v) onHull = *v;
            const sol::optional<double> dx = t["dx"], dy = t["dy"], dz = t["dz"];
            if (dx && dy && dz) dir[0] = *dx, dir[1] = *dy, dir[2] = *dz;
            if (const sol::optional<double> v = t["colour"]; v && *v >= 0 && *v <= 0xFFFFFF) tint = int(*v);
            else if (const sol::optional<std::string> s = t["colour"]; s && s->size() == 7 && (*s)[0] == '#' &&
                                                                      s->find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos)
                tint = int(std::stoul(s->substr(1), nullptr, 16));
        }
        const double pos[3] = {x, y, z};
        if (!effect) rt::effects::play(name, pos, scale, time, dir, tint, ride, onHull);
        else rt::boltend::queueEffect(effect, pos, dir, scale, sound);
        return {sol::make_object(ts, true), sol::make_object(ts, sol::lua_nil)};
    };
    // fx.explosion_looks{textures = {names}, frames = 36, columns = 6, original = 0.3} -> true, or false and why: the game's
    // explosion fireballs each play one of these pictures at random (effects.h ExplosionLooks); fx.explosion_looks() or
    // no textures = the game's own again
    ::rt::lua::apiTable(world.lua_state(), "fx")["explosion_looks"] = [](sol::optional<sol::table> t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        rt::effects::ExplosionLooks l;
        if (t) {
            if (const sol::optional<sol::table> names = (*t)["textures"]; names)
                for (size_t i = 1; i <= names->size() && i <= 32; i++)
                    if (const sol::optional<std::string> n = (*names)[i]; n) l.textures.push_back(*n);
            l.frames = std::clamp((*t)["frames"].get_or(l.frames), 1, 256);
            l.columns = std::clamp((*t)["columns"].get_or(l.columns), 1, 64);
            l.original = std::clamp((*t)["original"].get_or(l.original), 0.0, 1.0);
        }
        const std::string why = rt::effects::setExplosionLooks(l);
        if (!why.empty()) return {false, sol::make_object(ts, why)};
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // fx.emitter(name, {x =, y =, z = | attach = handle, node =, offset = {x, y, z}, scale =, time =, fade =}) -> id, or
    // nil and why: effect file name's fire / smoke_plume layers as the game's own emitters (fire decode 2026-12-09), burning
    // until fx.emitter_stop (or `time` seconds); riding `attach` (a game handle: world.pick, world.info, world.spawn)
    // they move with it and go out when it is gone
    ::rt::lua::apiTable(world.lua_state(), "fx")["emitter"] = [](const std::string& name, sol::table t, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        rt::effects::EmitterSpec s;
        const auto num = [&](const sol::table& tt, const char* k, double& v) {
            if (const sol::optional<double> o = tt[k]; o && std::isfinite(*o)) v = *o;
        };
        num(t, "x", s.pos[0]), num(t, "y", s.pos[1]), num(t, "z", s.pos[2]);
        if (const sol::optional<double> a = t["attach"]; a && *a >= 0 && *a <= 4294967295.0) s.attach = u32(*a);
        if (const sol::optional<double> n = t["node"]; n && *n >= 0 && *n < 256) s.node = int(*n);
        if (const sol::optional<sol::table> o = t["offset"]; o) {
            num(*o, "x", s.offset[0]), num(*o, "y", s.offset[1]), num(*o, "z", s.offset[2]);
            if (const sol::optional<double> v = (*o)[1]; v) s.offset[0] = *v;  // ({x, y, z} as a list too)
            if (const sol::optional<double> v = (*o)[2]; v) s.offset[1] = *v;
            if (const sol::optional<double> v = (*o)[3]; v) s.offset[2] = *v;
        }
        num(t, "scale", s.scale);
        double time = -1;
        num(t, "time", time);
        s.life = time > 0 ? time : -1;
        num(t, "fade", s.fade);
        s.fade = std::clamp(s.fade, 0.0, 60.0);
        const bool hasPos = t["x"].valid() && t["y"].valid() && t["z"].valid();
        if ((s.attach >> 16) == 0xFFFF && !hasPos)
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("give x, y, z or attach"))};
        std::string why;
        const int id = rt::effects::emitterStart(name, s, why);
        if (!id) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        return {sol::make_object(ts, id), sol::make_object(ts, sol::lua_nil)};
    };
    // fx.emitter_stop(id [, fade seconds = 1]) -> true, or false when it is gone already; fx.emitter_stop() stops all
    ::rt::lua::apiTable(world.lua_state(), "fx")["emitter_stop"] = [](sol::optional<int> id, sol::optional<double> fade) {
        if (!id) return rt::effects::emitterStopAll(fade.value_or(1.0)), true;
        return rt::effects::emitterStop(*id, fade.value_or(1.0));
    };
    // fx.emitters() -> { {id, name, started, burning, attach, node}, ... }
    ::rt::lua::apiTable(world.lua_state(), "fx")["emitters"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        for (const auto& e : rt::effects::emitterList()) {
            sol::table r = lua.create_table();
            r["id"] = e.id, r["name"] = e.name, r["started"] = e.started, r["burning"] = e.burning;
            if ((e.attach >> 16) != 0xFFFF) r["attach"] = e.attach, r["node"] = e.node >= 0 ? sol::make_object(lua, e.node) : sol::make_object(lua, sol::lua_nil);
            out.add(r);
        }
        return out;
    };
    // Placed emitters (the level editor's EMITTERS, 2026-12-09): spots that keep burning, saved with the level.
    // placed.add_emitter{effect =, x =, y =, z = [, scale = 1] [, on = true] [, parent = placed id]} -> id, or nil and why
    // placed.set_emitter(id, {effect, x, y, z, scale, on, parent}) -> true, or false and why (fields left out stay;
    //   x, y, z are always a world spot; parent = 0 / false lets go, keeping it where it is)
    // placed.remove_emitter(id) -> true / false
    // placed.list_emitters() -> { {id, effect, x, y, z (world, now), scale, on, parent, parent_here, burning}, ... }
    // placed.get_selected_emitter() -> id or nil, picks (clicks that picked one); placed.set_selected_emitter(id | nil)
    // placed.show_emitters([on]) -> shown (the orange dots, clickable; the level editor in level edit)
    // fx.emitter_effects() -> the effect file names with a fire / smoke_plume layer (sorted)
    const auto readPlaced = [](sol::table t, rt::effects::PlacedEmitter& p, const double world[3]) {
        if (const sol::optional<std::string> e = t["effect"]; e) p.effect = *e;
        const char* keys[3] = {"x", "y", "z"};
        for (int k = 0; k < 3; k++) {
            p.pos[k] = world[k];
            if (const sol::optional<double> v = t[keys[k]]; v && std::isfinite(*v)) p.pos[k] = *v;
        }
        if (const sol::optional<double> v = t["scale"]; v && std::isfinite(*v)) p.scale = *v;
        if (const sol::optional<bool> v = t["on"]; v) p.on = *v;
        const sol::object par = t["parent"];
        if (par.is<bool>() && !par.as<bool>()) p.parent = 0;
        else if (par.is<double>()) {
            const double d = par.as<double>();
            p.parent = d >= 1 && d < 4294967295.0 ? u32(d) : 0;
        }
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["add_emitter"] = [readPlaced](sol::table t, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        rt::effects::PlacedEmitter p;
        if (!(t["x"].valid() && t["y"].valid() && t["z"].valid()))
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, std::string("give x, y, z"))};
        const double none[3] = {0, 0, 0};
        readPlaced(t, p, none);
        p.id = 0;
        std::string why;
        const int id = rt::effects::placedAdd(p, why);
        if (!id) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        return {sol::make_object(ts, id), sol::make_object(ts, sol::lua_nil)};
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["set_emitter"] = [readPlaced](int id, sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        for (const auto& i : rt::effects::placedList()) {
            if (i.p.id != id) continue;
            rt::effects::PlacedEmitter p = i.p;
            readPlaced(t, p, i.world);  // (always a world spot here: turned into the parent's offset in placedSet)
            p.id = id;
            const std::string why = rt::effects::placedSet(p);
            if (!why.empty()) return {false, sol::make_object(ts, why)};
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        return {false, sol::make_object(ts, std::string("no such emitter"))};
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["remove_emitter"] = [](int id) { return rt::effects::placedRemove(id); };
    ::rt::lua::apiTable(world.lua_state(), "placed")["list_emitters"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        for (const auto& i : rt::effects::placedList()) {
            sol::table r = lua.create_table();
            r["id"] = i.p.id, r["effect"] = i.p.effect, r["x"] = i.world[0], r["y"] = i.world[1], r["z"] = i.world[2];
            r["scale"] = i.p.scale, r["on"] = i.p.on, r["burning"] = i.burning, r["parent_here"] = i.parentHere;
            if (i.p.parent) r["parent"] = i.p.parent;
            out.add(r);
        }
        return out;
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["get_selected_emitter"] = [](sol::this_state ts) -> std::tuple<sol::object, int> {
        int picks = 0;
        const int id = rt::effects::placedSelected(&picks);
        return {id ? sol::make_object(ts, id) : sol::make_object(ts, sol::lua_nil), picks};
    };
    ::rt::lua::apiTable(world.lua_state(), "placed")["set_selected_emitter"] = [](sol::optional<int> id) { rt::effects::placedSelect(id.value_or(0)); };
    ::rt::lua::apiTable(world.lua_state(), "placed")["show_emitters"] = [](sol::optional<bool> on) {
        if (on) rt::effects::placedShow(*on);
        return rt::effects::placedShown();
    };
    ::rt::lua::apiTable(world.lua_state(), "fx")["emitter_effects"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        for (const std::string& n : rt::effects::emitterEffects()) out.add(n);
        return out;
    };
}

}  // namespace rt::lua::boltend
