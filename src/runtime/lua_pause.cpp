// Lua mods in the game's own pause menu (START in a mission): rows added to its first page and pages
// of the mods' own, made of the game's own pause menu rows so they look and behave like the rest.
//
//   pause.add({text = "SWAP SHIP", on_select = fn, close = true})       a row on the first page
//   pause.add({text = "MOD OPTIONS", page = "mod_options"})             a row that opens a page
//   pause.page("mod_options", {title = "MOD OPTIONS", rows = {
//       {text = "AUTO FIRE", choices = {"OFF", "ON"}, value = 1, on_change = fn(value, choice)},
//       {text = function() return "SHIELDS " .. n end, on_select = fn},
//   }})
//   pause.remove(id), pause.open(page), pause.close(), pause.is_open(), pause.shown()
//   pause.set_emblem("empire_emblem" [, {fit = false}]) / pause.set_emblem(nil), pause.get_emblem()   (pause_emblem.h)
//   events.on("pause_open", fn), events.on("pause_close", fn), events.on("pause_quit", fn) (true: takes YES over)
// The first page always ends with our own row, QUIT TO DESKTOP: a YES / NO page (NO selected), then quitToDesktop.
//
// How the game's pause menu works (PauseMenuOpen 0x7FCDADEC, PauseMenuClose 0x7FCDAFE0, PauseMenuUpdate
// 0x7FCD9888, PauseMenuBuild 0x7FCD90B4, state 0x7FDF7E98; API\research\PAUSE-MENU.md):
//   item table 0x7FDCC7E0: 31 items of 0x1C bytes (+0 x, +4 y in 640x480, +8 scale, +0xC 2, +0x10 colour,
//     +0x14 text key after "PauseMenu/", +0x18 the text object while shown); an item's id is its index.
//   a page: rows of 16 bytes (+0 selectable, +1 variants - 1, +4.. item ids), ended by item id 0x1F.
//     Main 0x7FDCCB44, Game settings 0x7FDCCBA4, Sound settings 0x7FDCCC34, Abort 0x7FDCCCA4.
//   PauseMenuBuild(page, item): takes the old page's texts away, makes each row's text (TextLookup +
//     MakeText 0x7FD59020 at x, y) and selects the row holding `item`. state +0xC page, +0x10 cursor row,
//     +0x14 selected item, +0x138 open (0 -> 1 opening, 1 open, -1 closing), +0x13C the texts' opacity.
//   PauseMenuUpdate: down / up move the cursor; left / right 0x7FCDBA2C / 0x7FCDBBDC change a choice;
//     B (pad 0x200) goes back (Game / Sound -> Main, else Main with CONTINUE); A 0x7FCDBA08 runs the
//     selected item's code (jump table 0x7FDCCEEC by id: 2 CONTINUE, 3 ABORT, 5 / 6 the settings pages ...).
//
// What this file does: a page and its items are written to the port's arena, with item ids chosen so the
// game's `0x7FDCC7E0 + id * 0x1C` lands on them (ids past 30: the game's jump tables skip them, so its
// own code does nothing with them). Hooks (config/GSWE64/hooks.txt):
//   PauseMenuBuild   the Main page gets the mods' rows (a copy of it with them added), B on a mod's page
//                    goes back to the page it came from, and the rows' texts become the mods'.
//   PauseInputAccept / PauseInputLeft / PauseInputRight   on a mod's row: the press is the mod's (the game
//                    sees none), and it runs after the game's frame (PauseMenuUpdate).
//   PauseMenuUpdate  the mod rows' fade (the game fades its 31 items only) and the queued presses.
#include "control.h"
#include "custom_level.h"
#include "lua_menu.h"
#include "lua_pause.h"
#include "pause_emblem.h"
#include "pause_mouse.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "lang.h"
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

