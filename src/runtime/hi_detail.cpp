// Hi-detail ships in cutscenes: see hi_detail.h.
#include "hi_detail.h"

#include "camera_rig.h"
#include "control.h"
#include "craft_swap.h"
#include "custom_level.h"
#include "cutscene.h"
#include "ext.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "lua_core.h"
#include "runtime.h"
#include "wingmen_ext.h"
#include "world_spawn.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::hidetail {
namespace {

constexpr const char* kPrefix = "r2hd_";  // our copies of the hangar packs (never the game's own names)
// the crafts with a hangar model in Rogue2/data.dat (plCraft/<craft>_ha; data.dir 2026-12-16)
const char* const kCrafts[] = {"xwing", "ywing", "awing", "bwing", "tie", "vader", "falcon", "slave", "snowspeeder", "shuttle", "nsf"};

enum class Mode { Off, Scenes, Always };
Mode s_mode = Mode::Scenes;
const char* modeName() { return s_mode == Mode::Always ? "always" : s_mode == Mode::Off ? "off" : "scenes"; }
// CREW (cutscene.set_hi_detail_crew): your craft and your wingmen draw their hangar models all the time, in live play
// and any level, whatever the mode; the other ships keep the mode's rules. Only the crew's crafts are loaded for it.
bool s_crew = false;
bool s_crewWingmen = true;            // the wingmen too (else your craft only)
std::set<u32> s_crewHandles;          // this frame: the model handles (object +0xC8) of you and your wingmen
std::set<std::string> s_crewCrafts;   // ... and their crafts
bool s_crewLogged = false;            // the first crew swap of this level was logged

struct Fit {
    double scale = 1, off[3] = {0, 0, 0};
    bool identity() const { return scale == 1 && off[0] == 0 && off[1] == 0 && off[2] == 0; }
};
struct Hangar {
    int ticket = 0;      // level_assets data pack being built
    std::string model;   // our registered model ("r2hd_XWing_hangar"), "" until built
    std::string error;   // why not (logged once; asked again at the next level)
    bool logged = false; // its first swapped draw was logged
    Fit fit;
};
std::map<std::string, Hangar> s_hangars;  // by craft
// An instance keeps per-draw state of its own (world bound sphere cache +0x1B8 / +0x211, view depth +0x214, shadow
// +0x204 / +0x208), so every ship gets its own hangar instance: one shared instance (the first build) culled every
// ship by one ship's sphere (all vanished) and then crashed in ShadowRender 7FD3C8F8 on a null shadow (+0x204).
struct Note {
    std::string craft;  // "" not one of ours
    u64 serial = 0;     // when it was noted (s_serial)
    u32 hangar = 0;     // this ship's own hangar instance (0: none yet)
    u32 pilot[2] = {0, 0};  // its pilots' own instances, one per seat (0: none yet / no seat)
};
constexpr size_t kMaxInstances = 128;         // ours at once (the game's table holds 768 in all)
std::unordered_map<u32, Note> s_handles;      // game instance handle -> its craft
std::unordered_map<u32, bool> s_lastSwap;     // handle -> its last ModelDraw drew the hangar model
std::map<std::string, std::string> s_luaMap;  // Lua: model name (lower case) -> craft ("" = never)
std::set<std::string> s_seen;                 // crafts made in this level
std::set<std::string> s_namesLogged;
std::unordered_map<u32, float> s_wings;   // model instance handle -> its ship's wings (0 folded .. 1 open), noteWings
std::string s_levelKey;
u64 s_serial = 0;         // notes so far
u64 s_mark = 0;           // s_serial at the last frame in the level s_levelKey
size_t s_instances = 0;   // hangar and pilot instances we hold now
bool s_active = false;    // a cutscene plays this frame (a second view is asked per draw)
bool s_inMission = false; // this frame is in a mission (no swaps in menus or loads)

std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
bool has(const std::string& s, const char* k) { return s.find(k) != std::string::npos; }
bool knownCraft(const std::string& c) {
    return std::any_of(std::begin(kCrafts), std::end(kCrafts), [&](const char* k) { return c == k; });
}

// a model name -> the craft whose hangar model stands in for it ("" none). Guesses from the name; unknown names are
// logged once (tag hidetail) so a wrong guess can be fixed with cutscene.set_hi_detail_map.
std::string craftOf(const std::string& name) {
    const std::string n = lower(name);
    if (auto it = s_luaMap.find(n); it != s_luaMap.end()) return it->second;
    if (n.rfind(kPrefix, 0) == 0) return "";
    // never: cockpits, hangar copies, wrecks and other bits. The pieces a destroyed fighter throws off are named after it
    // ("tie_aiBrknWing01", "xwingBackLeft"): taken for the ship, each piece flew off as a whole TIE (2026-12-22, John)
    for (const char* k : {"brkn", "backleft", "backright", "frontleft", "frontright", "hangar", "ckp", "cockpit", "wreck", "dead", "debris", "pilot", "_ha", "select", "wire", "frontend"})
        if (has(n, k)) return "";
    if (has(n, "xwing")) return "xwing";
    if (has(n, "ywing")) return "ywing";
    if (has(n, "awing")) return "awing";
    if (has(n, "bwing")) return "bwing";
    if (has(n, "falcon") && !has(n, "gun")) return "falcon";
    if (has(n, "slave")) return "slave";
    if (has(n, "snowspeeder") || has(n, "speeder")) return "snowspeeder";
    if (has(n, "nsf") || has(n, "naboo")) return "nsf";
    if (has(n, "vader") || has(n, "tieadv") || has(n, "tie_adv")) return "vader";
    if (n.rfind("tie", 0) == 0) {
        for (const char* k : {"int", "bomb", "bmb", "hunt", "adv", "def", "boat", "box"})
            if (has(n, k)) return "";
        return "tie";
    }
    if (has(n, "lambda") || (has(n, "shuttle") && !has(n, "platform"))) return "shuttle";
    return "";
}

// a model instance handle still names a live instance: its slot's serial and pointer (ModelInstDraw's own lookup:
// index = handle & 0xFFF, serial = handle >> 12, tables [0x7FDE9AD0 +0x3428] serials / [+0x3424] pointers). ModelFree
// leaves both as they were, so a freed one reads live until its slot is used again.
constexpr gaddr::GameAddr kModelInsts{0x7FDE9AD0u};
bool instanceLive(u32 h) {
    if (!h) return false;
    const u32 serials = pk32(kModelInsts + 0x3428), ptrs = pk32(kModelInsts + 0x3424);
    if (!guestPtr(serials) || !guestPtr(ptrs)) return false;
    const u32 idx = (h & 0xFFFu) * 4;
    return pk32(serials + idx) == (h >> 12) && pk32(ptrs + idx) != 0;
}
void freeInstance(Ctx& c, u32& h) {
    if (!h) return;
    if (instanceLive(h)) control::guestCall(c, gfn::ModelFree, h);
    h = 0;
    if (s_instances) s_instances--;
}
void freeHangar(Ctx& c, Note& n) {
    for (u32& p : n.pilot) freeInstance(c, p);
    freeInstance(c, n.hangar);
}
// ModelCreate(name, 0) for one of our registered models -> its instance handle (0 none)
u32 createInstance(Ctx& c, const std::string& model) {
    const u32 name = control::guestScratch(c);  // (0x40 bytes: a model name is at most 31 characters)
    for (u32 i = 0; i < 32; i++) wr8(name + i, i < 31 && i < model.size() ? u8(model[i]) : 0);
    return control::guestCall(c, gfn::ModelCreate, name, 0);
}

// THE PILOT (research: API\research\cutscene-pilot\CUTSCENE-PILOT.md). The flight models have their pilot built in;
// the hangar models are empty. The game's own scenes seat a separate pilot model in them: SceneLoadCraftModels
// 7FD54AB0 loads plCraft/pilot_ha (model PilotPlayer) whenever it loaded a craft's _ha, and
// OBJcutsceneCraft::SetAltModel 7FD68398 makes one PilotPlayer instance per seat, posed once (ModelPoseUpdateHandle, no
// animation: its rest pose sits), on a node of the hangar model from the table at 0x80060B14 (per craft slot, per
// seat: the node, and the node when the model's name has "calamari" in it). CutsceneCraftDrawPilots 7FD68114 draws
// each after the ship: ModelNodeWorldMatrix 7FC11678 (out, hangar instance, the ship's world matrix, node),
// ModelBoundDirty, ModelDraw with the ship's pass arguments. We do the same after a ship's hangar draw, for the ships
// the shown scene names (cutscene::scenePilots: the graph's PILOT IN COCKPIT), every seated ship
// (cutscene.set_hi_detail_pilots) and the crew. The TIE, Vader, Slave I, Naboo fighter and shuttle have no seat.
constexpr const char* kPilotPack = "plCraft/pilot_ha";
struct Seats {
    const char* craft;
    int node[2][2];  // [seat][0: the hangar model, 1: a "calamari" hangar model] (-1: no pilot)
};
// read from main.dol (craft slots of the hangar pack table 0x8005DCF8 +0xD4: 0 xwing 1 ywing 2 awing 3 bwing
// 4 snowspeeder 5 falcon)
constexpr Seats kSeats[] = {
    {"xwing", {{57, 46}, {-1, -1}}}, {"ywing", {{21, 21}, {-1, -1}}},       {"awing", {{48, 36}, {-1, -1}}},
    {"bwing", {{36, 30}, {-1, -1}}}, {"snowspeeder", {{42, -1}, {43, -1}}}, {"falcon", {{56, -1}, {-1, -1}}},
};
// the seat's node in this hangar model (-1: none)
int seatNode(const std::string& craft, const std::string& model, int seat) {
    for (const Seats& k : kSeats)
        if (craft == k.craft) return k.node[seat][has(lower(model), "calamari") ? 1 : 0];
    return -1;
}
bool hasSeat(const std::string& craft) { return seatNode(craft, "", 0) >= 0 || seatNode(craft, "calamari", 0) >= 0; }
Hangar s_pilotPack;                  // its pack (model: our "r2hd_PilotPlayer")
bool s_allPilots = false;            // cutscene.set_hi_detail_pilots(true): every seated hangar ship
std::set<u32> s_pilotHandles;        // this frame: the flight instances of the shown scene's PILOT ships
int s_hangarDraws = 0, s_pilotDraws = 0;  // drawn this frame (hangar models not culled, pilots)
int s_hangarDrawsLast = 0, s_pilotDrawsLast = 0;  // ... and the last whole frame (get_hi_detail_info)

// you and your wingmen this frame: their objects' model handles (+0xC8) and crafts. The player's craft is [kPlayer];
// the wingmen are the game's two slots and the extras (wingext::all: object handles -> HandleToObject)
void findCrew(Ctx& c) {
    s_crewHandles.clear();
    s_crewCrafts.clear();
    if (!s_crew) return;
    const auto add = [](u32 obj) {
        if (!guestPtr(obj)) return;
        const u32 h = pk32(obj + 0xC8);
        const auto it = s_handles.find(h);
        if (!h || it == s_handles.end() || it->second.craft.empty()) return;  // (not a craft with a hangar model)
        s_crewHandles.insert(h);
        s_crewCrafts.insert(it->second.craft);
    };
    // your craft's model is "plCraft" whatever you fly: its craft comes from the craft you fly (craftswap), and it is
    // noted again when a level change dropped it (it is made before the level's key changes)
    const u32 me = pk32(gaddr::kPlayer), mh = guestPtr(me) ? pk32(me + 0xC8) : 0;
    if (mh && instanceLive(mh)) {
        const char* lua = craftswap::luaName(craftswap::currentIndex());
        std::string k = lua ? lua : "";
        if (k == "speeder") k = "snowspeeder";
        if (k == "slave1") k = "slave";
        Note& n = s_handles[mh];
        if (!n.serial) n.serial = ++s_serial;
        if (knownCraft(k) && n.craft != k) {
            freeHangar(c, n);  // (a craft swap: the old craft's hangar instance goes)
            n.craft = k;
            s_seen.insert(k);
        }
    }
    add(me);
    if (s_crewWingmen)
        for (const u32 wh : wingext::all()) add(control::guestCall(c, gfn::HandleToObject, wh));
    static std::string s_said;  // (who the crew is: logged when it changes)
    const auto pn = s_handles.find(mh);
    char b[160];
    std::snprintf(b, sizeof b, "crew: your craft %08X model %08X (%s), %zu wingmen, %zu crew ship(s)", me, mh,
                  pn == s_handles.end() ? "not noted" : pn->second.craft.empty() ? "no hangar model" : pn->second.craft.c_str(),
                  wingext::all().size(), s_crewHandles.size());
    if (s_said != b) s_said = b, logf("hidetail", "%s", b);
}
bool crewSwap(u32 handle) { return s_crew && s_inMission && s_crewHandles.count(handle) != 0; }

// A crew ship's wings (live play: nothing notes them, as the puppets and placed ships do through noteWings). The
// craft's moving parts are its model's animation, one time per channel, kept in the instance ([inst + 0xC + 0x14]
// + channel * 4); channel 1 is the S-foils / wings (SFoilsAnimate 7FC64BAC sets it 0 closed .. 1 open)
bool flightWingsOpen(u32 handle) {
    if (!instanceLive(handle)) return false;
    const u32 inst = pk32(pk32(kModelInsts + 0x3424) + (handle & 0xFFFu) * 4);
    const u32 times = guestPtr(inst) ? pk32(inst + 0xC + 0x14) : 0;
    if (!guestPtr(times)) return false;  // (its model has no animation bound)
    const float v = pkf(times + 4);
    return std::isfinite(v) && v > 0.001f && v < 1.01f;
}

// this ship's hangar model gets its pilot now: every seated ship, the crew (live play shows the cockpit), or the
// shown scene's PILOT ships
bool wantsPilot(u32 handle) {
    return s_allPilots || crewSwap(handle) || (s_pilotHandles.count(handle) && (s_active || ext::secondView()));
}

bool active() {
    return s_inMission && (s_mode == Mode::Always || (s_mode == Mode::Scenes && (s_active || ext::secondView())));
}

// the hangar instance to draw for this handle now (0: keep the game's)
u32 hangarFor(u32 handle) {
    const auto it = s_handles.find(handle);
    return it == s_handles.end() || it->second.craft.empty() ? 0 : it->second.hangar;
}
const Fit* fitFor(u32 handle) {
    const auto it = s_handles.find(handle);
    if (it == s_handles.end()) return nullptr;
    const auto h = s_hangars.find(it->second.craft);
    return h == s_hangars.end() || h->second.fit.identity() ? nullptr : &h->second.fit;
}

// a new level: the notes made while the old one ran go (those made while the new one loaded stay). Their hangar
// instances were freed by levelUnloading (or here, when the key changed without an unload)
void forgetLevel(Ctx& c) {
    s_seen.clear();
    s_wings.clear();
    s_lastSwap.clear();
    for (auto it = s_handles.begin(); it != s_handles.end();) {
        if (it->second.serial <= s_mark) {
            freeHangar(c, it->second);
            it = s_handles.erase(it);
        } else {
            if (!it->second.craft.empty()) s_seen.insert(it->second.craft);
            ++it;
        }
    }
    for (auto& [craft, h] : s_hangars) h.error.clear(), h.logged = false;  // (asked again in the new level)
    s_pilotPack.error.clear();
    s_crewLogged = false;
}

// the packs of the crafts this level has: asked for, then their model kept once built
void loadPacks(bool all) {
    for (const std::string& craft : s_seen) {
        if (!all && !s_crewCrafts.count(craft)) continue;  // (crew only: the crew's crafts)
        Hangar& h = s_hangars[craft];
        if (!h.error.empty() || (!h.model.empty() && assets::modelLoaded(h.model))) continue;
        h.model.clear();  // (went with a LevelUnload: asked for again)
        if (!h.ticket) {
            h.ticket = assets::requestDataPack("plCraft/" + craft + "_ha", kPrefix);
            logf("hidetail", "%s: loading plCraft/%s_ha", craft.c_str(), craft.c_str());
        }
        std::string why;
        const assets::Ticket k = assets::ticket(h.ticket, &why);
        if (k == assets::Ticket::Pending) continue;
        const auto models = assets::ticketModels(h.ticket);
        h.ticket = 0;
        if (k != assets::Ticket::Ready) h.error = why.empty() ? "the pack could not be made" : why;
        else if (models.empty()) h.error = "the pack holds no model";
        else if (!assets::modelLoaded(models[0])) h.error = models[0] + " is not registered after loading";
        if (!h.error.empty()) {
            logf("hidetail", "%s: %s", craft.c_str(), h.error.c_str());
            continue;
        }
        h.model = models[0];
        logf("hidetail", "%s: hangar model %s loaded", craft.c_str(), h.model.c_str());
    }
}

// the pilot pack, once a seated craft is in the level (SceneLoadCraftModels loads it with the first craft _ha)
void loadPilot() {
    Hangar& h = s_pilotPack;
    if (!h.error.empty() || (!h.model.empty() && assets::modelLoaded(h.model))) return;
    if (std::none_of(s_seen.begin(), s_seen.end(), hasSeat)) return;
    h.model.clear();
    if (!h.ticket) {
        h.ticket = assets::requestDataPack(kPilotPack, kPrefix);
        logf("hidetail", "loading %s", kPilotPack);
    }
    std::string why;
    const assets::Ticket k = assets::ticket(h.ticket, &why);
    if (k == assets::Ticket::Pending) return;
    const auto models = assets::ticketModels(h.ticket);
    h.ticket = 0;
    std::string model;
    for (const std::string& m : models)
        if (has(lower(m), "pilotplayer")) model = m;
    if (model.empty() && !models.empty()) model = models[0];
    if (k != assets::Ticket::Ready) h.error = why.empty() ? "the pack could not be made" : why;
    else if (model.empty()) h.error = "the pack holds no model";
    else if (!assets::modelLoaded(model)) h.error = model + " is not registered after loading";
    if (!h.error.empty()) {
        logf("hidetail", "pilot: %s", h.error.c_str());
        return;
    }
    h.model = model;
    logf("hidetail", "pilot model %s loaded (%zu model(s) in the pack)", h.model.c_str(), models.size());
}

// the ship's pilots: one instance per seat, posed once (OBJcutsceneCraft::SetAltModel's way)
void makePilots(Ctx& c, Note& n, const std::string& hangarModel) {
    if (s_pilotPack.model.empty() || !assets::modelLoaded(s_pilotPack.model)) return;
    for (int seat = 0; seat < 2; seat++) {
        if (n.pilot[seat] || seatNode(n.craft, hangarModel, seat) < 0 || s_instances >= kMaxInstances) continue;
        n.pilot[seat] = createInstance(c, s_pilotPack.model);
        if (!n.pilot[seat]) continue;
        s_instances++;
        control::guestCall(c, gfn::ModelPoseUpdateHandle, n.pilot[seat]);
        logf("hidetail", "%s: pilot seat %d on node %d", n.craft.c_str(), seat, seatNode(n.craft, hangarModel, seat));
    }
}

// after the ship's hangar draw (the same mode, flags and alpha): each pilot on its seat node
void drawPilots(Ctx& c, const Swap& s) {
    const auto it = s_handles.find(s.ship);
    if (it == s_handles.end() || !guestPtr(s.mtx)) return;
    const Note& n = it->second;
    const auto hi = s_hangars.find(n.craft);
    if (hi == s_hangars.end()) return;
    for (int seat = 0; seat < 2; seat++) {
        const int node = seatNode(n.craft, hi->second.model, seat);
        if (!n.pilot[seat] || node < 0 || !instanceLive(n.pilot[seat])) continue;
        const u32 out = control::guestScratch(c);  // (the seat's world matrix, 48 bytes: kept between the calls)
        control::guestCall(c, gfn::ModelNodeWorldMatrix, out, n.hangar, s.mtx, u32(node));
        control::guestCall(c, gfn::ModelBoundDirty, n.pilot[seat]);
        const u32 drawn = control::guestCall(c, gfn::ModelDraw, n.pilot[seat], s.mode, out, s.flags6, s.alpha);
        s_pilotDraws++;
        static std::set<std::string> s_firstPilot;  // (the first draw of each craft's seat: where it went)
        if (s_firstPilot.insert(n.craft + char('0' + seat)).second)
            logf("hidetail", "%s: first pilot draw (seat %d), ModelDraw gave %08X; seat at %.2f %.2f %.2f, ship at %.2f %.2f %.2f",
                 n.craft.c_str(), seat, drawn, pkf(out + 0xC), pkf(out + 0x1C), pkf(out + 0x2C), pkf(s.mtx + 0xC), pkf(s.mtx + 0x1C),
                 pkf(s.mtx + 0x2C));
    }
}

}  // namespace

