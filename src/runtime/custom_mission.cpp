// Custom missions on their own: CustomMissionRun in place of LevelRun, and mission number 99 (custom_mission.h).
//
// LevelRun 0x7FC002C0 (read from its code, 2026-12-09; game object g = 0x7FDE8000):
//   g+0x22C current level = g+0x258 (the mission), g+0x230 part = g+0x25C, +0x270 = 0, +0x271 = 1, +0x274 = 0,
//   +0x21B/+0x21A/+0x219/+0x21C = 0; 7FC02408(0), 7FC02334(0), 7FC0232C, LevelInitSystems 7FC0260C (the level's
//   packs by +0x22C/+0x230), RenderSplitEnd? 7FD47048, byte r13-19122 = 3. Then per part: +0x21A/+0x219/+0x21C = 0,
//   PlayerCreate(0x7FDEFE14, level), 7FC02CA0, 7FD4A3C0, SceneSetEndCallback?(0x7FC00904) -> true: the opening
//   scene (LevelRunIntro? 7FC011FC, LevelResetAfterIntro? 7FC02BA4; level 14 and the attract demo end there),
//   levels 5/9/11: 7FC84AA4(0x7FDCA04C), 7FC83E7C, ScriptObjectiveState? 7FCDA51C(i, 1) for i 0-4, 7FC02564,
//   GameFrame 7FC0099C (the frame loop, until the mission ends), RenderSplitMode? 7FD462B4(1); won with more parts
//   left: 7FC0294C and the next part. The end: LevelRunEnd? 7FD796B0, LevelUnload 7FC0284C, 7FC02330, 7FC023C4,
//   7FD69300 (the attract demo) -> screen byte r13-19121 = 4 and MusicPause 7FD4C050(0); mode 4 -> mode 3, part 0,
//   +0x264 = 18; mode 3 -> 7.
// CustomMissionRun does the same with the return addresses LevelRun's calls have (hooks look at lr), but one part
// only, and the current level reads kCustomLevel (99) while GameFrame runs. Still the same as LevelRun for now (L3
// replaces them): the host's packs and LevelInitSystems, its opening scene if one is queued (an emptied host
// queues none), 7FC84AA4 for hosts 5/9/11.
#include "custom_mission.h"

#include "custom_level.h"
#include "custom_level_def.h"
#include "environment.h"
#include "level_assets.h"
#include "cutscene.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "lua_core.h"
#include "lua_update.h"
#include "mod_ui.h"
#include "runtime.h"
#include "terrain.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <vector>

