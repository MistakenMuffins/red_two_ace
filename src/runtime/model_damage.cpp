// Destroyable placed custom models + light / glow markers: see model_damage.h
// (API\research\custom-model-settings_working_feature\docs\MODEL-SETTINGS.md).
#include "entity_skins.h"
#include "model_damage.h"
#include "effects.h"
#include "game_addrs.h"
#include "lighting.h"
#include "lua_core.h"
#include "model_settings.h"
#include "placed_models.h"
#include "play_mode.h"
#include "runtime.h"
#include "ship_lights.h"
#include "ship_parts.h"
#include "weapon_models.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>

namespace rt::mdamage {
namespace {
struct Health {
    std::string model;  // the model it was hurt as (a model swapped in the editor: whole again)
    double hp = 0, max = 0;
    bool dead = false;
    std::string deadModel;  // ("": gone)
};
std::mutex s_mu;
std::map<int, Health> s_health;
std::vector<Event> s_events;

// noteHit: the last few model hits written into hit records (a shot's record is handed to the world dummy's Damage in
// the same frame; a laser bolt's sits in the locked cache). Matched by the hit point (exact floats)
struct Noted {
    u32 rec = 0;
    float point[3] = {};
    int id = 0;
};
constexpr size_t kNoted = 32;
Noted s_noted[kNoted];
size_t s_notedNext = 0;

bool recordOk(u32 p) {
    return (p >= 0x7E000000u && p + 0x60 <= kGuestRamEnd) || (p >= kLockedCache && p + 0x60 <= kLockedCache + kLockedCacheSize);
}

// the placed model id, its model name, its world matrix and spot (pmodels::instances: what stands there now)
bool instanceOf(int id, pmodels::Instance& out) {
    for (pmodels::Instance& i : pmodels::instances())
        if (i.id == id) return out = std::move(i), true;
    return false;
}
float scaleOf(const float m[9]) {
    float s = 0;
    for (int j = 0; j < 3; j++) s = std::max(s, std::sqrt(m[j] * m[j] + m[3 + j] * m[3 + j] + m[6 + j] * m[6 + j]));
    return s;
}
void toWorld(const pmodels::Instance& i, const float v[3], float out[3]) {
    for (int r = 0; r < 3; r++) out[r] = i.pos[r] + i.m[r * 3] * v[0] + i.m[r * 3 + 1] * v[1] + i.m[r * 3 + 2] * v[2];
}
// the middle of its visible box (world) and its size (half the box's diagonal, world units)
void middleOf(const pmodels::Instance& i, float mid[3], float& size) {
    std::vector<wmodels::Marker> mk;
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    wmodels::markers(i.model, mk, lo, hi);
    const float c[3] = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
    toWorld(i, c, mid);
    const float d[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    size = 0.5f * std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * scaleOf(i.m);
}
std::string deadModelOf(const std::string& model, const msettings::Settings& s) {
    std::string lower = s.deadModel;
    for (char& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (lower == "none") return "";
    if (!s.deadModel.empty()) return wmodels::exists(s.deadModel) ? s.deadModel : "";
    return wmodels::exists(model + "_dead") ? model + "_dead" : "";
}
// a level is being played (not in level edit): models can be hurt
bool live() { return !playmode::editing(); }

// takes amount off; true when it went down with it (the death's effect played by the caller, outside the lock)
struct Result {
    bool ok = false, died = false;
    double hp = 0;
};
Result hurtLocked(int id, const std::string& model, const msettings::Settings& s, double amount) {
    if (const auto f = s_health.find(id); f != s_health.end() && f->second.dead) return {};  // (its rubble: nothing more)
    Health& h = s_health[id];
    if (h.model != model) h = Health{}, h.model = model;
    if (h.max <= 0) h.max = h.hp = s.health;
    if (h.dead) return {};
    h.hp = std::max(0.0, h.hp - amount);
    Result r;
    r.ok = true, r.hp = h.hp;
    if (h.hp <= 0) {
        h.dead = true;
        h.deadModel = deadModelOf(model, s);
        r.died = true;
    }
    return r;
}

void queueEvent(Event&& e) {
    if (s_events.size() < 256) s_events.push_back(std::move(e));
}

// after a death: the effect at its middle, collision and drawing changed (generation), logged
void died(const pmodels::Instance& i, const msettings::Settings& s, bool byPlayer) {
    float mid[3], size;
    middleOf(i, mid, size);
    std::string fx = s.deathEffect, lower = fx;
    for (char& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (!fx.empty() && lower != "none") {
        const double pos[3] = {mid[0], mid[1], mid[2]};
        const double scale = s.deathEffectScale > 0 ? s.deathEffectScale : std::clamp(double(size) / 40.0, 0.5, 6.0);
        if (!effects::play(fx, pos, scale)) rt::lua::log("models: no effect file %s for %s's death", fx.c_str(), i.model.c_str());
    }
    pmodels::touch();
    {
        std::lock_guard lk(s_mu);
        Event e;
        e.id = i.id, e.model = i.model, e.destroyed = true, e.byPlayer = byPlayer;
        std::copy(mid, mid + 3, e.pos);
        queueEvent(std::move(e));
    }
    rt::lua::log("models: placed model %d (%s) destroyed", i.id, i.model.c_str());
}

bool fail(std::string* why, std::string text) {
    if (why) *why = std::move(text);
    return false;
}

bool damageAt(const pmodels::Instance& i, double amount, int team, bool byPlayer, std::string* why, const float* at) {
    {
        std::lock_guard lk(s_mu);
        if (const auto f = s_health.find(i.id); f != s_health.end() && f->second.dead) return fail(why, "already destroyed");
    }
    const msettings::Settings s = msettings::get(i.model);
    if (!s.destroyable) return fail(why, i.model + " is not destroyable (its .json: \"Destroyable\": \"yes\")");
    if (!live()) return fail(why, "not while the level is being edited");
    if (team != 0 && s.team != 0 && team == s.team) return fail(why, "its own team");
    if (!(amount > 0) || !std::isfinite(amount)) return fail(why, "no damage");
    Result r;
    {
        std::lock_guard lk(s_mu);
        r = hurtLocked(i.id, i.model, s, amount);
        if (r.ok) {
            Event e;
            e.id = i.id, e.model = i.model, e.damage = amount, e.health = r.hp, e.byPlayer = byPlayer;
            if (at) std::copy(at, at + 3, e.pos);
            else std::copy(i.pos, i.pos + 3, e.pos);
            queueEvent(std::move(e));
        }
    }
    if (!r.ok) return fail(why, "already destroyed");
    if (r.died) died(i, s, byPlayer);
    return true;
}

// the player's craft handle (0xFFFFFFFF none)
u32 playerHandle() {
    const u32 craft = rd32(gaddr::kPlayer);
    return guestPtr(craft) ? rd32(craft + 0x14) : 0xFFFFFFFFu;
}

// ---- markers ----
int glowColour(const std::string& lowerName) {
    const auto has = [&](const char* w) { return lowerName.find(w) != std::string::npos; };
    if (has("red")) return 3;
    if (has("green")) return 2;
    if (has("blue")) return 1;
    if (has("yellow") || has("amber") || has("orange")) return 4;
    return 0;
}
constexpr float kGlowRgb[5][3] = {{1.f, 1.f, 1.f}, {0.45f, 0.65f, 1.f}, {0.35f, 1.f, 0.45f}, {1.f, 0.28f, 0.22f}, {1.f, 0.85f, 0.35f}};
// the glow colour (kGlowRgb) nearest a light's colour
int nearestGlow(const float rgb[3]) {
    int best = 0;
    float bestD = 1e30f;
    for (int c = 0; c < 5; c++) {
        float d = 0;
        for (int k = 0; k < 3; k++) d += (kGlowRgb[c][k] - rgb[k]) * (kGlowRgb[c][k] - rgb[k]);
        if (d < bestD) bestD = d, best = c;
    }
    return best;
}
// the blink from the name's words at time t (s): beacon a slow pulse, strobe a quick flash, blink on / off
float blinkOf(const std::string& lowerName, double t) {
    constexpr double kTwoPi = 6.283185307179586;
    if (lowerName.find("strobe") != std::string::npos) return std::fmod(t, 1.2) < 0.08 ? 1.f : 0.f;
    if (lowerName.find("beacon") != std::string::npos) return float(0.1 + 0.9 * std::pow(0.5 + 0.5 * std::cos(kTwoPi * t / 2.0), 2.0));
    if (lowerName.find("blink") != std::string::npos) return std::fmod(t, 1.0) < 0.5 ? 1.f : 0.f;
    return 1.f;
}
const auto s_start = std::chrono::steady_clock::now();
// a "_glow" marker's glow sprite: this x the marker's radius (half its largest side), at least kGlowMin world units, x
// GlowSize (was 3 model units whatever the marker: a 0.3 unit beacon on a turret got a 7.5 unit disc)
constexpr float kGlowPerRadius = 1.5f, kGlowMin = 1.f;
bool s_hadMarkers = false;

// one model's glow into the list (its glows start at `from`): markers whose glows land on one spot (a band of windows
// split into several meshes round one middle) make one glow, the biggest and brightest of them, not several added up
// (additive sprites stacked blow out to white and show the sprite's square edge)
void addGlow(std::vector<shiplights::StaticGlow>& glows, size_t from, const shiplights::StaticGlow& g) {
    for (size_t k = from; k < glows.size(); k++) {
        shiplights::StaticGlow& o = glows[k];
        const float d[3] = {o.pos[0] - g.pos[0], o.pos[1] - g.pos[1], o.pos[2] - g.pos[2]};
        const float reach = 0.5f * std::min(o.size, g.size);
        if (o.colour != g.colour || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > reach * reach) continue;
        o.size = std::max(o.size, g.size), o.intensity = std::max(o.intensity, g.intensity);
        return;
    }
    glows.push_back(g);
}

void markersFrame() {
    std::vector<lighting::EffectLight> lights;
    std::vector<shiplights::StaticGlow> glows;
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_start).count();
    // one marker (kind 1 "_light", 2 "_glow") at pos with dir (world; 0 0 0: all round) and radius (model units) of a
    // model with settings s, its world scale; seed puts each model a little out of step in its blinks; its glows start
    // at `from`; engine: a flying ship's power (ship_parts.h enginePower: its engines' glows go by it), -1 none
    const auto marker = [&](const std::string& name, int kind, const float pos[3], const float dir[3], float radius,
                            const msettings::Settings& s, float scale, int seed, size_t from, float engine = -1.f) {
        std::string ln = name;
        for (char& ch : ln) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        const float blink = blinkOf(ln, t + 0.37 * seed);
        if (kind == 2) {  // (sized by the marker: a small beacon a small glow, a band of windows a big one)
            shiplights::StaticGlow g;
            std::copy(pos, pos + 3, g.pos);
            g.colour = glowColour(ln);
            g.size = std::max(kGlowPerRadius * radius * scale, kGlowMin) * float(s.glowSize);
            g.intensity = blink;
            if (engine >= 0.f && isEngineGlow(ln)) g.size *= 0.55f + 0.45f * engine, g.intensity = 0.5f + 0.5f * std::min(engine, 1.f);
            if (g.intensity > 0.f) addGlow(glows, from, g);
            return;
        }
        lighting::EffectLight l;
        std::copy(pos, pos + 3, l.pos);
        const int named = glowColour(ln);  // (a colour word in its name wins over LightColour)
        for (int k = 0; k < 3; k++) l.rgb[k] = named ? kGlowRgb[named][k] : s.lightRgb[k];
        l.radius = float(s.lightRadius) * scale;
        l.brightness = float(s.lightBrightness) * blink;
        if (const float n = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]); n > 1e-6f) {
            for (int r = 0; r < 3; r++) l.dir[r] = dir[r] / n;
            l.cone = float(std::cos(s.lightCone * 3.14159265358979 / 180.0));
        }
        if (l.brightness > 0.f) lights.push_back(l);
        // (and a glow on the spot, so the lamp itself shines: the glow colour nearest the light's)
        shiplights::StaticGlow g;
        std::copy(pos, pos + 3, g.pos);
        g.colour = named ? named : nearestGlow(l.rgb);
        g.size = float(3.0 * s.glowSize) * scale;
        g.intensity = std::min(1.f, blink);
        if (g.intensity > 0.f) addGlow(glows, from, g);
    };
    std::vector<wmodels::Marker> mk;
    for (const pmodels::Instance& i : pmodels::instances()) {
        float lo[3], hi[3];
        if (!wmodels::exists(i.model) || !wmodels::markers(i.model, mk, lo, hi) || mk.empty()) continue;
        const msettings::Settings s = msettings::get(i.model);
        if (!s.light) continue;
        const float scale = scaleOf(i.m);
        const size_t from = glows.size();
        for (const wmodels::Marker& m : mk) {
            float pos[3], dir[3];
            toWorld(i, m.pos, pos);
            for (int r = 0; r < 3; r++) dir[r] = i.m[r * 3] * m.dir[0] + i.m[r * 3 + 1] * m.dir[1] + i.m[r * 3 + 2] * m.dir[2];
            marker(m.name, m.kind, pos, dir, m.radius, s, scale, i.id, from);
        }
    }
    // the skins' (custom ships, vehicles and turrets on game objects): posed as drawn, the head's lamps turning with it;
    // their glows in the object's own axes, so they sit on it as it is drawn (StaticGlow.obj)
    for (const wmodels::SkinLights& k : wmodels::skinLights()) {
        const msettings::Settings s = msettings::get(k.model);
        if (!s.light) continue;
        const size_t from = glows.size();
        const float engine = s.type == "ship" ? shipparts::enginePower(k.obj) : -1.f;
        for (const wmodels::SkinNode& n : k.nodes) {
            const bool glow = n.kind == "glow";
            if (!glow && s.type == "ship") continue;  // (a flying ship's lamps: mods\ship_lights, as every ship's: world.get_ship_lamps)
            marker(n.name, glow ? 2 : 1, n.pos, n.dir, n.radius, s, k.scale, int(k.obj >> 4), from, engine);
        }
        for (size_t i = from; i < glows.size(); i++) {
            wmodels::SkinNode at;
            std::copy(glows[i].pos, glows[i].pos + 3, at.pos);
            if (wmodels::toObjectAxes(k.obj, at)) std::copy(at.pos, at.pos + 3, glows[i].pos), glows[i].obj = k.obj;
        }
    }
    const bool any = !lights.empty() || !glows.empty();
    if (any || s_hadMarkers) {
        lighting::setEffectLights(std::move(lights), 2);
        shiplights::setStaticGlows(std::move(glows));
    }
    s_hadMarkers = any;
}
}  // namespace

bool isEngineGlow(const std::string& name) {
    std::string n = name;
    for (char& ch : n) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    for (const char* w : {"strobe", "beacon", "blink"})
        if (n.find(w) != std::string::npos) return false;
    return true;
}

void noteHit(u32 rec, const float point[3], int id) {
    Noted& n = s_noted[s_notedNext++ % kNoted];
    n.rec = rec, n.id = id;
    std::copy(point, point + 3, n.point);
}

void blast(const double pos[3], double radius, double damage) {
    if (!(radius > 0) || !(damage > 0) || !live()) return;
    for (const pmodels::Instance& i : pmodels::instances()) {
        if (!msettings::get(i.model).destroyable) continue;  // (a destroyed one: damageAt leaves it)
        float mid[3], size;
        middleOf(i, mid, size);
        const double d = std::sqrt((mid[0] - pos[0]) * (mid[0] - pos[0]) + (mid[1] - pos[1]) * (mid[1] - pos[1]) +
                                   (mid[2] - pos[2]) * (mid[2] - pos[2]));
        const double past = std::max(0.0, d - double(size));  // (from its side, not its middle)
        if (past >= radius) continue;
        damageAt(i, damage * (1.0 - past / radius), 0, false, nullptr, mid);
    }
}

bool damage(int id, double amount, int team, bool byPlayer, std::string* why) {
    pmodels::Instance i;
    if (!instanceOf(id, i)) return fail(why, "no placed model " + std::to_string(id));
    return damageAt(i, amount, team, byPlayer, why, nullptr);
}

void repair(int id) {
    bool changed = false;
    {
        std::lock_guard lk(s_mu);
        if (id == 0) changed = !s_health.empty(), s_health.clear();
        else changed = s_health.erase(id) != 0;
    }
    if (changed) pmodels::touch();
}

bool state(int id, const std::string& model, State& out) {
    const msettings::Settings s = msettings::get(model);
    out = State{};
    out.destroyable = s.destroyable;
    out.health = out.max = s.health;
    std::lock_guard lk(s_mu);
    if (const auto f = s_health.find(id); f != s_health.end() && f->second.model == model) {
        out.health = f->second.hp, out.max = f->second.max, out.dead = f->second.dead;
    }
    return true;
}

int drawAs(int id, const std::string& model, std::string& out) {
    std::lock_guard lk(s_mu);
    const auto f = s_health.find(id);
    if (f == s_health.end() || !f->second.dead || f->second.model != model) return 0;
    out = f->second.deadModel;
    return out.empty() ? 2 : 1;
}

void clear() {
    std::lock_guard lk(s_mu);
    s_health.clear();
    s_events.clear();
    for (Noted& n : s_noted) n = Noted{};
}

void frame(Ctx& c) {
    (void)c;
    if (!live()) {  // (level edit: every model whole again)
        bool any;
        {
            std::lock_guard lk(s_mu);
            any = !s_health.empty();
        }
        if (any) repair(0);
    }
    markersFrame();
}

std::vector<Event> takeEvents() {
    std::lock_guard lk(s_mu);
    std::vector<Event> out;
    out.swap(s_events);
    return out;
}
}  // namespace rt::mdamage