void noteModel(u32 handle, const std::string& name) {
    // (not our own hangar instances: frame makes them while it walks s_handles, so they must not be added to it)
    if (!handle || lower(name).rfind(kPrefix, 0) == 0) return;
    const std::string craft = craftOf(name);
    s_handles[handle] = Note{craft, ++s_serial, 0};  // (handle values never repeat: the serial part only grows)
    s_lastSwap.erase(handle);
    if (!craft.empty()) s_seen.insert(craft);
    if (s_namesLogged.size() < 400 && !name.empty() && s_namesLogged.insert(lower(name)).second)
        logf("hidetail", "model \"%s\": %s", name.c_str(), craft.empty() ? "no hangar model" : ("hangar model of " + craft).c_str());
}

void frame(Ctx& c) {
    s_active = cutscene::playing();
    s_hangarDrawsLast = s_hangarDraws, s_pilotDrawsLast = s_pilotDraws;
    s_hangarDraws = s_pilotDraws = 0;
    // a pack that went (LevelUnload, after levelUnloading freed our instances): anything left of it is forgotten
    for (auto& [craft, h] : s_hangars)
        if (!h.model.empty() && !assets::modelLoaded(h.model)) {
            logf("hidetail", "%s: hangar model %s unloaded", craft.c_str(), h.model.c_str());
            h.model.clear();
            for (auto& [handle, n] : s_handles)
                if (n.craft == craft && n.hangar) n.hangar = 0, s_instances -= s_instances ? 1 : 0;
        }
    if (!s_pilotPack.model.empty() && !assets::modelLoaded(s_pilotPack.model)) {
        logf("hidetail", "pilot model %s unloaded", s_pilotPack.model.c_str());
        s_pilotPack.model.clear();
        for (auto& [handle, n] : s_handles)
            for (u32& p : n.pilot)
                if (p) p = 0, s_instances -= s_instances ? 1 : 0;
    }
    s_inMission = camrig::available();
    if (!s_inMission) {
        s_crewHandles.clear();
        return;
    }
    // a new level (or part): its own ships, packs asked for again
    const std::string key = std::to_string(rd32(gaddr::kCurrentLevel)) + "." + std::to_string(rd32(gaddr::kCurrentPart)) + "." +
                            level::currentId();
    if (key != s_levelKey) {
        s_levelKey = key;
        forgetLevel(c);
    }
    s_mark = s_serial;
    // ships whose instance went (its slot used again): their hangar instance goes too
    for (auto it = s_handles.begin(); it != s_handles.end();) {
        if (it->second.hangar && !instanceLive(it->first)) {
            freeHangar(c, it->second);
            it = s_handles.erase(it);
        } else ++it;
    }
    findCrew(c);
    // every ship gets a hangar model in mode "always", or "scenes" in a custom level (stock levels: only "always");
    // else only the crew's ships, when crew is on
    const bool all = s_mode == Mode::Always || (s_mode == Mode::Scenes && !level::currentId().empty());
    if (!all && s_crewHandles.empty()) return;
    loadPacks(all);
    loadPilot();
    // the shown scene's PILOT ships (placed ids: a flight group's members too) by their flight instances
    s_pilotHandles.clear();
    for (const u32 id : cutscene::scenePilots())
        for (const u32 obj : worldspawn::objectsOfId(id))
            if (guestPtr(obj)) s_pilotHandles.insert(pk32(obj + 0xC8));
    // every live ship of a loaded craft: its own hangar instance, posed each frame
    for (auto& [handle, n] : s_handles) {
        if (n.craft.empty() || (!all && !s_crewHandles.count(handle))) continue;
        const auto hi = s_hangars.find(n.craft);
        if (hi == s_hangars.end() || hi->second.model.empty() || !assets::modelLoaded(hi->second.model)) continue;
        if (!n.hangar) {
            if (s_instances >= kMaxInstances) continue;
            n.hangar = createInstance(c, hi->second.model);
            if (!n.hangar) continue;
            s_instances++;
            s_lastSwap.erase(handle);
        }
        control::guestCall(c, gfn::ModelPoseUpdateHandle, n.hangar);
        if (s_allPilots || s_crewHandles.count(handle) || s_pilotHandles.count(handle))
            makePilots(c, n, hi->second.model);  // (made before they are needed: no pop-in)
    }
}

