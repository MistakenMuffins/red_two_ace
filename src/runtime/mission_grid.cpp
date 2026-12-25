// The endless mission select grid: a 13-column window onto a longer list (mission_grid.h).
#include "mission_grid.h"
#include "game_addrs.h"

#include "custom_level.h"
#include "game_funcs.h"
#include "lang.h"
#include "lua_pause.h"
#include "mission_previews.h"
#include "runtime.h"
#include "tunables.h"

#include <array>
#include <string>
#include <vector>

namespace rt::missiongrid {
namespace {

constexpr gaddr::GameAddr kGrid{0x7FDE6990u};       // 2 rows x 13 columns, 8-byte cells, row stride 0x68
constexpr u32 kRowStride = 0x68, kCellSize = 8;
constexpr int kCols = 13;
constexpr gaddr::GameAddr kCursorCol{0x80096384u};  // s32 (r13-0x4A1C)
constexpr gaddr::GameAddr kCursorRow{0x80096388u};  // u8 (r13-0x4A18)
constexpr gaddr::GameAddr kSelectState{0x8009639Cu};  // r13-0x4A04: 0 grid, 2 buy prompt, 3 craft select, 4 grid with panels
constexpr gaddr::GameAddr kPanelLastCol{0x800963B0u};  // r13-0x49F0: the column the mission name text was made for
constexpr gaddr::GameAddr kPanelScroll{0x7FE1EB34u};   // float +0: 39 per column, eased toward the cursor (7FD85F30); +4 the row's
constexpr float kColumnWidth = 39.f, kRowHeight = -27.f;
// the mission name keys by level (MissionSelectUpdate 7FD81684 looks up [0x7FDE6948 + level x 4]); 13 and 14 are 0
constexpr gaddr::GameAddr kNameKeys{0x7FDE6948u};
// A custom cell is level 13 (no mission of the game's: no briefing voice, no name key): its name key points at ours,
// and TextLookup gives back our entry for it (the key, then UTF-16 text at +0x94, as the game's entries). Port arena
// +0x7C000 .. +0x7C400 (custom_level.cpp has up to +0x7C000), saved in states.
constexpr u8 kCustomLevel = 13;
constexpr u32 kKey = kPortArena + 0x7C000u, kEntry = kKey + 0x40u, kEntryText = 0x94u, kEntryChars = 0x100u;
// a copy of a mission's next-part entry with the hangar a grid level asked for (hle_MissionNextPart)
constexpr u32 kNextPart = kPortArena + 0x7C300u, kNextPartSize = 20u;
static_assert(kEntry + kEntryText + kEntryChars * 2 + 2 <= kNextPart && kNextPart + kNextPartSize <= kPortArena + 0x7C400u &&
              kPortArena + 0x7C400u <= kPortScratch);
constexpr gaddr::GameAddr kMainMode = gaddr::kMainMode;   // 1: LevelLoad runs the craft select hangar next, 3: straight into the mission
constexpr gaddr::GameAddr kSelectBusy{0x80096394u};  // r13-0x4A0C: set while the mission select is leaving
constexpr const char kKeyName[] = "aceloader/grid/custom_mission";
static_assert(sizeof(kKeyName) <= 0x40);

RT_TUNE(kTestCopies, "mission_grid", "test_copies", 0.f, 0.f, 20.f, 1.f,
        "test only: copies of the Training column put left of it, to try the endless grid (0 = off)");

// one column: row 0 and row 1 cells, as the grid holds them
using Column = std::array<u8, kCellSize * 2>;
struct Slot {
    Column cells{};
    std::array<int, 2> custom{-1, -1};  // index in s_levels of a custom cell in that row, else -1
};

std::vector<Slot> s_list;          // every column, left to right
std::array<Column, kCols> s_game;  // the game's 13 columns as it made them (the save's layout)
std::vector<level::GridLevel> s_levels;
int s_first = 0;      // the list column shown in grid column 0
int s_gameFirst = 0;  // the list column of the game's own column 0
bool s_active = false;      // (the game's mission select is up and the list is built)
bool s_customs = false;     // custom cells are in the list (the name key is ours)
std::string s_lastPicked;   // the custom level last launched from the grid: the cursor goes back to it
// a pick on its way out of the mission select: the frame it was made, and where its cell is (it holds the host's level)
bool s_pending = false, s_pickFrame = false;
int s_pickCol = 0, s_pickRow = 0;

u32 cellAt(int row, int col) { return kGrid + u32(row) * kRowStride + u32(col) * kCellSize; }

Column readColumn(int col) {
    Column c{};
    for (int row = 0; row < 2; row++)
        for (u32 i = 0; i < kCellSize; i++) c[size_t(row) * kCellSize + i] = u8(rd8(cellAt(row, col) + i));
    return c;
}
void writeColumn(int col, const Column& c) {
    for (int row = 0; row < 2; row++)
        for (u32 i = 0; i < kCellSize; i++) wr8(cellAt(row, col) + i, c[size_t(row) * kCellSize + i]);
}
u32 cellState(const Column& c, int row) {
    const size_t o = size_t(row) * kCellSize;
    return u32(c[o]) << 24 | u32(c[o + 1]) << 16 | u32(c[o + 2]) << 8 | u32(c[o + 3]);
}
// a custom cell: playable, level 13, no cost, that picture slot
void setCustomCell(Column& c, int row, u8 picture) {
    const size_t o = size_t(row) * kCellSize;
    for (u32 i = 0; i < kCellSize; i++) c[o + i] = 0;
    c[o + 3] = 3, c[o + 4] = kCustomLevel, c[o + 6] = picture;
}

// the grid's cells back into the list (buying a mission changes a state)
void syncFromGrid() {
    for (int col = 0; col < kCols; col++) s_list[size_t(s_first + col)].cells = readColumn(col);
}
void showWindow(int first) {
    s_first = first;
    for (int col = 0; col < kCols; col++) writeColumn(col, s_list[size_t(first + col)].cells);
}
// the game's 13 columns in their own places, as the game knows them (our cells under its missions taken out)
void showGameLayout() {
    syncFromGrid();
    for (int col = 0; col < kCols; col++) {
        const Slot& s = s_list[size_t(s_gameFirst + col)];
        Column c = s.cells;
        for (int row = 0; row < 2; row++)
            if (s.custom[size_t(row)] >= 0)
                for (u32 i = 0; i < kCellSize; i++)
                    c[size_t(row) * kCellSize + i] = s_game[size_t(col)][size_t(row) * kCellSize + i];
        writeColumn(col, c);
    }
}
bool changed() { return s_first != s_gameFirst || s_customs; }

// slides the window by `by` columns (-1: one more column on the left shows) and keeps the screen where it was
void slide(int by) {
    syncFromGrid();
    showWindow(s_first + by);
    wr32(kCursorCol, u32(s32(rd32(kCursorCol)) - by));
    wr32(kPanelLastCol, u32(s32(rd32(kPanelLastCol)) - by));
    wr32(kPanelScroll, fbits(bflt(rd32(kPanelScroll)) - float(by) * kColumnWidth));
}

// the cursor sits on an end of the grid while the list goes on that way: slide one column
void keepCursorInside() {
    const s32 col = s32(rd32(kCursorCol));
    if (col <= 0 && s_first > 0) slide(-1);
    else if (col >= kCols - 1 && s_first + kCols < int(s_list.size())) slide(+1);
}

// the custom level under the cursor (index in s_levels), or -1
int cursorCustom() {
    const s32 col = s32(rd32(kCursorCol));
    const u32 row = rd8(kCursorRow);
    if (col < 0 || col >= kCols || row > 1) return -1;
    return s_list[size_t(s_first + col)].custom[row];
}

// the picture slot of an original mission's cell (by its level), else Training's
u8 pictureOf(int level) {
    for (const Column& c : s_game)
        for (int row = 0; row < 2; row++)
            if (cellState(c, row) != 0 && c[size_t(row) * kCellSize + 4] == level) return c[size_t(row) * kCellSize + 6];
    return s_game[0][6];
}
// a custom level's picture: its own (preview.movie or thumbnail.png: mission_previews.h), else its host's
u8 pictureFor(const level::GridLevel& g) {
    const u8 host = pictureOf(g.host);
    const int own = previews::slotFor(g.id, g.thumbnail, host);
    return own >= 0 ? u8(own) : host;
}

void buildList() {
    s_list.clear();
    previews::reset();
    s_levels = level::gridLevels();
    for (int col = 0; col < kCols; col++) s_game[size_t(col)] = readColumn(col);
    std::vector<Slot> game(kCols), left;
    for (int col = 0; col < kCols; col++) game[size_t(col)].cells = s_game[size_t(col)];
    for (size_t i = 0; i < s_levels.size(); i++) {
        const level::GridLevel& g = s_levels[i];
        // a flagged level under an original mission: that mission's column, row 1, when that cell is the game's hidden
        // one; shown once the mission above is playable. A taken spot puts it left of Training instead.
        bool placed = false;
        if (g.below >= 0) {
            for (int col = 0; col < kCols; col++) {
                Slot& s = game[size_t(col)];
                if (cellState(s.cells, 0) == 0 || s.cells[4] != g.below) continue;
                if (cellState(s.cells, 1) != 0 || s.custom[1] >= 0) {
                    logf("missions", "mission grid: %s: the spot under l%02d is taken; it goes left of Training", g.id.c_str(), g.below);
                    break;
                }
                if (cellState(s.cells, 0) == 3) setCustomCell(s.cells, 1, pictureFor(g));
                s.custom[1] = int(i);
                placed = true;
                break;
            }
            if (!placed) logf("missions", "mission grid: %s: no spot under l%02d; it goes left of Training", g.id.c_str(), g.below);
        }
        if (placed) continue;
        Slot s;
        setCustomCell(s.cells, 0, pictureFor(g));
        s.custom[0] = int(i);
        left.push_back(s);
    }
    // (test) copies of the Training column, its row 1 left hidden
    for (int i = 0; i < int(kTestCopies); i++) {
        Slot s;
        for (u32 b = 0; b < kCellSize; b++) s.cells[b] = s_game[0][b];
        left.push_back(s);
    }
    // left of Training: the first level next to it, the next one left of that
    s_list.assign(left.rbegin(), left.rend());
    s_gameFirst = int(s_list.size());
    s_list.insert(s_list.end(), game.begin(), game.end());
    s_first = s_gameFirst;
    s_customs = !s_levels.empty();
}

// back from a custom level picked here: the cursor on it again, the window around it
void cursorToLastPicked() {
    const std::string id = s_lastPicked;
    s_lastPicked.clear();
    if (id.empty()) return;
    for (int col = 0; col < int(s_list.size()); col++)
        for (int row = 0; row < 2; row++) {
            const int k = s_list[size_t(col)].custom[size_t(row)];
            if (k < 0 || s_levels[size_t(k)].id != id || cellState(s_list[size_t(col)].cells, row) != 3) continue;
            int first = col - kCols / 2;
            if (first > int(s_list.size()) - kCols) first = int(s_list.size()) - kCols;
            if (first < 0) first = 0;
            showWindow(first);
            wr32(kCursorCol, u32(col - first));
            wr8(kCursorRow, u8(row));
            wr32(kPanelScroll, fbits(float(col - first) * kColumnWidth));
            wr32(kPanelScroll + 4, fbits(row ? kRowHeight : 0.f));
            return;
        }
}

}  // namespace

void afterInit() {
    level::dropGridLaunch("back on the mission select");  // (out of the hangar with B)
    s_pending = s_pickFrame = false;
    buildList();
    s_active = true;
    showWindow(s_first);  // (with our cells under the originals)
    if (s_customs) {
        for (u32 i = 0; i < sizeof(kKeyName); i++) wr8(kKey + i, u8(kKeyName[i]));
        wr32(kNameKeys + kCustomLevel * 4, kKey);
    }
    cursorToLastPicked();
    keepCursorInside();
    if (s_list.size() > size_t(kCols) || s_customs)
        logf("missions", "mission grid: %d columns (%d left of Training), %d custom levels", int(s_list.size()), s_gameFirst,
             int(s_levels.size()));
}

void afterUpdate() {
    if (!s_active) return;
    const u32 state = rd32(kSelectState);
    if (s_pickFrame) {
        // a hangar by name: LevelLoad runs it even for a host that goes straight in (MissionLookup mode 3)
        s_pickFrame = false;
        if (level::gridHangar() >= 0) wr32(kMainMode, 1);
    } else if (s_pending && state == 0 && rd8(kSelectBusy) == 0) {
        // taken back (B out of the craft select): the cell is a custom cell again
        s_pending = false;
        level::dropGridLaunch("taken back on the mission select");
        wr8(cellAt(s_pickRow, s_pickCol) + 4, kCustomLevel);
        s_lastPicked.clear();
    }
    if (state != 0 && state != 4) return;  // (only while moving over the grid)
    keepCursorInside();
}

void beforeExit() {
    if (!s_active) return;
    if (changed()) showGameLayout();
    if (s_customs) wr32(kNameKeys + kCustomLevel * 4, 0);
    s_active = false;
}

Pick pick() {
    if (!s_active || s_pending) return Pick::None;
    const int k = cursorCustom();
    if (k < 0) return Pick::None;
    const level::GridLevel& g = s_levels[size_t(k)];
    if (const std::string why = level::loadFromGrid(g.id); !why.empty()) {
        logf("missions", "mission grid: %s can't start: %s", g.id.c_str(), why.c_str());
        return Pick::Refused;
    }
    // the game's own launch takes the cell's level: the host's, so it goes into the host (custom_mission.cpp then runs
    // the custom level in it), through the host's craft select and hangar unless the level says otherwise
    s_pickCol = s32(rd32(kCursorCol)), s_pickRow = int(rd8(kCursorRow));
    wr8(cellAt(s_pickRow, s_pickCol) + 4, u8(g.host));
    s_lastPicked = g.id;
    s_pending = s_pickFrame = true;
    const bool straight = g.hangar == level::kHangarNone || g.hangar == level::kHangarCustom;
    logf("missions", "mission grid: %s picked (host l%02d, %s)", g.id.c_str(), g.host,
         straight ? (g.hangar == level::kHangarCustom ? "a custom hangar is not there yet: straight in" : "straight in")
         : g.hangar == level::kHangarRegular ? "the host's own hangar" : "hangar by name");
    return straight ? Pick::LaunchStraight : Pick::Launch;
}

}  // namespace rt::missiongrid

