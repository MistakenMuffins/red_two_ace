// The custom award screen (award_screen.h). Each step names the game's own instruction it copies
// (MissionCompleteScreen::Enter 7FD7381C, MissionFailedScreen::Enter 7FD74D44, MissionResultScreen::Update 7FD74C5C;
// static read of main.dol, 2026-12-02).
#include <cmath>
#include "award_screen.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "mission_select.h"
#include "nav.h"
#include "runtime.h"
#include "sound_memory.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace rt::award {
namespace {

// ---- the game's pieces (named in debug\functionNames.txt with this file) -----------------------------------
constexpr auto& ResultScreenRedMovie = gfn::ResultScreenRedMovie;  // (menu+0x6744): the result screens' red background movie

// ---- the menu object (lua_menu.cpp has the full list) ------------------------------------------------------
constexpr u32 kPending = 0x00, kCursor = 0x23, kRowsEnd = 0x24, kFirstRow = 0x25, kPage = 0x3E;
constexpr u32 kSlotSize = 0x6C;
constexpr u32 kSlots = 0x3B80, kSlotsUsed = 0x3BA4, kPressed = 0x6699, kFlash = 0x6718, kMovie = 0x6744;
constexpr u8 kNoScreenChange = 0x26;
constexpr u8 kButtonA = 0x10, kButtonB = 0x20, kButtonStart = 0x40;

// ---- screens, music, sounds --------------------------------------------------------------------------------
constexpr u32 kSelectMission = 27, kMainMenu = 4;
// MusicPlay(group, song, volume, 0, fade f1 0): 7FD73868 (won, Level Complete) / 7FD74D6C (lost, Mission Failed)
constexpr u32 kWinGroup = 0x7A, kWinSong = 0x77, kLoseGroup = 0x7C, kLoseSong = 0x79, kVolume = 0x7F;
constexpr u32 kSfxSelect = 0x1E1, kSfxVolume = 0x40;
// the result screens' backdrop: TitleScreenSetup(menu, 0x1E, 0x0A, 0x18, 1) (7FD73954)
constexpr u32 kBackdropA = 0x1E, kBackdropB = 0x0A, kBackdropC = 0x18, kBackdropFlag = 1;
constexpr u32 kBackgroundClip = 0x15;  // MenuVideoSet: a random clip, as every result screen (7FD739F8)

// ---- the row -----------------------------------------------------------------------------------------------
// The main menu's item style (its text key) and scale (r2-0x3284, 0.8: also what 28's banner uses, 7FD73914),
// centred (align 3) at the middle of the screen, low (28's banner is at 320, 170; the 640 x 448 layout)
constexpr gaddr::GameAddr kItemKey = gaddr::kMainMenuItemKey;
constexpr gaddr::GameAddr kItemScale{0x8009B79Cu};  // (r2-0x3284 on the USA disc)
constexpr float kRowX = 320.f, kRowY = 360.f;
// TextSetAlign 7FD3E9C0 on this screen (measured 2026-12-16, BUGS-AND-FIXES 2.105): 2 = the text's middle at x, 3 =
// its right edge at x (lua_menu.cpp names them the other way round)
constexpr u32 kAlignCenter = 2;
// the mod's texts: the title (gold, larger) high up, the lines under it; a stat's label left, its value right
constexpr float kTitleY = 115.f, kTitleScale = 1.0f;
constexpr float kLinesY = 170.f, kLineStep = 24.f, kLineScale = 0.6f;
constexpr float kLabelX = 150.f, kValueX = 490.f;
constexpr u32 kAlignLeft = 0, kAlignRight = 3;
constexpr u32 kMaxSlots = 15;  // (lua_menu.cpp kMaxSlots)
// a text for the game's text code, copied from here (runtime.h kPortScratch: lua_menu.cpp uses +0x200..+0x6FF, the medal requirements +0x800..+0xC3C)
constexpr u32 kText = kPortScratch + 0xD00, kTextSize = 0x100;
constexpr u32 kBox = kText + kTextSize;  // TextGetBounds' 4 floats (min x, max x, min y, max y)

struct State {
    bool armed = false, won = false;
    bool shown = false, leaving = false;
    nav::Place ret;
    std::string level;
    Info info;
};
State s;

// the panel (award_screen.h Panel): set by enter() on the game's thread, read by the drawing each frame
std::mutex s_panelMu;
bool s_panelOn = false;
Info s_panelInfo;
bool s_panelWon = false;
std::string s_panelBack;
std::chrono::steady_clock::time_point s_panelAt;
std::atomic<bool> s_backClick{false};  // (the panel's BACK button, render thread -> update)
void setPanel(bool on) {
    std::lock_guard lk(s_panelMu);
    s_panelOn = on && s.info.rich();
    s_backClick = false;
    if (s_panelOn)
        s_panelInfo = s.info, s_panelWon = s.won, s_panelBack = nav::backText(s.ret), s_panelAt = std::chrono::steady_clock::now();
}


// A text slot, made as the game's screens make theirs (lua_menu.cpp makeSlot): the style of a text key
// (TextLookup), placed on the screen (MenuItemSetText r5 = 0), then the text (ASCII: the font has no other
// letters), shown, scaled, aligned, and in gold when asked (28's banner colour, 7FD7393C)
void makeText(Ctx& c, u32 m, u32 index, const std::string& text, float x, float y, float scale, u32 align, bool gold) {
    c.r[3] = kItemKey;
    gfn::TextLookup(c);
    const u32 style = c.r[3];
    const u32 slot = rd32(m + kSlots) + index * kSlotSize;
    c.r[3] = style, c.r[4] = slot, c.r[5] = 0;
    setF(c, 1, x), setF(c, 2, y);
    gfn::MenuItemSetText(c);
    u32 n = 0;
    for (; n < text.size() && n < kTextSize - 1; n++) {
        const u8 ch = u8(text[n]);
        wr8(kText + n, ch >= 0x20 && ch < 0x7F ? ch : u8('?'));
    }
    wr8(kText + n, 0);
    c.r[3] = slot, c.r[4] = kText;
    gfn::TextSetString8(c);
    c.r[3] = slot, c.r[4] = 1;
    gfn::TextSetVisible(c);
    c.r[3] = slot;
    setF(c, 1, scale);
    gfn::TextSetCharScale(c);
    c.r[3] = slot, c.r[4] = align;
    gfn::TextSetAlign(c);
    if (gold) {
        c.r[3] = slot, c.r[4] = 0, c.r[5] = 0xEB, c.r[6] = 0xD7, c.r[7] = 0x7D, c.r[8] = 0xFF;
        gfn::TextSetColor(c);
    }
}

// The mod's title and lines, after the row (slots 1..; never selected: rows are 0 only)
u32 makeInfo(Ctx& c, u32 m, const Info& info, u32 used) {
    if (!info.title.empty() && used < kMaxSlots)
        makeText(c, m, used++, info.title, kRowX, kTitleY, kTitleScale, kAlignCenter, true);
    float y = kLinesY;
    for (const Line& l : info.lines) {
        const u32 need = l.right.empty() ? 1 : 2;
        if (used + need > kMaxSlots) {
            logf("award", "no text slot left for \"%s\" (%u at most)", l.left.c_str(), kMaxSlots);
            break;
        }
        if (l.right.empty()) {
            makeText(c, m, used++, l.left, kRowX, y, kLineScale, kAlignCenter, false);
        } else {
            makeText(c, m, used++, l.left, kLabelX, y, kLineScale, kAlignLeft, false);
            makeText(c, m, used++, l.right, kValueX, y, kLineScale, kAlignRight, true);
        }
        y += kLineStep;
    }
    return used;
}

}  // namespace