void levelUnloading(Ctx& c) {
    size_t freed = 0;
    for (auto& [handle, n] : s_handles)
        if (n.hangar) freeHangar(c, n), freed++;
    s_lastSwap.clear();
    if (freed) logf("hidetail", "level unloading: %zu hangar instance(s) freed", freed);
}

Swap beginDraw(Ctx& c) {
    Swap s;
    const u32 handle = c.r[3];
    if (s_handles.empty() || !handle) return s;
    const auto wing = s_wings.find(handle);  // (wings not folded: the flight model, which animates them)
    const bool crew = crewSwap(handle);
    const bool folded = wing != s_wings.end() ? !(wing->second > 0.001f) : !(crew && flightWingsOpen(handle));
    const bool swap = ((s_mode != Mode::Off && active()) || crew) && hangarFor(handle) != 0 && folded;
    if (s_handles.count(handle)) s_lastSwap[handle] = swap;
    if (!swap) return s;
    if (crew && !s_crewLogged) {
        s_crewLogged = true;
        logf("hidetail", "crew: %s draws its hangar model in play (%zu crew ship(s) this frame)", s_handles[handle].craft.c_str(),
             s_crewHandles.size());
    }
    c.r[3] = hangarFor(handle);
    s.on = true;
    s.craft = &s_handles[handle].craft;
    s.ship = wantsPilot(handle) ? handle : 0;  // (its pilots are drawn in endDraw with the ship's arguments)
    s.mode = c.r[4], s.mtx = c.r[5], s.flags6 = c.r[6], s.alpha = c.f[1];
    const Fit* fit = fitFor(handle);
    const u32 src = c.r[5];
    if (!fit || !guestPtr(src)) return s;
    // a fitted copy of the world matrix (3x4 rows: axes in columns 0-2, place in column 3) below the stack
    s.sp = c.r[1];
    c.r[1] = (s.sp - 0x100) & ~0xFu;
    const u32 dst = c.r[1] + 0x40;
    double m[12];
    for (int i = 0; i < 12; i++) m[i] = rdf(src + u32(i) * 4);
    for (int r = 0; r < 3; r++) {
        const double* row = m + r * 4;
        const double t = row[3] + row[0] * fit->off[0] + row[1] * fit->off[1] + row[2] * fit->off[2];
        for (int k = 0; k < 3; k++) wrf(dst + u32(r * 16 + k * 4), row[k] * fit->scale);
        wrf(dst + u32(r * 16 + 12), t);
    }
    c.r[5] = dst;
    s.mtx = dst;
    return s;
}