namespace rt {
namespace cmission {
namespace {

bool s_on = false;  // between 99 written before GameFrame and the host's number back after it
bool s_ending = false;  // from the level's end after GameFrame until CustomMissionRun returns
bool s_loading = false;  // loadWait runs (the loading frames before the first frame)
bool s_init = false;    // CustomMissionRun is in LevelInitSystems (the level file setup, hle_LevelSpawnSetup)
u32 s_bareRecords = 0;  // the template's record count before bareDat (hle_LevelRecordsInit), 0 = not emptied
int s_host = -1;
bool s_healLogged = false;

constexpr gaddr::GameAddr kLevelRunExit{0x7FC00450u};   // LevelRun's return address from GameFrame
constexpr gaddr::GameAddr kRetFrameTiming{0x7FC02D04u};  // FrameTiming 0x7FC02CF0's return address from GameFrameDelta

}  // namespace

// ---- pack use (notePackUse, custom_mission.h) ----
std::map<std::string, std::set<std::string>> s_useFiles;  // pack alias -> files found in it
std::map<std::string, int> s_useModels;                   // model name -> times made
std::map<std::string, int> s_usePools;                    // texture pool -> textures found in it
void notePackUse(char kind, const std::string& what, const std::string& where) {
    if (level::launchHost() < 0 && !s_ending) return;
    if (kind == 'f') {
        if (s_useFiles[where].insert(what).second && s_useFiles[where].size() <= 200)
            logf("packuse", "file %s from pack %s", what.c_str(), where.c_str());
    } else if (kind == 'm') {
        if (s_useModels[what]++ == 0) logf("packuse", "model %s made", what.c_str());
    } else if (kind == 't') {
        s_usePools[where]++;
    }
}
namespace {
// the summary once the level ended: what of the template's shared pack lNN/00 it used (asset index: its models)
void packUseReport(int host) {
    char tpl[8];
    snprintf(tpl, sizeof tpl, "l%02d.00", host);
    std::string line;
    for (const auto& [pack, files] : s_useFiles) {
        line.clear();
        for (const std::string& f : files) line += (line.empty() ? "" : " ") + f;
        logf("packuse", "pack %s%s: %zu file(s): %s", pack.c_str(), pack == tpl ? " (the template's shared pack)" : "",
             files.size(), line.c_str());
    }
    std::string inTpl, other;
    for (const auto& [name, n] : s_useModels) {
        bool there = false;
        for (const assets::ModelRef& m : assets::models(name, host))
            if (m.level == host && m.part == 0) there = true;
        (there ? inTpl : other) += (there ? inTpl : other).empty() ? name : " " + name;
    }
    logf("packuse", "models made that the template's shared pack l%02d/00 has: %s", host, inTpl.empty() ? "(none)" : inTpl.c_str());
    logf("packuse", "other models made: %s", other.empty() ? "(none)" : other.c_str());
    line.clear();
    for (const auto& [pool, n] : s_usePools) line += (line.empty() ? "" : ", ") + pool + " " + std::to_string(n);
    logf("packuse", "textures found per pool: %s", line.empty() ? "(none)" : line.c_str());
    s_useFiles.clear(), s_useModels.clear(), s_usePools.clear();
}
}  // namespace

bool running() { return s_on; }
bool ending() { return s_ending; }
bool loading() { return s_loading; }

int gameLevel() {
    const u32 v = rd32(gaddr::kCurrentLevel);
    return s_on && v == kCustomLevel ? s_host : int(v);
}

void frameStart(u32 lr) {
    if (!s_on || lr != kRetFrameTiming || rd32(gaddr::kCurrentLevel) == kCustomLevel) return;
    if (int(rd32(gaddr::kCurrentLevel)) != s_host) return;  // (changed by the game: left as it is)
    wr32(gaddr::kCurrentLevel, kCustomLevel);
    if (!s_healLogged) {
        s_healLogged = true;
        logf("cmission", "the current level was left at the host's l%02d outside the wrapped functions: 99 again", s_host);
    }
}

// The level's own start before its first frame, as an official mission has everything in before GameFrame
// (LevelInitSystems waits in LoadingLoop 0x7FC03074 for its packs and the craft's files). Our systems (the custom level's
// stages, Lua's level_start, the saved objects, the craft a level that plays itself makes, its entrance cutscene) run
// from GameFrameDelta, so they get the game's loading frames: LoadingLoop's own steps, called here until the level is
// all there (level::readyToShow: for a level that plays itself, its entrance cutscene or fly-in begun). No level
// frame is drawn meanwhile: the picture is the loading frame the game shows for its own loads. Not LoadingLoop itself:
// it ends as soon as the game's own streaming is done, and each call posts the loader a message (7FD5A600).
//   AssetStreamUpdate? 7FD59A84, BootLoadingStep? 7FC03BC4(0) (GameFrameDelta), 7FC03C14(0) frame start,
//   7FC03C64(0) frame end (VideoFrameEnd); GameStateSet 7FC03CD8 1 before, 3 after, as LoadingLoop does.
constexpr int kLoadMaxTicks = 1200;  // (20 s: the level's first frame comes anyway)
static void loadWait(Ctx& c, const std::function<void(void (*)(Ctx&), u32)>& call) {
    c.r[3] = 1;
    call(gfn::GameStateSet, GA(0x7FC030DCu));  // GameStateSet(1)
    int ticks = 0;
    s_loading = true;
    for (; ticks < kLoadMaxTicks && !level::readyToShow(); ticks++) {
        call(gfn::AssetStreamUpdate, GA(0x7FC03174u));  // AssetStreamUpdate?
        c.r[3] = 0;
        call(gfn::BootLoadingStep, GA(0x7FC03190u));  // BootLoadingStep?: GameFrameDelta, our systems' frame
        c.r[3] = 0;
        call(gfn::LoadingFrameStart, GA(0x7FC0323Cu));  // frame start
        c.r[3] = 0;
        call(gfn::LoadingFrameEnd, GA(0x7FC03258u));  // frame end: the picture out
    }
    s_loading = false;
    terrain::prebuild(c);  // (the ground's heights and look: else the first frame builds them)
    c.r[3] = 3;
    call(gfn::GameStateSet, GA(0x7FC032A4u));  // GameStateSet(3)
    logf("cmission", "%s: loaded before its first frame in %d loading frame(s)%s", level::loadingId().c_str(), ticks,
         ticks >= kLoadMaxTicks ? " (timed out: not all there)" : cutscene::playing() ? ", its entrance cutscene starts" : "");
}

// A bare level (every custom level, bare-slate steps B1 space / B2 ground, 2026-12-10: "it should not be built
// on anything, just like loading the official maps"; level::bareLevel): the template level's file ("dat" of the part
// pack) is emptied before the game reads it, so nothing of the original mission exists: no objects, flight groups,
// paths, triggers, scripts or waves. Kept: the space debris records (classes 0x8C pieces, 0x8F / 0x90 zones; the
// level's DEBRIS FIELD setting turns the field on or off, custom_level.cpp debrisFrame), the "player_StartPosition"
// record (the player's start record the game keeps at player +0x10; on a ground map its out-of-bounds box too, the
// map's edges; space has none) and the heightmaps (+0x58: the ground map, which terrain.cpp shapes and paints). The
// level's packs (lNN/00 and the part's) come without the original mission's models (hle_ResourceLoad below).
//   dat header (offsets from the dat, made pointers by LevelSpawnSetup? 7FC1DED4; BARE-SLATE.md): +0x00/+0x04 records
//   (entries from the table), +0x10/+0x14, +0x18/+0x1C, +0x30/+0x34, +0x38/+0x3C, +0x40/+0x44, +0x6C/+0x70,
//   +0x74/+0x78 lists, +0x50/+0x54 the record index (entries from the dat; a record's number, its u16 +4, is its place
//   here, so the index keeps its size: world.spawn lends its first slot), +0x58/+0x5C heightmaps, +0x60/+0x64 a second
//   record list (count flags, then entries from the table + 4 x count for the flagged ones), +0x68 one offset.
//   A record: class u16 +0, number u16 +4, name +0x0C (from the record; 0 = none, LevelRecordFindByName? 7FC1E900
//   skips it).
namespace {
struct DatView {
    u32 d, size;
    bool in(u32 off, u32 len) const { return off < size && len <= size - off; }
};
bool keepRecord(const DatView& v, u32 rec) {
    const u32 cls = rd16(rec);
    if (cls == 0x8C || cls == 0x8F || cls == 0x90) return true;  // the space debris field
    const u32 name = rd32(rec + 0x0C);
    if (!name || !v.in(rec - v.d + name, 1)) return false;
    static const char kStart[] = "player_StartPosition";
    for (u32 i = 0; i < sizeof kStart; i++)
        if (rd8(rec + name + i) != u32(u8(kStart[i]))) return false;
    return true;
}
// The mission's own scripts hang on the player start record (LevelPartStartD? 7FC02564, before the first frame:
// +0x68 the start script run once, +0x6C / +0x70 / +0x74 the lists run every frame, ScriptRunPerFrame 7FC96B0C;
// GameFrame's end (7FC011CC, after GameFrameExit?) runs +0x80, the exit script; +0x64 / +0x78 / +0x7C more of the
// same kind (l01 uses them); offsets from the record, 0 = none) and its +0x34 trigger list: a bare level's start
// record keeps none of them (2026-12-10: with the skip gone, Tatooine's scripts ran and read records that
// aren't there, a crash; and leaving a custom level on Ison crashed in Ison's exit script, whose op A53 named a
// string of the emptied level file: crash_2026-12-10_06-58-51)
void stripScripts(u32 rec) {
    for (const u32 off : {0x34u, 0x64u, 0x68u, 0x6Cu, 0x70u, 0x74u, 0x78u, 0x7Cu, 0x80u}) wr32(rec + off, 0);
}
void bareDat(u32 d, u32 size) {
    const DatView v{d, size};
    if (rd32(d + 0x54) >= size || rd32(d + 0x04) >= size) {  // (pointers already: set up once, left alone)
        logf("cmission", "bare level: the level file at %08X is already set up: left as it is", d);
        return;
    }
    u32 kept = 0, records = 0;
    // records (+0x00): only the kept ones, in their order
    if (const u32 n = rd32(d + 0x00), t = rd32(d + 0x04); n && v.in(t, n * 4)) {
        u32 j = 0;
        for (u32 i = 0; i < n; i++) {
            const u32 e = rd32(d + t + i * 4);
            if (!v.in(t + e, 0x50) || !keepRecord(v, d + t + e)) continue;
            wr32(d + t + j * 4, e);
            j++;
        }
        records += n;
        kept += j;
        wr32(d + 0x00, j);
        s_bareRecords = n;
    }
    // the second record list (+0x60): same count, the others' flags cleared (as records a level doesn't have)
    if (const u32 n = rd32(d + 0x60), t = rd32(d + 0x64); n && v.in(t, n * 8)) {
        const u32 second = t + n * 4;
        std::vector<u32> keep;  // (offsets from the dat)
        u32 k = 0;
        for (u32 i = 0; i < n; i++) {
            if (!rd32(d + t + i * 4)) continue;
            const u32 e = rd32(d + second + k * 4);
            k++;
            const bool ok = v.in(second + e, 0x50) && keepRecord(v, d + second + e);
            wr32(d + t + i * 4, ok ? 1 : 0);
            if (ok) keep.push_back(second + e);
        }
        for (size_t i = 0; i < keep.size(); i++) wr32(d + second + u32(i) * 4, keep[i] - second);
        records += k;
        kept += u32(keep.size());
    }
    // the record index (+0x50): its size stays; the others are no class and have no name
    u32 indexed = 0;
    if (const u32 n = rd32(d + 0x50), t = rd32(d + 0x54); n && v.in(t, n * 4)) {
        for (u32 i = 0; i < n; i++) {
            const u32 e = rd32(d + t + i * 4);
            if (!v.in(e, 0x78)) continue;
            if (keepRecord(v, d + e)) {
                const u32 cls = rd16(d + e);
                if (cls != 0x8C && cls != 0x8F && cls != 0x90) stripScripts(d + e);  // (the player start)
                continue;
            }
            wr16(d + e, 0xFFFE);
            wr32(d + e + 0x0C, 0);
            indexed++;
        }
    }
    // everything else the template's mission had
    for (const u32 count : {0x10u, 0x18u, 0x30u, 0x38u, 0x40u, 0x6Cu, 0x74u}) wr32(d + count, 0);
    wr32(d + 0x68, 0);
    logf("cmission", "bare level: the template's level file emptied (kept %u of its %u records: debris field and "
         "player start; %u index entries cleared; %u heightmap(s) kept)", kept, records, indexed, rd32(d + 0x58));
}

// The space debris field on any map (Ison remake, 2026-12-10: "our own field, any map"). The game builds its
// field (DebrisFieldInit? 7FC9FCE4, DEBRIS-FIELD.md) from the level file's records: class 0x8C pieces (+0x4C the piece
// model's name, a string inside the record) and the 0x8F / 0x90 zones. Only Ison Corridor's files have them. For every
// custom level (level::debrisWanted; 2026-12-10 "always load it": parked while its DEBRIS FIELD is off, so a
// script can switch it on) whose template kept none, Ison's are copied out of l02/01's level file (as on the disc, before the game sets it up) into records
// bareDat cleared (class 0xFFFE) that are big enough, each keeping its slot's number (+4); the pieces go into the
// record list (+0x00), which makes their name offset a pointer (LevelSpawnSetup? relocates +0x0C / +0x34 / +0x4C from
// the record itself), as in Ison's file; the zones are in the index only, as there. Their models (gfxdebris*, l02/00)
// come first, as a donor pack kept to the level's end: no models, no records (no field, the toggle has nothing).
// custom_level.cpp debrisFrame then parks or shows it and debrisFollow keeps it round the camera.
constexpr int kDebrisLevel = 2, kDebrisPart = 1;  // l02/01: Ison Corridor's first part (17 pieces, 5 zones)
void addDebrisField(Ctx& c, u32 d, u32 size) {
    const DatView v{d, size};
    const u32 n = rd32(d + 0x50), t = rd32(d + 0x54);
    if (!n || !v.in(t, n * 4)) return;
    // free slots (cleared by bareDat), and none of the template's own pieces
    struct Slot {
        u32 off, size;
    };
    std::vector<Slot> free;
    for (u32 i = 0; i < n; i++) {
        const u32 e = rd32(d + t + i * 4);
        if (!v.in(e, 0x10)) continue;
        const u32 cls = rd16(d + e);
        if (cls == 0x8C) return;  // (the template has its own field: Ison)
        // (not the first: world.spawn lends that slot)
        if (cls == 0xFFFE && i > 0 && v.in(e, rd32(d + e + 8))) free.push_back({e, rd32(d + e + 8)});
    }
    // Ison's records, as on the disc
    const std::vector<u8> src = assets::partFile(kDebrisLevel, kDebrisPart, "dat");
    auto sb = [&](size_t o) { return o + 4 <= src.size() ? (u32(src[o]) << 24) | (u32(src[o + 1]) << 16) | (u32(src[o + 2]) << 8) | src[o + 3] : 0u; };
    struct Rec {
        u32 off, size, cls;
    };
    std::vector<Rec> recs;
    std::vector<std::string> models;
    if (src.size() >= 0x7C)
        for (u32 i = 0, sn = sb(0x50), st = sb(0x54); i < sn && st + i * 4 + 4 <= src.size(); i++) {
            const u32 r = sb(st + i * 4);
            const u32 cls = sb(r) >> 16, rs = sb(r + 8);
            if ((cls != 0x8C && cls != 0x8F && cls != 0x90) || rs < 0x50 || u64(r) + rs > src.size()) continue;
            if (cls == 0x8C) {
                const u32 m = sb(r + 0x4C);
                if (!m || m >= rs) continue;
                std::string name;
                for (u32 k = m; k < rs && src[r + k]; k++) name += char(src[r + k]);
                if (name.empty()) continue;
                models.push_back(name);
            }
            recs.push_back({r, rs, cls});
        }
    if (models.empty()) {
        logf("cmission", "debris field: no pieces in l%02d/%02d's level file (%zu bytes): none added", kDebrisLevel, kDebrisPart, src.size());
        return;
    }
    // a slot for each, in Ison's order (the field numbers its zones as it meets them: debrisFollow takes zone 0's
    // density), from the free slots that fit the biggest; and room in the record list for the pieces
    u32 biggest = 0;
    for (const Rec& r : recs) biggest = std::max(biggest, r.size);
    free.erase(std::remove_if(free.begin(), free.end(), [&](const Slot& f) { return f.size < biggest; }), free.end());
    const u32 listN = rd32(d + 0x00), listT = rd32(d + 0x04);
    const u32 pieces = u32(std::count_if(recs.begin(), recs.end(), [](const Rec& r) { return r.cls == 0x8C; }));
    if (free.size() < recs.size() || s_bareRecords < listN + pieces ||
        !v.in(listT, (listN + pieces) * 4)) {
        logf("cmission", "debris field: the template's level file has no room for Ison's %zu records (%zu free slots of %u bytes): none added",
             recs.size(), free.size(), biggest);
        return;
    }
    std::string why;
    if (!assets::loadModelsNow(c, models, kDebrisLevel, why)) {
        logf("cmission", "debris field: the piece models didn't load (%s): none added", why.c_str());
        return;
    }
    u32 list = listN;
    for (size_t i = 0; i < recs.size(); i++) {
        const u32 at = d + free[i].off, number = rd16(at + 4);
        for (u32 k = 0; k < recs[i].size; k++) wr8(at + k, src[recs[i].off + k]);
        wr16(at + 4, number);  // (its place in this file's index)
        if (recs[i].cls == 0x8C) wr32(d + listT + list++ * 4, free[i].off - listT);
    }
    wr32(d + 0x00, list);
    logf("cmission", "debris field: Ison's %u pieces and %zu zones copied in (l%02d/%02d), %zu piece models loaded", pieces,
         recs.size() - pieces, kDebrisLevel, kDebrisPart, models.size());
}

// The template's packs without its mission's models (2026-12-10, the leftovers after bare-slate B3: "trim the
// template's shared pack"). LevelInitSystems loads lNN/00 (shared: models, the texture pool, the sky, extras) and the
// part's lNN/PP+1 (the level file "dat", splines, terrain tiles, shadow, sun, more models) with ResourceLoad. For a
// bare level both are loaded here instead (assets::loadTrimmed: the game's container and alias, registered as its
// loader does) without every model folder a record of the template's mission names (its buildings, ships, troops,
// wingmen: what it placed) and its cutscene models (cutNNNNN). Kept: texture pools, terrain, sky, extras, the debris
// field's pieces (the records bareDat keeps) and the models no record names (made by the game's own code, as the
// landing cones). An object of a left-out model a custom level places comes over in a donor pack like any other
// level's (world_spawn.cpp). Pack-use log 2026-12-10 (packuse lines): no custom level read a file of lNN/00; its
// models were made only for objects the level placed (TIEs).
bool dropFolder(const std::set<std::string>& placed, const std::set<std::string>& kept, const std::string& folder,
                const std::vector<std::string>& models) {
    auto low = [](std::string t) {
        for (char& ch : t) ch = char(std::tolower(u8(ch)));
        return t;
    };
    const std::string f = low(folder);
    if (f.size() > 3 && f.rfind("cut", 0) == 0 && std::all_of(f.begin() + 3, f.end(), [](char ch) { return std::isdigit(u8(ch)); }))
        return true;  // (the mission's cutscene models)
    bool named = false;
    for (const std::string& m : models) {
        if (kept.count(low(m))) return false;
        named = named || placed.count(low(m));
    }
    return named;
}
bool trimmedLoad(Ctx& c, int level, int part, const std::string& alias) {
    // (the disc index: its file is read on a thread; a moment while it isn't there yet)
    for (int i = 0; i < 300 && !assets::indexReady() && assets::indexError().empty(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!assets::indexReady()) {
        logf("cmission", "bare level: l%02d/%02d loaded whole (no disc index yet%s%s)", level, part,
             assets::indexError().empty() ? "" : ": ", assets::indexError().c_str());
        return false;
    }
    std::set<std::string> placed, kept;
    for (const assets::RecordRef& r : assets::levelRecords(level)) {
        if (r.model.empty()) continue;
        std::string m = r.model;
        for (char& ch : m) ch = char(std::tolower(u8(ch)));
        (r.cls == 0x8C || r.cls == 0x8F || r.cls == 0x90 ? kept : placed).insert(m);
    }
    std::string why, summary;
    const auto drop = [&](const std::string& f, const std::vector<std::string>& ms) { return dropFolder(placed, kept, f, ms); };
    if (!assets::loadTrimmed(c, level, part, alias, drop, why, summary)) {
        logf("cmission", "bare level: l%02d/%02d loaded whole (%s)", level, part, why.c_str());
        return false;
    }
    logf("cmission", "bare level: l%02d/%02d loaded without the mission's models (%s)", level, part, summary.c_str());
    return true;
}

}  // namespace

// One custom mission, as LevelRun runs one mission (above). c = LevelRun's entry context.
static void customMissionRun(Ctx& c, int host) {
    const gaddr::GameAddr g = gaddr::kGameObject;
    const Ctx saved = c;
    c.r[1] = (c.r[1] - 0x100u) & ~0xFu;  // a frame of our own below the caller's, back chain to it
    wr32(c.r[1], saved.r[1]);
    const std::function<void(void (*)(Ctx&), u32)> call = [&](void (*fn)(Ctx&), u32 ret) {
        c.lr = ret;  // (the return address LevelRun's own call has: hle hooks look at it)
        fn(c);
    };
    logf("cmission", "custom mission %s starts in host l%02d (CustomMissionRun; level number %u during its frames)",
         level::loadingId().c_str(), host, kCustomLevel);
    lua::startMap(level::pathOf(level::loadingDir()), level::loadingId());  // (its own mods, before its files are read)
    level::resolveCraft();

    wr32(g + 0x22C, rd32(g + 0x258));
    wr32(g + 0x230, rd32(g + 0x25C));
    wr8(g + 0x270, 0);
    wr8(g + 0x271, 1);
    wr32(g + 0x274, 0);
    wr8(g + 0x21B, 0);
    wr8(g + 0x21A, 0);
    wr8(g + 0x219, 0);
    wr8(g + 0x21C, 0);
    c.r[3] = 0;
    call(gfn::LevelRunSetupA, GA(0x7FC00334u));
    c.r[3] = 0;
    call(gfn::LevelRunSetupB, GA(0x7FC0033Cu));
    call(gfn::LevelRunSetupC, GA(0x7FC00340u));
    s_init = true;
    call(gfn::LevelInitSystems, GA(0x7FC00344u));  // LevelInitSystems?: the host's packs (its level file emptied for a bare level), terrain, sky
    s_init = false;
    level::applyBounds();  // (level.json "bounds"; else a ground map's edges, none in space)
    call(gfn::RenderSplitEnd, GA(0x7FC00348u));
    wr8(GA(0x800962EEu) /* r13-0x4AB2 */, 3);

    // the one part
    wr8(g + 0x21A, 0);
    wr8(g + 0x219, 0);
    wr8(g + 0x21C, 0);
    c.r[3] = GA(0x7FDEFE14u);
    c.r[4] = rd32(g + 0x22C);
    call(gfn::PlayerCreate, GA(0x7FC00388u));  // PlayerCreate (hle: play_mode.cpp)
    call(gfn::LevelPartStartA, GA(0x7FC0038Cu));
    call(gfn::LevelPartStartB, GA(0x7FC00390u));
    c.r[3] = GA(0x7FC00904u);
    call(gfn::SceneSetEndCallback, GA(0x7FC00398u));  // SceneSetEndCallback?: true = an opening scene is queued
    if (c.r[3] & 0xFF) {
        logf("cmission", "host l%02d queued an opening scene: played as LevelRun does", host);
        call(gfn::LevelRunIntro, GA(0x7FC003A4u));  // LevelRunIntro?
        call(gfn::LevelResetAfterIntro, GA(0x7FC003A8u));  // LevelResetAfterIntro?
    }
    if (host == 5 || host == 9 || host == 11) {
        c.r[3] = GA(0x7FDCA04Cu);
        call(gfn::LevelSpecialInit5_9_11, GA(0x7FC00428u));
    }
    call(gfn::LevelPartStartC, GA(0x7FC0042Cu));
    for (u32 i = 0; i < 5; i++) {
        c.r[3] = i;
        c.r[4] = 1;
        call(gfn::ScriptObjectiveState, GA(0x7FC0043Cu));  // ScriptObjectiveState?
    }
    call(gfn::LevelPartStartD, GA(0x7FC0044Cu));
    level::applyBounds();  // (again: PlayerCreate and the rest are the game's)
    loadWait(c, call);  // (the custom level's own start: all there before the first frame)

    s_host = host;
    s_healLogged = false;
    wr32(gaddr::kCurrentLevel, kCustomLevel);
    s_on = true;
    call(gfn::MissionLoop, kLevelRunExit);  // GameFrame: the mission's frames, until it ends
    s_on = false;
    if (rd32(gaddr::kCurrentLevel) == kCustomLevel) wr32(gaddr::kCurrentLevel, u32(host));
    else logf("cmission", "the current level is %u after the mission (left as it is)", rd32(gaddr::kCurrentLevel));
    logf("cmission", "custom mission in l%02d ended: mode %u, won %u, quit %u", host, rd32(gaddr::kMainMode),
         rd8(g + 0x271), rd8(g + 0x21A));
    // the level ends after its last frame (as LevelUnload comes after the game's): level_end, then our systems' own
    // mission end (mod windows, spawns, AI, walkers...) while its objects still exist, before LevelRunEnd / LevelUnload
    s_ending = true;
    level::missionOver();
    packUseReport(host);
    modui::frame(c);
    lua::update::frame(c, 1.0 / 60.0, 0.0);

    c.r[3] = 1;
    call(gfn::RenderSplitMode, GA(0x7FC00458u));  // RenderSplitMode?(1)
    // (no next parts: a custom mission is one part)

    call(gfn::LevelRunEnd, GA(0x7FC004F4u));  // LevelRunEnd?
    call(gfn::LevelUnload, GA(0x7FC004F8u));  // LevelUnload (hle: hle_game.cpp)
    call(gfn::LevelRunEmpty, GA(0x7FC004FCu));
    call(gfn::LevelRunTeardown, GA(0x7FC00500u));
    call(gfn::AttractDemoActive, GA(0x7FC00504u));  // the attract demo?
    if (c.r[3] & 0xFF) {
        wr8(GA(0x800962EFu) /* r13-0x4AB1 */, 4);
        c.r[3] = 0;
        call(gfn::MusicPause, GA(0x7FC0051Cu));  // MusicPause
    }
    const u32 mode = rd32(g + 0x254);
    if (mode == 4) {
        wr32(g + 0x254, 3);
        wr32(g + 0x25C, 0);
        wr32(g + 0x264, 18);
    } else if (mode == 3) {
        wr32(g + 0x254, 7);
    }
    lua::endMap();  // (the player's own mods again)
    s_ending = false;
    c = saved;  // (LevelRun's registers as its caller left them; the game's memory keeps what the mission did)
}

}  // namespace cmission

namespace cmission {
// MissionStart 0x7FC002C0 (main-loop state 3; its hook is hle_game.cpp hle_MissionStart): a custom level starting (or
// restarted) in its host runs as a custom mission (above); every other mission is the game's own (false)
bool missionStart(Ctx& c) {
    const int host = level::launchHost();
    if (host < 0 || int(rd32(gaddr::kMission)) != host) return false;
    customMissionRun(c, host);
    return true;
}
}  // namespace cmission

// LevelSpawnSetup? 0x7FC1DED4 (hle; LevelInitSystems, r3 kept for it): finds the part pack's "dat" (the level file),
// makes its offsets pointers and builds the records' grid. A bare custom level's (above) is emptied first
void hle_LevelSpawnSetup(Ctx& c) {
    cmission::s_bareRecords = 0;
    if (cmission::s_init && level::bareLevel()) {
        const Ctx saved = c;
        c.r[1] = (c.r[1] - 0x20u) & ~0xFu;  // (a frame of our own for the size out)
        wr32(c.r[1], saved.r[1]);
        const u32 sizeAt = c.r[1] + 0x10;
        wr32(sizeAt, 0);
        c.r[3] = GA(0x80092E10u);  // "dat" (r13-32656 on the USA disc; the European and Japanese small data differ)
        c.r[4] = sizeAt;
        c.lr = GA(0x7FC1DF08u);
        gfn::PackFileFind(c);  // PackFileFind?(name, size out)
        const u32 dat = c.r[3], size = rd32(sizeAt);
        c = saved;
        if (dat && size >= 0x7C && size < 0x4000000) {
            cmission::bareDat(dat, size);
            if (level::debrisWanted()) cmission::addDebrisField(c, dat, size);
        } else logf("cmission", "bare level: no level file found (%08X, %u bytes): the template's is used", dat, size);
    }
    gfn::LevelSpawnSetup_orig(c);
}

// LevelRecordsInit? 0x7FC1EF50 (hle; LevelSpawnSetup's end): besides the per-object lists it makes the pool of 28-byte
// nodes for level objects that go dormant (+0x14C, free list +0x118 / +0x11C, free count +0x144), one node per record of
// the level file (dat +0x00). An object made from a level record (world.spawn's are copies of records) takes one when it
// is removed (7FC1FC1C, e.g. ObjectDeleteAll at LevelUnload) and there is no check for an empty pool: with a bare level's
// 3 kept records the 4th removal read node 0 (crash 2026-12-10_06-02-06, leaving the trailer mission). So the pool keeps
// the template's own size, as before the level file was emptied: the count reads the original while it is made.
void hle_LevelRecordsInit(Ctx& c) {
    const u32 dat = rd32(GA(0x7FDECF10u));
    const u32 kept = dat ? rd32(dat) : 0;
    if (cmission::s_init && cmission::s_bareRecords > kept) {
        wr32(dat, cmission::s_bareRecords);
        gfn::LevelRecordsInit_orig(c);
        wr32(dat, kept);
        logf("cmission", "bare level: %u dormant-object nodes (the template's record count; %u records kept)", cmission::s_bareRecords, kept);
        return;
    }
    gfn::LevelRecordsInit_orig(c);
}

// ResourceLoad 0x7FD5A0B4 (hle; name r3 "lNN/PP", alias r4, flags r5, callback r6): while CustomMissionRun is in
// LevelInitSystems, a bare level's two packs come trimmed (cmission::trimmedLoad above). Only the plain form
// LevelInitSystems uses (flags 1 register / 2 queued, no callback); anything else is the game's.
void hle_ResourceLoad(Ctx& c) {
    if (cmission::s_init && level::bareLevel() && !c.r[6] && (c.r[5] & 1) && !(c.r[5] & 8)) {
        std::string name, alias;
        for (u32 i = 0; i < 32 && rd8(c.r[3] + i); i++) name += char(rd8(c.r[3] + i));
        for (u32 i = 0; i < 31 && rd8(c.r[4] + i); i++) alias += char(rd8(c.r[4] + i));
        int level = -1, part = -1, n = 0;
        if (sscanf(name.c_str(), "l%d/%d%n", &level, &part, &n) == 2 && n == int(name.size()) && name.size() == 6 &&
            level == int(rd32(gaddr::kCurrentLevel)) && cmission::trimmedLoad(c, level, part, alias))
            return;
    }
    gfn::ResourceLoad_orig(c);
}

// PackFileFind? 0x7FD5A8A4 (hle; name r3, size out r4) -> the file's data in the loaded packs, 0 none: while a custom
// level loads or runs, which pack each file came from is noted (cmission::notePackUse, the trimmed-pack research)
void hle_PackFileFind(Ctx& c) {
    const u32 name = c.r[3];
    gfn::PackFileFind_orig(c);
    const u32 p = c.r[3];
    if (!p || (level::launchHost() < 0 && !cmission::s_ending)) return;
    std::string file;
    for (u32 i = 0; i < 64 && rd8(name + i); i++) file += char(rd8(name + i));
    // the pack whose data holds it: the node ([r13-0x4AF8] list: +0 next, +0xC data, +0x18 alias) with the highest
    // data start not past it
    u32 best = 0, bestData = 0;
    for (u32 n = rd32(GA(0x800962A8u) /* r13-0x4AF8 */), k = 0; n && k < 256; n = rd32(n), k++) {
        const u32 data = rd32(n + 0x0C);
        if (data && data <= p && data >= bestData) best = n, bestData = data;
    }
    std::string alias = "?";
    if (best) {
        alias.clear();
        for (u32 i = 0; i < 31 && rd8(best + 0x18 + i); i++) alias += char(rd8(best + 0x18 + i));
    }
    cmission::notePackUse('f', file, alias);
}

// hooks.txt "wrap" functions (the recompiler calls these around them): while a custom mission's frames run, the
// current level reads the host's number inside them (their tables have no row 99); the token says whether this call
// changed it (the outermost wrapped call only).
//
// The Empire side (2026-12-18, thread "Fix Empire-side wingmen in custom levels"): the game has no side switch, a
// few functions pick the Imperial way by the level number alone (16 / 17, the Vader levels; decode-1212 item 52).
// While the custom mission's player flies for the Empire (level.json player.side "imperial" / player.set_team, team 2
// at craft +8) these read 16 instead of the host's number:
//   WingmanHitChatter? 7FCE9350  the voice when you hit a wingman: the Imperial pilots' lines, not the Rebels'
//   IsEmpireLevel?     7FC62748  TIE / Vader missiles home with kind 0x2A (as on the Vader levels), not 9
// They are called from inside other wrapped functions too (OBJtie*::Damage 7FCF70A4 -> ... -> WingmanHitChatter?),
// where the level already reads the host's: then it reads 16 for the inner call and the host's again after it.
namespace {
constexpr u32 kEmpireLevel = 16;
bool sideFunction(u32 fn) { return fn == GA(0x7FCE9350u) || fn == GA(0x7FC62748u); }
bool imperialPlayer() {
    const u32 craft = rd32(gaddr::kPlayer);
    return guestPtr(craft) && rd32(craft + 8) == 2;
}
}  // namespace
u32 wrapEnter(Ctx&, u32 fn) {
    if (!cmission::s_on) return 0;
    const u32 now = rd32(gaddr::kCurrentLevel);
    const bool side = sideFunction(fn) && imperialPlayer();
    if (now == cmission::kCustomLevel) {
        wr32(gaddr::kCurrentLevel, side ? kEmpireLevel : u32(cmission::s_host));
        return side ? 3 : 1;  // (3: 16 written over 99)
    }
    if (side && int(now) == cmission::s_host) {  // (inside another wrapped function)
        wr32(gaddr::kCurrentLevel, kEmpireLevel);
        return 2;  // (2: 16 written over the host's)
    }
    return 0;
}
void wrapLeave(Ctx& c, u32 fn, u32 token) {
    if (fn == GA(0x7FC07E54u)) env::sunLevelLights(c.r[3]);  // (LevelLightDirs?: the sun position, environment.cpp)
    // (a function that changed the level itself keeps its change)
    if (!token || !cmission::s_on) return;
    const u32 now = rd32(gaddr::kCurrentLevel);
    if (token == 1 && int(now) == cmission::s_host) wr32(gaddr::kCurrentLevel, cmission::kCustomLevel);
    else if (token == 3 && now == kEmpireLevel) wr32(gaddr::kCurrentLevel, cmission::kCustomLevel);
    else if (token == 2 && now == kEmpireLevel) wr32(gaddr::kCurrentLevel, u32(cmission::s_host));
}

}  // namespace rt