void arm(bool won, const nav::Place& ret, const std::string& levelId, const Info& info) {
    s = State{};
    s.armed = true, s.won = won, s.ret = ret, s.level = levelId, s.info = info;
    logf("award", "%s %s: the award screen comes next (back to %s)", levelId.c_str(), won ? "won" : "lost", nav::placeName(ret).c_str());
}

bool shown() { return s.shown; }

bool panel(Panel& out) {
    std::lock_guard lk(s_panelMu);
    if (!s_panelOn) return false;
    out.won = s_panelWon;
    out.info = s_panelInfo;
    out.back = s_panelBack;
    out.since = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_panelAt).count();
    return true;
}

void pressBack() { s_backClick = true; }

// ---- MissionCompleteScreen::Enter 7FD7381C, the screen only ------------------------------------------------
bool enter(Ctx& c, u32 m, int screen) {
    if (screen != kScreen || !s.armed) {
        if (s.armed) logf("award", "screen %d opened before the award screen: dropped", screen);
        s.armed = false, s.shown = false;
        setPanel(false);
        return false;
    }
    s.armed = false, s.shown = true, s.leaving = false;
    // (7FD73840: Strike at the Core's ending path, progress +0x658 0x200 -> screen 32: not a custom level's)
    // 7FD73860: the red background movie
    c.r[3] = m + kMovie;
    ResultScreenRedMovie(c);
    // 7FD73868 / 7FD74D6C: the jingle (sound_memory.cpp: any song may play)
    const u32 group = s.won ? kWinGroup : kLoseGroup, song = s.won ? kWinSong : kLoseSong;
    soundmem::allowSong(group, song);
    c.r[3] = group, c.r[4] = song, c.r[5] = kVolume, c.r[6] = 0;
    setF(c, 1, 0.f);
    gfn::MusicPlay(c);
    // 7FD73954: the result screens' backdrop (here before the row, as lua_menu.cpp's screens)
    c.r[3] = m, c.r[4] = kBackdropA, c.r[5] = kBackdropB, c.r[6] = kBackdropC, c.r[7] = kBackdropFlag;
    gfn::TitleScreenSetup(c);
    // (7FD73880..7FD73950 the MISSION COMPLETE banner; 7FD7396C..7FD73990 the 4 s hop to screen 30; 7FD73994 the
    // pilot upgrades; 7FD73998..7FD739EC unlocks; 7FD739F4 7FD73A20 the tally, medal and card save: not copied)
    // the way back, the only row (slot 0), then the mod's title and lines
    // (right-aligned, so the row's icon goes after the text, as on the game's screens; then moved right by half its
    // width so the text is centred)
    // (the richer panel draws its own title and BACK button: the row stays, blank, so the menu works as before)
    const bool rich = s.info.rich();
    const std::string back = rich ? std::string(" ") : nav::backText(s.ret);
    const float rowScale = bflt(rd32(kItemScale));
    makeText(c, m, 0, back, kRowX, kRowY, rowScale, kAlignRight, false);
    c.r[3] = rd32(m + kSlots), c.r[4] = kBox, c.r[5] = kBox + 4, c.r[6] = kBox + 8, c.r[7] = kBox + 12;
    gfn::TextGetBounds(c);
    const float width = std::fabs(bflt(rd32(kBox + 4)) - bflt(rd32(kBox)));
    if (width > 0.f && width < 640.f) {
        c.r[3] = rd32(m + kSlots);
        setF(c, 1, width / 2.f), setF(c, 2, 0.f);
        gfn::TextMove(c);
    }
    Info texts = s.info;
    if (rich) texts.lines.clear(), texts.title.clear();
    wr8(m + kSlotsUsed, u8(makeInfo(c, m, texts, 1)));
    setPanel(true);
    wr8(m + kFirstRow, 0);
    wr8(m + kRowsEnd, 1);
    wr8(m + kCursor, 0);
    c.r[3] = m;
    gfn::MenuSelectionChanged(c);  // (as every screen's Enter ends)
    // 7FD739F8: a new background clip
    c.r[3] = m, c.r[4] = kBackgroundClip;
    gfn::MenuVideoSet(c);
    logf("award", "%s: award screen (%s)", s.level.c_str(), s.won ? "won" : "lost");
    return true;
}

