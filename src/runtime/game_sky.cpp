// The game's own skies in any level (game_sky.h).
#include "game_sky.h"
#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "mod_list.h"
#include "runtime.h"
#include "sky.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cctype>
#include <string>
#include <vector>

namespace rt::gamesky {
namespace {

struct Def {
    const char* id;
    const char* label;
    int level, part;  // the level and part whose sky it is (the part as 0x7FDE8230 counts it: 0 = the first)
};
// The ids the exported skyboxes had (level.json files name them)
constexpr Def kSkies[] = {
    {"tatooine_1", "Tatooine, part 1", 0, 0},      {"tatooine_2", "Tatooine, part 2", 0, 1},
    {"tatooine_night", "Tatooine, night", 0, 2},   {"tatooine_4", "Tatooine, part 4", 0, 3},
    {"death_star", "Death Star Attack", 1, 0},     {"ison_1", "Ison Corridor, part 1", 2, 0},
    {"ison_2", "Ison Corridor, part 2", 2, 1},     {"hoth", "Hoth", 3, 0},
    {"maw_1", "The Maw, part 1", 4, 0},            {"maw_2", "The Maw, part 2", 4, 1},
    {"razor", "Razor Rendezvous", 5, 0},           {"kothlis", "Kothlis", 6, 0},
    {"academy_night", "Imperial Academy, night", 7, 0}, {"academy_day", "Imperial Academy, day", 7, 1},
    {"bespin", "Bespin", 8, 0},                    {"endor_1", "Endor, part 1", 9, 0},
    {"endor_2", "Endor, part 2", 9, 1},            {"stars_11", "Death Star Escape", 11, 0},
    {"asteroids", "Asteroid Chase", 12, 0},        {"yavin", "Yavin", 17, 0},
};
constexpr int kCount = int(sizeof(kSkies) / sizeof(kSkies[0]));
constexpr gaddr::GameAddr kSkyVtable{0x7FDCDF70};  // OBJsky
// two words of the game's sky state SkyCreate sets: r13-0x5018 (= 15) and r13-0x4D88 (the new sky's id)
constexpr gaddr::GameAddr kSkyState{0x80095D88}, kSkyId{0x80096018};

u32 s_obj = 0, s_handle = 0;  // our sky object (and its handle +0x14, so a reused slot isn't taken for it)
int s_objSky = -1;            // which of kSkies it is
int s_ticket = -1, s_ticketSky = -1;
std::vector<std::string> s_models;  // the donor pack's models (kept once the sky is made)
// One sky's pack at a time: the next sky's may have the same model names (Ison's two parts: sky02, sky02_nb), and the
// game skips a name already registered. Dropped a while after its object was removed (deleted objects go a little
// later), before another sky's pack is asked for; the same sky again uses it as it is.
int s_packSky = -1;
std::chrono::steady_clock::time_point s_removedAt;
constexpr double kDropAfter = 1.0;  // seconds
bool s_failed[kCount] = {};         // (this level: logged once, not tried again)

// The level and part set to a sky's own for a call, then put back
struct AsLevel {
    u32 level, part;
    explicit AsLevel(const Def& d) : level(rd32(gaddr::kCurrentLevel)), part(rd32(gaddr::kCurrentPart)) {
        wr32(gaddr::kCurrentLevel, u32(d.level)), wr32(gaddr::kCurrentPart, u32(d.part));
    }
    ~AsLevel() { wr32(gaddr::kCurrentLevel, level), wr32(gaddr::kCurrentPart, part); }
};

bool alive() { return s_obj && pk32(s_obj + 0x80) == u32(kSkyVtable) && pk32(s_obj + 0x14) == s_handle; }
bool levelsOwn(int i) {
    return rd32(gaddr::kCurrentLevel) == u32(kSkies[i].level) && rd32(gaddr::kCurrentPart) == u32(kSkies[i].part);
}
int indexOf(const std::string& name) {
    for (int i = 0; i < kCount; i++)
        if (name == kSkies[i].id) return i;
    return -1;
}
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}
// the sky's models: every model folder of its level's shared resource (part 00) and of its part whose name has "sky"
// (not the skyhopper craft)
std::vector<std::string> modelsOf(const Def& d) {
    std::vector<std::string> v;
    for (const assets::ModelRef& m : assets::levelModels(d.level)) {
        const std::string n = lower(m.name);
        if (m.part != 0 && m.part != d.part + 1) continue;
        if (n.find("sky") == std::string::npos || n.find("skyhopper") != std::string::npos) continue;
        if (std::none_of(v.begin(), v.end(), [&](const std::string& x) { return lower(x) == n; })) v.push_back(m.name);
    }
    return v;
}

// its draw, in place of the level's own sky (false: the level's own sky this time)
bool draw(Ctx& c, int i, u32 pass) {
    if (levelsOwn(i) || !alive() || s_objSky != i) return false;
    AsLevel as(kSkies[i]);
    control::guestCall(c, [&](Ctx& t) { t.r[3] = s_obj, t.r[4] = pass; }, gfn::SkyDraw_orig);
    return true;
}

}  // namespace

void registerAll() {
    for (int i = 0; i < kCount; i++)
        sky::add(kSkies[i].id, kSkies[i].label, [i](Ctx& c, u32, u32 pass) { return draw(c, i, pass); },
                 "the game's (level " + std::to_string(kSkies[i].level) + ")");
}

bool owns(u32 obj) { return obj && obj == s_obj && alive(); }

