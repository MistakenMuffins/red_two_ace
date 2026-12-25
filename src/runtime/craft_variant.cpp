// Craft variants: see craft_variant.h.
#include "craft_variant.h"

#include "craft_swap.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "lua_core.h"
#include "objects.h"
#include "rl_import.h"
#include "runtime.h"
#include "weapon_models.h"

#include <algorithm>
#include <cctype>

namespace rt::variants {
namespace {

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}

constexpr int kSnowspeeder = 4, kTieFighter = 8;  // craftswap indices

// on the player TIE fighter, whose cockpit they keep: the TIE interceptor (the disc's AI model, level packs' tieInter,
// the same size as the player TIE fighter's) and Rebel Strike's player TIE Bomber (RS's PLAYERcockpitTieBomber::Init
// 7F469440 sets the HUD up exactly as the TIE fighter's). On the snowspeeder: the V-wing (John's model, objects\models\vwing.glb)
std::vector<Variant> builtins() {
    Variant i;
    i.id = "tie_interceptor", i.name = "TIE INTERCEPTOR", i.model = "rl:tieinter@full", i.base = kTieFighter, i.builtin = true;
    i.stats = "playercraft_tie_interceptor";
    Variant b;
    b.id = "tie_bomber", b.name = "TIE BOMBER", b.base = kTieFighter, b.builtin = true;
    b.model = "rs:TieBomber_ply", b.fallback = "rl:tiebomber@full";
    b.stats = "playercraft_tie_bomber";
    Variant v;
    v.id = "vwing", v.name = "V-WING", v.model = "vwing", v.base = kSnowspeeder, v.builtin = true;
    v.stats = "playercraft_vwing";
    return {i, b, v};
}
std::vector<Variant> s_list = builtins();

int s_active = -1, s_armed = -1;
std::string s_level;    // the running custom level's variant id (setLevel)
u32 s_skinned = 0;      // the craft object the skin was last put on
bool s_failed = false;  // (the active variant's model can't be had: logged once)

u32 craftNow() { return craftswap::currentIndex() >= 0 ? pk32(gaddr::kPlayer) : 0; }

// the built-ins' stats files: objects\playercraft_<id>.json, written once from the TIE fighter's values (objects.h
// addCraftFile). The interceptor: the A-wing's speeds and handling, its lasers from the Ship Editor's four "gun" nodes of the
// TIE interceptor (class 0x25: gun_1 / gun_1_mirror with the TIE's left gun, gun_2 / gun_2_mirror with its right one: gun:2 / gun:3,
// its two guns sit below the craft's middle), the
// TIE's own two silent. The bomber: Rebel Strike's numbers (research\tie-bomber\TIE-BOMBER.md 2.1 - 2.6; RS speeds
// are 7.3125 x factor x 0.9), hold-to-lock homing missiles on A (weapons\missile_tie_bomber) and bombs on B
// (weapons\bomb_tie_bomber).
void registerFiles() {
    static bool done = false;
    if (done) return;
    done = true;
    using json = nlohmann::json;
    const json silent = json::array({{{"Point", "gun:0"}, {"Weapon", "none"}}, {{"Point", "gun:1"}, {"Weapon", "none"}},
                                     {{"Point", "gun:2"}, {"Weapon", "none"}}, {{"Point", "gun:3"}, {"Weapon", "none"}}});
    json hp = silent;
    hp.push_back({{"Point", "nodes:gun_1"}, {"With", "gun:2"}});
    hp.push_back({{"Point", "nodes:gun_1_mirror"}, {"With", "gun:2"}});
    hp.push_back({{"Point", "nodes:gun_2"}, {"With", "gun:3"}});
    hp.push_back({{"Point", "nodes:gun_2_mirror"}, {"With", "gun:3"}});
    objects::addCraftFile("playercraft_tie_interceptor", kTieFighter, 2, {{"Nodes", "0x25"}, {"Hardpoints", hp}});
    const json about = "Rebel Strike's player TIE Bomber (OBJtieBomberPlayer) on the TIE fighter: RS's stats "
                       "(PLAYERconfigEntryTieBomber::Init), no lasers, hold-to-lock missiles on A, bombs on B, RS's cameras. "
                       "A field left out is playercraft_tie_fighter's.";
    objects::addCraftFile(
        "playercraft_tie_bomber", kTieFighter, -1,
        {{"MinSpeed", 78.975},  // (12 x 7.3125 x 0.9: the TIE fighter's)
         {"MaxSpeed", 197.44},  // (20 x 7.3125 x 1.5 x 0.9; the TIE fighter 157.95)
         {"SpeedLimitA", 138.21},
         {"Health", 180},  // (150 x 1.2; the TIE fighter 84)
         {"TurnRate", 40},
         {"PitchRate", 30},
         {"RollRate", 30},
         {"BankLimit", 60},
         {"BankLimitLow", -60},
         {"WeaponPrimary", "missile_tie_bomber"},
         {"WeaponSecondary", "bomb_tie_bomber"},
         // RS camMan 7F468650 (chase: eye y 5.16, value 312) and 7F46885C (cockpit: eye z -6.3, value 340); the TIE's
         // chase eye (0, 5.2, -20) value 216, cockpit (0, 2.6, -2.3) 270
         {"CameraChase", {{"Eye", {0.0, 5.16, -20.0}}, {"Look", {0.0, 4.0, 30.0}}, {"Value", 312}}},
         {"CameraCockpit", {{"Eye", {0.0, 2.6, -6.3}}, {"Value", 340}}},
         // (named here so the objects folder's load makes it from a Rebel Strike disc: rs_import.h)
         {"VariantModel", "rs:TieBomber_ply"},
         {"_about", about}},
        {{"missile_tie_bomber",
          {{"Ammo", 20}, {"Speed", 500.0}, {"Damage", 50}, {"Volley", 1}, {"Count", 1}, {"LockOn", true}, {"MaxLocks", 4},
           {"VolleyPattern", 7}, {"AmmoRegen", 1}, {"LockOnRange", 2000.0}, {"LockTargets", "fighters"},
           {"LockSound", "rs:targeting_computer_lockon"}, {"LaunchSound", "rs:player_tiebomber_missile_ext"},
           {"LaunchSoundCockpit", "rs:player_tiebomber_missile_int"}, {"Pattern", "jinks"}, {"PatternSize", 1},
           {"PatternSpeed", 5}, {"FadeIn", 5}, {"FadeOut", 5}, {"Trail", false}, {"Model", "rs:SFXMissile"},
           {"TrailEffect", "rs_player_missile_smoke"}, {"TrailEvery", 0.04}, {"Effect", "rs_missile_hit"},
           {"_about", "Rebel Strike's TIE Bomber missiles (WPNplayerLockingRocket, params 7F794EB8: speed 500, 20, one back "
                      "every 1 s, 4 locks; Damage 50 is a guess from its 50 / 100 / 50 / 100). Hold A to lock, let go to fire; "
                      "a tap fires one seeking missile."}}},
         {"bomb_tie_bomber",
          {{"Fires", "bomb"}, {"Ammo", 12}, {"AmmoRegen", 4.5}, {"Damage", 100}, {"BlastRadius", 50}, {"Cooldown", 0.5},
           {"DropOffset", {0.0, -3.0, 0.0}}, {"LaunchSound", "rs:player_tiebomber_bomb_ext"},
           {"LaunchSoundCockpit", "rs:player_tiebomber_bomb_int"},
           {"_about", "Rebel Strike's TIE Bomber bombs (WPNPlayerBomb, params 7F794EE0: 12, one back every 4.5 s, damage 100, "
                      "radius 50) through the Y-wing's bomb weapon: the first B press opens the bomb view, each press drops "
                      "one. DropOffset: where they leave the craft (right, up, forward from its middle)."}}}});
    // The V-wing: the snowspeeder's hover, ceiling, speeds and handling; twice its boost (its top speed 175 x 3 = 525, the
    // speeder's 175 x 1.5 = 262); both barrels every shot until they overheat; Vader's homing cluster missiles on B
    // (ClusterMissileLaunch; no tow cable). The numbers of the lasers' heat are guesses.
    objects::addCraftFile(
        "playercraft_vwing", kSnowspeeder, -1,
        {{"BoostMultiplier", 3.0},
         {"BoostTrail", "#ff2020"},
         {"LaserMuzzles", "linked"},
         {"WeaponPrimary", "laser_vwing"},
         {"WeaponSecondary", "missile_vwing"}},
        {{"laser_vwing",
          {{"Base", "laser"}, {"ROF", 15.0}, {"ROFHeld", 15.0}, {"Damage", 10}, {"DamageUpgraded", 15}, {"LaserSpeed", 900.0},
           {"LaserWidth", 0.25}, {"LaserLength", 40.0}, {"HeatTime", 2.5}, {"CoolTime", 2.0}}},
         {"missile_vwing", {{"Fires", "cluster"}, {"Ammo", 20}, {"Damage", 25}, {"Cooldown", 1.0}}}});
}

// the model to put on: the variant's, else its fallback ("" none yet / none at all)
std::string modelFor(const Variant& v, bool& pending) {
    pending = false;
    for (const std::string* m : {&v.model, &v.fallback}) {
        if (m->empty()) continue;
        if (rlimport::isRl(*m)) {
            std::string why;
            const rlimport::State st = rlimport::request(*m, &why);
            if (st == rlimport::State::Pending) {
                pending = true;
                return "";
            }
            if (st == rlimport::State::Failed) continue;
        }
        if (wmodels::exists(*m)) return *m;
    }
    return "";
}

}  // namespace