// ---- MissionResultScreen::Update 7FD74C5C's A (screen 28's own Update does nothing) ---------------------------
bool update(Ctx& c, u32 m, int screen) {
    if (screen != kScreen || !s.shown) {
        if (s.shown) setPanel(false);
        s.shown = false;
        return false;
    }
    if (s.leaving || rd8(m + kPending) != kNoScreenChange) return true;
    const bool clicked = s_backClick.exchange(false);  // (the panel's BACK button)
    if (!clicked && !(rd8(m + kPressed) & (kButtonA | kButtonStart | kButtonB))) return true;
    s.leaving = true;
    setPanel(false);
    // 7FD74CC4..7FD74CE4: the select sound and the row's flash
    c.r[3] = kSfxSelect, c.r[4] = kSfxVolume;
    gfn::SfxPlay(c);
    c.r[3] = m + kFlash, c.r[4] = rd8(m + kCursor), c.r[5] = 1, c.r[6] = rd8(m + kPage);
    gfn::MenuCursorUpdate(c);
    // 7FD74CF0: on to Select Mission (27), whose Enter starts the briefing room (main mode 2). The Custom
    // Missions room is armed first, so the room's hooks build it there instead (mission_select.h).
    u32 to = kSelectMission;
    if (s.ret.kind == "missions") missionsel::armReturn();
    else if (s.ret.kind == "menu") to = kMainMenu, nav::toMenu(s.ret);  // (the main menu, then on to the page)
    c.r[3] = m, c.r[4] = to, c.r[5] = 0;
    gfn::TitleGoToScreen(c);
    logf("award", "%s: leaving the award screen to %s", s.level.c_str(), nav::placeName(s.ret).c_str());
    return true;
}

}  // namespace rt::award