namespace rt {
// WorldDummyDamage 0x7FCEEB8C (OBJWorldDummy::Damage: world dummy r3, hit r4): a shot or crash into the world (the terrain, water, and
// the solid placed models, model_collision.cpp). Hit: +4 attacker handle, +8 its team, +0xC type (1 laser, 2 ion, 5 / 6
// a crash, 8 - 10 a scripted kill), +0x10 amount, +0x18 the collision record (+0 its point). A record model_collision
// noted as a placed model's hit (the same point) hurts that model; then the game's own (the hit's sparks,
// smoke, scorch: WorldHitEffect 0x7FCEF914).
void hle_WorldDummyDamage(Ctx& c) {
    const u32 hit = c.r[4];
    if (guestPtr(hit)) {
        const u32 rec = rd32(hit + 0x18), type = rd32(hit + 0xC);
        const s32 amount = s32(rd32(hit + 0x10));
        if (rec && mdamage::recordOk(rec) && amount > 0 && type != 2 && type < 8) {
            float p[3];
            for (u32 k = 0; k < 3; k++) p[k] = bflt(rd32(rec + 4 * k));
            int id = 0;
            for (const mdamage::Noted& n : mdamage::s_noted)
                // (by the point alone: a caller may hand on a copy of the record; the same exact point is the same hit)
                if (n.id && n.point[0] == p[0] && n.point[1] == p[1] && n.point[2] == p[2]) id = n.id;
            if (id) {
                const u32 team = rd32(hit + 8), attacker = rd32(hit + 4);
                const bool byPlayer = attacker != 0xFFFFFFFFu && attacker == mdamage::playerHandle();
                pmodels::Instance i;
                if (mdamage::instanceOf(id, i)) mdamage::damageAt(i, double(amount), team <= 2 ? int(team) : 0, byPlayer, nullptr, p);
            }
        }
    }
    ORIG(WorldDummyDamage)(c);
}
}  // namespace rt