void levelUnloading(Ctx& c) {
    if (!alive() || s_objSky < 0) return;
    logf("sky", "the %s sky's object %08X removed (the level unloads)", kSkies[s_objSky].id, s_obj);
    {
        AsLevel as(kSkies[s_objSky]);
        control::guestCall(c, gfn::ObjectRemove, s_obj);
    }
    s_obj = s_handle = 0, s_objSky = -1;
}

void levelUnloaded() {
    s_obj = s_handle = 0, s_objSky = -1, s_ticket = s_ticketSky = -1, s_packSky = -1;  // (the packs go with the level)
    s_models.clear();
    std::fill(std::begin(s_failed), std::end(s_failed), false);
}

void frame(Ctx& c) {
    if (s_obj && !alive()) s_obj = s_handle = 0, s_objSky = -1;
    int want = indexOf(sky::shown());
    if (want < 0) want = indexOf(sky::selected());  // (one not added yet shows the level's own: never ours)
    if (want >= 0 && (levelsOwn(want) || s_failed[want])) want = -1;
    if (s_obj && s_objSky != want) {
        logf("sky", "the %s sky's object %08X removed", kSkies[s_objSky].id, s_obj);
        {
            AsLevel as(kSkies[s_objSky]);  // (OBJsky::Remove frees its layers by the level and part too)
            control::guestCall(c, gfn::ObjectRemove, s_obj);
        }
        s_obj = s_handle = 0, s_objSky = -1, s_removedAt = std::chrono::steady_clock::now();
    }
    if (!s_obj && s_packSky >= 0 && s_packSky != want) {
        if (s_ticketSky == s_packSky && assets::ticket(s_ticket) == assets::Ticket::Pending) return;  // (dropped once in)
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - s_removedAt).count() < kDropAfter) return;
        assets::unloadModels(c, s_models);
        if (s_ticketSky == s_packSky) s_ticket = s_ticketSky = -1;
        s_packSky = -1;
    }
    if (want < 0 || s_obj) return;
    const Def& d = kSkies[want];
    if (!assets::indexReady()) return assets::startIndex();
    if (s_ticketSky != want) {
        s_models = modelsOf(d);
        if (s_models.empty()) {
            logf("sky", "%s: the disc index has no sky models of level %d", d.id, d.level);
            s_failed[want] = true;
            return;
        }
        // and the sprites OBJsky::Init finds by name (ResourceFind?: SkySurfaceCreate 7FD8C9B0's sun, cloud billboards
        // and Bespin's fog layers, 7FCED2FC's moon on the Razor), loose in the level's extra folder: without them it
        // read 0 + 4 (2026-12-14). Every sky sprite of the disc's extra folders (the rest there: ground people, water)
        std::vector<assets::PartFile> sprites;
        for (const int part : {0, d.part + 1})
            for (const char* nm : {"sun", "cloud0", "cloud1", "fogTop", "fogTopCity", "fogFloor", "moon02"})
                sprites.push_back({d.level, part, std::string("extra/") + nm});
        s_ticket = assets::requestModels(s_models, d.level, sprites, d.part + 1), s_ticketSky = s_packSky = want;  // (its part's copies)
        return;
    }
    std::string why;
    switch (assets::ticket(s_ticket, &why)) {
    case assets::Ticket::Pending: return;
    case assets::Ticket::Ready: break;
    default:
        logf("sky", "%s: its models could not be loaded (%s)", d.id, why.c_str());
        s_failed[want] = true;
        return;
    }
    // SkyCreate also sets two words of the game's sky state (kSkyState, kSkyId): put back, the level's own sky keeps them
    const u32 state = kSkyState, skyId = kSkyId, keptState = rd32(state), keptId = rd32(skyId);
    u32 obj = 0;
    {
        AsLevel as(d);
        obj = control::guestCall(c, gfn::SkyCreate, 0);
    }
    wr32(state, keptState), wr32(skyId, keptId);
    if (!obj) {
        logf("sky", "%s: SkyCreate made nothing (its dome sky%02d isn't registered)", d.id, d.level);
        s_failed[want] = true;
        return;
    }
    assets::keepModels(s_models);
    s_obj = obj, s_handle = pk32(obj + 0x14), s_objSky = want, s_packSky = want;
    logf("sky", "%s: level %d part %d's sky made (object %08X, %zu models from the disc)", d.id, d.level, d.part, obj, s_models.size());
}

std::string preview(const std::string& name) {
    if (indexOf(name) < 0) return "";
    std::error_code ec;
    for (const std::filesystem::path& root : modlist::coreRoots()) {
        const std::filesystem::path f = root / "skyboxes" / std::filesystem::path(std::u8string(name.begin(), name.end())).concat(u8".png");
        if (std::filesystem::is_regular_file(f, ec)) {
            const std::u8string u = f.u8string();
            return std::string(u.begin(), u.end());
        }
    }
    return "";
}

bool fogColour(const std::string& name, u8& r, u8& g, u8& b) {
    const int i = indexOf(name);
    if (i < 0) return false;
    const u32 rec = gaddr::kRenderTable + u32(kSkies[i].level) * 128u + 0x10u + u32(kSkies[i].part) * 16u;
    r = u8(rd8(rec + 4)), g = u8(rd8(rec + 5)), b = u8(rd8(rec + 6));
    return true;
}

}  // namespace rt::gamesky

// OBJsky::Update 0x7FCEBF18 (sky r3): ours runs as in its own level (its mission and part's branches)
namespace rt {
void hle_SkyUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    if (!gamesky::owns(obj)) return gfn::SkyUpdate_orig(c);
    gamesky::AsLevel as(gamesky::kSkies[gamesky::s_objSky]);
    gfn::SkyUpdate_orig(c);
}
}  // namespace rt