int find(const std::string& id) {
    const std::string n = lower(id);
    for (size_t i = 0; i < s_list.size(); i++)
        if (s_list[i].id == n) return int(i);
    return -1;
}
const Variant* get(int v) { return v >= 0 && v < int(s_list.size()) ? &s_list[size_t(v)] : nullptr; }
const std::vector<Variant>& all() {
    registerFiles();
    return s_list;
}

std::string add(const Variant& in) {
    Variant v = in;
    v.id = lower(v.id);
    if (v.id.empty()) return "no id";
    if (craftswap::indexOf(v.id.c_str()) >= 0) return "\"" + v.id + "\" is one of the game's crafts";
    if (!craftswap::swappable(v.base)) return "the base craft can't be flown";
    if (v.model.empty()) return "no model";
    for (std::string* m : {&v.model, &v.fallback})
        if (rlimport::isRl(*m)) {
            std::string why;
            *m = rlimport::canonical(*m, &why);
            if (m->empty()) return why;
            rlimport::request(*m);  // (start making it now)
        }
    if (v.name.empty()) v.name = v.id;
    if (v.stats.empty()) v.stats = "playercraft_" + v.id;
    objects::addCraftFile(v.stats, v.base);  // (its file, from the mod's objects\ folder: what it leaves out is the base's)
    for (char& c : v.name) c = char(std::toupper(u8(c)));
    v.builtin = false;
    const int at = find(v.id);
    if (at >= 0 && s_list[size_t(at)].builtin) return "\"" + v.id + "\" is a built-in variant";
    if (at >= 0) {
        s_list[size_t(at)] = v;
        if (s_active == at) s_skinned = 0;  // (the new look at once)
    } else {
        s_list.push_back(v);
    }
    return "";
}