namespace rt::lua::mdamage {
namespace md = ::rt::mdamage;
void bind(sol::state& lua) {
    sol::table placed = ::rt::lua::apiTable(lua.lua_state(), "placed");
    // placed.get_model_settings(name) -> the model's settings as used (its .json over the defaults), or nil and why
    placed["get_model_settings"] = [](const std::string& name, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (!::rt::wmodels::exists(name)) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, "no objects\\models\\" + name + ".glb")};
        const ::rt::msettings::Settings s = ::rt::msettings::get(name);
        sol::state_view L(ts);
        sol::table t = L.create_table();
        using C = ::rt::msettings::Collision;
        t["name"] = s.name, t["type"] = s.type;
        if (const std::string pic = ::rt::msettings::thumbnailPath(name); !pic.empty()) t["thumbnail"] = pic;
        t["collision"] = s.collision == C::Box ? "box" : s.collision == C::Mesh ? "mesh" : s.collision == C::None ? "none" : "auto";
        t["destroyable"] = s.destroyable, t["health"] = s.health;
        t["team"] = s.team == 1 ? "rebel" : s.team == 2 ? "imperial" : "any";
        t["dead_model"] = s.deadModel, t["death_effect"] = s.deathEffect, t["death_effect_scale"] = s.deathEffectScale;
        t["outputs_light"] = s.light, t["light_radius"] = s.lightRadius, t["light_brightness"] = s.lightBrightness;
        t["light_colour"] = L.create_table_with(1, s.lightRgb[0], 2, s.lightRgb[1], 3, s.lightRgb[2]);
        t["light_cone"] = s.lightCone, t["glow_size"] = s.glowSize, t["from_file"] = s.fromFile;
        std::vector<::rt::wmodels::Marker> mk;
        float lo[3], hi[3];
        sol::table ms = L.create_table();
        if (::rt::wmodels::markers(name, mk, lo, hi))
            for (size_t k = 0; k < mk.size(); k++) {
                const auto& m = mk[k];
                sol::table r = L.create_table();
                r["name"] = m.name, r["kind"] = m.kind == 2 ? "glow" : "light";
                r["x"] = m.pos[0], r["y"] = m.pos[1], r["z"] = m.pos[2];
                if (m.dir[0] != 0 || m.dir[1] != 0 || m.dir[2] != 0) r["dx"] = m.dir[0], r["dy"] = m.dir[1], r["dz"] = m.dir[2];
                ms[k + 1] = r;
            }
        t["markers"] = ms;
        t["entity"] = ::rt::lua::skins::entityTable(name, ts);  // (the "Entity" block: a custom entity model, entity_skins.h)
        return {sol::make_object(ts, t), sol::make_object(ts, sol::lua_nil)};
    };
    // placed.get_model_health(id) -> health, max, destroyed, destroyable (nil: no such placed model)
    placed["get_model_health"] = [](int id, sol::this_state ts) -> std::tuple<sol::object, sol::object, sol::object, sol::object> {
        for (const ::rt::pmodels::PlacedModel& e : ::rt::pmodels::list()) {
            if (e.id != id) continue;
            md::State s;
            md::state(id, e.model, s);
            return {sol::make_object(ts, s.health), sol::make_object(ts, s.max), sol::make_object(ts, s.dead),
                    sol::make_object(ts, s.destroyable)};
        }
        const sol::object nil = sol::make_object(ts, sol::lua_nil);
        return {nil, nil, nil, nil};
    };
    // placed.damage_model(id, amount [, by_player]) -> true, or false and why
    placed["damage_model"] = [](int id, double amount, sol::optional<bool> byPlayer) -> std::tuple<bool, sol::object> {
        std::string why;
        const bool ok = md::damage(id, amount, 0, byPlayer.value_or(false), &why);
        sol::state_view L(::rt::lua::state());
        return {ok, ok ? sol::make_object(L, sol::lua_nil) : sol::make_object(L, why)};
    };
    // placed.repair_model([id]): whole again (no id: every one)
    placed["repair_model"] = [](sol::optional<int> id) { md::repair(id.value_or(0)); };
}
}  // namespace rt::lua::mdamage
