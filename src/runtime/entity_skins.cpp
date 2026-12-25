// Custom entity models: see entity_skins.h (and weapon_models.h "Skins").
#include "entity_skins.h"
#include "game_addrs.h"
#include "guns.h"
#include "lua_core.h"
#include "model_settings.h"
#include "objects.h"
#include "runtime.h"
#include "walker.h"
#include "wingman_cmd.h"
#include "world_spawn.h"

#include "game_funcs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <tuple>

namespace rt::skins {
namespace {
using json = nlohmann::json;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

// the gun turret classes (TurretUpdate 7FCF87B8's family, research TURRET-GUNS.md section 3): turn rate +0x24C,
// tilt limits +0x258 / +0x25C
constexpr u32 kTurretClasses[] = {0x2C, 0x2E, 0x30, 0x34, 0x38, 0x3F, 0x40, 0x41, 0x44, 0x48, 0x49, 0x4B, 0x56, 0x57, 0x62, 0x63};
// the ship words of "Host": the class for a rebel (or no side) and for an imperial one
struct ShipHost {
    const char* word;
    u32 rebel, imperial;
};
constexpr ShipHost kShipHosts[] = {{"ship", 0x6F, 0x23},         // Y-wing / TIE fighter
                                   {"fighter", 0x6E, 0x23},      // X-wing / TIE fighter
                                   {"interceptor", 0x6C, 0x25},  // A-wing / TIE interceptor
                                   {"bomber", 0x6F, 0x26}};      // Y-wing / TIE bomber
constexpr u32 kVehicleHost = 0x9D;  // "vehicle": the AT-PT (a walker: control.take / walk_to drive it, its head aims)
u32 s_aimed = 0;  // the owner handle whose shot hle AiGunAimFix just moved to a skin muzzle (its bolt is placed already)
// skinned owners' muzzle flashes (WPNLaserNozzle): the flash, its own handle (+0x14: gone once that no longer finds it),
// the skin and the muzzle its shot left
struct Flash {
    u32 nozzle, self, obj;
    int muzzle;
};
std::vector<Flash> s_flashes;
constexpr size_t kMaxFlashes = 64;

std::string lower(std::string v) {
    for (char& ch : v) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return v;
}
bool num3(const json& e, const char* key, double out[3]) {
    if (!e.contains(key)) return true;
    const json& a = e[key];
    if (!a.is_array() || a.size() != 3) return false;
    for (size_t i = 0; i < 3; i++) {
        if (!a[i].is_number() || !std::isfinite(a[i].get<double>())) return false;
        out[i] = a[i].get<double>();
    }
    return true;
}
}  // namespace

bool entityOf(const std::string& model, Entity& out, std::string& why) {
    out = Entity{};
    if (!wmodels::exists(model)) return why = "no objects\\models\\" + model + ".glb", false;
    const json raw = msettings::raw(model);
    if (!raw.is_object() || !raw.contains("Entity") || !raw["Entity"].is_object()) return why = model + ".json has no \"Entity\" block", false;
    const json& e = raw["Entity"];
    const std::string side = lower(e.value("Side", std::string()));
    out.team = side == "rebel" ? 1 : side == "imperial" ? 2 : side == "neutral" ? 3 : 0;
    if (!side.empty() && !out.team) return why = "Side is rebel, imperial or neutral", false;
    // Host: turret | vehicle | a ship word (kShipHosts), or a class id ("0x44" / 68)
    const json h = e.value("Host", json("turret"));
    if (h.is_number_integer()) out.host = u32(std::clamp(h.get<int>(), 0, 0xFFFF));
    else if (h.is_string()) {
        const std::string hs = lower(h.get<std::string>());
        const auto ship = std::find_if(std::begin(kShipHosts), std::end(kShipHosts), [&](const ShipHost& s) { return hs == s.word; });
        if (hs == "turret") out.host = 0x44;                          // Hoth turret (OBJhothTurret)
        else if (ship != std::end(kShipHosts)) out.host = out.team == 2 ? ship->imperial : ship->rebel;
        else if (hs == "vehicle") out.host = kVehicleHost;
        else {
            char* end = nullptr;
            const unsigned long v = std::strtoul(hs.c_str(), &end, 0);
            if (end && *end == 0 && !hs.empty() && v <= 0xFFFF) out.host = u32(v);
        }
    }
    if (!out.host) return why = "Host is turret, vehicle, ship, fighter, interceptor, bomber or a class id (\"0x44\")", false;
    out.skin.model = model;
    out.skin.scale = e.value("Scale", 1.0);
    if (!std::isfinite(out.skin.scale) || out.skin.scale <= 0) return why = "Scale must be above 0", false;
    if (!num3(e, "Offset", out.skin.offset) || !num3(e, "Turn", out.skin.turn)) return why = "Offset / Turn are [x, y, z]", false;
    out.skin.hideHost = e.value("HideHost", true);
    out.quiet = e.value("Quiet", out.host == kVehicleHost);
    out.turnAll = e.value("TurnAll", out.host == kVehicleHost);
    if (e.contains("Gun") && !e["Gun"].is_string()) return why = "Gun is a gun file's name", false;
    out.gunFile = e.value("Gun", std::string());
    out.health = std::max(0.0, e.value("Health", 0.0));
    const std::string fireRaw = e.value("Fire", std::string("laser"));
    const std::string fire = lower(fireRaw);
    static const std::pair<const char*, guns::Launch> kKinds[] = {{"laser", guns::Launch::Own}, {"homing", guns::Launch::Homing},
                                                                  {"proton", guns::Launch::Proton}, {"cluster", guns::Launch::Cluster},
                                                                  {"bomb", guns::Launch::Bomb}, {"ion", guns::Launch::Ion}};
    bool known = false;
    for (const auto& [n, k] : kKinds)
        if (fire == n) out.fire = int(k), known = true;
    if (!known && objects::aiWeaponFile(fireRaw)) out.weapon = fireRaw, known = true;  // (a weapon file: its kind, damage, Model)
    if (!known) return why = "Fire is laser, homing, proton, cluster, bomb, ion or a weapon file an AI gun can fire", false;
    out.headSpeed = std::max(0.0, e.value("HeadSpeed", 0.0));
    out.tiltMin = e.value("TiltMin", 0.0), out.tiltMax = e.value("TiltMax", 0.0);
    out.hasTurn = e.contains("TurnMin") || e.contains("TurnMax");
    out.turnMin = e.value("TurnMin", 0.0), out.turnMax = e.value("TurnMax", 0.0);
    if (out.hasTurn && out.turnMax - out.turnMin >= 360) out.turnMin = out.turnMax = 0;  // (the game: both 0 = all the way round)
    static_assert(objects::kGunStatN == int(std::size(Entity{}.hasGun)), "Entity gun keys = the GunStat keys");
    for (int k = 0; k < objects::kGunStatN; k++) {
        const char* key = objects::kGunStatKeys[k];
        if (!e.contains(key)) continue;
        if (!e[key].is_number() || !std::isfinite(e[key].get<double>())) return why = std::string(key) + " is a number", false;
        out.hasGun[k] = true, out.gun[k] = e[key].get<double>();
    }
    return true;
}

void applyEntity(u32 obj, u32 cls, const std::string& model) {
    Entity e;
    std::string why;
    // (never quietly: a failed one is its bare host, a Hoth turret where a custom one was placed; the Lua log says why)
    if (!entityOf(model, e, why) || !wmodels::setSkin(obj, e.skin, why))
        return rt::lua::log("custom entity %s on object %08X: %s (it shows as its host, class 0x%02X)", model.c_str(), obj, why.c_str(), cls);
    // (its own side from now on: the stats panel's default; a side chosen in EDIT STATS, put back just before, stays)
    if (e.team && objects::setOwnTeam(obj, u32(e.team))) worldspawn::setTeam(obj, u32(e.team));
    if (e.quiet) worldspawn::setMuted(obj, true);
    if (walker::isWalker(obj)) walker::setSkinAim(obj, e.turnAll, e.headSpeed, e.tiltMin, e.tiltMax);
    objects::StatsCopy sc;  // (health, the weapon file and the Gun* keys in one: applyStats sets every gun key it is given)
    if (e.health > 0) sc.any = sc.hasHealth = true, sc.health = s32(std::min(e.health, 1e9));
    if (!e.weapon.empty()) sc.any = true, sc.weapon = e.weapon;
    if (!e.gunFile.empty()) sc.any = true, sc.gun_ = e.gunFile;  // (its fields on top of the rest)
    for (int k = 0; k < objects::kGunStatN; k++)
        if (e.hasGun[k]) sc.any = sc.hasGun[k] = true, sc.gun[k] = e.gun[k];
    objects::applyStats(obj, sc);
    if (e.weapon.empty() && e.fire) {
        guns::GunLaunch l;
        l.kind = guns::Launch(e.fire);
        for (const auto& [gun, owner] : objects::gunsOf(obj)) guns::setLaunch(gun, owner, l);
    }
    if (std::find(std::begin(kTurretClasses), std::end(kTurretClasses), cls) != std::end(kTurretClasses)) {
        if (e.headSpeed > 0) wrf(obj + 0x24C, e.headSpeed * kDeg);
        if (e.hasTurn) wrf(obj + 0x250, e.turnMin * kDeg), wrf(obj + 0x254, e.turnMax * kDeg);
        if (e.tiltMin != 0 || e.tiltMax != 0) wrf(obj + 0x258, e.tiltMin * kDeg), wrf(obj + 0x25C, e.tiltMax * kDeg);
    }
    logf("skin", "entity %s on %08X (class 0x%02X): side %d, health %.0f, fire %s%s%s", model.c_str(), obj, cls, e.team, e.health,
         e.weapon.empty() ? guns::launchName(guns::Launch(e.fire)) : e.weapon.c_str(), e.quiet ? ", host sounds muted" : "", walker::isWalker(obj) && e.turnAll ? ", turns all the way round" : "");
}

namespace {
// a flash at the skin's muzzle: its rows and place, moved on along its way by its offset +0xEC and drift +0xFC
void placeFlash(const Flash& f) {
    float m[12];
    if (!wmodels::skinMuzzleAt(f.obj, f.muzzle, m)) return;
    const float on = pkf(f.nozzle + 0xEC) + pkf(f.nozzle + 0xFC);
    for (int r = 0; r < 3; r++) m[9 + r] += m[6 + r] * on;
    for (u32 k = 0; k < 12; k++) wrf(f.nozzle + 0x84 + 4 * k, m[k]);
}
}  // namespace
void flashAt(u32 obj, u32 nozzle, int muzzle) {
    if (!guestPtr(nozzle)) return;
    std::erase_if(s_flashes, [&](const Flash& f) { return f.nozzle == nozzle || lua::wingcmd::objectOfHandle(f.self) != f.nozzle; });
    if (s_flashes.size() >= kMaxFlashes) s_flashes.erase(s_flashes.begin());
    s_flashes.push_back({nozzle, pk32(nozzle + 0x14), obj, muzzle});
    placeFlash(s_flashes.back());
}
void flashFromSkin(u32 handle, u32 nozzle) {
    const u32 obj = wmodels::skinnedByHandle(handle);
    if (!obj || !guestPtr(nozzle) || !wmodels::skinHasMuzzles(obj)) return;
    // (hle AiGunAimFix moved this shot already: the muzzle it took; else the bolt comes next and takes the next one)
    const int muzzle = wmodels::skinMuzzleIndex(obj, handle != s_aimed);
    if (muzzle < 0) return;
    flashAt(obj, nozzle, muzzle);
    static int s_said = 0;
    if (s_said < 6 && ++s_said) logf("skin", "muzzle flash of %08X at skin muzzle %d", obj, muzzle);
}
void flashUpdated(u32 nozzle) {
    if (s_flashes.empty()) return;
    for (size_t i = 0; i < s_flashes.size(); i++) {
        if (s_flashes[i].nozzle != nozzle) continue;
        if (lua::wingcmd::objectOfHandle(s_flashes[i].self) != nozzle) s_flashes.erase(s_flashes.begin() + i);  // (it went)
        else placeFlash(s_flashes[i]);
        return;
    }
}
void boltFromSkin(u32 handle, u32 mtx) {
    if (!handle) return;
    if (handle == s_aimed) return void(s_aimed = 0);  // (hle AiGunAimFix put it at a muzzle already)
    const u32 obj = wmodels::skinnedByHandle(handle);
    float m[12];
    if (!obj || !guestPtr(mtx) || !wmodels::skinHasMuzzles(obj) || !wmodels::skinMuzzle(obj, m)) return;
    static int s_said = 0;
    if (s_said < 6 && ++s_said)
        logf("skin", "bolt of %08X from a skin muzzle at %.1f %.1f %.1f, way %.2f %.2f %.2f (its own way %.2f %.2f %.2f)", obj,
             m[9], m[10], m[11], m[6], m[7], m[8], pkf(mtx + 24), pkf(mtx + 28), pkf(mtx + 32));
    for (u32 k = 0; k < 12; k++) wrf(mtx + 4 * k, m[k]);
}
std::string nameOf(u32 obj) {
    wmodels::SkinOpts o;
    if (!obj || !wmodels::skinned(obj) || !wmodels::skinOf(obj, o)) return {};
    return msettings::get(o.model).name;
}
}  // namespace rt::skins