namespace rt {
using namespace missiongrid;

// MissionGridToMasks 7FD7F870 (&playable r3, &visible r4): the save's unlock masks from the grid, by grid position.
// With the window slid or our cells in it, the game's 13 columns go back in their places for the call.
void hle_MissionGridToMasks(Ctx& c) {
    if (!s_active || !changed()) {
        gfn::MissionGridToMasks_orig(c);
        return;
    }
    const int shown = s_first;
    showGameLayout();
    gfn::MissionGridToMasks_orig(c);
    showWindow(shown);
}

// MissionNextPart? 7FC086BC (from LevelLoad: -> the mission's next-part entry 0x7FDBC27C + mission x 20: +0 the next level,
// the craft select hangar l18-l21, +4 its variant, +8 the craft mask; it writes +0 / +4 to 0x7FDE8264 / 0x7FDE8268).
// A grid level with a hangar by name gets a copy of its host's entry with that hangar (the variant one of the game's
// missions in it uses; the host's craft mask kept).
void hle_MissionNextPart(Ctx& c) {
    gfn::MissionNextPart_orig(c);
    const int hangar = level::gridHangar();
    if (hangar < 0 || c.r[3] < 0x7FC00000u) return;
    constexpr u32 kVariant[4] = {4, 0, 0, 7};  // l18 Hoth (l03), l19 Mon Cal (l02), l20 Yavin (l01), l21 Vader (l16)
    for (u32 i = 0; i < kNextPartSize; i += 4) wr32(kNextPart + i, rd32(c.r[3] + i));
    wr32(kNextPart, u32(hangar)), wr32(kNextPart + 4, kVariant[hangar - 18]);
    wr32(GA(0x7FDE8264u), u32(hangar)), wr32(GA(0x7FDE8268u), kVariant[hangar - 18]);
    c.r[3] = kNextPart;
    logf("missions", "mission grid: craft select in hangar l%02d", hangar);
}

// TextLookup 7FD58DD8 (key r3) -> the text entry: our custom cells' name key gives the name of the custom level under
// the cursor (the mission select makes the name text when the cursor moves onto a cell); the pause menu's own
// texts come from lua_pause.cpp (textFor).
void hle_TextLookup(Ctx& c) {
    if (c.r[3] != kKey || !s_active) {
        if (const u32 e = lua::pause::textFor(c.r[3])) c.r[3] = e;  // (the pause menu's own texts)
        else gfn::TextLookup_orig(c);
        return;
    }
    const int k = cursorCustom();
    const std::string text = lang::fold(k >= 0 ? s_levels[size_t(k)].name : std::string());  // (the game's font: no accents)
    for (u32 i = 0; i < kEntryText; i++) wr8(kEntry + i, i < sizeof(kKeyName) ? u8(kKeyName[i]) : 0);
    u32 n = 0;
    for (; n < text.size() && n < kEntryChars; n++) wr16(kEntry + kEntryText + n * 2, u8(text[n]));
    wr16(kEntry + kEntryText + n * 2, 0);
    c.r[3] = kEntry;
}

}  // namespace rt