void dropAdded() {
    const Variant* a = get(s_active);
    const Variant* r = get(s_armed);
    if (r && !r->builtin) arm(-1);
    if (a && !a->builtin) select(-1);
    std::erase_if(s_list, [](const Variant& v) { return !v.builtin; });  // (the built-ins are first: their numbers stay)
}

int active() { return s_active; }
int armed() { return s_armed; }
// An armed variant's values go on its base craft's config at once when that craft is not flown now (a swap from
// another craft): the new craft object is then made with them (its health, its cameras' setup)
void arm(int v) {
    const int was = s_armed;
    s_armed = get(v) ? v : -1;
    if (was == s_armed) return;
    const Variant* a = get(s_armed);
    const Variant* old = get(was);
    if (old && was != s_active && craftswap::currentIndex() != old->base) objects::setCraftFile(old->base, "");
    if (a && craftswap::currentIndex() != a->base) objects::setCraftFile(a->base, a->stats);
}

void select(int v) {
    if (!get(v)) v = -1;
    if (v == s_active) return;
    if (s_active >= 0 && v < 0 && s_skinned) wmodels::detachPlayer();
    if (const Variant* old = get(s_active)) objects::setCraftFile(old->base, "");  // (the base craft's own values again)
    if (v >= 0) objects::setCraftFile(s_list[size_t(v)].base, s_list[size_t(v)].stats);
    s_active = v, s_skinned = 0, s_failed = false;
    if (v >= 0) {
        s_armed = -1;
        lua::log("craft variant: %s (on the %s)", s_list[size_t(v)].id.c_str(), craftswap::displayName(s_list[size_t(v)].base));
    }
}