namespace rt {
// AiGunAimFix? 0x7FCDF0E8 (hle, hooks.txt; gun r3, muzzle matrix r4, aim point r5 or 0): see entity_skins.h. Reads only
// its own arguments and the gun block (owner +0x68).
void hle_AiGunAimFix(Ctx& c) {
    const u32 gun = c.r[3], mtx = c.r[4];
    const u32 owner = guestPtr(gun) ? pk32(gun + 0x68) : 0;
    float m[12];
    if (guestPtr(owner) && guestPtr(mtx) && wmodels::skinHasMuzzles(owner) && wmodels::skinMuzzle(owner, m)) {
        for (u32 k = 0; k < 12; k++) wrf(mtx + 4 * k, m[k]);  // (rows x, y, z, then the place +0x24)
        skins::s_aimed = pk32(owner + 0x14);
        static int s_said = 0;
        if (s_said < 6 && ++s_said)
            logf("skin", "shot of %08X from a skin muzzle at %.1f %.1f %.1f, way %.2f %.2f %.2f", owner, m[9], m[10], m[11], m[6], m[7], m[8]);
    }
    gfn::AiGunAimFix_orig(c);
}
// OBJtie::BreakApart 0x7FCF5C98 (hle, hooks.txt; TIE r3): a TIE shot down comes apart in TIE wing and hull pieces
// (OBJtieWingDebris). One wearing a skin does not: 0 back, as for a TIE that stays whole (OBJtie::DyingUpdate? 7FCF5F14
// then blows it up in one piece; the Damage callers don't read it). Reads only r3.
void hle_OBJtie_BreakApart(Ctx& c) {
    if (wmodels::skinned(c.r[3])) return void(c.r[3] = 0);
    gfn::OBJtie_BreakApart_orig(c);
}
// WPNLaserNozzle::Update 0x7FC6F908 (hle, hooks.txt; nozzle r3): the game puts the muzzle flash on its parent's node again
// each frame; a skinned owner's flash goes back to its skin muzzle after (entity_skins.h flashFromSkin). Reads only r3.
void hle_WPNLaserNozzleUpdate(Ctx& c) {
    const u32 nozzle = c.r[3];
    gfn::WPNLaserNozzleUpdate_orig(c);
    skins::flashUpdated(nozzle);
}
}  // namespace rt