void endDraw(Ctx& c, const Swap& s) {
    // (the pilots: before the stack goes back, a fit's matrix is on it; c.r[3] is ModelDraw's result, 0 = culled)
    if (s.on && c.r[3]) s_hangarDraws++;
    if (s.on && s.ship && c.r[3]) drawPilots(c, s);
    if (s.on && s.sp) c.r[1] = s.sp;
    if (s.on && s.craft) {  // (the first swapped draw of each craft: ModelDraw's result, 0 = nothing drawn)
        Hangar& h = s_hangars[*s.craft];
        if (!h.logged) {
            h.logged = true;
            logf("hidetail", "%s: first hangar draw, ModelDraw gave %08X (0 = culled / nothing drawn), %zu instance(s)",
                 s.craft->c_str(), c.r[3], s_instances);
        }
    }
}

// The flight model's glows and self-shadow pass are skipped for a swapped ship (its LOD flags came from the hangar
// model's ModelDraw). The hangar instance's own pass is not run: its shadow state (+0x204) is made by object code we
// don't run (the first build crashed in ShadowRender there)
void noteWings(u32 handle, float open) {
    if (!handle) return;
    if (s_wings.size() > 512) s_wings.clear();
    s_wings[handle] = open;
}
bool skipInstDraw(u32 handle) {
    if (!s_inMission || !handle) return false;
    const auto it = s_lastSwap.find(handle);
    return it != s_lastSwap.end() && it->second;
}