void frame() {
    const int index = craftswap::currentIndex();
    if (s_armed >= 0 && index == s_list[size_t(s_armed)].base && !craftswap::busy()) select(s_armed);
    if (s_active < 0) return;
    const Variant& v = s_list[size_t(s_active)];
    if (index != v.base) {  // (another craft now, or out of the mission)
        if (!craftswap::busy()) select(-1);
        return;
    }
    const u32 craft = craftNow();
    if (!craft || (craft == s_skinned && wmodels::playerSkinned(craft))) return;
    bool pending = false;
    const std::string model = modelFor(v, pending);
    if (pending) return;
    if (model.empty()) {
        if (!s_failed) lua::log("craft variant %s: no model (%s, %s): the %s's own look", v.id.c_str(), v.model.c_str(),
                                v.fallback.empty() ? "no fallback" : v.fallback.c_str(), craftswap::displayName(v.base));
        s_failed = true;
        return;
    }
    objects::ModelRef m;
    m.name = model, m.scale = v.scale;
    for (int k = 0; k < 3; k++) m.rot[k] = v.rot[k], m.offset[k] = v.off[k];
    if (wmodels::attachPlayer(craft, m)) s_skinned = craft;
}

void setLevel(const std::string& id) { s_level = lower(id); }
const std::string& level() { return s_level; }
void levelStart() {
    const int v = find(s_level);
    if (v >= 0) arm(v);
    else {
        arm(-1);
        select(-1);
    }
}

std::string nameFor(int craftIndex, bool armedToo) {
    if (const Variant* a = get(s_active); a && a->base == craftIndex) return a->id;
    if (const Variant* a = get(s_armed); armedToo && a && a->base == craftIndex) return a->id;
    return craftIndex >= 0 ? craftswap::luaName(craftIndex) : "";
}

}  // namespace rt::variants

namespace rt {
namespace {
// a player craft's camera view from its file (objects.h craftCamera: CameraChase / CameraCockpit) over the game's
// (view def: +0x04 eye, +0x10 look, +0x1C the view value, all floats)
void cameraView(u32 craft, u32 def, int view) {
    if (!guestPtr(craft) || !guestPtr(def)) return;
    objects::CameraView cv;
    if (!objects::craftCamera(int(rd32(craft + 0x368)), view, cv)) return;
    for (u32 k = 0; k < 3; k++) {
        if (cv.eye) wrf(def + 0x04 + 4 * k, cv.eyeAt[k]);
        if (cv.look) wrf(def + 0x10 + 4 * k, cv.lookAt[k]);
    }
    if (cv.value) wrf(def + 0x1C, cv.valueIs);
}
}  // namespace

// PLAYERcamManTie::SetupCockpitView? / SetupChaseView? (craft r3, view def r4): the TIE's views (cockpit eye (0, 2.6,
// -2.3) 270; chase eye (0, 5.2, -20), look (0, 4, 30) 216), then the craft file's CameraCockpit / CameraChase on top
void hle_TieCamCockpitSetup(Ctx& c) {
    const u32 craft = c.r[3], def = c.r[4];
    ORIG(TieCamCockpitSetup)(c);
    cameraView(craft, def, 1);
}
void hle_TieCamChaseSetup(Ctx& c) {
    const u32 craft = c.r[3], def = c.r[4];
    ORIG(TieCamChaseSetup)(c);
    cameraView(craft, def, 0);
}
}  // namespace rt