namespace rt::lua::skins {
namespace {
std::tuple<sol::object, sol::object> nope(sol::this_state ts, const std::string& why) {
    return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
}
bool read3(const sol::table& t, const char* key, double out[3]) {
    const sol::optional<sol::table> a = t[key];
    if (!a) return true;
    for (int i = 0; i < 3; i++) {
        const sol::optional<double> v = (*a)[i + 1];
        if (!v || !std::isfinite(*v)) return false;
        out[i] = *v;
    }
    return true;
}
}  // namespace

sol::object entityTable(const std::string& model, sol::this_state ts) {
    ::rt::skins::Entity e;
    std::string why;
    if (!::rt::skins::entityOf(model, e, why)) return sol::make_object(ts, sol::lua_nil);
    sol::state_view L(ts);
    sol::table t = L.create_table();
    t["host"] = e.host, t["side"] = e.team == 1 ? "rebel" : e.team == 2 ? "imperial" : e.team == 3 ? "neutral" : "";
    t["scale"] = e.skin.scale, t["hide_host"] = e.skin.hideHost, t["health"] = e.health;
    t["offset"] = L.create_table_with(1, e.skin.offset[0], 2, e.skin.offset[1], 3, e.skin.offset[2]);
    t["turn"] = L.create_table_with(1, e.skin.turn[0], 2, e.skin.turn[1], 3, e.skin.turn[2]);
    t["fire"] = e.weapon.empty() ? std::string(::rt::guns::launchName(::rt::guns::Launch(e.fire))) : e.weapon;
    t["head_speed"] = e.headSpeed, t["tilt_min"] = e.tiltMin, t["tilt_max"] = e.tiltMax;
    if (e.hasTurn) t["turn_min"] = e.turnMin, t["turn_max"] = e.turnMax;
    t["quiet"] = e.quiet, t["turn_all"] = e.turnAll;
    if (!e.gunFile.empty()) t["gun"] = e.gunFile;
    sol::table guns = L.create_table();  // (the Gun* keys given, by weapon.get_gun_stats names: burst, burst_gap, ...)
    for (int k = 0; k < ::rt::objects::kGunStatN; k++)
        if (e.hasGun[k]) guns[::rt::objects::kGunStatNames[k]] = e.gun[k];
    t["guns"] = guns;
    return sol::make_object(ts, t);
}

void bind(sol::state& lua) {
    sol::object wo = lua["world"];
    sol::table world = wo.is<sol::table>() ? wo.as<sol::table>() : lua.create_named_table("world");
    namespace wm = ::rt::wmodels;
    // world.set_skin(h, model | nil [, {scale, offset = {x, y, z}, turn = {x, y, z}, hide_host}]) -> true, or false and why
    world["set_skin"] = [](double hd, sol::object model, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        if (model.get_type() == sol::type::lua_nil) {
            wm::dropSkin(obj);
            return {true, ""};
        }
        if (!model.is<std::string>()) return {false, "model is a model name (objects\\models\\<name>.glb) or nil"};
        wm::SkinOpts o;
        o.model = model.as<std::string>();
        if (opts) {
            o.scale = opts->get_or("scale", 1.0);
            if (!std::isfinite(o.scale) || o.scale <= 0) return {false, "scale must be above 0"};
            if (!read3(*opts, "offset", o.offset) || !read3(*opts, "turn", o.turn)) return {false, "offset / turn are {x, y, z}"};
            o.hideHost = opts->get_or("hide_host", true);
        }
        std::string why;
        if (!wm::setSkin(obj, o, why)) return {false, why};
        return {true, ""};
    };
    // world.get_skin(h) -> {model, scale, offset, turn, hide_host}, or nil
    world["get_skin"] = [](double hd, sol::this_state ts) -> sol::object {
        wm::SkinOpts o;
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj || !wm::skinOf(obj, o)) return sol::make_object(ts, sol::lua_nil);
        sol::state_view L(ts);
        sol::table t = L.create_table();
        t["model"] = o.model, t["scale"] = o.scale, t["hide_host"] = o.hideHost;
        t["offset"] = L.create_table_with(1, o.offset[0], 2, o.offset[1], 3, o.offset[2]);
        t["turn"] = L.create_table_with(1, o.turn[0], 2, o.turn[1], 3, o.turn[2]);
        return sol::make_object(ts, t);
    };
    // world.set_skin_part(h, part, {yaw, pitch, roll} | nil) -> true, or false and why (degrees; nil: the host's aim again)
    world["set_skin_part"] = [](double hd, const std::string& part, sol::object angles) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        std::string why;
        if (angles.get_type() == sol::type::lua_nil) {
            if (!wm::setSkinPart(obj, part, nullptr, why)) return {false, why};
            return {true, ""};
        }
        if (!angles.is<sol::table>()) return {false, "angles are {yaw, pitch, roll} (degrees) or nil"};
        const sol::table t = angles.as<sol::table>();
        float ypr[3];
        const char* keys[3] = {"yaw", "pitch", "roll"};
        for (int i = 0; i < 3; i++) {
            const double v = t.get_or(keys[i], t.get_or(i + 1, 0.0));
            if (!std::isfinite(v)) return {false, "angles must be finite"};
            ypr[i] = float(v * 3.14159265358979323846 / 180.0);
        }
        if (!wm::setSkinPart(obj, part, ypr, why)) return {false, why};
        return {true, ""};
    };
    // world.get_skin_part(h, part) -> {yaw, pitch, roll, own}, or nil and why
    world["get_skin_part"] = [](double hd, const std::string& part, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return nope(ts, "no such object");
        float ypr[3];
        bool own = false;
        if (!wm::skinPart(obj, part, ypr, own)) return nope(ts, "no skin with that part");
        sol::state_view L(ts);
        sol::table t = L.create_table();
        const double k = 180.0 / 3.14159265358979323846;
        t["yaw"] = ypr[0] * k, t["pitch"] = ypr[1] * k, t["roll"] = ypr[2] * k, t["own"] = own;
        return {sol::make_object(ts, t), sol::make_object(ts, sol::lua_nil)};
    };
    // world.get_skin_nodes(h) -> { {name, kind, x, y, z, dx, dy, dz}, ... } in the world now (empty: no skin)
    world["get_skin_nodes"] = [](double hd, sol::this_state ts) {
        sol::state_view L(ts);
        sol::table out = L.create_table();
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return out;
        int i = 1;
        for (const wm::SkinNode& n : wm::skinNodes(obj)) {
            sol::table t = L.create_table();
            t["name"] = n.name, t["kind"] = n.kind;
            t["x"] = n.pos[0], t["y"] = n.pos[1], t["z"] = n.pos[2];
            t["dx"] = n.dir[0], t["dy"] = n.dir[1], t["dz"] = n.dir[2];
            out[i++] = t;
        }
        return out;
    };
    // world.get_ship_lamps(h | "player") -> { model, {name, x, y, z, nx, ny, nz}, ... }: a flying custom ship's "_light" markers in
    // its own axes (right, up, forward), named as nodes.find's; nil: not a custom ship (model Type ship), or it has none
    world["get_ship_lamps"] = [](const sol::object& who, sol::this_state ts) -> sol::object {
        const u32 obj = who.is<std::string>() && who.as<std::string>() == "player" ? rd32(gaddr::kPlayer)
                        : who.is<double>() ? ::rt::worldspawn::anyObject(who.as<double>()) : 0;
        const wm::SkinLights l = guestPtr(obj) ? wm::skinLamps(obj) : wm::SkinLights{};
        const msettings::Settings s = l.nodes.empty() ? msettings::Settings{} : msettings::get(l.model);
        if (l.nodes.empty() || s.type != "ship") return sol::make_object(ts, sol::lua_nil);
        sol::table out = sol::state_view(ts).create_table();
        out["model"] = l.model;
        if (!s.light) return out;  // (OutputsLight no)
        for (size_t i = 0; i < l.nodes.size(); i++) {
            const wm::SkinNode& n = l.nodes[i];
            const bool flat = n.dir[0] != 0.f || n.dir[1] != 0.f || n.dir[2] != 0.f;  // (any other shape: forward)
            out[i + 1] = sol::state_view(ts).create_table_with("name", n.name, "x", n.pos[0], "y", n.pos[1], "z", n.pos[2], "nx",
                                                               n.dir[0], "ny", n.dir[1], "nz", flat ? n.dir[2] : 1.f);
        }
        return out;
    };
}
}  // namespace rt::lua::skins