bool seated(u32 handle) {
    const auto it = s_handles.find(handle);
    if (it == s_handles.end() || it->second.craft.empty()) return false;
    const auto h = s_hangars.find(it->second.craft);  // (its hangar model known: that model's seat, a "calamari" one may have none)
    return h != s_hangars.end() && !h->second.model.empty() ? seatNode(it->second.craft, h->second.model, 0) >= 0 : hasSeat(it->second.craft);
}

void reset() {
    s_mode = Mode::Scenes;
    s_allPilots = false;
    s_crew = false, s_crewWingmen = true;  // (a mod sets it again when it loads)
    s_crewHandles.clear();
    s_luaMap.clear();
    for (auto& [craft, h] : s_hangars) h.fit = Fit{};
    s_lastSwap.clear();  // (the ships keep their crafts; Lua's maps count for instances made from now on)
}

void bind(sol::state& lua) {
    sol::table cs = ::rt::lua::apiTable(lua.lua_state(), "cutscene");
    // cutscene.set_hi_detail("scenes" | "always" | "off") -> true, or false and why
    cs["set_hi_detail"] = [](const std::string& m) -> std::tuple<bool, std::string> {
        if (m == "scenes") s_mode = Mode::Scenes;
        else if (m == "always") s_mode = Mode::Always;
        else if (m == "off") s_mode = Mode::Off;
        else return {false, "\"scenes\", \"always\" or \"off\""};
        logf("hidetail", "mode %s", m.c_str());
        return {true, ""};
    };
    // cutscene.get_hi_detail() -> "scenes" | "always" | "off"
    cs["get_hi_detail"] = []() -> std::string { return modeName(); };
    // cutscene.set_hi_detail_crew(on [, wingmen = true]): your craft (and your wingmen) draw their hangar models all
    // the time (live play too, any level); the other ships keep the mode's rules
    cs["set_hi_detail_crew"] = [](bool on, sol::optional<bool> wingmen) {
        const bool w = wingmen.value_or(true);
        if (on != s_crew || w != s_crewWingmen)
            logf("hidetail", "crew %s", !on ? "off" : w ? "on: your ship and wingmen always hi-detail" : "on: your ship always hi-detail");
        s_crew = on, s_crewWingmen = w;
        if (!on) s_crewHandles.clear();
        s_crewLogged = false;
    };
    // cutscene.get_hi_detail_crew() -> on, wingmen
    cs["get_hi_detail_crew"] = []() { return std::make_tuple(s_crew, s_crewWingmen); };
    // cutscene.set_hi_detail_pilots(all): true = every hi-detail ship with a seat gets its pilot (a test without a
    // scene, with "always"); false (default) = the ships a scene names (the graph's PILOT IN COCKPIT) and the crew
    cs["set_hi_detail_pilots"] = [](bool all) {
        s_allPilots = all;
        logf("hidetail", "pilots: %s", all ? "every seated ship" : "the scenes' PILOT ships and the crew");
    };
    cs["get_hi_detail_pilots"] = []() { return s_allPilots; };
    // cutscene.set_hi_detail_fit(craft, scale, x, y, z) -> true, or false and why: the hangar model drawn scaled and
    // moved (model space) to match the flight model
    cs["set_hi_detail_fit"] = [](const std::string& craft, double scale, sol::optional<double> x, sol::optional<double> y,
                                 sol::optional<double> z) -> std::tuple<bool, std::string> {
        if (!knownCraft(craft)) return {false, "no hangar model for " + craft};
        if (!std::isfinite(scale) || scale < 0.01 || scale > 100) return {false, "scale: 0.01 - 100"};
        const double off[3] = {x.value_or(0), y.value_or(0), z.value_or(0)};
        for (double v : off)
            if (!std::isfinite(v) || std::abs(v) > 1000) return {false, "x, y, z: numbers within 1000"};
        Fit& f = s_hangars[craft].fit;
        f.scale = scale, f.off[0] = off[0], f.off[1] = off[1], f.off[2] = off[2];
        logf("hidetail", "%s: fit scale %.3f offset %.2f %.2f %.2f", craft.c_str(), f.scale, f.off[0], f.off[1], f.off[2]);
        return {true, ""};
    };
    // cutscene.set_hi_detail_map(model name, craft | false) -> true, or false and why: which hangar model stands in for
    // a game model (false: none). Instances made from now on.
    cs["set_hi_detail_map"] = [](const std::string& model, sol::object craft) -> std::tuple<bool, std::string> {
        std::string c;
        if (craft.is<std::string>()) {
            c = craft.as<std::string>();
            if (!knownCraft(c)) return {false, "no hangar model for " + c};
        } else if (!(craft.is<bool>() && !craft.as<bool>())) return {false, "a craft name or false"};
        s_luaMap[lower(model)] = c;
        return {true, ""};
    };
    // cutscene.get_hi_detail_info() -> { mode, crafts = { [craft] = { state = "ready" | "loading" | "failed" |
    // "not used", why, scale, x, y, z } } }
    cs["get_hi_detail_info"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table t = lv.create_table();
        t["mode"] = modeName();
        t["all_pilots"] = s_allPilots;
        t["pilot"] = !s_pilotPack.error.empty() ? "failed" : !s_pilotPack.model.empty() ? "ready" : s_pilotPack.ticket ? "loading" : "not used";
        if (!s_pilotPack.error.empty()) t["pilot_why"] = s_pilotPack.error;
        t["crew"] = s_crew;
        t["crew_wingmen"] = s_crewWingmen;
        int crewReady = 0;  // crew ships whose hangar instance exists now
        for (const u32 h : s_crewHandles)
            if (hangarFor(h)) crewReady++;
        t["crew_ships"] = int(s_crewHandles.size());
        t["crew_ready"] = crewReady;
        t["hangar_draws"] = s_hangarDrawsLast, t["pilot_draws"] = s_pilotDrawsLast;  // (the last frame's)
        sol::table crafts = lv.create_table();
        for (const char* k : kCrafts) {
            sol::table e = lv.create_table();
            const auto it = s_hangars.find(k);
            const Hangar* h = it == s_hangars.end() ? nullptr : &it->second;
            e["state"] = !h ? "not used" : !h->error.empty() ? "failed" : !h->model.empty() ? "ready" : h->ticket ? "loading" : "not used";
            if (h && !h->error.empty()) e["why"] = h->error;
            const Fit f = h ? h->fit : Fit{};
            e["scale"] = f.scale, e["x"] = f.off[0], e["y"] = f.off[1], e["z"] = f.off[2];
            crafts[k] = e;
        }
        t["crafts"] = crafts;
        return t;
    };
}

}  // namespace rt::hidetail