namespace rt {
namespace lua::pause {
namespace {

// ---- the game's pause menu -------------------------------------------------------------------------
constexpr gaddr::GameAddr kItems = gaddr::kPauseItems;
constexpr u32 kItemSize = 0x1Cu;
constexpr u32 kEnd = 0x1Fu;  // a page's last row
constexpr gaddr::GameAddr kMainPage = gaddr::kPauseMainPage;
constexpr gaddr::GameAddr kAbortPage{0x7FDCCCA4u, 0u};  // the abort page's rows (PAUSE-END-CHALLENGE.md)
constexpr u32 kItemQuitYes = 29;  // its YES (PauseMenuUpdate's quit, 0x7FCD9F60)
constexpr u32 kMainRows = 5;  // PAUSED, CONTINUE, ABORT (2 variants), GAME / SOUND SETTINGS
constexpr gaddr::GameAddr kState = gaddr::kPauseState;
constexpr gaddr::GameAddr kPage = kState + 0x0C, kCursor = kState + 0x10, kSelected = kState + 0x14, kFade = kState + 0x1C;
constexpr gaddr::GameAddr kOpen = kState + 0x138, kOpacity = kState + 0x13C;
constexpr u32 kItemTitle = 1, kItemContinue = 2, kItemBack = 19;  // (the styles our items copy)
constexpr u32 kTextOpacity = 0x2C;                                 // a text object's opacity (0x7FD3E9F8)
// PauseMenuBuild's callers
constexpr gaddr::GameAddr kRetBackToMain = gaddr::kRetPauseBackToMain;  // B on a page that is not Game / Sound / Abort
constexpr gaddr::GameAddr kRetClose = gaddr::kRetPauseClose;       // PauseMenuClose
constexpr u32 kSfxSelect = 0x1E1, kSfxVolume = 0x40;
// the y the Main page's rows have (CONTINUE, ABORT / ABORT TRAINING, GAME SETTINGS, SOUND SETTINGS)
constexpr u32 kMainItems[] = {2, 3, 4, 5, 6};
constexpr float kRowsTop = 320.f, kRowsBottom = 455.f, kRowStep = 25.f, kTitleY = 268.f;

// ---- ours, in the port's arena (kPortArena .. +0x70100 is hle_game.cpp's) -----------------------------
constexpr u32 kSlots = 10;                   // 0: the Main page with the added rows, 1-8: mods' pages, 9: QUIT TO DESKTOP
constexpr u32 kQuitSlot = kSlots - 1;
constexpr u32 kSlotRows = 18, kRowBytes = 16;
constexpr u32 kSlotItems = 16;               // per slot: 0 title, 1-14 rows, 15 BACK
constexpr u32 kMaxRows = 10;                 // rows on a mod's page (BACK added)
constexpr u32 kMaxMainRows = 4;              // rows the mods add to the Main page
constexpr u32 kArena = kPortArena + 0x78000u;
constexpr u32 kTables = kArena;                                    // kSlots * kSlotRows * 16
constexpr u32 kText = kArena + 0xC00u, kTextSize = 0x200;          // a text for MakeText's object
constexpr u32 kItemArea = kArena + 0x1000u;
// our items continue the game's item table (ids count 0x1C-byte records from kItems, which is where the release being
// run has it): ourItems() is the first record at or after kItemArea on that grid, item id firstId()
u32 ourItems() {
    const u32 items = kItems;
    return kItemArea + (kItemSize - (kItemArea - items) % kItemSize) % kItemSize;
}
u32 firstId() { return (ourItems() - kItems) / kItemSize; }
static_assert(kItemArea + (kItemSize - 1) + kSlots * kSlotItems * kItemSize <= kArena + 0x3000u);
static_assert(kArena >= kPortArena + 0x70100u && kArena + 0x3000u <= kPortScratch);
static_assert(kTables + kSlots * kSlotRows * kRowBytes <= kText);
// pause.set_text's own words: text entries, copies of the game's (its font and size), one per key set
constexpr u32 kTextEntries = kArena + 0x2400u, kEntrySize = 0x300u, kEntryWords = 0x94u, kEntryLength = 0x8Eu;
constexpr u32 kMaxTexts = 4, kEntryChars = (kEntrySize - kEntryWords) / 2u - 1u;
static_assert(kItemArea + kItemSize + kSlots * kSlotItems * kItemSize <= kTextEntries &&
              kTextEntries + kMaxTexts * kEntrySize <= kArena + 0x3000u);

u32 tableOf(u32 slot) { return kTables + slot * kSlotRows * kRowBytes; }
u32 itemId(u32 slot, u32 k) { return firstId() + slot * kSlotItems + k; }
u32 itemAddr(u32 id) { return kItems + id * kItemSize; }
bool ours(u32 id) { return id >= firstId() && id < firstId() + kSlots * kSlotItems; }
u32 slotOfId(u32 id) { return (id - firstId()) / kSlotItems; }
u32 kOfId(u32 id) { return (id - firstId()) % kSlotItems; }
int slotOfTable(u32 table) {
    for (u32 s = 0; s < kSlots; s++)
        if (table == tableOf(s)) return int(s);
    return -1;
}

bool s_soundPlayed = false;  // (this frame's presses: one sound)
void playSound(Ctx& c, u32 id) {
    if (s_soundPlayed) return;
    s_soundPlayed = true;
    c.r[3] = id, c.r[4] = kSfxVolume;
    gfn::SfxPlay(c);  // SfxPlay
}

// ---- the mods' rows and pages ----------------------------------------------------------------------------
struct Row {
    std::string id;
    std::string text;
    Callback textFn;  // (text = function: asked each time the row is shown or something on its page changes)
    Callback onSelect, onChange;
    std::string page;  // opens this page
    bool close = false;
    bool quit = false;  // (ours: YES on the QUIT TO DESKTOP page)
    std::vector<std::string> choices;
    int value = 1;
    int mod = -1;
};
struct Page {
    std::string id;
    std::string title;  // "": PAUSED in the menu's language
    Callback titleFn;
    std::string back;   // "": BACK in the menu's language
    std::vector<Row> rows;
    bool onBack = false;  // opens with its last row (BACK) selected
    int mod = -1;
};
std::vector<Row> s_mainRows;  // pause.add
std::vector<Page> s_pages;    // pause.page (slot = index + 1)
Row s_quitRow;                // QUIT TO DESKTOP, the first page's last row, and its page (bind)
Page s_quitPage;
std::vector<Callback> s_onOpen, s_onClose, s_onQuit;
bool s_bound = false;

// ---- what is shown (guest thread) ------------------------------------------------------------------------
bool s_open = false;
struct Shown {
    int slot;        // a mod's page (1-8)
    u32 parentPage;  // the page it came from (kMainPage or one of our tables)
    u32 returnItem;  // selected there when it opens again
};
std::vector<Shown> s_stack;
std::vector<int> s_rowOfK[kSlots];  // the slot's items k -> index in its rows (-1 title / back)
enum class Press { Accept, Left, Right };
struct Queued {
    Press press;
    u32 id;
};
std::vector<Queued> s_queue;
bool s_closeWanted = false;
std::string s_openWanted;
bool s_mainYSaved = false;
float s_mainY[std::size(kMainItems)];
struct OwnText {
    std::string key;    // after "PauseMenu/", e.g. "Main/Abort"
    std::string words;
};
std::vector<OwnText> s_texts;  // pause.set_text (at most kMaxTexts; entry i at kTextEntries + i * kEntrySize)

bool live(int mod) { return mod < 0 || !modFailed(mod); }
// the rows added to the Main page: the mods', then ours
std::vector<Row*> mainRows() {
    std::vector<Row*> rows;
    for (Row& r : s_mainRows)
        if (live(r.mod) && rows.size() < kMaxMainRows) rows.push_back(&r);
    rows.push_back(&s_quitRow);
    return rows;
}
Page* pageById(const std::string& id) {
    for (Page& p : s_pages)
        if (p.id == id) return &p;
    return nullptr;
}
Page* pageOfSlot(int slot) {
    if (slot == int(kQuitSlot)) return &s_quitPage;
    return slot >= 1 && size_t(slot) <= s_pages.size() ? &s_pages[size_t(slot) - 1] : nullptr;
}
Row* rowOfId(u32 id) {
    const u32 slot = slotOfId(id), k = kOfId(id);
    if (k >= s_rowOfK[slot].size() || s_rowOfK[slot][k] < 0) return nullptr;
    const size_t i = size_t(s_rowOfK[slot][k]);
    if (slot == 0) {
        const std::vector<Row*> rows = mainRows();
        return i < rows.size() ? rows[i] : nullptr;
    }
    Page* p = pageOfSlot(int(slot));
    return p && i < p->rows.size() ? &p->rows[i] : nullptr;
}

std::string callText(const Callback& fn, const std::string& fallback) {
    if (!fn) return fallback;
    const sol::object r = call(fn);
    if (r.is<std::string>()) return r.as<std::string>();
    if (r.get_type() == sol::type::number) {
        const double d = r.as<double>();
        if (d == double(static_cast<long long>(d))) return std::to_string(static_cast<long long>(d));
        char buf[32];
        snprintf(buf, sizeof buf, "%g", d);
        return buf;
    }
    return fallback;
}
std::string rowText(const Row& r) {
    std::string t = callText(r.textFn, r.text);
    if (!r.choices.empty()) {
        const int v = std::clamp(r.value, 1, int(r.choices.size()));
        t += (t.empty() ? "" : ": ") + r.choices[size_t(v - 1)];
    }
    return t;
}

// a text object's text (MenuTextSet 0x7FD3E418: from an 8-bit string, copied)
void setText(Ctx& c, u32 obj, const std::string& text) {
    u32 n = 0;
    for (; n < text.size() && n < kTextSize - 1; n++) {
        const u8 ch = u8(text[n]);
        wr8(kText + n, (ch >= 0x20 && ch < 0x7F) ? ch : u8('?'));
    }
    wr8(kText + n, 0);
    ::rt::control::GuestScope g(c, 0x40);
    c.r[3] = obj, c.r[4] = kText;
    gfn::TextSetString8(c);
}

// one of our items, in the style of a game item (its colour, scale and text key: its text replaced)
void writeItem(u32 id, u32 styleOf, float x, float y) {
    const u32 a = itemAddr(id), s = itemAddr(styleOf);
    for (u32 o = 0; o < 0x18; o += 4) wr32(a + o, rd32(s + o));
    wr32(a + 0, fbits(x)), wr32(a + 4, fbits(y));
    wr32(a + 0x18, 0);
}
void writeRow(u32 table, u32 row, bool selectable, u32 id) {
    const u32 a = table + row * kRowBytes;
    wr32(a, 0), wr32(a + 4, id), wr32(a + 8, 0), wr32(a + 12, 0);
    wr8(a, selectable ? 1 : 0);
}
float rowY(u32 i, u32 count, float top) {
    const float step = count > 1 ? std::min(kRowStep, (kRowsBottom - top) / float(count - 1)) : kRowStep;
    return top + float(i) * step;
}

// The Main page's y for its own rows: spread to make room for the added rows, or put back.
void mainLayout(size_t extra) {
    if (!s_mainYSaved) {
        for (size_t i = 0; i < std::size(kMainItems); i++) s_mainY[i] = bflt(rd32(itemAddr(kMainItems[i]) + 4));
        s_mainYSaved = true;
    }
    for (size_t i = 0; i < std::size(kMainItems); i++) {
        float y = s_mainY[i];
        if (extra) {
            const u32 row = kMainItems[i] <= 2 ? 0 : kMainItems[i] <= 4 ? 1 : kMainItems[i] - 3;  // CONTINUE, ABORT x2, GAME, SOUND
            y = rowY(row, u32(4 + extra), kRowsTop);
        }
        wr32(itemAddr(kMainItems[i]) + 4, fbits(y));
    }
}

// Writes a slot's page (the Main page with the added rows, or a page of ours): returns its table.
u32 writeSlot(int slot) {
    const u32 table = tableOf(u32(slot));
    std::vector<int>& map = s_rowOfK[slot];
    map.assign(kSlotItems, -1);
    u32 row = 0;
    if (slot == 0) {
        const std::vector<Row*> rows = mainRows();
        mainLayout(rows.size());
        for (; row < kMainRows; row++)
            for (u32 o = 0; o < kRowBytes; o += 4) wr32(table + row * kRowBytes + o, rd32(kMainPage + row * kRowBytes + o));
        for (size_t i = 0; i < rows.size(); i++) {
            const u32 id = itemId(0, u32(i + 1));
            writeItem(id, kItemContinue, 320.f, rowY(u32(4 + i), u32(4 + rows.size()), kRowsTop));
            writeRow(table, row++, true, id);
            map[i + 1] = int(i);
        }
    } else {
        const Page& p = *pageOfSlot(slot);
        const u32 n = u32(std::min<size_t>(p.rows.size(), kMaxRows));
        const float top = n + 1 > 6 ? 294.f : kRowsTop;  // (a long page starts higher, as Game Settings)
        writeItem(itemId(u32(slot), 0), kItemTitle, 320.f, kTitleY);
        writeRow(table, row++, false, itemId(u32(slot), 0));
        for (u32 i = 0; i < n; i++) {
            const u32 id = itemId(u32(slot), i + 1);
            writeItem(id, kItemContinue, 320.f, rowY(i, n + 1, top));
            writeRow(table, row++, true, id);
            map[i + 1] = int(i);
        }
        const u32 back = itemId(u32(slot), kSlotItems - 1);
        writeItem(back, kItemBack, 320.f, rowY(n, n + 1, top));
        writeRow(table, row++, true, back);
    }
    writeRow(table, row, false, kEnd);
    return table;
}

// The texts of the page shown (ours), from the mods' rows.
void refreshTexts(Ctx& c) {
    const int slot = slotOfTable(rd32(kPage));
    if (slot < 0) return;
    Page* page = pageOfSlot(slot);
    for (u32 k = 0; k < kSlotItems; k++) {
        const u32 obj = rd32(itemAddr(itemId(u32(slot), k)) + 0x18);
        if (!obj || k >= s_rowOfK[slot].size()) continue;
        if (const Row* r = rowOfId(itemId(u32(slot), k))) setText(c, obj, rowText(*r));
        else if (page && k == 0) setText(c, obj, callText(page->titleFn, page->title.empty() ? lang::text("PAUSE_TITLE") : page->title));
        else if (page && k == kSlotItems - 1) setText(c, obj, page->back.empty() ? lang::text("BACK") : page->back);
    }
}

// PauseMenuBuild (the game's) on a page of ours: the old page's texts go first (its table may be the
// one rewritten), then the page is written and built with `item` selected.
void buildSlot(Ctx& c, int slot, u32 item) {
    {
        ::rt::control::GuestScope g(c, 0x40);
        c.r[3] = 0, c.r[4] = 0;
        gfn::PauseMenuBuild_orig(c);
    }
    const u32 table = writeSlot(slot);
    {
        ::rt::control::GuestScope g(c, 0x40);
        c.r[3] = table, c.r[4] = item;
        gfn::PauseMenuBuild_orig(c);
    }
    refreshTexts(c);
}
void buildTable(Ctx& c, u32 table, u32 item) {
    const int slot = slotOfTable(table);
    if (table == kMainPage || slot == 0) return buildSlot(c, 0, item);
    if (slot > 0 && pageOfSlot(slot)) return buildSlot(c, slot, item);
    ::rt::control::GuestScope g(c, 0x40);
    c.r[3] = table, c.r[4] = item;
    gfn::PauseMenuBuild_orig(c);
}

void openSlot(Ctx& c, int slot) {
    const Page& p = *pageOfSlot(slot);
    s_stack.push_back({slot, rd32(kPage), rd32(kSelected)});
    buildSlot(c, slot, itemId(u32(slot), p.rows.empty() || p.onBack ? kSlotItems - 1 : 1));
}
bool openPage(Ctx& c, const std::string& id) {
    Page* p = pageById(id);
    if (!p) {
        log("pause.open: no page \"%s\"", id.c_str());
        return false;
    }
    openSlot(c, int(p - s_pages.data()) + 1);  // (pause.page keeps at most kQuitSlot - 1 pages)
    return true;
}
void goBack(Ctx& c) {
    if (s_stack.empty()) return buildSlot(c, 0, kItemContinue);
    const Shown top = s_stack.back();
    s_stack.pop_back();
    buildTable(c, top.parentPage, top.returnItem);
}
// as the game's CONTINUE (jump table 0x7FDCCEEC item 2: 0x7FCD9EC0)
void closeMenu(Ctx& c) {
    ::rt::control::GuestScope g(c, 0x40);
    playSound(c, kSfxSelect);
    wr32(kOpen, fbits(-1.f));
    gfn::MovieStop(c);  // MovieStop (the mission info movie)
}

template <class... A>
void emit(const std::vector<Callback>& list, A&&... args) {
    const std::vector<Callback> copy = list;  // (a handler may add handlers)
    for (const Callback& cb : copy) call(cb, args...);
}

void runPress(Ctx& c, const Queued& q) {
    const u32 slot = slotOfId(q.id), k = kOfId(q.id);
    if (slot > 0 && k == kSlotItems - 1) {  // BACK
        if (q.press == Press::Accept) {
            {
                ::rt::control::GuestScope g(c, 0x40);
                playSound(c, kSfxSelect);
            }
            goBack(c);
        }
        return;
    }
    Row* r = rowOfId(q.id);
    if (!r) return;
    if (!r->choices.empty()) {
        const int n = int(r->choices.size());
        const int step = q.press == Press::Left ? -1 : 1;
        r->value = (std::clamp(r->value, 1, n) - 1 + step + n) % n + 1;
        {
            ::rt::control::GuestScope g(c, 0x40);
            playSound(c, kSfxSelect);
        }
        const Callback cb = r->onChange;
        const int v = r->value;
        const std::string choice = r->choices[size_t(v - 1)];
        if (cb) call(cb, v, choice);
        refreshTexts(c);
        return;
    }
    if (q.press != Press::Accept) return;
    if (r->quit) {
        logf("menu", "quit to desktop (pause menu)");
        quitToDesktop();
    }
    const Callback cb = r->onSelect;
    const std::string page = r->page;
    const bool close = r->close;
    {
        ::rt::control::GuestScope g(c, 0x40);
        playSound(c, kSfxSelect);
    }
    const bool toQuit = r == &s_quitRow;
    if (cb) call(cb);  // (may change the rows: r is not used after this)
    if (toQuit) openSlot(c, int(kQuitSlot));
    else if (!page.empty()) openPage(c, page);
    else if (close) s_closeWanted = true;
    else refreshTexts(c);
}

// the selected row's item, on a page of ours
u32 selectedOurs() {
    const u32 table = rd32(kPage);
    if (!table || slotOfTable(table) < 0) return 0;
    const u32 id = rd32(table + rd32(kCursor) * kRowBytes + 4);
    return ours(id) ? id : 0;
}
// YES on the abort page: the pause_quit handlers first; one that returns true takes the quit over (the menu closes
// as CONTINUE does, the game does not quit)
bool quitTaken() {
    if (s_onQuit.empty() || rd32(kPage) != u32(kAbortPage) || rd32(kSelected) != kItemQuitYes) return false;
    bool taken = false;
    const std::vector<Callback> copy = s_onQuit;  // (a handler may add handlers)
    for (const Callback& cb : copy) {
        const sol::object r = call(cb);
        if (r.get_type() == sol::type::boolean && r.as<bool>()) taken = true;
    }
    if (taken) lua::log("pause: the abort page's YES taken by a pause_quit handler");
    return taken;
}
void pressHook(Ctx& c, void (*orig)(Ctx&), Press press) {
    orig(c);
    if (!s_bound || !(c.r[3] & 0xFF)) return;
    if (press == Press::Accept && quitTaken()) {
        s_closeWanted = true;
        c.r[3] = 0;  // (the game's own code sees no press)
        return;
    }
    const u32 id = selectedOurs();
    if (!id) return;
    if (s_queue.size() < 8) s_queue.push_back({press, id});
    c.r[3] = 0;  // (the game's own code sees no press)
}

// ---- Lua helpers ---------------------------------------------------------------------------------------
Callback fnOf(const sol::object& o, const char* what, bool required = false) {
    if (o.get_type() == sol::type::function) return makeCallback(o.as<sol::protected_function>());
    if (o.valid() && o.get_type() != sol::type::lua_nil) throw sol::error(std::string(what) + " must be a function");
    if (required) throw sol::error(std::string(what) + " is missing");
    return {};
}
std::string strOf(const sol::object& o, const char* what, const std::string& fallback = "") {
    if (!o.valid() || o.get_type() == sol::type::lua_nil) return fallback;
    if (o.is<std::string>()) return o.as<std::string>();
    throw sol::error(std::string(what) + " must be a string");
}
Row parseRow(sol::table t, const std::string& where) {
    Row r;
    r.mod = currentMod();
    r.id = strOf(t["id"], (where + ".id").c_str());
    const sol::object text = t["text"];
    if (text.get_type() == sol::type::function) r.textFn = fnOf(text, (where + ".text").c_str());
    else r.text = strOf(text, (where + ".text").c_str());
    if (r.id.empty()) r.id = r.text;
    r.onSelect = fnOf(t["on_select"], (where + ".on_select").c_str());
    r.onChange = fnOf(t["on_change"], (where + ".on_change").c_str());
    r.page = strOf(t["page"], (where + ".page").c_str());
    if (const sol::object cl = t["close"]; cl.get_type() == sol::type::boolean) r.close = cl.as<bool>();
    if (const sol::object ch = t["choices"]; ch.get_type() == sol::type::table) {
        const sol::table list = ch;
        for (size_t i = 1; i <= list.size(); i++) {
            const sol::object v = list[i];
            r.choices.push_back(v.is<std::string>() ? v.as<std::string>() : std::to_string(i));
        }
        if (const sol::object v = t["value"]; v.get_type() == sol::type::number) r.value = std::clamp(v.as<int>(), 1, int(std::max<size_t>(1, r.choices.size())));
    }
    return r;
}

// keys compare as the game's do: without case
bool sameText(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::toupper(u8(a[i])) != std::toupper(u8(b[i]))) return false;
    return true;
}
// A copy of the game's entry for `key` (its font, size) with our words, at `at`; 0 when the game has no such entry
u32 ownEntry(u32 at, const std::string& key, const std::string& words) {
    const u32 game = ::rt::lua::menu::findTextEntry(key);
    if (!game) return 0;
    for (u32 i = 0; i < kEntryWords; i += 4) wr32(at + i, rd32(game + i));
    u32 n = 0;
    for (; n < words.size() && n < kEntryChars; n++) {
        const u8 ch = u8(words[n]);
        wr16(at + kEntryWords + n * 2, (ch >= 0x20 && ch < 0x7F) ? ch : u16('?'));  // (the game's font: ASCII)
    }
    wr16(at + kEntryWords + n * 2, 0);
    wr16(at + kEntryLength, u16(n));
    return at;
}

}  // namespace

// TextLookup (mission_grid.cpp's hle) asks first: a "PauseMenu/..." key gets pause.set_text's words when a mod set
// them. The abort row and the abort page's title have a Training variant (PauseRowVariant 7FCD85B4: "...Training"
// when the level number 0x7FDE822C is 0); a custom level runs in its host's level number (often l00, training), so
// there the Training keys give the plain ones (ABORT, or the words set for the plain key). 0: the game's lookup.
u32 textFor(u32 key) {
    static const char kPrefix[] = "PauseMenu/";
    for (u32 i = 0; i + 1 < sizeof(kPrefix); i++)
        if (pk8(key + i) != u8(kPrefix[i])) return 0;  // (pk8: the key is a buffer on the game's stack, any alignment)
    std::string suffix;
    for (u32 i = sizeof(kPrefix) - 1; i < 64 && pk8(key + i); i++) suffix += char(pk8(key + i));
    auto own = [&](const std::string& k) -> u32 {
        for (size_t n = 0; n < s_texts.size(); n++)
            if (sameText(s_texts[n].key, k))
                return ownEntry(kTextEntries + u32(n) * kEntrySize, std::string(kPrefix) + k, s_texts[n].words);
        return 0;
    };
    if (const u32 e = own(suffix)) return e;
    static const char kTraining[] = "Training";
    const size_t t = sizeof(kTraining) - 1;
    if (::rt::level::currentId().empty() || suffix.size() <= t || suffix.compare(suffix.size() - t, t, kTraining)) return 0;
    const std::string plain = suffix.substr(0, suffix.size() - t);
    if (const u32 e = own(plain)) return e;
    return ::rt::lua::menu::findTextEntry(std::string(kPrefix) + plain);
}
void clearTexts() { s_texts.clear(); }

bool isEvent(const std::string& name) { return name == "pause_open" || name == "pause_close" || name == "pause_quit"; }
void addEvent(const std::string& name, const Callback& fn) {
    (name == "pause_open" ? s_onOpen : name == "pause_quit" ? s_onQuit : s_onClose).push_back(fn);
}

void bind(sol::state& lua) {
    s_bound = true;
    s_quitRow = {}, s_quitPage = {};  // (a reload: the language may have changed)
    s_quitRow.text = lang::text("PAUSE_QUIT");
    s_quitPage.title = lang::text("PAUSE_QUIT_SURE");
    s_quitPage.back = lang::text("PAUSE_NO");
    s_quitPage.onBack = true;
    Row yes;
    yes.text = lang::text("PAUSE_YES"), yes.quit = true;
    s_quitPage.rows.push_back(std::move(yes));
    sol::table pause = lua.create_named_table("pause");
    pause["add"] = [](sol::table def) {
        Row r = parseRow(def, "pause.add");
        std::erase_if(s_mainRows, [&](const Row& o) { return o.id == r.id; });
        s_mainRows.push_back(std::move(r));
        if (s_mainRows.size() > kMaxMainRows) log("pause.add: only %u rows fit on the pause menu", kMaxMainRows);
    };
    pause["remove"] = [](const std::string& id) { std::erase_if(s_mainRows, [&](const Row& o) { return o.id == id; }); };
    pause["page"] = [](const std::string& id, sol::table def) {
        Page p;
        p.id = id;
        p.mod = currentMod();
        const sol::object title = def["title"];
        if (title.get_type() == sol::type::function) p.titleFn = fnOf(title, "pause.page title");
        else p.title = strOf(title, "pause.page title");
        p.back = strOf(def["back"], "pause.page back");
        if (const sol::object rows = def["rows"]; rows.get_type() == sol::type::table) {
            const sol::table list = rows;
            for (size_t i = 1; i <= list.size(); i++) {
                const sol::object o = list[i];
                if (o.get_type() != sol::type::table) throw sol::error("pause.page rows[" + std::to_string(i) + "] must be a table");
                p.rows.push_back(parseRow(o.as<sol::table>(), "pause.page rows[" + std::to_string(i) + "]"));
            }
        }
        if (p.rows.size() > kMaxRows) log("pause.page \"%s\": only the first %u rows are shown", id.c_str(), kMaxRows);
        if (Page* old = pageById(id)) *old = std::move(p);  // (same slot: a shown page keeps its place)
        else if (s_pages.size() + 1 < kQuitSlot) s_pages.push_back(std::move(p));
        else throw sol::error("pause.page: at most " + std::to_string(kQuitSlot - 1) + " pages");
    };
    pause["open"] = [](const std::string& id) {
        if (!pageById(id)) throw sol::error("pause.open: no page \"" + id + "\"");
        s_openWanted = id;
    };
    pause["close"] = [] { s_closeWanted = true; };
    pause["is_open"] = [] { return s_open; };
    pause["shown"] = [](sol::this_state ts) -> sol::object {  // the mod page shown, nil on the game's pages
        const int slot = slotOfTable(rd32(kPage));
        if (s_open && slot > 0 && slot != int(kQuitSlot))
            if (const Page* p = pageOfSlot(slot)) return sol::make_object(ts, p->id);
        return sol::make_object(ts, sol::lua_nil);
    };
    // the emblem in the middle of the pause menu: a model name (objects\models\<name>.glb) in place of the Rebel
    // insignia from the next pause on, nil = the game's own
    pause["set_emblem"] = [](sol::object model, sol::optional<sol::table> opts) {
        ::rt::pauseemblem::Emblem e;
        if (model.get_type() == sol::type::string) e.model = model.as<std::string>();
        else if (model.get_type() != sol::type::lua_nil) throw sol::error("pause.set_emblem: a model name or nil");
        if (opts) e.fit = opts->get_or("fit", true);
        ::rt::pauseemblem::set(e);
    };
    // a pause menu text by its key after "PauseMenu/" ("Main/Abort", "Abort/Abort", "Main/Continue" ...): these words
    // from the next time it is made; nil or "" = the game's. Cleared when the mods reload and when a custom level
    // loads or ends. At most kMaxTexts keys
    pause["set_text"] = [](const std::string& key, sol::object words) {
        std::string k = key;
        if (k.rfind("PauseMenu/", 0) == 0) k = k.substr(10);
        const std::string w = strOf(words, "pause.set_text words");
        auto it = std::find_if(s_texts.begin(), s_texts.end(), [&](const OwnText& o) { return sameText(o.key, k); });
        if (w.empty()) {
            if (it != s_texts.end()) s_texts.erase(it);
            return;
        }
        if (it != s_texts.end()) it->words = w;
        else if (s_texts.size() < kMaxTexts) s_texts.push_back({k, w});
        else throw sol::error("pause.set_text: at most " + std::to_string(kMaxTexts) + " texts (set one to nil first)");
    };
    pause["get_text"] = [](const std::string& key, sol::this_state ts) -> sol::object {
        std::string k = key;
        if (k.rfind("PauseMenu/", 0) == 0) k = k.substr(10);
        for (const OwnText& o : s_texts)
            if (sameText(o.key, k)) return sol::make_object(ts, o.words);
        return sol::make_object(ts, sol::lua_nil);
    };
    pause["get_emblem"] = [](sol::this_state ts) -> sol::object {
        const auto& e = ::rt::pauseemblem::get();
        if (e.model.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, e.model);
    };
}

void reset() {
    ::rt::pauseemblem::set({});  // (a reload: the mods set it again)
    clearTexts();
    s_mainRows.clear();
    s_pages.clear();
    s_onOpen.clear();
    s_onClose.clear();
    s_onQuit.clear();
    s_queue.clear();
    s_closeWanted = false;
    s_openWanted.clear();
    s_bound = false;
}

// ---- the mouse (hle_game.cpp mouseMenuUpdate) ------------------------------------------------------------
// Each selectable row's text box (TextGetBounds, in the 640x480 layout the items are placed in). The
// pointer's row is only a target: the game moves its own cursor there, one row a frame, as if down / up
// were pressed (hooks on its down / up checks 0x7FCDB818 / 0x7FCDB910). A click is A once the cursor is
// on the clicked row (hook on the A check). Moving the cursor ourselves (PauseMenuCursor 0x7FCD8964(0))
// crashed on the Sound settings page, from the frame's start and from PauseMenuUpdate alike, 2026-11-30.
constexpr u32 kBox = kText + 0x100;  // 4 floats (TextGetBounds' results)
constexpr u32 kNoRow = 0xFFFFFFFFu;
u32 s_targetRow = kNoRow, s_targetTable = 0, s_targetSteps = 0;  // (the row the pointer is on)
u32 s_clickRow = kNoRow, s_clickTable = 0, s_clickFrames = 0;    // (a click waiting for the cursor)
// A volume being set (A on MUSIC / SOUND FX / SPEECH VOLUME: +0x1C goes to 0.01 and up to 1, A again
// sets -1 and it fades back to 0; left / right are not read then). PauseMenuUpdate reads the stick's x
// (axis 0, 0x7FDE97E0) instead: past 0.25 it adds int(2 * x) a frame to the volume byte (kProgress
// +0x650 music, +0x651 sound fx, +0x652 speech, 0..127) through SoundVolumesSet 0x7FD57E24, which also
// starts the sound fx / speech sample. A drag sets a target (a unit per pointer unit); each frame the
// byte is put one short of it and the stick reads +-0.5, so the game's own step lands on it.
constexpr gaddr::GameAddr kStickX{0x7FDE97E0u};
constexpr gaddr::GameAddr kVolumes{gaddr::kProgress.usa, 0x650};
constexpr float kVolumePerUnit = 1.f;  // (volume per pointer unit, 640-wide layout)
int s_volTarget = -1;                  // (the dragged volume, -1 none)
int s_dragStartVol = 0;
bool s_dragging = false, s_dragged = false, s_editPress = false;
float s_dragAnchor = 0.f;
int volumeIndex() {  // the volume being set (as PauseMenuUpdate picks it), -1 none
    if (bflt(rd32(kFade)) <= 0.f) return -1;
    const u32 item = rd32(kSelected);
    if (item < 0x14 || item > 0x16) return -1;
    return int(item - 0x14);
}
MouseResult mouse(Ctx& c, const gfx::GameMouse& m) {
    MouseResult r;
    float x = m.x, y = m.y;
    const bool hover = m.moved || m.left, click = m.left;
    const u32 table = rd32(kPage);
    if (s_clickFrames && --s_clickFrames == 0) s_clickRow = kNoRow;  // (the cursor never got there)
    // The pointer and TextGetBounds' boxes share one layout: measured on the video of all three pages
    // (boxes within 1 of the drawn texts), so no shift.
    if (!table || bflt(rd32(kOpen)) != 1.f) return r;
    r.open = true;
    if (bflt(rd32(kFade)) != 0.f) {  // (+0x1C: a volume being set with left / right)
        r.editing = true;
        // hold the left button and move sideways: the volume follows; letting go ends it (A) after a
        // drag or a press made while setting it (the click that starts it only starts it)
        const int vi = volumeIndex();
        if (vi < 0) return r;  // (fading out)
        if (m.left) s_editPress = true;
        if (m.leftHeld && !s_dragging) s_dragging = true, s_dragAnchor = x, s_dragStartVol = rd8(kVolumes + u32(vi));
        if (s_dragging && m.leftHeld) {
            const int t = std::clamp(s_dragStartVol + int(std::lround((x - s_dragAnchor) * kVolumePerUnit)), 0, 127);
            if (t != s_dragStartVol) s_dragged = true;
            s_volTarget = t;
        }
        if (m.wheel != 0 && !s_dragging)  // (the wheel: 4 a notch)
            s_volTarget = std::clamp((s_volTarget >= 0 ? s_volTarget : int(rd8(kVolumes + u32(vi)))) + 4 * m.wheel, 0, 127);
        if (m.leftUp || (s_dragging && !m.leftHeld)) {
            r.pressA = s_editPress || s_dragged;
            s_dragging = s_dragged = s_editPress = false;
            s_volTarget = -1;
        }
        return r;
    }
    s_dragging = s_dragged = s_editPress = false;
    s_volTarget = -1;
    struct Box {
        u32 row, item;
        float x0, x1, y0, y1;
    };
    Box boxes[kSlotRows];
    u32 n = 0;
    for (u32 row = 0; row < kSlotRows && rd32(table + row * kRowBytes + 4) != kEnd; row++) {
        const u32 rowAt = table + row * kRowBytes;
        if (!rd8(rowAt)) continue;
        u32 item = 0, obj = 0;  // (the variant shown: the one with a text)
        for (u32 v = 0; v <= rd8(rowAt + 1) && v < 3; v++) {
            const u32 id = rd32(rowAt + 4 + v * 4);
            if (const u32 o = rd32(itemAddr(id) + 0x18)) {
                item = id, obj = o;
                break;
            }
        }
        if (!obj) continue;
        {
            ::rt::control::GuestScope g(c, 0x40);
            c.r[3] = obj, c.r[4] = kBox, c.r[5] = kBox + 4, c.r[6] = kBox + 8, c.r[7] = kBox + 12;
            gfn::TextGetBounds(c);
        }
        const float bx0 = bflt(rd32(kBox)), bx1 = bflt(rd32(kBox + 4)), by0 = bflt(rd32(kBox + 8)), by1 = bflt(rd32(kBox + 12));
        boxes[n++] = {row, item, std::min(bx0, bx1), std::max(bx0, bx1), std::min(by0, by1), std::max(by0, by1)};
    }
    // On a row's text: that row. Between two rows (up to half way to the next line): the row already
    // chosen keeps it, else the nearer one; so the highlight only moves once the pointer reaches the
    // other text (in the gap just under a row it jumped to the next one, 2026-11-30).
    const u32 current = s_targetRow != kNoRow && s_targetTable == table ? s_targetRow : rd32(kCursor);
    const Box* best = nullptr;
    const Box* onText = nullptr;
    const Box* keep = nullptr;
    float bestDy = 1e9f, bestDx = 1e9f, textDy = 1e9f;
    for (u32 i = 0; i < n; i++) {
        const Box& b = boxes[i];
        const float cy = 0.5f * (b.y0 + b.y1), cx = 0.5f * (b.x0 + b.x1);
        bool shared = false;  // (ABORT's YES / NO: two rows on one line)
        for (u32 j = 0; j < n; j++)
            if (j != i && std::fabs(0.5f * (boxes[j].y0 + boxes[j].y1) - cy) < 4.f) shared = true;
        const float xa = shared ? b.x0 - 16.f : std::min(b.x0 - 24.f, 160.f);
        const float xb = shared ? b.x1 + 16.f : std::max(b.x1 + 24.f, 480.f);
        if (x < xa || x > xb) continue;
        const float dy = std::fabs(y - cy), dx = std::fabs(x - cx);
        // (half the text's height, at least 9, or half way to the next row's line: no gaps between rows)
        float nearest = 1e9f;
        for (u32 j = 0; j < n; j++) {
            const float d = std::fabs(0.5f * (boxes[j].y0 + boxes[j].y1) - cy);
            if (d >= 4.f) nearest = std::min(nearest, d);
        }
        const float tol = std::max({0.5f * (b.y1 - b.y0) + 2.f, 9.f, nearest < 1e8f ? 0.5f * nearest + 0.5f : 0.f});
        if (dy > tol) continue;
        if (dy <= 0.5f * (b.y1 - b.y0) + 1.f && dy < textDy) onText = &b, textDy = dy;
        if (b.row == current) keep = &b;
        if (dy < bestDy - 0.5f || (std::fabs(dy - bestDy) <= 0.5f && dx < bestDx)) best = &b, bestDy = dy, bestDx = dx;
    }
    if (onText) best = onText;
    else if (keep) best = keep;
    static const bool log = envFlag("R2_MOUSE_LOG");  // (the rows' boxes, to check them against the pointer)
    if (log && hover) {
        static u32 lastTable = 0;
        if (table != lastTable)
            for (u32 i = 0; i < n; i++)
                logf("mouse", "pause row %u item %u box x %.0f-%.0f y %.0f-%.0f", boxes[i].row, boxes[i].item, boxes[i].x0, boxes[i].x1,
                     boxes[i].y0, boxes[i].y1);
        lastTable = table;
    }
    if (log && hover) {  // (the pointer's row as it changes, to check the shift)
        static u32 lastRow = kNoRow;
        const u32 row = best ? best->row : kNoRow;
        if (row != lastRow) logf("mouse", "pause pointer %.0f,%.0f: row %d", x, y, best ? int(row) : -1);
        lastRow = row;
    }
    if (!best) return r;
    r.overRow = true;
    if ((hover || click) && best->row != rd32(kCursor)) {
        if (best->row != s_targetRow || table != s_targetTable) s_targetSteps = 0;
        s_targetRow = best->row, s_targetTable = table;
    }
    if (click) s_clickRow = best->row, s_clickTable = table, s_clickFrames = 30;
    return r;
}

namespace {
bool idleOn(u32 table) { return table && rd32(kPage) == table && bflt(rd32(kOpen)) == 1.f && bflt(rd32(kFade)) == 0.f; }

// the game's down / up check found no press: one step toward the pointer's row
void stepToTarget(Ctx& c, bool down) {
    if (c.r[3] & 0xFF) {  // (a real down / up: the pad wins)
        s_targetRow = s_clickRow = kNoRow;
        return;
    }
    if (s_targetRow == kNoRow || !idleOn(s_targetTable)) return;
    const u32 cursor = rd32(kCursor);
    if (cursor == s_targetRow || s_targetSteps >= kSlotRows) {  // (there, or a row down / up can't reach)
        s_targetRow = kNoRow;
        return;
    }
    if ((s_targetRow > cursor) != down) return;
    s_targetSteps++;
    c.r[3] = 1;
}

// the game's A check found no press: a click waiting for the cursor, now on its row
void clickWhenThere(Ctx& c) {
    if (c.r[3] & 0xFF) return;
    if (s_clickRow == kNoRow || !idleOn(s_clickTable) || rd32(kCursor) != s_clickRow) return;
    s_clickRow = kNoRow;
    c.r[3] = 1;
}
void acceptOrig(Ctx& c) {
    gfn::PauseInputAccept_orig(c);
    clickWhenThere(c);
}
}  // namespace

}  // namespace lua::pause

