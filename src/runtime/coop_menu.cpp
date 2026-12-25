// Online co-op in the game's own menus: MULTIPLAYER on the title screen, between START and OPTIONS, and its screens
// (host, join with a code, open games, name). They are the game's: its text and font, its row icons, its transitions, colors and sounds. What
// they do is coop_net.cpp's.
//
// The front end (menu object r3 = [r13-0x4AB8]) has a setup and an input function per screen. All but the title are screen 6,
// OPTIONS, entered again with another page (kPage): its picture has a marker node for the title and one for each of
// seven rows, the last (BACK) set apart, and one for each row's icon. A row is a text slot (108 bytes, [menu+0x3B80]) and an icon
// (44 bytes, [menu+0x6520]) that stand at their nodes; rows 0..[menu+0x24]-1 are what the player moves over, any other
// slot is plain text. A page is written again whenever what it shows changes (sync), without leaving the screen.
#include "coop_menu.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "coop.h"
#include "coop_net.h"
#include "runtime.h"
#include "settings.h"
#include "table.h"

namespace rt {
namespace {

enum Page : u32 { Options, Main, JoinCode, Games, Name, HostPage };

// In saved states, as the screen they belong to is
constexpr u32 kPage = kPortScratch + 0x648, kPageMagic = 0x4D500000;
constexpr u32 kIdString = kPortScratch + 0x650;  // the name of one of the game's texts
constexpr u32 kText = kPortScratch + 0x700;      // what a slot is given (it takes a copy)
constexpr size_t kTextMax = 64;

constexpr u32 kSlotSize = 108, kIconSize = 44, kIcons = 9;
constexpr int kTitleNode = 3, kBackLine = 6;  // (7 rows, the last BACK)
constexpr int kInfoSlots = 20;  // from kFirstInfo on (the game has 70)
constexpr int kTitleSlot = 9, kFirstInfo = 10;

enum Pressed : u8 { PadUp = 1, PadDown = 2, PadLeft = 4, PadRight = 8, PadA = 0x10, PadB = 0x20, PadStart = 0x40 };

enum class Do { Nothing, HostScreen, Host, Join, Games, Name, Listed, Direct, Code, Leave, Back, Room };

struct Line {
    int line = 0;              // the node it stands at: 0..6
    std::string text;
    Do what = Do::Nothing;     // Nothing: plain text
    bool dim = false;
    float x = 0, y = 0, scale = 1;
    std::string room;          // Do::Room: its code
    bool middle = false;       // x is its middle
    bool operator==(const Line&) const = default;
};

Page s_next = Options;
bool s_haveNext = false;
bool s_toTitle = false;       // back to the title from one of ours: to MULTIPLAYER
int s_titleRow = 1;           // the title's row of MULTIPLAYER (another for a main menu of another's: coopmenu::open)
bool s_stale = true;           // the slots do not hold s_shown (another screen, a loaded state)
std::vector<Line> s_shown;     // what the slots show
std::vector<Line> s_items;     // its rows, by the game's selection
bool s_leaveAsked = false;
double s_copiedAt = -10;

// the code or the name being written
std::string s_edit;
size_t s_at = 0;
std::atomic<bool> s_typing{false};
std::mutex s_keysLock;
std::vector<int> s_keys;       // letters as they are, the rest as Key
enum Key { KeyLeft = 256, KeyRight, KeyUp, KeyDown, KeyErase, KeyEnter, KeyEscape };

double seconds() { return double(tbNow()) / double(kTbClock); }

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

Page page() {
    const u32 v = rd32(kPage);
    return (v & 0xFFFF0000u) == kPageMagic && (v & 0xFFFF) <= HostPage ? Page(v & 0xFFFF) : Options;
}

void writeString(u32 at, const std::string& s, size_t room) {
    const size_t n = std::min(s.size(), room - 1);
    for (size_t i = 0; i < n; i++) wr8(at + u32(i), u8(s[i]));
    wr8(at + u32(n), 0);
}

// letters the game's font has, as its menus write them
std::string gameText(const std::string& s) {
    std::string out;
    for (char ch : s) {
        if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
        out += (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr(" -.,:'!?()/", ch) ? ch : ' ';
    }
    if (out.size() > kTextMax - 1) out.resize(kTextMax - 1);
    return out;
}

u32 slotAt(u32 menu, int i) { return rd32(menu + 0x3B80) + u32(i) * kSlotSize; }
u32 iconAt(u32 menu, int i) { return rd32(menu + 0x6520) + u32(i) * kIconSize; }

void sound(Ctx& c, u32 id) {
    c.r[3] = id, c.r[4] = 0x40;
    dispatch(c, GA(0x7FD5123Cu));
}
void color(u32 slot, u8 r, u8 g, u8 b) { wr8(slot + 28, r), wr8(slot + 29, g), wr8(slot + 30, b), wr8(slot + 31, 0xFF); }

// A slot set up as the game's own text `id` is (font, size, place at its node), with other words if there are any
void setSlot(Ctx& c, u32 menu, int i, const char* id, int node, const std::string& text, float x, float y, float scale, u32 how = 1) {
    const u32 slot = slotAt(menu, i);
    writeString(kIdString, id, 0x80);
    c.r[3] = kIdString;
    dispatch(c, GA(0x7FD58DD8u));
    c.r[4] = slot, c.r[5] = how;
    c.f[1] = c.ps1[1] = x;
    c.f[2] = c.ps1[2] = y;
    dispatch(c, GA(0x7FD58EF0u));
    if (scale != 1) wrf(slot + 56, rdf(slot + 56) * scale);
    if (!text.empty()) {
        writeString(kText, gameText(text), kTextMax);
        c.r[3] = slot, c.r[4] = kText;
        dispatch(c, GA(0x7FD3E418u));
    }
    wr32(rd32(menu + 0x4508) + u32(i) * 4, u32(node));
    wr8(slot + 1, 1);
}
void setIcon(Ctx& c, u32 menu, int i, int node, float y) {
    const u32 icon = iconAt(menu, i);
    c.r[3] = icon, c.r[4] = u32(node);
    dispatch(c, GA(0x7FD77960u));
    wrf(icon + 36, y * -0.83f);  // (the picture's units, up)
    wr8(icon, 1);
}
void select(Ctx& c, u32 menu, int item) {
    wr8(menu + 0x23, u8(item));
    c.r[3] = menu;
    dispatch(c, GA(0x7FD6AF54u));  // (the game's own update of the selection's colors)
}

void enter(Ctx& c, u32 menu, u32 screen, int selection) {
    c.r[3] = menu, c.r[4] = screen, c.r[5] = u32(selection);
    dispatch(c, GA(0x7FD6BCF0u));
}
void turnTo(Ctx& c, u32 menu, Page p, int selection) {
    s_next = p;
    s_haveNext = true;
    s_leaveAsked = false;
    enter(c, menu, 6, selection);
}
void goBack(Ctx& c, u32 menu, Page p) {
    if (p == Main) {
        s_toTitle = true;
        wr32(kPage, kPageMagic | Options);  // (no page of ours: a main menu of another's may build OPTIONS itself)
        enter(c, menu, 4, s_titleRow);
    } else {
        turnTo(c, menu, Main, p == HostPage ? 0 : p == JoinCode ? 1 : p == Name ? 3 : 2);
    }
}
// as the game's screens do for A on a row: its sound, another film behind the text, the flash at the row
void accept(Ctx& c, u32 menu, int item, bool film = true) {
    sound(c, 0x1E1);
    if (film) {
        c.r[3] = menu, c.r[4] = 0x15;
        dispatch(c, GA(0x7FD7695Cu));
    }
    c.r[3] = menu + 0x6718, c.r[4] = u32(item), c.r[5] = 1, c.r[6] = rd8(menu + 0x3E);
    dispatch(c, GA(0x7FD77158u));
}
void refuse(Ctx& c, u32 menu, int item) {
    c.r[3] = menu + 0x6718, c.r[4] = u32(item), c.r[5] = 1, c.r[6] = rd8(menu + 0x3E);
    dispatch(c, GA(0x7FD77158u));
    sound(c, 0x1E2);
}

const char* editChars(Page p) { return p == JoinCode ? "ABCDEFGHJKMNPQRSTUVWXYZ23456789" : "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.' "; }
size_t editLength(Page p) { return p == JoinCode ? 6 : 16; }

// Long words in lines of the menu's smaller text
void wrap(std::vector<Line>& to, int line, const std::string& text, bool dim) {
    constexpr size_t kWidth = 38;
    std::string rest = gameText(text);
    if (text.size() > rest.size()) rest = text;  // (cut below, not by the slot's limit)
    float y = 0;
    for (int n = 0; n < 4 && !rest.empty(); n++) {
        size_t cut = rest.size();
        if (cut > kWidth) {
            cut = rest.rfind(' ', kWidth);
            if (cut == std::string::npos) cut = kWidth;
        }
        to.push_back({line, rest.substr(0, cut), Do::Nothing, dim, 0, y, 0.75f});
        rest.erase(0, std::min(rest.size(), cut + 1));
        y += 21;
    }
}

std::vector<Line> content(Page p) {
    const settings::Settings& s = settings::get();
    std::vector<Line> out;
    const auto row = [&](int line, const std::string& text, Do what, bool dim = false) { out.push_back({line, text, what, dim}); };
    if (p == Main && !coopnet::active()) {
        row(0, "HOST A GAME", Do::HostScreen);
        row(1, "JOIN WITH A CODE", Do::Join);
        row(2, "OPEN GAMES", Do::Games);
        row(3, "YOUR NAME: " + s.coopName, Do::Name);
        row(4, std::string("DIRECT CONNECTION: ") + (s.coopDirect ? "ON" : "OFF"), Do::Direct);
        wrap(out, 5, s.coopDirect ? "FASTER, IF BOTH HAVE IT ON. YOUR PARTNER CAN SEE YOUR INTERNET ADDRESS"
                                  : "THROUGH A RELAY: NEITHER SEES THE OTHER'S INTERNET ADDRESS", true);
    } else if (p == Main) {
        const std::string code = coopnet::code();
        if (coopnet::linked()) {
            const std::string name = coop::partnerName();
            const int ms = coopnet::roundTripMs();
            wrap(out, 0, (name.empty() ? "YOUR PARTNER" : name) + " IS HERE" + (ms >= 0 ? " (" + std::to_string(ms) + " MS)" : ""), false);
            wrap(out, 1, coopnet::hosting() ? "GO BACK AND START THE GAME: YOU CHOOSE THE MISSIONS, AND THEY COME ALONG"
                                            : "GO BACK AND START THE GAME: THEY CHOOSE THE MISSIONS, AND YOU COME ALONG", true);
        } else if (coopnet::hosting() && !code.empty()) {
            row(0, "YOUR CODE: " + code, Do::Code);
            wrap(out, 1, seconds() - s_copiedAt < 3 ? "THE CODE IS COPIED: PASTE IT TO YOUR PARTNER"
                                                    : s.coopListed ? "YOUR GAME IS OPEN TO ANYONE. A FRIEND CAN ALSO TYPE THIS CODE. WAITING FOR A PARTNER"
                                                    : "YOUR PARTNER TYPES IT UNDER JOIN WITH A CODE. WAITING FOR THEM", true);
        } else {
            wrap(out, 0, coopnet::status(), false);
        }
        row(4, s_leaveAsked ? "LEAVE: ARE YOU SURE?" : coopnet::hosting() ? "CLOSE THE GAME" : "LEAVE THE GAME", Do::Leave);
    } else if (p == HostPage) {
        row(0, "START HOSTING", Do::Host);
        row(1, std::string("OPEN GAME: ") + (s.coopListed ? "ON" : "OFF"), Do::Listed);
        wrap(out, 2, s.coopListed ? "ANYONE CAN JOIN: YOUR GAME IS IN THE LIST OF OPEN GAMES, BY YOUR NAME"
                                  : "ONLY A FRIEND WITH YOUR CODE CAN JOIN", true);
    } else if (p == Games) {
        int line = 0;
        for (const coopnet::Room& r : coopnet::rooms()) {
            if (line == kBackLine) break;
            const bool can = r.same && r.players < r.max;
            Line l{line++, r.name + (!r.same ? " (OTHER VERSION)" : r.players >= r.max ? " (FULL)" : ""), Do::Room, !can};
            if (can) l.room = r.code;
            out.push_back(l);
        }
        if (!line) wrap(out, 0, "NO OPEN GAMES RIGHT NOW. HOST ONE YOURSELF, OR JOIN A FRIEND WITH THEIR CODE", true);
    } else if (p == JoinCode || p == Name) {
        const bool blink = std::fmod(seconds(), 0.7) < 0.45;
        const float pitch = p == JoinCode ? 27.f : 19.f;
        for (size_t i = 0; i < editLength(p); i++) {
            const char ch = i < s_edit.size() ? s_edit[i] : ' ';
            const bool here = i == s_at;
            if (ch == ' ' && !here && p == Name) continue;
            out.push_back({1, std::string(1, ch == ' ' ? '-' : ch), Do::Nothing, here ? !blink : ch == ' ', (float(i) + 0.5f) * pitch, 0, p == JoinCode ? 1.25f : 1.f, "", true});
        }
        wrap(out, 3, "UP / DOWN: LETTER. LEFT / RIGHT: PLACE. OR TYPE IT", true);
        wrap(out, 5, p == JoinCode ? "A: NEXT, THEN JOIN. B: BACK" : "A: DONE. B: BACK", true);
        return out;
    }
    row(kBackLine, "", Do::Back);  // (the game's own word)
    if (p == Main && coopnet::failed()) {
        const size_t at = out.size();
        wrap(out, kBackLine, coopnet::status(), false);
        for (size_t i = at; i < out.size(); i++) out[i].y += 32;
    }
    return out;
}

const char* titleOf(Page p) {
    switch (p) {
    case JoinCode: return "JOIN WITH A CODE";
    case Games: return "OPEN GAMES";
    case Name: return "YOUR NAME";
    case HostPage: return "HOST A GAME";
    default: return "MULTIPLAYER";
    }
}

constexpr const char* kRowText = "FrntEnd_opts_main_specialFeatures";
constexpr const char* kBackText = "FrntEnd_opts_main_back";
constexpr const char* kTitleOptions = "FrntEnd_StartScrn_options";
constexpr const char* kTitleText = "FrntEnd_opts_main_options";

int textNode(int line) { return 4 + line * 2; }

void title(Ctx& c, u32 menu, int slot, const std::string& text) {
    setSlot(c, menu, slot, kTitleText, kTitleNode, text, 0, 0, 1);
    color(slotAt(menu, slot), 0xEB, 0xD7, 0x7D);
}

// The slots and icons take what the page shows now
void sync(Ctx& c, u32 menu, Page p, bool setup) {
    std::vector<Line> now = content(p);
    if (setup || s_stale) s_shown.clear(), s_items.clear();
    else if (now == s_shown) return;
    std::vector<Line> items, infos;
    for (const Line& l : now) (l.what == Do::Nothing ? infos : items).push_back(l);
    if (infos.size() > size_t(kInfoSlots)) infos.resize(size_t(kInfoSlots));
    std::vector<Line> wereInfos;
    for (const Line& l : s_shown)
        if (l.what == Do::Nothing) wereInfos.push_back(l);
    const bool all = setup || s_stale;
    if (all) title(c, menu, kTitleSlot, titleOf(p));
    // the selection stays on what it was on
    int selected = int(s8(rd8(menu + 0x23)));
    if (!all && selected >= 0 && size_t(selected) < s_items.size()) {
        const Line was = s_items[size_t(selected)];
        int found = -1;
        for (size_t i = 0; i < items.size(); i++)
            if (items[i].what == was.what && items[i].room == was.room && found < 0) found = int(i);
        selected = found;
        // a session's own page starts on its code, or on BACK: a second A must not close what the first one opened
        const auto code = std::find_if(items.begin(), items.end(), [](const Line& l) { return l.what == Do::Code; });
        const bool hadCode = std::any_of(s_items.begin(), s_items.end(), [](const Line& l) { return l.what == Do::Code; });
        if (code != items.end() && !hadCode) selected = int(code - items.begin());
        else if (p == Games && s_items.size() == 1) selected = 0;  // (the list has come: BACK was all there was)
        else if (found < 0) selected = coopnet::active() ? int(items.size()) - 1 : 0;
    }
    if (all && p == Main && selected == 0 && !items.empty() && items[0].what == Do::Leave) selected = int(items.size()) - 1;
    selected = std::clamp(selected, 0, std::max(0, int(items.size()) - 1));
    for (size_t i = 0; i < kIcons; i++) {
        if (i >= items.size()) {
            wr8(slotAt(menu, int(i)) + 1, 0);
            wr8(iconAt(menu, int(i)), 0);
            continue;
        }
        if (!all && i < s_items.size() && s_items[i] == items[i]) continue;
        const Line& l = items[i];
        setSlot(c, menu, int(i), l.what == Do::Back ? kBackText : kRowText, textNode(l.line), l.text, l.x, l.y, l.scale);
        setIcon(c, menu, int(i), textNode(l.line) + 1, l.y);
    }
    for (int i = 0; i < kInfoSlots; i++) {
        const int slot = kFirstInfo + i;
        if (size_t(i) >= infos.size()) {
            wr8(slotAt(menu, slot) + 1, 0);
            continue;
        }
        const Line& l = infos[size_t(i)];
        if (all || size_t(i) >= wereInfos.size() || !(wereInfos[size_t(i)] == l)) setSlot(c, menu, slot, kRowText, textNode(l.line), l.text, l.x, l.y, l.scale);
        wr32(slotAt(menu, slot) + 8, l.middle ? 2 : 0);
        if (l.dim) color(slotAt(menu, slot), 0xA8, 0xA8, 0xA8);
        else if (p == JoinCode || p == Name) color(slotAt(menu, slot), 0xFF, 0xE0, 0x60);
        else color(slotAt(menu, slot), 0xFF, 0xFF, 0xFF);
    }
    const u8 slots = u8(kFirstInfo + kInfoSlots);
    wr8(menu + 0x3BA4, slots);
    if (!setup) wr8(menu + 0x3BA5 + rd8(menu + 0x3E), slots);
    wr8(menu + 0x25, 0);
    wr8(menu + 0x24, u8(items.size()));
    select(c, menu, selected);
    s_shown = std::move(now), s_items = std::move(items);
    s_stale = false;
}

// rows that cannot be chosen stay gray (the game colors every row but the selected one white)
void grayRows(u32 menu) {
    for (size_t i = 0; i < s_items.size(); i++)
        if (s_items[i].dim && int(i) != int(s8(rd8(menu + 0x23)))) color(slotAt(menu, int(i)), 0x80, 0x80, 0x80);
}

void startEdit(Page p) {
    s_edit = p == Name ? gameText(settings::get().coopName) : "";
    if (s_edit.size() > editLength(p)) s_edit.resize(editLength(p));
    s_at = p == Name ? std::min(s_edit.size(), editLength(p) - 1) : 0;
    const std::lock_guard lk(s_keysLock);
    s_keys.clear();
}
void put(Page p, char ch) {
    if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    if (!ch || !strchr(editChars(p), ch)) return;
    if (s_edit.size() <= s_at) s_edit.resize(s_at + 1, ' ');
    s_edit[s_at] = ch;
}

void editFrame(Ctx& c, u32 menu, Page p, u8 pressed) {
    bool done = false, back = pressed & PadB;
    const auto turn = [&](int by) {
        const char* chars = editChars(p);
        const int n = int(strlen(chars));
        const char ch = s_at < s_edit.size() ? s_edit[s_at] : ' ';
        const char* at = ch == ' ' ? nullptr : strchr(chars, ch);
        put(p, chars[at ? (int(at - chars) + by + n) % n : by > 0 ? 0 : p == Name ? n - 2 : n - 1]);
        sound(c, 0x1E5);
    };
    const auto move = [&](int by) {
        const size_t to = size_t(std::clamp(int(s_at) + by, 0, int(editLength(p)) - 1));
        if (to != s_at) s_at = to, sound(c, 0x1E5);
    };
    if (pressed & PadUp) turn(1);
    if (pressed & PadDown) turn(-1);
    if (pressed & PadLeft) move(-1);
    if (pressed & PadRight) move(1);
    if (pressed & PadA) {
        if (p == JoinCode && s_at + 1 < editLength(p) && coopnet::cleanCode(s_edit).empty()) move(1);
        else done = true;
    }
    if (pressed & PadStart) done = true;
    std::vector<int> keys;
    {
        const std::lock_guard lk(s_keysLock);
        keys.swap(s_keys);
    }
    for (const int k : keys) {
        if (k < 256) put(p, char(k)), s_at = std::min(s_at + 1, editLength(p) - 1);
        else if (k == KeyLeft) move(-1);
        else if (k == KeyRight) move(1);
        else if (k == KeyUp) turn(1);
        else if (k == KeyDown) turn(-1);
        else if (k == KeyEnter) done = true;
        else if (k == KeyEscape) back = true;
        else if (k == KeyErase) {
            // the letter here, else the one before
            if ((s_at >= s_edit.size() || s_edit[s_at] == ' ') && s_at > 0) s_at--;
            if (s_at < s_edit.size()) s_edit[s_at] = ' ';
            while (!s_edit.empty() && s_edit.back() == ' ') s_edit.pop_back();
        }
    }
    if (back) {
        sound(c, 0x1E2);
        goBack(c, menu, p);
    } else if (done && p == Name) {
        settings::get().coopName = settings::cleanPilotName(s_edit);
        settings::save();
        sound(c, 0x1E1);
        turnTo(c, menu, Main, 3);
    } else if (done) {
        const std::string code = coopnet::cleanCode(s_edit);
        if (code.size() != editLength(p)) {
            sound(c, 0x1E2);
            return;
        }
        sound(c, 0x1E1);
        coop::open(false, code);
        turnTo(c, menu, Main, 0);
    }
}

void choose(Ctx& c, u32 menu, Page p, int item) {
    settings::Settings& s = settings::get();
    const Line l = s_items[size_t(item)];
    if (l.what != Do::Leave) s_leaveAsked = false;
    switch (l.what) {
    case Do::HostScreen:
        accept(c, menu, item);
        turnTo(c, menu, HostPage, 0);
        break;
    case Do::Host:
        accept(c, menu, item);
        coop::open(true, "");
        turnTo(c, menu, Main, 0);
        break;
    case Do::Join:
        accept(c, menu, item);
        turnTo(c, menu, JoinCode, 0);
        break;
    case Do::Games:
        accept(c, menu, item);
        turnTo(c, menu, Games, 0);
        break;
    case Do::Name:
        accept(c, menu, item);
        turnTo(c, menu, Name, 0);
        break;
    case Do::Listed:
        accept(c, menu, item, false);
        s.coopListed = !s.coopListed;
        settings::save();
        break;
    case Do::Direct:
        accept(c, menu, item, false);
        s.coopDirect = !s.coopDirect;
        settings::save();
        break;
    case Do::Code:
        accept(c, menu, item, false);
        SDL_SetClipboardText(coopnet::code().c_str());
        s_copiedAt = seconds();
        break;
    case Do::Leave:
        accept(c, menu, item, false);
        if (s_leaveAsked || !coopnet::linked()) coopnet::close(), s_leaveAsked = false;
        else s_leaveAsked = true;
        break;
    case Do::Room:
        if (l.room.empty()) {
            refuse(c, menu, item);
            break;
        }
        accept(c, menu, item);
        coop::open(false, l.room);
        turnTo(c, menu, Main, 0);
        break;
    case Do::Back:
        refuse(c, menu, item);  // (BACK's own sound)
        goBack(c, menu, p);
        break;
    case Do::Nothing: break;
    }
}

}  // namespace

// The title screen's setup (menu object r3): START, OPTIONS. MULTIPLAYER goes between them.
void hle_TitleSetup(Ctx& c) {
    const u32 menu = c.r[3];
    const bool ours = s_toTitle;
    s_toTitle = false;
    ORIG(TitleSetup)(c);
    if (!coopnet::available()) return;
    Frame f(c);
    for (int i = 1; i <= 2; i++) {  // (the game's own places: START at 160, 80, OPTIONS at 160, 107)
        setSlot(c, menu, i, kTitleOptions, -1, i == 1 ? "MULTIPLAYER" : "", 160, 80 + 27.f * float(i), 1, 0);
        wrf(slotAt(menu, i) + 56, 0.8f);
    }
    wr8(menu + 0x3BA4, 3);
    wr8(menu + 0x24, 3);
    // the game's screens come back to its second row, OPTIONS
    const int item = int(s8(rd8(menu + 0x23)));
    select(c, menu, item == 1 && !ours ? 2 : item);
}

void hle_TitleInput(Ctx& c) {
    const u32 menu = c.r[3];
    const int item = int(s8(rd8(menu + 0x23)));
    if (coopnet::available()) {
        if (coopnet::active()) wrf(menu + 44, 30);  // (no attract demo while a partner is awaited)
        if ((rd8(menu + 0x6699) & PadA) && item > 0) {
            Frame f(c);
            accept(c, menu, item, false);
            if (item == 1) s_titleRow = 1, turnTo(c, menu, Main, 0);
            else enter(c, menu, 6, 0);
            return;
        }
    }
    ORIG(TitleInput)(c);
}

// OPTIONS' setup (menu object r3): the game's own page, or one of ours
void hle_OptionsSetup(Ctx& c) {
    const u32 menu = c.r[3];
    const Page p = s_haveNext ? s_next : Options;
    s_haveNext = false;
    wr32(kPage, kPageMagic | p);
    s_stale = true;
    ORIG(OptionsSetup)(c);
    s_typing = p == JoinCode || p == Name;
    if (p == Options) return;
    Frame f(c);
    if (s_typing) startEdit(p);
    sync(c, menu, p, true);
}

// OPTIONS' input, each frame while it is the screen (menu object r3; what was pressed at +0x6699, 0 in transitions)
void hle_OptionsInput(Ctx& c) {
    const u32 menu = c.r[3];
    const Page p = page();
    const u8 pressed = u8(rd8(menu + 0x6699));
    if (p == Options) {
        ORIG(OptionsInput)(c);
        return;
    }
    if (rd8(menu) != 0x26) return;  // (on the way to another screen)
    Frame f(c);
    if (p == JoinCode || p == Name) {
        editFrame(c, menu, p, pressed);
        if (rd8(menu) == 0x26) sync(c, menu, p, false);
        else s_typing = false;
        return;
    }
    sync(c, menu, p, false);
    grayRows(menu);
    const int at = int(s8(rd8(menu + 0x23)));
    if (pressed & PadB) {
        refuse(c, menu, int(s_items.size()) - 1);
        goBack(c, menu, p);
    } else if ((pressed & PadA) && at >= 0 && size_t(at) < s_items.size()) {
        choose(c, menu, p, at);
    }
}

namespace coopmenu {

bool shown() { return rd32(GA(0x7FDE8254u)) == 6 && rd8(GA(0x800962EFu)) == 6 && page() != Options; }

bool typing() { return s_typing && shown(); }

void key(const void* event) {
    const SDL_KeyboardEvent& e = static_cast<const SDL_Event*>(event)->key;
    if (!typing()) return;
    std::vector<int> keys;
    if ((e.mod & SDL_KMOD_CTRL) && e.key == SDLK_V) {
        if (char* text = SDL_GetClipboardText()) {
            for (const char* t = text; *t && t - text < 40; t++)
                if (*t > ' ') keys.push_back(u8(*t));
            SDL_free(text);
        }
    } else if (e.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) {
        return;
    } else {
        switch (e.key) {
        case SDLK_LEFT: keys.push_back(KeyLeft); break;
        case SDLK_RIGHT: keys.push_back(KeyRight); break;
        case SDLK_UP: keys.push_back(KeyUp); break;
        case SDLK_DOWN: keys.push_back(KeyDown); break;
        case SDLK_BACKSPACE: case SDLK_DELETE: keys.push_back(KeyErase); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: keys.push_back(KeyEnter); break;
        case SDLK_ESCAPE: keys.push_back(KeyEscape); break;
        default:
            if (e.key >= ' ' && e.key < 0x7F) keys.push_back(int(e.key));
            else if (e.key >= SDLK_KP_1 && e.key <= SDLK_KP_9) keys.push_back('1' + int(e.key - SDLK_KP_1));
            else if (e.key == SDLK_KP_0) keys.push_back('0');
        }
    }
    const std::lock_guard lk(s_keysLock);
    s_keys.insert(s_keys.end(), keys.begin(), keys.end());
}

bool keysHeld() {
    if (!typing()) return false;
    int n = 0;
    const bool* keys = SDL_GetKeyboardState(&n);
    return keys && std::any_of(keys, keys + n, [](bool down) { return down; });
}

void open(int titleRow) {
    s_titleRow = titleRow;
    s_next = Main;
    s_haveNext = true;
    s_leaveAsked = false;
}

bool opening() { return s_haveNext; }

void afterLoad() {
    const Page p = page();
    s_haveNext = false;
    s_stale = true;
    s_typing = p == JoinCode || p == Name;
    if (s_typing) startEdit(p);
}

}  // namespace coopmenu

namespace coop {
void open(bool host, const std::string& code) {
    const settings::Settings& s = settings::get();
    coopnet::Link link;
    link.host = host;
    link.code = code;
    link.direct = s.coopDirect;
    link.listed = host && s.coopListed;
    link.spectators = host && s.coopSpectators;
    link.name = s.coopName;
    link.about = "Choosing a mission";
    coopnet::open(link);
}
}  // namespace coop
}  // namespace rt
