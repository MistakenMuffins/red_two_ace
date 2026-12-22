// Online co-op (work in progress: what the engine does with a second player craft)
#include "coop.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include <iterator>

#include "table.h"
#include "runtime.h"

namespace rt {
namespace {

// the game's registers around calls of its functions from a hook
struct Frame {
    Ctx& c;
    Ctx keep;
    explicit Frame(Ctx& c) : c(c), keep(c) {
        const u32 sp = c.r[1];
        wr32(sp - 0x40u, sp);
        c.r[1] = sp - 0x40u;
    }
    ~Frame() {
        const u32 r2 = c.r[2], r13 = c.r[13];
        memcpy(c.r, keep.r, sizeof c.r);
        c.r[2] = r2, c.r[13] = r13;
        memcpy(c.f, keep.f, sizeof c.f);
        memcpy(c.ps1, keep.ps1, sizeof c.ps1);
        memcpy(c.cr, keep.cr, sizeof c.cr);
        c.lr = keep.lr, c.ctr = keep.ctr, c.so = keep.so, c.ov = keep.ov, c.ca = keep.ca;
    }
};
// A craft manager of the port's own for the partner's craft, laid out as the game's (0x7FDEFE14: +0 the craft, +4 its
// id, +8 its class, +0xB8 / +0xBC the buffers its model and textures load into, +0xC8 the class whose files are read
// ahead, +0xCC the craft's name, +0xEC which textures are in: 1 the craft's, 2 the cockpit's). In saved states.
constexpr u32 kManager = kPortScratch + 0x300, kManagerSize = 0xF0;
constexpr u32 kMatrix = kPortScratch + 0x400;  // (for the calls below)
constexpr u32 kOwnFields = 0xB8, kOwnFieldsEnd = 0xF0;
bool s_making = false;  // the game's craft code runs for the partner's craft

u32 s_ghost = 0;
double s_flown = 0;

float rdf(u32 a) { return float(s2d(rd32(a))); }
void wrf(u32 a, float v) { wr32(a, d2s(double(v))); }

}  // namespace

// Craft models. A craft's files (pl_<name>_base, _craftTex, _cockpit) are listed by name with every other loaded file
// ([0x800962A8]: next +0, name +0x18), and give models named plCraft and plCockpit whatever the craft ([0x7FDECED0]:
// name +0, next +0x20). The game has one player craft, and looks for these by name. With two, the names of whichever is
// not being worked on carry bit 7 of their first letter; this swaps the two.
static void swapCraftNames() {
    const auto swap = [](u32 name, bool ours) {
        if (ours) wr8(name, u8(rd8(name) ^ 0x80));
    };
    const auto is = [](u32 name, const char* text) {
        if ((rd8(name) & 0x7F) != u8(text[0])) return false;
        for (u32 i = 1; text[i]; i++)
            if (rd8(name + i) != u8(text[i])) return false;
        return true;
    };
    int guard = 0;
    for (u32 e = rd32(GA(0x800962A8u)); e && ++guard < 4096; e = rd32(e)) swap(e + 0x18, is(e + 0x18, "pl_"));
    guard = 0;
    for (u32 e = rd32(GA(0x7FDECED0u)); e && ++guard < 4096; e = rd32(e + 0x20))
        swap(e, is(e, "plCraft") || is(e, "plCockpit"));
}

// Runs the game's craft code on the partner's craft: its names in place of the player's, and its own buffers and
// loading state in the game's craft manager, which that code takes for granted
template <class F>
static void asPartner(F&& f) {
    const u32 mgr = GA(0x7FDEFE14u);
    u32 keep[(kOwnFieldsEnd - kOwnFields) / 4];
    for (u32 i = 0; i < std::size(keep); i++) {
        keep[i] = rd32(mgr + kOwnFields + i * 4);
        wr32(mgr + kOwnFields + i * 4, rd32(kManager + kOwnFields + i * 4));
    }
    swapCraftNames();
    s_making = true;
    f(mgr);
    s_making = false;
    swapCraftNames();
    for (u32 i = 0; i < std::size(keep); i++) {
        wr32(kManager + kOwnFields + i * 4, rd32(mgr + kOwnFields + i * 4));
        wr32(mgr + kOwnFields + i * 4, keep[i]);
    }
}

static u32 callGame(Ctx& c, u32 fn, u32 a = 0, u32 b = 0, u32 d = 0) {
    c.r[3] = a, c.r[4] = b, c.r[5] = d;
    dispatch(c, fn);
    return c.r[3];
}
// A craft's own method (vtable +0x80)
static u32 callMethod(Ctx& c, u32 craft, u32 slot, u32 b = 0, u32 d = 0) {
    return callGame(c, rd32(rd32(craft + 0x80) + slot), craft, b, d);
}

// The partner's craft, or 0 once the game has thrown it away
static u32 partnerCraft(Ctx& c) {
    const u32 id = rd32(kManager + 4);
    return rd8(kManager + 0xCC) && id != 0xFFFFFFFFu && callGame(c, GA(0x7FC0CCD8u), id) ? rd32(kManager) : 0;
}

// Puts a craft somewhere: position, and its rotation as rows (left, up, forward)
static void placeCraft(Ctx& c, u32 craft, const float* pos, const float* rot) {
    for (u32 i = 0; i < 3; i++) wrf(kMatrix + 0x40 + i * 4, pos[i]);
    for (u32 i = 0; i < 3; i++)  // (as a 3 x 4 matrix: the rows are its columns)
        for (u32 k = 0; k < 4; k++) wrf(kMatrix + (i * 4 + k) * 4, k < 3 ? rot[k * 3 + i] : pos[i]);
    callMethod(c, craft, 288, kMatrix + 0x40);
    callMethod(c, craft, 280, kMatrix);
}

// As the game puts its own craft at the mission's start (0x7FC45144): in place, seen and solid, whole, flying
static void startPartner(Ctx& c) {
    const u32 craft = rd32(kManager), me = rd32(GA(0x7FDEFE14u));
    float pos[3], rot[9];
    for (u32 i = 0; i < 3; i++) pos[i] = rdf(me + 0xA8 + i * 4);
    for (u32 i = 0; i < 9; i++) rot[i] = rdf(me + 0x84 + i * 4);
    placeCraft(c, craft, pos, rot);
    callMethod(c, craft, 268, 0xF3);
    callMethod(c, craft, 304);
    // (not +760, the fly-in: that is the camera's, and there is one)
}

// The partner's craft: made as the player's is, but not told to the HUD, and never updated by the game (it updates
// only its own manager's craft), so it does nothing by itself
static void makePartner(Ctx& c, u32 type) {
    for (u32 i = 0; i < kManagerSize; i += 4) wr32(kManager + i, 0);
    wr32(kManager + 4, 0xFFFFFFFFu);
    wr32(kManager + 0xC8, 15);  // (no files read ahead)
    Frame f(c);
    asPartner([&](u32 mgr) {
        const bool other = type != rd32(GA(0x7FDEFE14u) + 8);
        if (other) callGame(c, GA(0x7FC44664u), mgr, type);  // reads its files ahead: only those load at once
        callGame(c, GA(0x7FC442E8u), kManager, type);
        if (other) callGame(c, GA(0x7FC44664u), mgr, 15);
    });
    startPartner(c);
    const u32 craft = rd32(kManager);
    logf("coop", "partner's craft %08X id %08X class %u", craft, craft ? rd32(craft + 0x14) : 0, type);
}

static void dropPartner(Ctx& c) {
    if (!rd8(kManager + 0xCC)) return;
    Frame f(c);
    const u32 id = rd32(kManager + 4);
    if (id != 0xFFFFFFFFu && callGame(c, GA(0x7FC0CCD8u), id)) callGame(c, GA(0x7FC0CF60u), id);
    asPartner([&](u32 mgr) { callGame(c, GA(0x7FC44A2Cu), mgr, 1); });
    wr32(kManager, 0), wr32(kManager + 4, 0xFFFFFFFFu);
    logf("coop", "partner's craft gone");
}

void hle_PlayerCreate(Ctx& c) {
    dropPartner(c);
    ORIG(PlayerCreate)(c);
    s_ghost = 0;
    static const char* test = getenv("R2_COOP_GHOST");
    if (!test || rd32(GA(0x7FDE8254u)) != 3) return;
    makePartner(c, u32(atoi(test)));
    s_ghost = rd32(kManager);
}

// The mission's end: the game gives up its craft
void hle_CraftManagerClose(Ctx& c) {
    dropPartner(c);
    s_ghost = 0;
    ORIG(CraftManagerClose)(c);
}

// The partner's craft gets no cockpit: its textures would take the place of the craft's own. While its setup runs, the
// method that makes one (vtable +0xE8) is one that does nothing.
void hle_CraftSetup(Ctx& c) {
    if (!s_making) return ORIG(CraftSetup)(c);
    const u32 craft = c.r[3], slot = rd32(craft + 0x80) + 0xE8, method = rd32(slot);
    wr32(craft + 0x384, 0);
    wr32(slot, GA(0x7FC2E618u));
    ORIG(CraftSetup)(c);
    wr32(slot, method);
}

// In flight a craft is drawn from its place relative to the camera (+0x3A0), which its own update keeps: the partner's
// has none
void hle_CraftDraw(Ctx& c) {
    if (const u32 craft = c.r[3]; coop::isPartner(craft)) {
        const u32 eye = rd32(c.r[13] - 19360u) + 0x3C;
        for (u32 i = 0; i < 12; i += 4) wrf(craft + 0x3A0 + i, rdf(craft + 0xA8 + i) - rdf(eye + i));
    }
    ORIG(CraftDraw)(c);
}

// The HUD's craft and weapon symbols follow the player's craft only
void hle_HudCraftSymbols(Ctx& c) {
    if (!s_making) ORIG(HudCraftSymbols)(c);
}
void hle_HudCraftSymbolsDrop(Ctx& c) {
    if (!s_making) ORIG(HudCraftSymbolsDrop)(c);
}

void hle_StatsTick(Ctx& c) {
    const float dt = float(c.f[1]);
    ORIG(StatsTick)(c);
    static const char* test = getenv("R2_COOP_GHOST");
    if (!test && !getenv("R2_COOP_GHOST_NONE")) return;
    const u32 me = rd32(GA(0x7FDEFE14u));
    static int k = 0;
    if (me && k++ % 120 == 0) {
        const u32 g = rd32(kManager);
        logf("coop", "me %08X state %u flags %08X vt %08X at %.0f %.0f %.0f v %.1f 744 %u | ghost %08X state %u flags %08X at %.0f %.0f %.0f", me, rd32(me + 0x370), rd32(me), rd32(me + 0x80), rdf(me + 0xA8), rdf(me + 0xAC), rdf(me + 0xB0), rdf(me + 0xBC), rd32(me + 0x374), g, g ? rd32(g + 0x370) : 99, g ? rd32(g) : 0, g ? rdf(g + 0xA8) : 0, g ? rdf(g + 0xAC) : 0, g ? rdf(g + 0xB0) : 0);
    }
    if (!me || viXfbLines() < 400 || rd32(me + 0x370) != 0) return;
    s_flown += dt;
    Frame f(c);
    const u32 craft = partnerCraft(c);
    static int n = 0;
    if (n++ % 120 == 0)
        logf("coop", "ghost %08X state %u flags %08X health %.1f team %d", craft, craft ? rd32(craft + 0x370) : 0, craft ? rd32(craft) : 0, craft ? rdf(craft + 0x6F4) : 0, craft ? rd32(craft + 8) : 0);
    if (!craft) return;
    float r[9], p[3];
    for (u32 i = 0; i < 9; i++) r[i] = rdf(me + 0x84 + i * 4);
    for (u32 i = 0; i < 3; i++) p[i] = rdf(me + 0xA8 + i * 4) - 6 * r[i] + 25 * r[6 + i];
    placeCraft(c, craft, p, r);
    if (const float full = rdf(craft + 0x6F4); full < 180) wrf(craft + 0x6F4, 180);
}

void hle_StatsObjectDestroyed(Ctx& c) {
    ORIG(StatsObjectDestroyed)(c);
}
void hle_ObjectDamage(Ctx& c) {
    const u32 obj = c.r[3], hit = c.r[4];
    static int n = 0;
    static const bool log = envFlag("R2_COOP_PROBE");
    ORIG(ObjectDamage)(c);
    if (log && n++ < 400)
        logf("coop", "damage: object %08X class %d id %08X by %08X kind %u amount %.2f -> %.2f", obj, rd32(obj + 0xEC) ? rd16(rd32(obj + 0xEC)) : -1, rd32(obj + 0x14), rd32(hit + 4), rd32(hit + 12), rdf(hit + 16), c.f[1]);
}
void hle_LevelObjectSpawn(Ctx& c) {
    const u32 rec = c.r[3];
    ORIG(LevelObjectSpawn)(c);
    static const bool log = envFlag("R2_COOP_PROBE");
    static int n = 0;
    if (log && n++ < 600) logf("coop", "spawn: record %08X class %u at %.0f %.0f %.0f flags %08X", rec, rd16(rec), rdf(rec + 0x10), rdf(rec + 0x14), rdf(rec + 0x18), rd32(rec + 0x3C));
}

// From the front end straight into a mission: what its own ways in write (the hangar, REPLAY MISSION 0x7FD73690) -
// mission mode, the mission, its start point, the craft (an index into the table at 0x7FDBEA78; -1: the mission's
// own) - and the byte that ends the front end's loop (0x7FC02128)
static void startMission(u32 mission, u32 start, u32 craft) {
    wr32(GA(0x7FDE8254u), 3);
    wr32(GA(0x7FDE8258u), mission);
    wr32(GA(0x7FDE825Cu), start);
    wr32(GA(0x7FDE826Cu), craft);
    wr8(GA(0x7FDE8219u), 1);
    logf("coop", "mission %u starts (start point %u, craft %d)", mission, start, int(craft));
}

namespace coop {
bool isPartner(u32 craft) { return craft && rd8(kManager + 0xCC) && craft == rd32(kManager); }

void frame(Ctx&, bool) {
    if (static const char* t = getenv("R2_COOP_MISSION"); t && *t) {
        static int frames = 0;
        if (rd32(GA(0x7FDE8254u)) == 6 && rd8(GA(0x800962EFu)) == 4 && frames >= 0 && ++frames == 30) {
            frames = -1;
            const char* colon = strchr(t, ':');
            startMission(u32(atoi(t)), 0, colon ? u32(atoi(colon + 1)) : ~0u);
        }
    }
}
}  // namespace coop
}  // namespace rt