using namespace lua::pause;

// PauseMenuBuild (page r3, item r4)
void hle_PauseMenuBuild(Ctx& c) {
    if (!s_bound) return gfn::PauseMenuBuild_orig(c);
    const u32 page = c.r[3], item = c.r[4], from = c.lr;
    if (page == 0) {
        gfn::PauseMenuBuild_orig(c);
        if (from == kRetClose && s_open) {
            s_open = false;
            s_stack.clear();
            s_queue.clear();
            s_closeWanted = false;
            s_openWanted.clear();
            mainLayout(0);
            emit(s_onClose);
        }
        return;
    }
    const bool opening = !s_open;
    s_open = true;
    if (from == kRetBackToMain && slotOfTable(rd32(kPage)) > 0) goBack(c);  // B on a mod's page
    else if (page == kMainPage) {
        if (opening) s_stack.clear();
        buildSlot(c, 0, item);
    } else gfn::PauseMenuBuild_orig(c);
    if (opening) {
        lua::log("pause menu open");
        emit(s_onOpen);
    }
}

void runQueued(Ctx& c);

// PauseMenuUpdate (frame time f1): the mod rows' fade, then the presses queued this frame
void hle_PauseMenuUpdate(Ctx& c) {
    // a volume dragged with the mouse: one step toward it through the game's own stick path
    const int vi = s_volTarget >= 0 ? volumeIndex() : -1;
    const u32 stickWas = rd32(kStickX);
    bool stick = false;
    if (vi >= 0) {
        const int cur = rd8(kVolumes + u32(vi));
        if (cur == s_volTarget && !s_dragging) s_volTarget = -1;  // (the wheel's, reached)
        else if (cur != s_volTarget) {
            const int dir = s_volTarget > cur ? 1 : -1;
            wr8(kVolumes + u32(vi), u8(s_volTarget - dir));
            wr32(kStickX, fbits(0.5f * float(dir)));  // (int(2 * 0.5) = 1)
            stick = true;
        }
    }
    gfn::PauseMenuUpdate_orig(c);
    if (stick) wr32(kStickX, stickWas);
    if (!s_bound || !s_open || !rd32(kPage)) return;
    ::rt::control::GuestScope g(c, 0x40);  // (PauseMenuUpdate's result is kept)
    const bool idle = bflt(rd32(kOpen)) == 1.f && bflt(rd32(kFade)) == 0.f;  // (as the game takes input)
    if (idle) runQueued(c);
    const int slot = slotOfTable(rd32(kPage));
    if (slot >= 0)
        for (u32 k = 0; k < kSlotItems; k++)
            if (const u32 obj = rd32(itemAddr(itemId(u32(slot), k)) + 0x18)) wr32(obj + kTextOpacity, rd32(kOpacity));
}

// The presses queued this frame, then pause.open / pause.close
void runQueued(Ctx& c) {
    s_soundPlayed = false;
    std::vector<Queued> queue;
    queue.swap(s_queue);
    for (const Queued& q : queue) runPress(c, q);
    if (!s_openWanted.empty()) {
        const std::string id = s_openWanted;
        s_openWanted.clear();
        openPage(c, id);
    }
    if (s_closeWanted) {
        s_closeWanted = false;
        closeMenu(c);
    }
}

// The pause menu's down / up checks (only PauseMenuUpdate calls them, first): the mouse's row
void hle_PauseInputDown(Ctx& c) {
    gfn::PauseInputDown_orig(c);
    stepToTarget(c, true);
}
void hle_PauseInputUp(Ctx& c) {
    gfn::PauseInputUp_orig(c);
    stepToTarget(c, false);
}

// The pause menu's A / left / right checks (only PauseMenuUpdate calls them)
void hle_PauseInputAccept(Ctx& c) { pressHook(c, acceptOrig, Press::Accept); }  // (with a mouse click)
void hle_PauseInputLeft(Ctx& c) { pressHook(c, gfn::PauseInputLeft_orig, Press::Left); }
void hle_PauseInputRight(Ctx& c) { pressHook(c, gfn::PauseInputRight_orig, Press::Right); }

}  // namespace rt
