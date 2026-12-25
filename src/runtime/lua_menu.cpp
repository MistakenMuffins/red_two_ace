// Lua mods in the game's own front-end menus: new items on the game's screens, whole new screens,
// menu sounds and screen events, all drawn and animated by the game's own menu code so they look
// and sound like the originals (the same font, fades, highlight, background and sounds).
//
// How the game runs its menus (decoded 2026-11-29, /mnt/project-files/function-names/MENU-SYSTEM.md)
//   The front end has one menu object (pointer at r13-0x4AB8 = 0x800962E8) and a current screen
//   number (byte r13-0x4AB1 = 0x800962EF, 0-37). Each screen has an Enter function, run once when
//   the screen opens (it makes the screen's text items), and an Update function, run every frame
//   (it reacts to the buttons). Both are called through tables of C++ member pointers with
//   __ptmf_scall (0x8004DDD0):
//     Enter:  TitleScreenChange 0x7FD6B9B0, the call at 0x7FD6BC20 (returns to 0x7FD6BC24)
//     Update: TitleMenuUpdate   0x7FD6A290, the call at 0x7FD6A6FC (returns to 0x7FD6A700)
//   So one hook on __ptmf_scall (hooks.txt: hle PtmfScall) sees every screen open and every screen
//   frame, told apart from the game's other member-pointer calls by where they return to.
//
// The menu object's fields used here
//   +0x00  the screen to change to (0x26 = none pending)     +0x23  the selected row (cursor)
//   +0x24  rows end (rows are +0x25 .. +0x24 - 1)            +0x25  first row
//   +0x3E  page (0/1)                                        +0x3B80 the text slots (0x6C bytes each)
//   +0x3BA4 text slots used                                  +0x6699 buttons pressed this frame
//   +0x6718 the selection flash                              (0x10 A, 0x20 B, 0x40 START)
//   Row n is text slot n: TitleMenuUpdate fades the highlight in on slot == cursor. The game's
//   tables for rows have 9 entries (+0x58 row flags, +0x6520 row objects), so a screen has at most
//   9 rows.
//
// The Lua API (what mods call; see mods/ship_test/mod.lua for an example)
//   menu.extend("main", { text = "SHIP TEST", on_select = function() ... end })
//       adds an item to one of the game's screens (for now the main menu); text can also be a
//       function returning the text (asked each time the screen opens)
//   menu.screen("name", { title = "SHIPS", items = { {text = ..., on_select = fn(row)}, ... },
//                         back = true, on_enter = fn(), on_back = fn() })
//       layout = "panel" (the default): laid out as the game's Special Features screen, the text
//         tied to the 3D backdrop so it unfolds and folds with it as the game's screens do;
//         x = .., y = .. then move the whole panel (percent of the screen)
//       layout = "free": each row at x, y in percent of the screen from its top-left corner (no
//         fold animation); a screen giving x or y without a layout is free
//       spacing = .. (percent) between rows; title_x / title_y put the title at a place of its own;
//       an item's own x, y put it there; align = "left" / "right" / "center" on the screen or an
//       item (with "right", x is the text's right edge and the row's spinning icon goes after it)
//       defines a new screen (up to 8 items; back = true, the default, adds a BACK row; on_back
//       returning false stays on the screen)
//   menu.replace("main", { ... })   the game's own main menu (or "options") built by Lua instead,
//       on the game's own screen (menus\main.lua, menus\options.lua). Takes what menu.screen takes,
//       and: backdrop = {a, b, c} (the 3D background's layers), music = {group, song, volume},
//       parent = "main" (where B goes), wrap = false, new_clip_on_select = true, idle_seconds = 30
//       with idle_go = "attract_demo" (or on_idle = fn), title_key / title_node. Its items can
//       have key = "FrntEnd_..." (the game's own text and style), node = n (on a backdrop node),
//       icon_node = n (the row's icon on a node), scale, go = "screen" (game or Lua screen),
//       is_back = true (B selects it too), start = true (START selects it too). Ctrl+O in the
//       menus switches between the Lua screens and the game's own, to compare them.
//       Also game_settings and sound_settings (menus\game_settings.lua, sound_settings.lua), whose
//       rows use: choices = { {key = ..}, {key = .., color = {r, g, b, a}} } with value = fn()
//       (which to show, from 1) and on_change = fn(step) (A, left, right); volume = "music"
//       (the game's volume slider); sound = sfx.SELECT; flash = false; go = "game_settings_defaults"
//       (the question shown over the screen). parent_row = n selects that row on the parent.
//   game.save_settings()    the game's options saved to the memory card, if they changed
//   settings.get_game("rumble") / settings.set_game("rumble", false)   the settings screens' options
//   game.volume("music")    a volume as the slider shows it (the options block byte)
//   level.load(n)      leaves the menus and starts level n (l00-l16) without the hangar
//   game.leaders()          the Rogue Leaders list: the ten pilots of the save, best first
//   game.text("FrntEnd_..") the game's own text of a text key (nil when the game has none)
//   menu.replace("rogue_leaders", { .., board = { .. } })   Rogue Leaders (screen 7, in
//       menus\rogue_leaders.lua): a "board" is rows of texts in columns, one page at a time;
//       left / right turn the page (it also turns by itself), the rows sliding as the game's do
//   menu.open("name")       opens a Lua screen (B / BACK returns to the screen it was opened from)
//   menu.back()             goes back as B does
//   menu.go("options")      opens one of the game's screens (menu.SCREEN lists the safe ones)
//   menu.refresh()          builds the open Lua screen again (texts given as functions change)
//   menu.current()          the game's screen number; menu.lua_screen() the open Lua screen or nil
//   menu.cursor()           the selected row, from 1
//   menu.passcode("SHIPS", fn)   a code of the mod's own on the Passcodes screen (which also
//       takes typing from the keyboard: see "the Passcodes screen" below)
//   sfx.play(id [, volume]) a menu sound: sfx.SELECT, sfx.BACK, sfx.MOVE, sfx.ACCEPT, sfx.REJECT
//   music.play(song [, volume]) a song: music.HYPERSPACE (the names: crafts, objects, music,
//       sfx, levels are read-only tables of constants, lua_constants.cpp / API/CONSTANTS.md)
//   events.on("menu.enter", function(screen, lua_screen) ... end)   each time a screen opens
//
// Screens of Lua's own live on screen 3, one of the game's three unused screens (its own Enter
// only jumps to the title screen): its Enter is replaced by the Lua screen's and its Update
// (which does nothing) by the Lua screen's buttons. The game goes on believing it is on screen 3.
//
// What Lua asks for (sounds, screen changes) is queued and done by the hook once the Lua code has
// returned, at a point where the game's own code would do the same.
#include "control.h"
#include "lua_menu.h"
#include "lua_core.h"
#include "lang.h"
#include "ext.h"
#include "lua_profile.h"
#include "lua_pause.h"
#include "lua_play.h"
#include "lua_update.h"
#include "lua_voice.h"
#include "lua_config.h"
#include "lua_player.h"
#include "pickup.h"
#include "trigger_zones.h"
#include "cutscene.h"
#include "bolt_end.h"
#include "distant_fire.h"
#include "sfx_event.h"
#include "lua_atat.h"
#include "route.h"
#include "award_screen.h"
#include "coop_menu.h"
#include "coop_net.h"
#include "menu_ship.h"
#include "custom_level.h"
#include "mission_select.h"
#include "sound_memory.h"
#include "gfx/gx_bridge.h"

#include <SDL3/SDL_timer.h>
#include <aurora/input.hpp>

#include "game_funcs.h"
#include "game_addrs.h"
#include "game_constants.h"
#include "menu_keys.h"
#include "runtime.h"
#include "settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rt {
namespace lua::menu {
namespace {

// ---- the game's addresses ------------------------------------------------------------------------
constexpr gaddr::GameAddr kMenuPtr = gaddr::kMenuPtr;     // r13-0x4AB8: the menu object
constexpr gaddr::GameAddr kScreenByte = gaddr::kScreenByte;  // r13-0x4AB1: the screen shown
constexpr gaddr::GameAddr kEnterReturn = gaddr::kRetScreenEnter;   // __ptmf_scall from TitleScreenChange (a screen's Enter)
constexpr gaddr::GameAddr kUpdateReturn = gaddr::kRetScreenUpdate;  // __ptmf_scall from TitleMenuUpdate (a screen's Update)
constexpr int kHostScreen = 3;            // the unused screen Lua's screens are shown on
constexpr int kMainScreen = 4;
constexpr int kOptionsScreen = 6;
constexpr u8 kNoScreenChange = 0x26;
constexpr int kMaxRows = 9;               // the game's row tables (see the top)
constexpr int kMaxExtraMainItems = 4;     // room on the main menu below START / OPTIONS

// menu object fields
constexpr u32 kPending = 0x00, kCursor = 0x23, kRowsEnd = 0x24, kFirstRow = 0x25, kPage = 0x3E;
constexpr u32 kSlots = 0x3B80, kSlotsUsed = 0x3BA4, kPressed = 0x6699, kFlash = 0x6718;
constexpr u32 kSlotSize = 0x6C;
constexpr u8 kButtonUp = 0x01, kButtonDown = 0x02;  // (rows one above another; TitleMenuUpdate 0x7FD6A5EC)
constexpr u8 kButtonA = 0x10, kButtonB = 0x20, kButtonStart = 0x40;
// left and right (Game Settings and Sound Settings test 0x0C for them; which bit is which is a
// guess: they toggle, so it makes no difference to them)
constexpr u8 kButtonLeft = 0x04, kButtonRight = 0x08;

// the main menu's layout, read from the game's constants (small-data floats its Enter 0x7FD6C0D4 reads through r2; the
// USA disc's addresses, r2-0x320C ..: the other releases lay their small data out differently)
constexpr gaddr::GameAddr kItemX{0x8009B814u};      // x of its items (r2-0x320C)
constexpr gaddr::GameAddr kItemY0{0x8009B82Cu};     // y of START (r2-0x31F4)
constexpr gaddr::GameAddr kItemY1{0x8009B830u};     // y of OPTIONS (r2-0x31F0)
constexpr gaddr::GameAddr kItemScale{0x8009B79Cu};  // its items' scale (r2-0x3284)
constexpr gaddr::GameAddr kTextTemplate = gaddr::kMainMenuItemKey;  // a text key the main menu uses (its item style)

// The Special Features screen's layout (its Enter 0x7FD70188), used by Lua screens by default.
// Its items are not placed at x, y: each is tied to a node of the screen's 3D backdrop model (a
// layout id in menu+0x4508), so the text moves with the model and unfolds and folds with it when
// the screen opens and closes (the "scale on x" seen in testing on the game's screens, 2026-11-29).
//   backdrop  TitleScreenSetup(menu, 0xC, 0xC, 0x18, 0)
//   items     layout node 4, 30 apart (MenuItemSetText r5 = 1: f1, f2 = offset from the node)
//   BACK      layout node 6            title  layout node 3, in gold
//   the spinning icon of a row (menu+0x6520, 0x2C each, row n follows text slot n) is moved by
//   +0x20 (x) / +0x24 (y): 3 for items, 2 for BACK
constexpr gaddr::GameAddr kKeysBase = gaddr::kFrontEndTextKeys;            // the front end's text keys
constexpr gaddr::GameAddr kPanelItemKey = kKeysBase + 0x1930;  // FrntEnd_opts_specialFeatures_audioTest
constexpr gaddr::GameAddr kPanelBackKey = kKeysBase + 0x1A84;  // FrntEnd_opts_specialFeatures_back
constexpr gaddr::GameAddr kPanelTitleKey = kKeysBase + 0x1AA8; // FrntEnd_opts_specialFeatures_specialFeatures
constexpr u32 kPanelItemNode = 4, kPanelBackNode = 6, kPanelTitleNode = 3;
constexpr gaddr::GameAddr kPanelStep{0x8009B828u};      // (small-data float, r2-0x31F8: 30, the items' spacing)
constexpr gaddr::GameAddr kPanelIconItem{0x8009B808u};  // (r2-0x3218: 3, an item's icon offset)
constexpr gaddr::GameAddr kPanelIconBack{0x8009B7B0u};  // (r2-0x3270: 2, BACK's)
constexpr u32 kLayoutIds = 0x4508, kRowObjects = 0x6520, kRowObjectSize = 0x2C;
constexpr u32 kRowIconX = 0x20, kRowIconY = 0x24;

// Text alignment (a text slot's +8, 0x7FD3E9C0; MenuItemSetText sets it from the style): x is the
// text's left edge, its right edge or its middle. A row's icon goes on the side the game puts it
// for that alignment (0x7FD779BC: left of left-aligned text, after right-aligned text).
constexpr u32 kAlignLeft = 0, kAlignRight = 2, kAlignCenter = 3;

// sounds (SfxPlay 0x7FD5123C: sound r3, volume r4; the menus pass volume 0x40)
constexpr u32 kSfxSelect = 0x1E1, kSfxBack = 0x1E2, kSfxAccept = 0x1E3, kSfxReject = 0x1E4, kSfxMove = 0x1E5;
constexpr u32 kSfxVolume = 0x40;
constexpr u32 kSfxCount = r2const::kSoundCount;  // (the game does not check: ids past its sound table would crash)

// the guest string the game's text code copies an item's text from, and a text key's name: port arena
// +0x7D000 .. +0x7D500, after hud_text.cpp's +0x7C400 .. +0x7CD80 (saved in states). Not in kPortScratch: upstream's
// online co-op (coop.cpp, coop_menu.cpp) uses its +0x300 .. +0x740, where these were until the 1.6 merge; at +0x800
// they once overwrote the medal table (2026-12-13)
constexpr u32 kTextScratch = kPortArena + 0x7D000u;
constexpr u32 kTextScratchSize = 0x400;
constexpr u32 kKeyScratch = kTextScratch + kTextScratchSize, kKeyScratchSize = 0x100;  // (a text key's name)
static_assert(kTextScratch >= kPortArena + 0x7CD80u && kKeyScratch + kKeyScratchSize <= kPortScratch);

// The game's screens mods may open with menu.go (the others crash when opened out of their flow,
// or belong to a mission's end: MENU-SYSTEM.md)
struct NamedScreen {
    const char* name;
    int screen;
};
constexpr NamedScreen kScreens[] = {
    {"main", 4},           {"attract_demo", 5},      {"options", 6},           {"rogue_leaders", 7},  {"passcodes", 8},
    {"game_settings", 9},  {"video_settings", 11},   {"sound_settings", 15}, {"special_features", 18},
    {"teaser", 19},        {"artwork", 20},          {"save_select", 23},   {"select_mission", 27},
    {"credits", 35},       {"sound_test", 36},
    // the settings screens' "restore defaults?" questions (shown over the screen: see goTo)
    {"game_settings_defaults", 10}, {"sound_settings_defaults", 17},
    // online co-op's pages (coop_menu.cpp: OPTIONS, screen 6, with its own page; only with menu.is_multiplayer())
    {"multiplayer", 0x100},
};
constexpr int kMultiplayer = 0x100;  // (no screen byte: opened as co-op's first page, see the screen change)

// Screens shown over the one before (the game sets menu+0x31 before going to them and passes its
// cursor, so the question's NO goes back to the same row): Game Settings 0x7FD6E33C, Sound
// Settings 0x7FD6FA00, Video Settings 0x7FD6EE14.
bool overlayScreen(int n) { return n == 10 || n == 14 || n == 17; }

// The game screens menu.replace can take (with the game's own Enter steps each needs, see
// gameScreenExtras), and the Sound Settings volume slider (screen 16, the game's own).
constexpr int kGameSettings = 9, kSoundSettings = 15, kVolumeSlider = 16;
constexpr int kRogueLeaders = 7;
bool replaceable(int n) { return n == 4 || n == 6 || n == kRogueLeaders || n == kGameSettings || n == kSoundSettings; }

float gameFloat(Ctx&, u32 addr) { return bflt(rd32(addr)); }

void playSound(Ctx& c, u32 id, u32 volume) {
    c.r[3] = id, c.r[4] = volume;
    gfn::SfxPlay(c);  // SfxPlay
}

// TitleGoToScreen 0x7FD6BCF0 (menu, screen, row): the screen changes on the menu's next frame,
// with `row` selected on it (TitleScreenChange writes it to the cursor). The game's screens pass
// the row to come back to: Options goes back to the main menu with OPTIONS (1) selected, Game
// Settings back to Options with GAME SETTINGS (2) selected.
void goToScreen(Ctx& c, u32 menuObj, int screen, int row) {
    // To a Lua screen: as TitleGoToScreen does itself for the main menu, Options and Rogue
    // Leaders (screens 4-6): the backdrop folds away (its out animation) before the change
    if (screen == kHostScreen) wr8(menuObj + 0x32, 1), wr8(menuObj + 0x35, 0);
    c.r[3] = menuObj, c.r[4] = u32(screen), c.r[5] = u32(std::max(row, 0));
    gfn::TitleGoToScreen(c);
}

// The text of a slot (ASCII; the game's font has no other letters). Also the few control
// characters and icons the game's own texts use (Rogue Leaders, 0x7FD7853C): "\n" a new line,
// "\1" (before a pilot's name), "\4" (before a number) and the icons "\16" "\17" "\18" "\24"
// (over the medal columns: bronze, silver, gold, aces; which is which guessed from their order).
// Any other byte shows as "?". (0x7FD3E418 copies each byte to a UTF-16 character, at most 0x400.)
bool textByteOk(u8 ch) {
    return (ch >= 0x20 && ch < 0x7F) || ch == '\n' || ch == 0x01 || ch == 0x04 || ch == 0x10 || ch == 0x11 ||
           ch == 0x12 || ch == 0x18;
}
void setSlotText(Ctx& c, u32 slot, const std::string& utf8) {
    const std::string text = lang::fold(utf8);  // (other languages: É shows as E, the game's font has no accents)
    u32 n = 0;
    for (; n < text.size() && n < kTextScratchSize - 1; n++) {
        const u8 ch = u8(text[n]);
        wr8(kTextScratch + n, textByteOk(ch) ? ch : u8('?'));
    }
    wr8(kTextScratch + n, 0);
    c.r[3] = slot, c.r[4] = kTextScratch;
    gfn::TextSetString8(c);  // the slot's text, from an 8-bit string (copied into the slot)
}

// One text slot, made as the game's screens make theirs: the style (and the game's own text) of a
// text key (TextLookup 0x7FD58DD8), then MenuItemSetText 0x7FD58EF0 either at x, y on the screen
// (r5 = 0, the main menu's way) or on a node of the 3D backdrop with x, y as the offset from it
// (r5 = 1 plus the node in menu+0x4508, the Options / Special Features way: the text then moves
// with the backdrop, unfolding and folding with it). The text given replaces the key's own.
struct SlotSpec {
    u32 key = kTextTemplate;              // the guest address of the text key's name
    std::optional<u32> node;              // on this backdrop node, else at x, y
    float x = 0.f, y = 0.f;
    std::optional<float> scale;           // the text's scale (else the style's)
    std::optional<float> iconX;           // the row's spinning icon moved by this (its +0x20)
    std::optional<u32> iconNode;          // the row's icon on this backdrop node (MenuItemSetId)
    const std::string* text = nullptr;    // else the key's own text
};

u32 makeSlot(Ctx& c, u32 menuObj, u32 index, const SlotSpec& s) {
    c.r[3] = s.key;
    gfn::TextLookup(c);
    const u32 style = c.r[3];
    const u32 slot = rd32(menuObj + kSlots) + index * kSlotSize;
    c.r[3] = style, c.r[4] = slot, c.r[5] = s.node ? 1u : 0u;
    setF(c, 1, s.x), setF(c, 2, s.y);
    gfn::MenuItemSetText(c);
    if (s.node) wr32(rd32(menuObj + kLayoutIds) + index * 4, *s.node);
    const u32 row = rd32(menuObj + kRowObjects) + index * kRowObjectSize;
    if (s.iconX) wr32(row + kRowIconX, fbits(*s.iconX)), wr32(row + kRowIconY, fbits(0.f));
    if (s.iconNode) {
        c.r[3] = row, c.r[4] = *s.iconNode;
        gfn::MenuItemSetId(c);  // MenuItemSetId: the row's icon on that node (Options' bars)
    }
    if (s.text) setSlotText(c, slot, *s.text);
    c.r[3] = slot, c.r[4] = 1;
    gfn::TextSetVisible(c);  // shown
    if (s.scale) {
        c.r[3] = slot;
        setF(c, 1, *s.scale);
        gfn::TextSetCharScale(c);
    }
    return slot;
}

// A text key a mod names ("FrntEnd_opts_main_options"): copied where TextLookup reads it. The
// game looks it up by name in its text table; an unknown name gives the table's default entry.
// another language's words for a game text key (menus\text\<code>.lua, lang.h): the slot keeps the key's style
// and shows these (the disc has the game's texts in English only)
void keyText(const std::string& key, std::string& buf, const std::string*& text) {
    if (text || key.empty()) return;
    if (std::string t = lang::gameKey(key); !t.empty()) buf = std::move(t), text = &buf;
}

u32 keyAddress(const std::string& key) {
    if (key.empty()) return kTextTemplate;
    u32 n = 0;
    for (; n < key.size() && n < kKeyScratchSize - 1; n++) wr8(kKeyScratch + n, u8(key[n]));
    wr8(kKeyScratch + n, 0);
    return kKeyScratch;
}

void setAlign(Ctx& c, u32 slot, u32 align) {
    c.r[3] = slot, c.r[4] = align;
    gfn::TextSetAlign(c);
}

// The flash over a row (the selection flash: selecting, and going back from the BACK row)
void flashRow(Ctx& c, u32 menuObj, int row) {
    c.r[3] = menuObj + kFlash, c.r[4] = u32(row), c.r[5] = 1, c.r[6] = rd8(menuObj + kPage);
    gfn::MenuCursorUpdate(c);
}

// The rows' highlight and the game's selection state (as every screen's Enter ends)
void selectionChanged(Ctx& c, u32 menuObj) {
    c.r[3] = menuObj;
    gfn::MenuSelectionChanged(c);
}

// The select sound and flash, as the main menu's Update on A (0x7FD6C284)
void selectFeedback(Ctx& c, u32 menuObj, int row) {
    playSound(c, kSfxSelect, kSfxVolume);
    flashRow(c, menuObj, row);
}

bool menuObjectOk(u32 m) { return m >= 0x7FC00000u && m < 0x81800000u && rd32(m + kSlots) >= 0x7FC00000u; }

// ---- the menu B-wing / X-wing cards in widescreen ------------------------------------------------
// The ship cards along the menus' edge (B-wing left/right, X-wing left/right, each with a Front and a Back variant
// picked at random: models 21-28 of the front end's model table 0x7FDE6148; OBJfrontendFlashy, vtable 0x7FDE631C,
// Update 0x7FD7A078, Draw 0x7FD7A14C) are flat orthographic pieces with small CMPR textures (the B-wing's S-foil
// arm 336x64). In widescreen the bridge repeats the menu's background mosaic into the sides: a run of ascending CMPR
// tile textures marks them as background tiles (gx_bridge.cpp tileDraw). A card drawn right after the mosaic, with
// its textures allocated after the tiles', joined that run, so its pieces were drawn again one 4:3 width to each
// side: the "extra arm" left of the right B-wing (Special Features, Extras, our Lua panels: TitleScreenSetup B 12),
// random with where the textures landed. Not in 4:3 or on GameCube (2026-12-12). The card's draw is bracketed
// with a BP marker (gx_bridge.h kMenuCardMagic): nothing inside is taken for a background tile.
void cardMarker(bool open) {
    wr8(0xCC008000, 0x61);  // a BP marker in the game's stream (as sky.cpp's)
    wr32(0xCC008000, 0x7E000000u | gfx::kMenuCardMagic | (open ? 0u : 1u));
}

// ---- what mods gave ------------------------------------------------------------------------------
// A text: fixed, or a function asked each time the screen opens.
struct Text {
    std::string fixed;
    Callback fn;
    bool given() const { return bool(fn) || !fixed.empty(); }
};

// Positions mods give are percentages of the menu's 4:3 screen from its top-left corner: x 0-100
// across, y 0-100 down. The game's text positions are in a 640 x 480 space (the main menu's
// START is at 160, 80: x 25%, y 16.7%; its rows are 27 apart: 5.625%) and place an item's left
// edge.
constexpr float kScreenW = 640.f, kScreenH = 480.f;
float pctX(double pct) { return float(pct) * kScreenW / 100.f; }
float pctY(double pct) { return float(pct) * kScreenH / 100.f; }

// Where an item (or the idle timer) goes: one of the game's screens, or a Lua screen by name.
struct Target {
    int screen = -1;
    std::string luaScreen;
};

struct Item {
    Text text;                          // (else the text key's own text)
    std::string key;                    // a game text key: its style and its text
    std::optional<u32> node, iconNode;  // on a backdrop node; its icon on a backdrop node
    std::optional<double> x, y;         // its own place (percent), else where the list puts it
    std::optional<double> scale;
    std::optional<u32> align;           // kAlign*, else the screen's
    std::optional<double> iconX;        // its spinning icon moved by this (percent across)
    Callback onSelect;
    std::optional<Target> go;           // selecting it goes there (after on_select)
    bool isBack = false;                // it is the screen's BACK: B selects it too
    bool start = false;                 // START selects it too (while it is the row selected)
    std::optional<u32> sound;           // the sound A plays on it (else select, or back on BACK)
    bool flash = true;                  // the selection flash over it when selected
    std::optional<u32> volume;          // opens the game's volume slider: 0 music, 1 fx, 2 speech
    // A row showing one of several values (Game Settings' ON / OFF): each choice a text of its own
    // on the row's place, the one value() names shown. A, left and right call on_change(step).
    struct Choice {
        std::string key;
        Text text;
        std::optional<std::array<u32, 4>> color;  // its colour 0 (r, g, b, a)
    };
    std::vector<Choice> choices;
    Callback value, onChange;
    std::optional<bool> visible;  // false: not shown
    Callback visibleFn;           // shown only while it returns true (asked when the screen opens)
    std::string unlock;  // shown only once the game's save has it (profile.unlocked's names)
};

// An item's unlock / visible say it is shown now (a failed mod's visible hides it)
bool itemShown(const Item& it) {
    if (!it.unlock.empty() && !rt::lua::profile::unlocked(it.unlock)) return false;
    if (it.visible && !*it.visible) return false;
    if (!it.visibleFn) return true;
    const sol::object r = call(it.visibleFn);
    return r.valid() && r.get_type() != sol::type::lua_nil && !(r.get_type() == sol::type::boolean && !r.as<bool>());
}

// menu.extend: an item added to one of the game's screens
struct Extension {
    int screen;
    Item item;
    double order = 0;  // menu.extend's order: lower first, the same in the order they were added
    int mod = -1;      // the mod that added it (shown while that mod runs; an item with only go has no callback)
};

// menu.screen: a screen of Lua's own (shown on screen 3); menu.replace: a game screen's own
// Enter and Update done by Lua (shown on that screen, so the game's transitions stay its own)
struct LuaScreen {
    std::string name;
    int gameScreen = -1;  // menu.replace: the game screen it is; -1: a Lua screen of its own
    int mod = -1;         // the mod that made it (a replacement whose mod failed: the game's own)
    Text title;
    std::string titleKey;
    std::optional<u32> titleNode;
    std::vector<Item> items;
    bool backRow = true;  // a BACK row of its own after the items
    Callback onEnter, onBack;
    // the list's place (percent): its first row at x, y, the rows `spacing` apart (default: the
    // main menu's START and its spacing); the title 1.5 rows above the first, or at title_x/title_y
    std::optional<double> x, y, spacing, titleX, titleY;
    // "panel" (the default): the Special Features screen's layout, tied to the backdrop model so it
    // animates as the game's screens do; x / y / title_x / title_y then move the list (and title)
    // from there. "free": every row at x, y on the screen, the main menu's look (no fold animation).
    bool panel = true;
    std::optional<u32> align;  // the rows' alignment (kAlign*); default: the style's (left)
    std::optional<std::array<u32, 3>> backdrop;  // TitleScreenSetup's three layers
    struct Music {
        u32 group, song, volume;
    };
    std::optional<Music> music;
    std::optional<int> parent;  // B / BACK go back to this game screen (menu.replace)
    int parentRow = 0;          // with this row selected there (parent_row, from 1)
    bool wrap = true;           // up on the first row selects the last, down on the last the first
    bool newClipOnSelect = false;  // selecting changes the background clip (Options)
    double idleSeconds = 0;     // > 0: with no button pressed that long, idle_go / on_idle
    std::optional<Target> idleGo;
    Callback onIdle;
    // texts that are not rows (a copyright line, a hint): shown, never selected
    struct Label {
        Text text;
        std::string key;                     // the game's text and style, else the main menu's style
        std::optional<double> x, y;          // percent of the screen
        std::optional<u32> node;             // or on a backdrop node (folds with the screen)
        std::optional<double> scale;
        std::optional<u32> align;
        std::optional<std::array<u32, 4>> color;
    };
    std::vector<Label> labels;
    // A board (Rogue Leaders' list of pilots): rows of texts in columns, one page of rows at a
    // time. Left / right turn the page (and it turns by itself), the rows sliding out and the next
    // page's in, as the game's own board does (0x7FD78150 / 0x7FD78330). Places are percent of the
    // screen, as everywhere (the game's are in a 640 x 480 space).
    struct Cell {
        Text text;                                  // a text, or fn(page, row) (the caption: fn(page))
        std::optional<double> x;                    // percent across ...
        Callback xFn;                               // ... or fn() -> percent, asked as the screen opens
        std::optional<double> y;                    // the caption: its y; a column: added to the row's y
        std::optional<u32> align;                   // default left
        std::optional<double> scale;
        std::optional<std::array<u32, 4>> color;
        std::optional<std::array<double, 2>> offset;  // the text's own offset (slot +0x30 / +0x34), percent
        double slide = 1;                           // 1: in from the top, out at the bottom; -1: the other way; 0: still
        std::optional<bool> visible;                // false, or fn() returning false: not shown
        Callback visibleFn;
    };
    struct Board {
        int pages = 1;
        std::optional<int> firstPage;  // page = n, or page = fn() -> n: the page shown first (1 ..)
        Callback pageFn;
        double autoTurn = 5.0 / 0.9;   // seconds a page stays before the next comes (the game's); 0: never
        int rows = 5;                  // rows on a page
        double y = 145.0 * 100 / 480, spacing = 50.0 * 100 / 480;  // the first row's y, the rows' spacing
        double slide = 500.0 * 100 / 480;  // how far the rows slide
        std::optional<Cell> caption;   // a text over the page (Rogue Leaders: FIRST FIVE / SECOND FIVE)
        std::vector<Cell> columns;
    };
    std::optional<Board> board;
};

struct Event {
    std::string name;
    Callback fn;
};

std::vector<Extension> s_extensions;
std::vector<LuaScreen> s_screens;
std::vector<Event> s_events;

// s_extensions' indices by their order (see Extension)
std::vector<size_t> extensionOrder() {
    std::vector<size_t> out(s_extensions.size());
    for (size_t i = 0; i < out.size(); i++) out[i] = i;
    std::stable_sort(out.begin(), out.end(), [](size_t a, size_t b) { return s_extensions[a].order < s_extensions[b].order; });
    return out;
}

// what the screen shown has of Lua's
int s_shownScreen = -1;               // the screen these rows belong to
std::vector<int> s_shownExtensions;   // (a game screen's own Enter) row - first added row -> s_extensions index
int s_firstAddedRow = 0;
bool s_hostActive = false;            // screen 3 shows the Lua screen s_open
std::string s_open;                   // the Lua screen open (or to open on screen 3)
std::string s_shown;                  // the Lua screen (or replacement) built on the screen shown
// its rows: an item of its own, an item from menu.extend, or its BACK row
struct Row {
    enum Kind { Own, Added, Back } kind;
    size_t index;
    std::vector<u32> choiceSlots{};  // (a row with choices) the text slot of each choice
};
std::vector<Row> s_rows;
int s_wantCursor = -1;                // the row to select when the Lua screen is built again
int s_lastCursor = -1;                // the Lua screen's selection on its last frame (wrapping)
bool s_rebuilding = false;            // the Lua screen opens again (menu.refresh, a reload)
// the board of the screen shown (see LuaScreen::Board)
struct BoardRun {
    bool active = false;
    enum Phase { In, Wait, Out, Leave } phase = In;
    int page = 1;            // 1 ..
    int turn = 1;            // the turn under way: +1 the next page, -1 the one before
    float t = 0;             // the phase's time (0 .. 1 sliding; the game's pace: 0.9 a second)
    float off = 0;           // how far the rows are slid (menu space)
    float leaveFrom = 0;     // (Leave) where they were when the screen began to change
    u32 captionSlot = 0;     // its text slots: the caption, then row by row, column by column
    u32 firstCell = 0;
    float captionX = 0;
    std::vector<float> colX;
    std::vector<bool> colShown;
    bool youRow = false;     // the game's 3D marker on "your" row (Rogue Leaders after a game over)
};
BoardRun s_board;
std::unordered_map<std::string, u32> s_textEntries;  // game.text: key -> the game's text entry
float s_idleLeft = 0;                 // seconds until the idle action
bool s_original = false;              // Ctrl+O: the game's own screens instead of menu.replace's

// where B goes back to: the game's screen, or a Lua screen (name)
struct Parent {
    int screen;
    std::string luaScreen;
    int row;  // the row that was selected there
};
std::vector<Parent> s_backStack;

// queued by Lua, done by the hook (see the top)
struct Sound {
    u32 id, volume;
};
std::vector<Sound> s_sounds;
struct QueuedMusic {
    u32 group, song, volume;
    u32 fadeMs = 0;  // music.set: the old song fades out and this one in over it (0: music.play, a cut)
};
std::optional<QueuedMusic> s_music;  // music.play() / music.set()
bool s_musicStop = false;            // music.stop(), at the mission's next frame
bool s_saveSettings = false;  // game.save_settings()
int s_launchLevel = -1;       // level.load(): the level to start (via screen 27, see launchEnter)
struct ScreenChange {
    int screen;
    int row = 0;                  // the row to select there
    bool overlay = false;         // shown over this screen (the "restore defaults?" questions)
    std::optional<u32> volume{};  // the volume slider for this volume (screen 16)
};
std::optional<ScreenChange> s_change;
// nav.h toMenu: back from a level or the Custom Missions room, the screen to go on to once the main menu is up
struct MenuReturn {
    std::string luaScreen;
    int screen = 4, row = 0;
};
std::optional<MenuReturn> s_return;

LuaScreen* findScreen(const std::string& name) {
    for (LuaScreen& s : s_screens)
        if (s.name == name) return &s;
    return nullptr;
}

// The replacement of a game screen, while it is to be used (not after Ctrl+O, not once its mod
// has failed).
LuaScreen* replacementFor(int screen) {
    if (s_original) return nullptr;
    for (LuaScreen& s : s_screens)
        if (s.gameScreen == screen && !modFailed(s.mod)) return &s;
    return nullptr;
}

std::string textOf(const Text& t) {
    if (!t.fn) return t.fixed;
    sol::object v = call(t.fn);
    return v.is<std::string>() ? v.as<std::string>() : std::string("?");
}

int screenNumber(const sol::object& target) {
    if (target.is<int>()) return target.as<int>();
    if (target.is<std::string>()) {
        const std::string name = target.as<std::string>();
        for (const NamedScreen& s : kScreens)
            if (name == s.name) return s.screen;
        throw sol::error("unknown screen \"" + name + "\" (menu.SCREEN lists them)");
    }
    throw sol::error("a screen is a name such as \"main\" or a number");
}

bool safeScreen(int n) {
    for (const NamedScreen& s : kScreens)
        if (s.screen == n) return true;
    return false;
}

void emit(const char* name, int screen, const std::string& luaScreen) {
    for (size_t i = 0; i < s_events.size(); i++)  // (by index: a handler may add handlers)
        if (s_events[i].name == name) {
            const Callback cb = s_events[i].fn;
            if (luaScreen.empty()) call(cb, screen, sol::lua_nil);
            else call(cb, screen, luaScreen);
        }
}

// The game's options saved to the memory card when they changed (as Options' Update does on its
// way back, 0x7FD6C8C0: the options block 0x7FE1C4A0 starts with its "changed" byte, and
// r13-0x4AB0 says a card is there)
constexpr gaddr::GameAddr kOptionsBlock = gaddr::kProgress, kCardPresent = gaddr::kCardPresent;
void saveSettings(Ctx& c) {
    if (rd8(kOptionsBlock) == 0 || rd8(kCardPresent) == 0) return;
    c.r[3] = kOptionsBlock;
    gfn::OptionsSaveToCard(c);
}

// The game's options (settings.get_game / settings.set_game), in the options block as the settings
// screens change them: Game Settings' six are bits of the byte at +0x648 (OptionSetFlag
// 0x7FD57D7C), Sound Settings' stereo is the word at +0x64C (0x7FD57DE8, which also switches the
// sound output with 0x7FD4B734), the three volumes the bytes at +0x650 (music, fx, speech).
// Changing one sets the block's "changed" byte (+0), so it is saved on the way out of Options.
struct OptionBit {
    const char* name;
    u8 mask;
};
constexpr OptionBit kOptionBits[] = {
    {"cockpit", 0x01}, {"enemy_cam", 0x02}, {"roll", 0x04}, {"level", 0x08}, {"crosshair", 0x10}, {"rumble", 0x20},
};
constexpr gaddr::GameAddr kOptionFlags = kOptionsBlock + 0x648, kOptionStereo = kOptionsBlock + 0x64C, kOptionVolumes = kOptionsBlock + 0x650;
std::optional<bool> s_stereoChanged;  // the sound output to switch (queued: see flush)

const OptionBit* optionBit(const std::string& name) {
    for (const OptionBit& o : kOptionBits)
        if (name == o.name) return &o;
    return nullptr;
}

// Starting a level from the menus (level.load), as the game leaves its menus for a mission:
// the Select Mission screen (27) is where the front end ends. Its Enter (0x7FD73690) sets the
// main loop's mode (0x7FDE8254: 3 = run a level) and level (0x7FDE8258, with 0x7FDE825C), marks
// the front end as finishing (r13-0x4AB2 = 3), folds the backdrop away (TitleScreenSetup 0x1E,
// 0xA, 0x18, 1) and stops the background movie (MovieStop 0x7FD30A38). Its Update then waits for
// the fold and the movie and ends the front end (0x7FDF8219 = 1); the main loop runs the level.
// Here screen 27 opens as usual and, while a level is waiting, this replaces its Enter with the
// same steps for that level. Mode 3 skips the hangar (found by the function naming thread,
// 2026-11-29: untested in game).
constexpr gaddr::GameAddr kMainMode = gaddr::kMainMode, kNextLevel = gaddr::kMission, kNextLevelPart = gaddr::kMissionPart;
constexpr gaddr::GameAddr kFrontEndState = gaddr::kLivesOrFrontEnd;  // r13-0x4AB2
constexpr int kSelectMission = 27;
constexpr int kMaxLevel = 16;  // l00-l16 (l18-l21 are the hangars, l22 the front end)
void launchEnter(Ctx& c, u32 m, int level) {
    log("starting level %02d (level.load)", level);
    wr32(kMainMode, 3);
    wr32(kNextLevel, u32(level));
    wr32(kNextLevelPart, 0);
    wr8(kFrontEndState, 3);
    c.r[3] = m, c.r[4] = 0x1E, c.r[5] = 0xA, c.r[6] = 0x18, c.r[7] = 1;
    gfn::TitleScreenSetup(c);
    gfn::MovieStop(c);  // MovieStop
}

void openLuaScreen(const std::string& name, bool remember);  // (below)

// The queued sounds, settings save and screen change (see the top).
void flush(Ctx& c) {
    rt::lua::profile::frame();  // mods' storage files, at most once a second (lua_profile.cpp)
    for (const Sound& s : s_sounds) playSound(c, s.id, s.volume);
    s_sounds.clear();
    if (s_music) {
        soundmem::allowSong(s_music->group, s_music->song);  // (any song: sound_memory.cpp)
        c.r[3] = s_music->group, c.r[4] = s_music->song, c.r[5] = s_music->volume, c.r[6] = s_music->fadeMs;
        setF(c, 1, 0.f);
        gfn::MusicPlay(c);  // MusicPlay (as a screen's music; r6 the fade in, ms; the old song fades out over it, 300 if 0)
        s_music.reset();
    }
    if (s_stereoChanged) {
        c.r[3] = *s_stereoChanged ? 1u : 0u;
        gfn::SoundOutputApply(c);  // (the sound output, as 0x7FD57DE8 does once it has set the option)
        s_stereoChanged.reset();
    }
    if (s_saveSettings) saveSettings(c), s_saveSettings = false;
    if (const int lv = ext::takeLaunchLevel(); lv >= 0 && lv <= kMaxLevel) s_launchLevel = lv;  // (a tool: ext.h launchLevel)
    // level.load (custom_level.cpp; a hangar l18-l21 hosts the ship editor's stage)
    if (const int lv = rt::level::takeLaunch(); (lv >= 0 && lv <= kMaxLevel) || (lv >= 18 && lv <= 21)) s_launchLevel = lv;
    if (s_launchLevel >= 0 && !s_change) s_backStack.clear(), s_change = ScreenChange{kSelectMission};
    // the Custom Missions room (mission_select.h): Select Mission's own Enter / Update open the room (its exit
    // brings the front end back on the main menu itself)
    if (rt::missionsel::takeOpenRoom() && !s_change) s_backStack.clear(), s_change = ScreenChange{kSelectMission};
    // back from a level or the Custom Missions room (nav.cpp): on from the main menu to where it was opened from
    if (s_return && !s_change && int(rd8(kScreenByte)) == kMainScreen) {
        const MenuReturn r = *s_return;
        s_return.reset();
        s_backStack.clear();
        if (!r.luaScreen.empty() && findScreen(r.luaScreen)) {
            openLuaScreen(r.luaScreen, true);  // (B: back to the main menu)
            s_wantCursor = r.row;
        } else if (r.luaScreen.empty() && safeScreen(r.screen)) {
            s_change = ScreenChange{r.screen, r.row};
        } else {
            log("back to \"%s\": no such screen now (after a reload?): the main menu", r.luaScreen.c_str());
        }
    }
    if (s_change) {
        const u32 m = rd32(kMenuPtr);
        if (menuObjectOk(m) && rd8(m + kPending) == kNoScreenChange) {
            if (s_change->volume) {
                // as Sound Settings opens its slider (0x7FD6F9B0): which volume (menu+4) and its
                // value (menu+8, from the options block's three volume bytes at +0x650)
                const u32 v = *s_change->volume;
                wr8(m + 0x34, 1);
                wr32(m + 4, v);
                wr32(m + 8, rd8(kOptionsBlock + 0x650 + v));
                wr8(m + 0x31, 0);
                goToScreen(c, m, kVolumeSlider, 0);
            } else if (s_change->screen == kMultiplayer) {
                // co-op's pages are OPTIONS with a page of its own; its BACK comes back to the row picked here
                if (coopnet::available()) {
                    coopmenu::open(std::max(int(s8(rd8(m + kCursor))), 0));  // (the row selected now)
                    goToScreen(c, m, kOptionsScreen, 0);
                } else {
                    log("multiplayer: this build has no online co-op (tools\\build_netdeps.ps1)");
                }
            } else {
                if (s_change->overlay) wr8(m + 0x31, 1);
                goToScreen(c, m, s_change->screen, s_change->row);
            }
        }
        s_change.reset();
    }
}

// The row selected now (0 when there is no menu)
int currentRow() {
    const u32 m = rd32(kMenuPtr);
    return menuObjectOk(m) ? std::max(int(s8(rd8(m + kCursor))), 0) : 0;
}

// Opens a Lua screen (queued), remembering where B goes back to.
void openLuaScreen(const std::string& name, bool remember) {
    if (remember) {
        const int screen = int(rd8(kScreenByte));
        s_backStack.push_back({screen, screen == kHostScreen && s_hostActive ? s_open : std::string(), currentRow()});
    }
    s_open = name;
    s_wantCursor = -1;
    s_change = ScreenChange{kHostScreen};
}

// Goes to a target (queued): a game screen (its own way back: the remembered ones are dropped) or
// a Lua screen.
void goTo(const Target& t) {
    if (!t.luaScreen.empty()) {
        if (!findScreen(t.luaScreen)) return void(log("go: no Lua screen \"%s\"", t.luaScreen.c_str()));
        return openLuaScreen(t.luaScreen, true);
    }
    if (overlayScreen(t.screen)) {
        // a question over this screen: its NO comes back to this row (the way back stays)
        s_change = ScreenChange{t.screen, currentRow(), true};
        return;
    }
    s_backStack.clear();
    s_change = ScreenChange{t.screen};
}

// B, or BACK: the screen before, with the row selected there again (the main menu when nothing
// is remembered).
void goBack() {
    Parent p{kMainScreen, "", 0};
    if (!s_backStack.empty()) p = s_backStack.back(), s_backStack.pop_back();
    if (!p.luaScreen.empty()) s_open = p.luaScreen, s_wantCursor = p.row;
    s_change = ScreenChange{p.luaScreen.empty() ? p.screen : kHostScreen, p.row};
}

// ---- the game's screens with items added ----------------------------------------------------------
// After a game screen's own Enter: its items from menu.extend, below its own. Only where its rows
// are its first text slots (row n = slot n) and have room.
void addExtensions(Ctx& c, u32 m, int screen) {
    s_shownScreen = screen;
    s_shownExtensions.clear();
    if (screen != kMainScreen) return;  // (the other screens place items by layout: later)
    const int rows = int(s8(rd8(m + kRowsEnd)));
    const int used = int(rd8(m + kSlotsUsed));
    if (rows != used || rows < 2) {
        log("main menu: %d rows in %d text slots, not the usual layout: no items added", rows, used);
        return;
    }
    const float x = gameFloat(c, kItemX), y0 = gameFloat(c, kItemY0), y1 = gameFloat(c, kItemY1);
    const float step = y1 - y0;  // (START to OPTIONS)
    s_firstAddedRow = rows;
    int row = rows;
    for (const size_t i : extensionOrder()) {
        const Extension& e = s_extensions[i];
        if (e.screen != screen || modFailed(e.mod) || !itemShown(e.item)) continue;
        if (row >= kMaxRows || row - rows >= kMaxExtraMainItems) {
            log("main menu: no room for more items (%d at most), \"%s\" left out", kMaxExtraMainItems, textOf(e.item.text).c_str());
            break;
        }
        const Item& it = e.item;
        const std::string text = textOf(it.text);
        SlotSpec spec;
        spec.x = it.x ? pctX(*it.x) : x, spec.y = it.y ? pctY(*it.y) : y0 + step * float(row);
        spec.scale = gameFloat(c, kItemScale), spec.text = &text;
        makeSlot(c, m, u32(row), spec);
        s_shownExtensions.push_back(int(i));
        row++;
    }
    if (row == rows) return;
    wr8(m + kRowsEnd, u8(row));
    wr8(m + kSlotsUsed, u8(row));
    selectionChanged(c, m);
}

// Before a game screen's own Update: A on an added item is the mod's (the screen's own Update
// would take it for one of its items: the main menu goes to Options on any row but the first).
void extensionsUpdate(Ctx& c, u32 m, int screen) {
    if (screen != s_shownScreen || s_shownExtensions.empty() || rd8(m + kPending) != kNoScreenChange) return;
    const u8 pressed = u8(rd8(m + kPressed));
    if (!(pressed & kButtonA)) return;
    const int index = int(s8(rd8(m + kCursor))) - s_firstAddedRow;
    if (index < 0 || index >= int(s_shownExtensions.size())) return;
    wr8(m + kPressed, pressed & u8(~(kButtonA | kButtonStart)));  // (the screen's own Update: no A)
    selectFeedback(c, m, s_firstAddedRow + index);
    call(s_extensions[size_t(s_shownExtensions[size_t(index)])].item.onSelect);
}

// ---- screens built by Lua (on screen 3, or a game screen menu.replace took) -------------------------
// The gold of the game's titles: their colour 0 (as Options' and Special Features' Enter set it)
void makeGold(Ctx& c, u32 slot) {
    c.r[3] = slot, c.r[4] = 0, c.r[5] = 0xEB, c.r[6] = 0xD7, c.r[7] = 0x7D, c.r[8] = 0xFF;
    gfn::TextSetColor(c);
}

const Item* rowItem(const LuaScreen& s, const Row& r) {
    if (r.kind == Row::Own) return r.index < s.items.size() ? &s.items[r.index] : nullptr;
    if (r.kind == Row::Added) return r.index < s_extensions.size() ? &s_extensions[r.index].item : nullptr;
    return nullptr;
}

// What a screen's Enter does beyond its items. The main menu's and Options' Enter (and so Lua's
// own screens) set the fold flags (+0x32 / +0x35), call 0x7FD76500 and pick another background
// clip; the settings screens' Enter (Game Settings 0x7FD6DA0C, Sound Settings 0x7FD6F4EC) do
// none of that: the clip goes on playing behind them.
// Rogue Leaders' Enter (0x7FD6C9F0) does none of it either.
bool fullEnter(int gameScreen) { return gameScreen != kGameSettings && gameScreen != kSoundSettings && gameScreen != kRogueLeaders; }

// The text slots a screen may use: the game's screens use 15 at most (Game Settings: its rows,
// its title and the OFF texts). Choices past that are left out.
constexpr u32 kMaxSlots = 15;
constexpr u32 kSlotRow = 0x3C34;  // per text slot: the row whose highlight it shares (-1: its own)

void showSlot(Ctx& c, u32 slot, bool on) {
    c.r[3] = slot, c.r[4] = on ? 1u : 0u;
    gfn::TextSetVisible(c);
}

// The choice of each row with choices shown, the one its value() names (as Game Settings' refresh
// 0x7FD6E034 shows ON or OFF per option)
void showChoices(Ctx& c, const LuaScreen& s) {
    for (const Row& r : s_rows) {
        const Item* it = rowItem(s, r);
        if (!it || r.choiceSlots.empty()) continue;
        sol::object v = call(it->value);
        int n = v.is<int>() ? v.as<int>() : 1;
        if (n < 1 || n > int(r.choiceSlots.size())) n = 1;
        for (size_t i = 0; i < r.choiceSlots.size(); i++) showSlot(c, r.choiceSlots[i], int(i) == n - 1);
    }
}

void setColor(Ctx& c, u32 slot, const std::array<u32, 4>& rgba) {
    c.r[3] = slot, c.r[4] = 0, c.r[5] = rgba[0], c.r[6] = rgba[1], c.r[7] = rgba[2], c.r[8] = rgba[3];
    gfn::TextSetColor(c);
}

// ---- boards (LuaScreen::Board) ----------------------------------------------------------------------
// Rogue Leaders' board (decoded 2026-11-30 from 0x7FD6C9F0, 0x7FD780A8, 0x7FD78150, 0x7FD78330,
// 0x7FD7853C): its texts are plain text slots (no text key): alignment, the menu's font
// (menu+0x3B84), a scale, sometimes a colour and an offset. The board object at menu+0x6774 runs
// states: slide in (the offset 500 x (1 - t)^5, t growing 0.9 a second), wait (after t > 5 the next
// page comes by itself; left / right: at once), slide out (-500 x t^5), the next page's texts, slide
// in again. Leaving the screen, it slides on from where it was (offset +- 500 t^2). Each row's y is
// 145 + 50 n - offset; the caption's and the mission / rank text's y move the other way (+ offset).
constexpr gaddr::GameAddr kMenuFrameSeconds = gaddr::kMenuFrameSeconds;  // the menu's frame time (seconds)
constexpr gaddr::GameAddr kGameFrameSeconds = gaddr::kGameFrameSeconds;  // r13-0x5028 (Rogue Leaders' marker animation)
constexpr u32 kMaxBoardSlots = 60;    // (a page of text slots holds 70: 0x1D88 bytes; the game's board uses 38)
constexpr u32 kMenuFont = 0x3B84;     // the menu's font (a text slot's +4)
constexpr u32 kSlotX = 0x14, kSlotY = 0x18, kSlotOffset = 0x30;
constexpr u32 kGameBoard = 0x6774;    // the game's own board object (its state byte +0xC, first page +0xE)
constexpr u32 kShowYou = 0x3C;        // menu+0x3C: draw the 3D marker on "your" row (0x7FD6B4D4 -> 0x7FD76A34)
constexpr u32 kYouSpin = 0x38, kYouTurn = 0x608C;  // its animation (Rogue Leaders' Update, 0x7FD6CF44)

std::string cellText(const LuaScreen::Cell& cell, int page, std::optional<int> row) {
    if (!cell.text.fn) return cell.text.fixed;
    sol::object v = row ? call(cell.text.fn, page, *row) : call(cell.text.fn, page);
    if (v.is<std::string>()) return v.as<std::string>();
    if (v.get_type() == sol::type::number) {
        const double d = v.as<double>();
        const long long n = static_cast<long long>(d);
        return d == double(n) ? std::to_string(n) : std::to_string(d);
    }
    return std::string();  // (nil: empty)
}

u32 boardSlot(u32 m, u32 index) { return rd32(m + kSlots) + index * kSlotSize; }

// A text slot as the game's board makes them (Rogue Leaders' Enter)
void makeCell(Ctx& c, u32 m, u32 index, const LuaScreen::Cell& cell) {
    const u32 slot = boardSlot(m, index);
    setAlign(c, slot, cell.align.value_or(kAlignLeft));
    wr32(slot + 4, rd32(m + kMenuFont));
    if (cell.scale) {
        c.r[3] = slot;
        setF(c, 1, float(*cell.scale));
        gfn::TextSetCharScale(c);
    }
    if (cell.color) setColor(c, slot, *cell.color);
    if (cell.offset) wr32(slot + kSlotOffset, fbits(pctX((*cell.offset)[0]))), wr32(slot + kSlotOffset + 4, fbits(pctY((*cell.offset)[1])));
    showSlot(c, slot, true);
}

// The page's texts
void boardFill(Ctx& c, u32 m, const LuaScreen& s) {
    const LuaScreen::Board& b = *s.board;
    if (b.caption) setSlotText(c, boardSlot(m, s_board.captionSlot), cellText(*b.caption, s_board.page, std::nullopt));
    u32 i = s_board.firstCell;
    for (int r = 0; r < b.rows; r++)
        for (size_t k = 0; k < b.columns.size(); k++, i++) {
            const u32 slot = boardSlot(m, i);
            if (s_board.colShown[k]) setSlotText(c, slot, cellText(b.columns[k], s_board.page, r + 1));
            showSlot(c, slot, s_board.colShown[k]);
        }
    if (s_board.youRow) wr8(m + kGameBoard + 0xE, s_board.page == 1 ? 1 : 0);  // (the marker's page)
}

// The texts' places for the board's offset now
void boardPlace(u32 m, const LuaScreen& s) {
    const LuaScreen::Board& b = *s.board;
    const float off = s_board.off;
    if (b.caption) {
        const LuaScreen::Cell& cap = *b.caption;
        const u32 slot = boardSlot(m, s_board.captionSlot);
        wr32(slot + kSlotX, fbits(s_board.captionX));
        wr32(slot + kSlotY, fbits(pctY(cap.y.value_or(b.y)) - float(cap.slide) * off));
    }
    u32 i = s_board.firstCell;
    for (int r = 0; r < b.rows; r++) {
        const float rowY = pctY(b.y) + pctY(b.spacing) * float(r);
        for (size_t k = 0; k < b.columns.size(); k++, i++) {
            const LuaScreen::Cell& col = b.columns[k];
            const u32 slot = boardSlot(m, i);
            wr32(slot + kSlotX, fbits(s_board.colX[k]));
            wr32(slot + kSlotY, fbits(rowY + pctY(col.y.value_or(0.0)) - float(col.slide) * off));
        }
    }
}

bool truthy(const sol::object& v) { return v.valid() && v != sol::lua_nil && !(v.is<bool>() && !v.as<bool>()); }

// Makes the board's text slots (after the screen's other slots) and shows its first page.
u32 buildBoard(Ctx& c, u32 m, const LuaScreen& s, u32 used) {
    s_board = BoardRun{};
    wr8(m + kShowYou, 0);
    if (!s.board) return used;
    const LuaScreen::Board& b = *s.board;
    const u32 cols = u32(b.columns.size());
    const u32 need = (b.caption ? 1u : 0u) + cols * u32(b.rows);
    if (used + need > kMaxBoardSlots) {
        log("%s: the board needs %u text slots, %u are left (%u at most): not shown", s.name.c_str(), need, kMaxBoardSlots - used, kMaxBoardSlots);
        return used;
    }
    s_board.active = true;
    // the first page
    int page = b.firstPage.value_or(1);
    if (b.pageFn) {
        sol::object v = call(b.pageFn);
        if (v.is<int>()) page = v.as<int>();
    }
    s_board.page = std::clamp(page, 1, b.pages);
    // where each column goes and whether it shows (asked now, as the screen opens)
    auto xOf = [](const LuaScreen::Cell& cell) {
        double x = cell.x.value_or(0.0);
        if (cell.xFn) {
            sol::object v = call(cell.xFn);
            if (v.get_type() == sol::type::number) x = v.as<double>();
        }
        return pctX(x);
    };
    if (b.caption) s_board.captionX = xOf(*b.caption);
    for (const LuaScreen::Cell& col : b.columns) {
        s_board.colX.push_back(xOf(col));
        s_board.colShown.push_back(col.visibleFn ? truthy(call(col.visibleFn)) : col.visible.value_or(true));
    }
    if (b.caption) s_board.captionSlot = used, makeCell(c, m, used++, *b.caption);
    s_board.firstCell = used;
    for (int r = 0; r < b.rows; r++)
        for (const LuaScreen::Cell& col : b.columns) makeCell(c, m, used++, col);
    // The game's 3D marker on "your" row works on the game's own layout only: the caption in slot 2
    // and rows of 7 texts from slot 3 (0x7FD76A34 reads slot 7 n + 3).
    s_board.youRow = s.gameScreen == kRogueLeaders && b.caption && s_board.captionSlot == 2 && cols == 7 && b.rows == 5;
    wr8(m + kShowYou, s_board.youRow ? 1 : 0);
    wr8(m + kGameBoard + 0xC, 0);  // (the game's own board stays still)
    s_board.phase = BoardRun::In;
    s_board.off = pctY(b.slide);
    boardFill(c, m, s);
    boardPlace(m, s);
    return used;
}

// Left / right: the next page (or the one before), once the page has slid in
void boardTurn(const LuaScreen& s, int dir) {
    if (!s_board.active || !s.board || s.board->pages < 2 || s_board.phase != BoardRun::Wait) return;
    s_board.phase = BoardRun::Out, s_board.t = 0, s_board.turn = dir;
}

// Every frame of the screen (also while it changes to another)
void boardFrame(Ctx& c, u32 m, const LuaScreen& s) {
    if (!s_board.active || !s.board) return;
    const LuaScreen::Board& b = *s.board;
    const float slide = pctY(b.slide);
    if (rd8(m + kPending) != kNoScreenChange && s_board.phase != BoardRun::Leave)
        s_board.phase = BoardRun::Leave, s_board.t = 0, s_board.leaveFrom = s_board.off;
    s_board.t += 0.9f * bflt(rd32(kMenuFrameSeconds));
    const float t = s_board.t;
    switch (s_board.phase) {
    case BoardRun::In:
        if (t > 1.f) s_board.t = 0, s_board.off = 0, s_board.phase = BoardRun::Wait;
        else s_board.off = slide * std::pow(1.f - t, 5.f);
        break;
    case BoardRun::Wait:
        if (b.pages > 1 && b.autoTurn > 0 && t > float(b.autoTurn) * 0.9f) s_board.phase = BoardRun::Out, s_board.t = 0, s_board.turn = 1;
        break;
    case BoardRun::Out:
        if (t > 1.f) {
            s_board.t = 0;
            s_board.page = ((s_board.page - 1 + s_board.turn) % b.pages + b.pages) % b.pages + 1;
            boardFill(c, m, s);
            s_board.phase = BoardRun::In, s_board.off = slide;
        } else {
            s_board.off = -slide * std::pow(t, 5.f);
        }
        break;
    case BoardRun::Leave:
        if (t <= 1.f) s_board.off = s_board.leaveFrom + (s_board.leaveFrom < 0 ? -1.f : 1.f) * slide * t * t;
        break;
    }
    boardPlace(m, s);
    if (s_board.youRow) {
        // the marker's animation, as Rogue Leaders' Update (0x7FD6CF44)
        const float dt = bflt(rd32(kGameFrameSeconds));
        float spin = bflt(rd32(m + kYouSpin));
        spin -= 4.f * std::max(spin, 1.f) * dt;
        if (spin < 1.f) spin = 20.f;
        wr32(m + kYouSpin, fbits(spin));
        float turn = bflt(rd32(m + kYouTurn)) + 0.1f * dt;
        if (turn >= 5.f) turn -= 5.f;
        wr32(m + kYouTurn, fbits(turn));
    }
}

// What only the game's own Enter of a screen does beyond its items, for the screens menu.replace
// takes (kept here: not yet named, and nothing a mod would change)
void gameScreenExtras(Ctx& c, int screen) {
    if (screen == kMainScreen) {
        c.r[3] = 0;
        gfn::MainMenuMovieInit(c);           // (main menu Enter 0x7FD6C204)
        wr8(gaddr::kLeaderYou, 0xFF);  // (r13-0x4AAE = -1, 0x7FD6C21C)
    }
}

// In place of a screen's Enter: the rows (items, menu.extend's for a replaced game screen, BACK)
// and the title, laid out as the Special Features screen ("panel"), at positions on the screen
// ("free"), or each on the backdrop node it names.
void buildScreen(Ctx& c, u32 m, LuaScreen& s) {
    const int screen = s.gameScreen >= 0 ? s.gameScreen : kHostScreen;
    s_hostActive = s.gameScreen < 0;
    s_shown = s.name;
    s_shownScreen = screen;
    s_shownExtensions.clear();
    const bool full = fullEnter(s.gameScreen);
    if (full) wr8(m + 0x32, 1), wr8(m + 0x35, 0);  // (as the main menu's and Options' Enter)
    if (s.music) {
        soundmem::allowSong(s.music->group, s.music->song);  // (any song: sound_memory.cpp)
        c.r[3] = s.music->group, c.r[4] = s.music->song, c.r[5] = s.music->volume, c.r[6] = 0;
        setF(c, 1, 0.f);
        gfn::MusicPlay(c);  // MusicPlay (as the main menu's Enter: 88, 38, 116)
    }
    // the background (TitleScreenSetup 0x7FD6AD9C): the screen's, else Special Features' for a
    // panel and Options' for a free layout. Without one the screen was black (2026-11-29)
    c.r[3] = m, c.r[7] = 0;
    if (s.backdrop) c.r[4] = (*s.backdrop)[0], c.r[5] = (*s.backdrop)[1], c.r[6] = (*s.backdrop)[2];
    else if (s.panel) c.r[4] = 0xC, c.r[5] = 0xC, c.r[6] = 0x18;
    else c.r[4] = 6, c.r[5] = 0xB, c.r[6] = 0x18;
    gfn::TitleScreenSetup(c);

    // the rows
    s_rows.clear();
    for (size_t i = 0; i < s.items.size(); i++)
        if (itemShown(s.items[i])) s_rows.push_back({Row::Own, i});
    if (s.gameScreen >= 0)
        for (const size_t i : extensionOrder())
            if (s_extensions[i].screen == s.gameScreen && !modFailed(s_extensions[i].mod) &&
                itemShown(s_extensions[i].item)) {
                if (s_rows.size() >= size_t(kMaxRows - (s.backRow ? 1 : 0))) {
                    log("%s: no room for more items (%d rows at most), \"%s\" left out", s.name.c_str(), kMaxRows, textOf(s_extensions[i].item.text).c_str());
                    break;
                }
                s_rows.push_back({Row::Added, i});
            }
    if (s.backRow) s_rows.push_back({Row::Back, 0});
    const int rows = int(s_rows.size());

    // alignment: the item's, else the screen's, else the style's own
    auto align = [&](u32 slot, const std::optional<u32>& own) {
        if (own) setAlign(c, slot, *own);
        else if (s.align) setAlign(c, slot, *s.align);
    };
    // the list's place
    const float dx = s.panel && s.x ? pctX(*s.x) : 0.f, dy = s.panel && s.y ? pctY(*s.y) : 0.f;
    const float x = s.x ? pctX(*s.x) : gameFloat(c, kItemX);
    const float top = s.y ? pctY(*s.y) : gameFloat(c, kItemY0);
    const float step = s.spacing ? pctY(*s.spacing)
                     : s.panel ? gameFloat(c, kPanelStep)
                               : gameFloat(c, kItemY1) - gameFloat(c, kItemY0);
    std::vector<std::string> texts(size_t(rows) + 1);  // (alive while the slots are made)
    std::vector<SlotSpec> places(static_cast<size_t>(rows));        // each row's place (for its other choices)
    std::vector<char> panelRow(static_cast<size_t>(rows), 0);        // (a row in the panel: its choices take its style)
    for (int r = 0; r < rows; r++) {
        SlotSpec& spec = places[size_t(r)];
        const Item* it = rowItem(s, s_rows[size_t(r)]);
        if (!it) {
            // BACK: the panel's, or a free row under the others
            texts[size_t(r)] = lang::text("BACK");
            spec.text = &texts[size_t(r)];
            if (s.panel) spec.key = kPanelBackKey, spec.node = kPanelBackNode, spec.x = dx, spec.y = dy, spec.iconX = gameFloat(c, kPanelIconBack);
            else spec.x = x, spec.y = top + step * float(r), spec.scale = gameFloat(c, kItemScale);
            align(makeSlot(c, m, u32(r), spec), std::nullopt);
            continue;
        }
        // its place
        bool panelItem = false;
        if (it->node) {
            // on its node (Options' way); x / y then move it from there (Rogue Leaders' BACK: 25 below)
            spec.node = *it->node;
            spec.x = it->x ? pctX(*it->x) : 0.f, spec.y = it->y ? pctY(*it->y) : 0.f;
        } else if (it->x || it->y) {
            // its own place on the screen
            spec.x = it->x ? pctX(*it->x) : x, spec.y = it->y ? pctY(*it->y) : top + step * float(r);
            spec.scale = gameFloat(c, kItemScale);
        } else if (s.panel) {
            panelItem = true;
            spec.node = kPanelItemNode, spec.x = dx, spec.y = dy + step * float(r);
        } else {
            spec.x = x, spec.y = top + step * float(r), spec.scale = gameFloat(c, kItemScale);
        }
        if (it->scale) spec.scale = float(*it->scale);
        // its text: the item's, else its first choice's (the others are made after the title)
        SlotSpec row = spec;
        const Item::Choice* first = it->choices.empty() ? nullptr : &it->choices[0];
        const std::string& key = first && !first->key.empty() ? first->key : it->key;
        if (first && first->text.given()) texts[size_t(r)] = textOf(first->text), row.text = &texts[size_t(r)];
        else if (it->text.given()) texts[size_t(r)] = textOf(it->text), row.text = &texts[size_t(r)];
        row.key = key.empty() && panelItem ? u32(kPanelItemKey) : keyAddress(key);
        keyText(key, texts[size_t(r)], row.text);
        panelRow[size_t(r)] = panelItem;
        row.iconNode = it->iconNode;
        if (panelItem) row.iconX = gameFloat(c, kPanelIconItem);
        if (it->iconX) row.iconX = pctX(*it->iconX);
        const u32 slot = makeSlot(c, m, u32(r), row);
        align(slot, it->align);
        if (first && first->color) setColor(c, slot, *first->color);
        if (first) s_rows[size_t(r)].choiceSlots.push_back(slot);
    }
    u32 used = u32(rows);
    if (s.title.given() || !s.titleKey.empty()) {
        // the title: not a row (after the rows' slots), in gold
        std::string& title = texts[size_t(rows)];
        SlotSpec spec;
        if (s.title.given()) title = textOf(s.title), spec.text = &title;
        spec.key = keyAddress(s.titleKey);
        keyText(s.titleKey, title, spec.text);
        if (s.titleX || s.titleY) {
            spec.x = s.titleX ? pctX(*s.titleX) : x, spec.y = s.titleY ? pctY(*s.titleY) : top - step * 1.5f;
            spec.scale = gameFloat(c, kItemScale);
        } else if (s.titleNode || s.panel) {
            if (s.titleKey.empty()) spec.key = kPanelTitleKey;
            spec.node = s.titleNode.value_or(kPanelTitleNode), spec.x = dx, spec.y = dy;
        } else {
            spec.x = x, spec.y = top - step * 1.5f, spec.scale = gameFloat(c, kItemScale);  // 1.5 rows above the first
        }
        const u32 slot = makeSlot(c, m, used++, spec);
        align(slot, std::nullopt);
        makeGold(c, slot);
    }
    // the labels: texts that are not rows (after the rows and the title, so never selected)
    for (const LuaScreen::Label& l : s.labels) {
        if (used >= kMaxSlots) {
            log("%s: no text slot left for a label (%u slots at most)", s.name.c_str(), kMaxSlots);
            break;
        }
        SlotSpec spec;
        std::string text;
        if (l.text.given()) text = textOf(l.text), spec.text = &text;
        spec.key = keyAddress(l.key);
        keyText(l.key, text, spec.text);
        if (l.node) spec.node = *l.node, spec.x = l.x ? pctX(*l.x) : 0.f, spec.y = l.y ? pctY(*l.y) : 0.f;
        else spec.x = pctX(*l.x), spec.y = pctY(*l.y), spec.scale = gameFloat(c, kItemScale);
        if (l.scale) spec.scale = float(*l.scale);
        const u32 slot = makeSlot(c, m, used++, spec);
        align(slot, l.align);
        if (l.color) setColor(c, slot, *l.color);
    }
    // the rows' other choices (Game Settings' OFF texts): each on its row's place, sharing its
    // row's highlight (menu+0x3C34, set before the slot is made, as the game does)
    for (int r = 0; r < rows; r++) {
        const Item* it = rowItem(s, s_rows[size_t(r)]);
        if (!it) continue;
        for (size_t i = 1; i < it->choices.size(); i++) {
            const Item::Choice& ch = it->choices[i];
            if (used >= kMaxSlots) {
                log("%s: no text slot left for \"%s\"'s choice %d (%u slots at most)", s.name.c_str(), textOf(it->text).c_str(), int(i) + 1, kMaxSlots);
                break;
            }
            wr8(rd32(m + kSlotRow) + used, u8(r));
            SlotSpec spec = places[size_t(r)];
            std::string text;
            if (ch.text.given()) text = textOf(ch.text), spec.text = &text;
            // (the row's style: in the panel its key, else the other choices were made in the big
            // default style, off the panel's right edge: profile_test's AUTO AIM OFF, 2026-11-30)
            const std::string& chKey = ch.key.empty() ? it->key : ch.key;
            spec.key = chKey.empty() && panelRow[size_t(r)] ? u32(kPanelItemKey) : keyAddress(chKey);
            keyText(chKey, text, spec.text);
            const u32 slot = makeSlot(c, m, used++, spec);
            align(slot, it->align);
            if (ch.color) setColor(c, slot, *ch.color);
            s_rows[size_t(r)].choiceSlots.push_back(slot);
        }
    }
    used = buildBoard(c, m, s, used);
    wr8(m + kRowsEnd, u8(rows));
    wr8(m + kFirstRow, 0);
    wr8(m + kSlotsUsed, u8(used));
    int cursor = s_wantCursor >= 0 ? s_wantCursor : int(s8(rd8(m + kCursor)));
    if (cursor < 0 || cursor >= rows) cursor = 0;
    wr8(m + kCursor, u8(cursor));
    s_wantCursor = -1;
    s_lastCursor = cursor;
    s_idleLeft = float(s.idleSeconds);
    showChoices(c, s);
    selectionChanged(c, m);
    if (full) {
        c.r[3] = m, c.r[4] = 2;
        gfn::MenuFoldStart(c);  // (as the main menu's and Options' Enter)
    }
    if (s.gameScreen >= 0) gameScreenExtras(c, s.gameScreen);
    if (s.gameScreen == kRogueLeaders) {
        // (as its Enter ends, 0x7FD6CF00: the marker's two animation values)
        wr32(m + kYouSpin, fbits(0.f));
        wr32(m + kYouTurn, fbits(1.5f));
    }
    if (!s_rebuilding && full) {
        c.r[3] = m, c.r[4] = 0x15;
        gfn::MenuVideoSet(c);  // MenuVideoSet: another background clip, as every menu screen opening
    }
    s_rebuilding = false;
    call(s.onEnter);
}

// The seconds one menu frame takes (the game's frame time, as the main menu's idle timer counts)
// (0x7FDE8288: the game reads it as lis 0x7FDF / addi -0x8000 / +0x288. It was 0x7FDF8288 here,
// so the main menu's idle timer read the wrong word.)
constexpr gaddr::GameAddr kFrameSeconds = kMenuFrameSeconds;

// In place of the screen's Update: A selects, B or BACK goes back, the idle timer runs. Moving the
// selection up and down is the game's own (TitleMenuUpdate, before the screen's Update).
void screenUpdate(Ctx& c, u32 m) {
    LuaScreen* s = findScreen(s_shown);
    if (s) boardFrame(c, m, *s);
    if (!s || rd8(m + kPending) != kNoScreenChange) return;
    const u8 pressed = u8(rd8(m + kPressed));
    int cursor = int(s8(rd8(m + kCursor)));
    // Wrapping (2026-11-29: up on the first row goes to the last, so BACK is one press away
    // on a tall list; down on the last goes to the first). The game's own move (TitleMenuUpdate,
    // before this) stops at the ends: an up or down press that left the selection on the end it
    // was already on wraps it around.
    const int rows = int(s8(rd8(m + kRowsEnd)));
    const bool up = pressed & kButtonUp, down = pressed & kButtonDown;
    if (s->wrap && rows > 1 && cursor == s_lastCursor && ((up && cursor == 0) || (down && cursor == rows - 1))) {
        cursor = up ? rows - 1 : 0;
        wr8(m + kCursor, u8(cursor));
        selectionChanged(c, m);  // (the highlight moves; the game already played the move sound)
    }
    s_lastCursor = cursor;
    if (pressed) s_idleLeft = float(s->idleSeconds);  // (any button: the idle timer starts again)

    // the BACK row: its own, or the item marked is_back
    int backRow = -1;
    for (int r = 0; r < int(s_rows.size()); r++) {
        const Item* it = rowItem(*s, s_rows[size_t(r)]);
        if (s_rows[size_t(r)].kind == Row::Back || (it && it->isBack)) backRow = r;
    }
    const bool hasBack = backRow >= 0 || s->gameScreen < 0 || s->parent;
    const Item* it = cursor >= 0 && cursor < int(s_rows.size()) ? rowItem(*s, s_rows[size_t(cursor)]) : nullptr;
    const bool select = (pressed & kButtonA) || ((pressed & kButtonStart) && it && it->start);
    const bool sideways = pressed & (kButtonLeft | kButtonRight);
    if (hasBack && ((pressed & kButtonB) || (select && cursor == backRow))) {
        // as Options and Special Features go back: the flash over BACK, then the back sound (A on
        // the settings screens' BACK plays the select sound: the item's sound)
        const Item* back = backRow >= 0 ? rowItem(*s, s_rows[size_t(backRow)]) : nullptr;
        if (!back || back->flash) flashRow(c, m, backRow >= 0 ? backRow : cursor);
        playSound(c, (pressed & kButtonB) || !back || !back->sound ? kSfxBack : *back->sound, kSfxVolume);
        sol::object stay = call(s->onBack);
        if (stay.is<bool>() && !stay.as<bool>()) return;  // (on_back returned false)
        if (back && back->onSelect) call(back->onSelect, backRow + 1);
        if (back && back->go) goTo(*back->go);
        else if (s->gameScreen == kRogueLeaders && rd8(m + 0x36)) {
            // (Rogue Leaders shown after a game over goes back to the main menu, 0x7FD6D01C)
            wr8(m + 0x36, 0);
            s_change = ScreenChange{kMainScreen, 0};
        } else if (s->parent) s_change = ScreenChange{*s->parent, s->parentRow};
        else if (s->gameScreen < 0) goBack();
    } else if (sideways && s_board.active && s->board && (!it || it->choices.empty())) {
        // the board's page (Rogue Leaders 0x7FD6D058: the move sound on any left / right)
        playSound(c, kSfxMove, kSfxVolume);
        boardTurn(*s, (pressed & kButtonLeft) ? -1 : 1);
    } else if (it && !it->choices.empty() && (select || sideways)) {
        // a row with choices (Game Settings 0x7FD6E3A4): A, left or right change it, with the
        // select sound and no flash, and the text of its new value is shown
        playSound(c, it->sound.value_or(kSfxSelect), kSfxVolume);
        call(it->onChange, (pressed & kButtonLeft) && !select ? -1 : 1);
        showChoices(c, *s);
    } else if (select && it) {
        // as the main menu and Options select: the select sound, (Options: a new background clip),
        // the flash over the row
        playSound(c, it->sound.value_or(kSfxSelect), kSfxVolume);
        if (s->newClipOnSelect) c.r[3] = m, c.r[4] = 0x15, gfn::MenuVideoSet(c);
        if (it->flash) flashRow(c, m, cursor);
        if (s_rows[size_t(cursor)].kind == Row::Added) call(it->onSelect);
        else if (it->onSelect) call(it->onSelect, cursor + 1);
        if (it->volume) s_change = ScreenChange{kVolumeSlider, 0, false, *it->volume};
        else if (it->go) goTo(*it->go);
    } else if (s->idleSeconds > 0) {
        // the idle timer (the main menu's: 30 s with no button, then the attract movie)
        s_idleLeft -= bflt(rd32(kFrameSeconds));
        if (s_idleLeft <= 0.f) {
            s_idleLeft = float(s->idleSeconds);
            call(s->onIdle);
            if (s->idleGo) goTo(*s->idleGo);
        }
    }
}

// ---- the Passcodes screen: typing on the keyboard, and mods' own codes ------------------------------
// The game's own Passcodes screen (8) stays: its letter grid is a 3D object of its own, and the
// codes are checked against hashes (PasswordsScreen::Update 0x7FD6D338, MENU-SYSTEM.md). What is
// added: the keyboard types into it, and mods can add codes of their own (menu.passcode).
//
// The screen's state in the menu object
//   +0x04 (word) letters typed, 0-8       +0x14 the text shown ("" + the 8 letters at +0x15, "-" = none)
//   +0x08 / +0x0C the two-part codes' first half (cleared with the letters, as the game does)
//   cursor 0 = the letter grid, 1 = ENTER (A checks the code), 2 = BACK
// The game on its own: A on the grid adds the grid's letter (select sound, at most 8), B on the
// grid takes the last one away (back sound), A on ENTER checks the code, B elsewhere or A on
// BACK goes back to Options (with PASSCODES, row 1, selected).
//
// Typing: while this screen shows, an input layer above the game's (registerKeyboardLayer, from
// input.cpp) takes the keyboard from the game, so letter keys do not also fly the grid around
// (W A S D are the stick, Space is A, Shift is B). Controllers still reach the game as usual.
//   A-Z, ! (Shift+1) and ? (Shift+/)   add the letter, as A on the grid does
//   Backspace                           takes the last letter away, as B on the grid does
//   Enter                               checks the code, as A on ENTER does
//   Esc                                 back to Options, as BACK does
// The key presses come from the window's events; they are queued and done by the hook, in the
// screen's frame, before the screen's own Update.
constexpr int kPasscodes = 8;
constexpr u32 kCodeCount = 0x04, kCodeShown = 0x14, kCodeLetters = 0x15, kCodeHalf = 0x08, kCodeHalfSet = 0x0C;
constexpr u32 kCodeMax = 8;
constexpr int kCodeRowEnter = 1, kCodeRowBack = 2;
constexpr char kKeyDelete = '\b', kKeyEnter = '\r', kKeyBack = 0x1B;

std::atomic<u64> s_passcodesShownMs{0};  // SDL_GetTicks of the Passcodes screen's last frame
bool s_passcodesWas = false;             // (the keyboard was taken last frame)
std::mutex s_typedMutex;
std::vector<char> s_typed;               // keys waiting for the screen's next frame
int s_restoreCursor = -1;                // the row to select again after Enter put it on ENTER

struct ModPasscode {
    std::string code;
    Callback fn;
};
std::vector<ModPasscode> s_passcodes;  // menu.passcode

// The keyboard is the Passcodes screen's while it shows (its frames ran in the last 0.25 s: a
// save state loaded into a mission, or the front end ending, gives the keyboard back at once).
bool passcodesTyping() { return SDL_GetTicks() - s_passcodesShownMs.load() < 250; }

// The letter a key types, or 0. The keycode is the keyboard layout's own (a French keyboard's A
// key types A).
char typedChar(const aurora::input::InputEvent::KeyChanged& k) {
    if (k.modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;  // (Ctrl+R and the like)
    const bool shift = k.modifiers & SDL_KMOD_SHIFT;
    if (k.keycode >= SDLK_A && k.keycode <= SDLK_Z) return char('A' + (k.keycode - SDLK_A));
    if (k.keycode == SDLK_EXCLAIM || (shift && k.keycode == SDLK_1)) return '!';
    if (k.keycode == SDLK_QUESTION || (shift && k.keycode == SDLK_SLASH)) return '?';
    if (k.keycode == SDLK_BACKSPACE) return kKeyDelete;
    if (k.keycode == SDLK_RETURN || k.keycode == SDLK_KP_ENTER) return kKeyEnter;
    if (k.keycode == SDLK_ESCAPE) return kKeyBack;
    return 0;
}

aurora::input::EventResult onKeyboard(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    if (e.source.kind != aurora::input::InputSource::Kind::Keyboard || !passcodesTyping()) return EventResult::Pass;
    if (const auto* k = e.payload.get_if<aurora::input::InputEvent::KeyChanged>(); k && k->pressed) {
        const char ch = typedChar(*k);
        if (ch && (!k->repeat || ch == kKeyDelete)) {  // (holding Backspace deletes on)
            std::lock_guard<std::mutex> lock(s_typedMutex);
            if (s_typed.size() < 32) s_typed.push_back(ch);
        }
    }
    return EventResult::Consume;
}

bool capturesKeyboard(const aurora::input::InputSource& src, void*) {
    return src.kind == aurora::input::InputSource::Kind::Keyboard && passcodesTyping();
}

std::string typedCode(u32 m) {
    std::string code;
    for (u32 i = 0; i < kCodeMax; i++) {
        const char ch = char(rd8(m + kCodeLetters + i));
        if (ch == '-') break;
        code += ch;
    }
    return code;
}

void showCode(Ctx& c, u32 m) {
    c.r[3] = rd32(m + kSlots), c.r[4] = m + kCodeShown;
    gfn::TextSetString8(c);  // the first text slot shows the letters again (as the game does after each change)
}

void clearCode(Ctx& c, u32 m) {
    for (u32 i = 0; i < kCodeMax; i++) wr8(m + kCodeLetters + i, '-');
    showCode(c, m);
    wr32(m + kCodeCount, 0), wr32(m + kCodeHalf, 0), wr32(m + kCodeHalfSet, 0);
}

// The screen's frame, before its own Update: the keys typed, then a mod's code checked before the
// game checks its own.
void passcodesUpdate(Ctx& c, u32 m) {
    s_passcodesShownMs = SDL_GetTicks();
    if (!s_passcodesWas) {
        s_passcodesWas = true;
        aurora::input::reconcile();  // (keys held as the screen opened are let go for the game)
    }
    if (rd8(m + kPending) != kNoScreenChange) return;
    if (s_restoreCursor >= 0) {
        // the frame after Enter: the row selected before it (the letter grid) again
        wr8(m + kCursor, u8(s_restoreCursor));
        selectionChanged(c, m);
        s_restoreCursor = -1;
    }
    std::vector<char> keys;
    {
        std::lock_guard<std::mutex> lock(s_typedMutex);
        keys.swap(s_typed);
    }
    u8 pressed = u8(rd8(m + kPressed));
    for (char ch : keys) {
        if (ch == kKeyEnter || ch == kKeyBack) {
            // as A on ENTER / A on BACK: the game's own Update does the rest
            const int cursor = int(s8(rd8(m + kCursor)));
            wr8(m + kCursor, u8(ch == kKeyEnter ? kCodeRowEnter : kCodeRowBack));
            if (ch == kKeyEnter) s_restoreCursor = cursor;
            pressed = u8((pressed & ~(kButtonA | kButtonB)) | kButtonA);
            break;  // (keys after these wait: the screen may be changing)
        }
        const u32 n = rd32(m + kCodeCount);
        if (ch == kKeyDelete) {
            playSound(c, kSfxBack, kSfxVolume);  // (B on the grid: 0x7FD6D3C0)
            if (n == 0) continue;
            wr32(m + kCodeCount, n - 1);
            wr8(m + kCodeLetters + n - 1, '-');
        } else {
            playSound(c, kSfxSelect, kSfxVolume);  // (A on the grid: 0x7FD6D44C)
            if (n >= kCodeMax) continue;
            wr8(m + kCodeLetters + n, u8(ch));
            wr32(m + kCodeCount, n + 1);
        }
        showCode(c, m);
    }
    wr8(m + kPressed, pressed);
    // A on ENTER (a button or the Enter key): a mod's code first
    if ((pressed & kButtonA) && int(s8(rd8(m + kCursor))) == kCodeRowEnter && !s_passcodes.empty()) {
        const std::string code = typedCode(m);
        for (size_t i = 0; i < s_passcodes.size(); i++) {
            if (s_passcodes[i].code != code || modFailed(s_passcodes[i].fn.mod)) continue;
            wr8(m + kPressed, u8(pressed & ~kButtonA));  // (not the game's: it would reject it)
            playSound(c, kSfxAccept, kSfxVolume);
            clearCode(c, m);
            log("passcode %s: %s's", code.c_str(), modName(s_passcodes[i].fn.mod));
            const Callback fn = s_passcodes[i].fn;
            call(fn);
            break;
        }
    }
}

// ---- the volume slider (screen 16): dragging it with the mouse ---------------------------------------
// The slider's Update (0x7FD6FE04) moves the volume (menu+8, 0-127) by 2 a frame while left or
// right is held (menu+0x6698 bits 0x04 / 0x08), sets the sound's volume as it changes, and plays
// a sample of it once it stops. The mouse (hle_game.cpp, volumeSliderDragTarget) gives the volume
// it is dragged to: here, just before that Update, the volume is put 2 short of it and the button
// towards it held, so the game's own step lands on it and does the rest.
constexpr u32 kSliderVolume = 0x08, kHeld = 0x6698;
void sliderDrag(u32 m) {
    const int target = volumeSliderDragTarget();
    if (target < 0 || rd8(m + kPending) != kNoScreenChange) return;
    const int v = int(rd32(m + kSliderVolume));
    if (target == v) return;
    const u8 held = u8(rd8(m + kHeld) & ~(kButtonLeft | kButtonRight));
    wr32(m + kSliderVolume, u32(target > v ? target - 2 : target + 2));
    wr8(m + kHeld, u8(held | (target > v ? kButtonRight : kButtonLeft)));
}

// A bug of the game's: the slider's Enter (0x7FD6FA60) makes Sound Settings' rows again behind the
// slider, in its own order (the three volumes, RESTORE DEFAULTS, MONO or STEREO, BACK, title),
// then shows MONO or STEREO with Sound Settings' code (0x7FD6FD34), which hides text slot 3 when
// stereo is on. Here slot 3 is RESTORE DEFAULTS: it vanished behind the slider (its spinning icon
// stayed), with stereo on, in the original game too (2026-11-29). Shown again here.
void sliderEnterFix(Ctx& c, u32 m) {
    if (!settings::get().fixSoundMenu || rd32(kOptionStereo) == 0 || rd8(m + kSlotsUsed) < 4) return;
    showSlot(c, rd32(m + kSlots) + 3 * kSlotSize, true);
}

// ---- parsing what mods give --------------------------------------------------------------------------
Text parseText(const sol::object& v, const char* what) {
    Text t;
    if (v.is<sol::protected_function>() && v.get_type() == sol::type::function) t.fn = makeCallback(v.as<sol::protected_function>());
    else if (v.is<std::string>()) t.fixed = v.as<std::string>();
    else if (v.valid() && v != sol::lua_nil) throw sol::error(std::string(what) + ": text is a string or a function");
    return t;
}

Callback parseFunction(const sol::object& v, const char* what, bool required) {
    if (v.get_type() == sol::type::function) return makeCallback(v.as<sol::protected_function>());
    if (required || (v.valid() && v != sol::lua_nil)) throw sol::error(std::string(what) + " must be a function");
    return Callback{};
}

bool given(const sol::object& v) { return v.valid() && v != sol::lua_nil; }

// A position in percent (optional): a number, -50 to 150 (a little off screen is allowed, for
// items sliding in later).
std::optional<double> percent(const sol::object& v, const char* what, const char* field) {
    if (!given(v)) return std::nullopt;
    if (v.get_type() != sol::type::number) throw sol::error(std::string(what) + ": " + field + " is a number (percent of the screen)");
    const double p = v.as<double>();
    if (p < -50.0 || p > 150.0) throw sol::error(std::string(what) + ": " + field + " = " + std::to_string(p) + " is far off the screen (percent: 0-100)");
    return p;
}

// A whole number (optional) from lo to hi.
std::optional<u32> whole(const sol::object& v, const std::string& what, const char* field, int lo, int hi) {
    if (!given(v)) return std::nullopt;
    if (!v.is<int>()) throw sol::error(what + ": " + field + " is a whole number");
    const int n = v.as<int>();
    if (n < lo || n > hi) throw sol::error(what + ": " + field + " = " + std::to_string(n) + " is not " + std::to_string(lo) + "-" + std::to_string(hi));
    return u32(n);
}

// A text key's name (optional): letters, digits and _ (as the game's are).
std::string parseKey(const sol::object& v, const std::string& what, const char* field) {
    if (!given(v)) return {};
    const std::string k = v.is<std::string>() ? v.as<std::string>() : std::string();
    bool ok = !k.empty() && k.size() < kKeyScratchSize;
    for (char ch : k) ok = ok && (isalnum(u8(ch)) || ch == '_');
    if (!ok) throw sol::error(what + ": " + field + " is a game text key such as \"FrntEnd_opts_main_options\"");
    return k;
}

// An alignment (optional): "left", "right" or "center".
std::optional<u32> parseAlign(const sol::object& v, const std::string& what) {
    if (!given(v)) return std::nullopt;
    const std::string a = v.is<std::string>() ? v.as<std::string>() : std::string();
    if (a == "left") return kAlignLeft;
    if (a == "right") return kAlignRight;
    if (a == "center" || a == "centre") return kAlignCenter;
    throw sol::error(what + ": align is \"left\", \"right\" or \"center\"");
}

// Where to go (optional): a game screen's name or number (menu.SCREEN), else a Lua screen's name.
std::optional<Target> parseTarget(const sol::object& v, const std::string& what, const char* field) {
    if (!given(v)) return std::nullopt;
    Target t;
    if (v.is<std::string>()) {
        const std::string name = v.as<std::string>();
        for (const NamedScreen& s : kScreens)
            if (name == s.name) t.screen = s.screen;
        if (t.screen < 0) t.luaScreen = name;  // (a Lua screen: it may be made after this one)
        return t;
    }
    if (!v.is<int>()) throw sol::error(what + ": " + field + " is a screen's name (menu.SCREEN, or a Lua screen's)");
    t.screen = v.as<int>();
    if (!safeScreen(t.screen)) throw sol::error(what + ": " + field + ": screen " + std::to_string(t.screen) + " is not one mods can open (see menu.SCREEN)");
    return t;
}

// An item's choices: { "ON", "OFF" }, or tables { key = "FrntEnd_...", text = .., color = {r, g, b, a} }
// A colour (optional): { r, g, b [, a] }, 0-255 each
std::optional<std::array<u32, 4>> parseColor(const sol::object& v, const std::string& what) {
    if (!given(v)) return std::nullopt;
    if (v.get_type() != sol::type::table) throw sol::error(what + ": color is { r, g, b [, a] }, 0-255 each");
    const sol::table col = v.as<sol::table>();
    std::array<u32, 4> rgba{0, 0, 0, 0xFF};
    for (int k = 0; k < 4; k++) {
        const std::optional<u32> n = whole(col[k + 1], what, "color", 0, 255);
        if (!n && k < 3) throw sol::error(what + ": color is { r, g, b [, a] }, 0-255 each");
        if (n) rgba[size_t(k)] = *n;
    }
    return rgba;
}

std::vector<Item::Choice> parseChoices(const sol::object& v, const std::string& what) {
    std::vector<Item::Choice> out;
    if (!given(v)) return out;
    if (v.get_type() != sol::type::table) throw sol::error(what + ": choices is a list, as { \"ON\", \"OFF\" }");
    const sol::table list = v.as<sol::table>();
    for (size_t i = 1; i <= list.size(); i++) {
        const sol::object e = list[i];
        Item::Choice ch;
        if (e.is<std::string>()) {
            ch.text.fixed = e.as<std::string>();
        } else if (e.get_type() == sol::type::table) {
            const sol::table t = e.as<sol::table>();
            ch.key = parseKey(t["key"], what, "choices' key");
            ch.text = parseText(t["text"], what.c_str());
            ch.color = parseColor(t["color"], what);
        } else {
            throw sol::error(what + ": each choice is a text or { key = .., text = .., color = .. }");
        }
        if (!ch.text.given() && ch.key.empty()) throw sol::error(what + ": a choice needs a text (or a game text key)");
        out.push_back(std::move(ch));
    }
    if (out.size() < 2) throw sol::error(what + ": choices needs two or more");
    return out;
}

Item parseItem(const sol::table& t, const std::string& what, bool needSelect) {
    Item item;
    item.text = parseText(t["text"], what.c_str());
    item.key = parseKey(t["key"], what, "key");
    item.choices = parseChoices(t["choices"], what);
    if (!item.text.given() && item.key.empty() && item.choices.empty()) throw sol::error(what + ": an item needs a text (or a game text key)");
    if (!item.choices.empty()) {
        item.value = parseFunction(t["value"], (what + ": value").c_str(), true);
        item.onChange = parseFunction(t["on_change"], (what + ": on_change").c_str(), true);
    }
    if (given(t["volume"])) {
        const std::string v = t["volume"].is<std::string>() ? t["volume"].get<std::string>() : std::string();
        if (v == "music") item.volume = 0;
        else if (v == "fx") item.volume = 1;
        else if (v == "speech") item.volume = 2;
        else throw sol::error(what + ": volume is \"music\", \"fx\" or \"speech\"");
    }
    item.sound = whole(t["sound"], what, "sound", 0, int(kSfxCount) - 1);
    item.flash = t.get_or("flash", true);
    item.go = parseTarget(t["go"], what, "go");
    item.isBack = t.get_or("is_back", false);
    item.start = t.get_or("start", false);
    item.onSelect = parseFunction(t["on_select"], (what + ": on_select").c_str(),
                                  needSelect && !item.go && !item.isBack && item.choices.empty() && !item.volume);
    item.x = percent(t["x"], what.c_str(), "x");
    item.y = percent(t["y"], what.c_str(), "y");
    item.node = whole(t["node"], what, "node", 0, 63);
    item.iconNode = whole(t["icon_node"], what, "icon_node", 0, 63);
    if (given(t["scale"])) {
        if (t["scale"].get_type() != sol::type::number) throw sol::error(what + ": scale is a number");
        item.scale = std::clamp(t["scale"].get<double>(), 0.05, 8.0);
    }
    item.align = parseAlign(t["align"], what);
    if (t["visible"].get_type() == sol::type::function) item.visibleFn = makeCallback(t["visible"].get<sol::protected_function>());
    else if (given(t["visible"])) {
        if (t["visible"].get_type() != sol::type::boolean) throw sol::error(what + ": visible is true / false or a function");
        item.visible = t["visible"].get<bool>();
    }
    if (given(t["unlock"])) {
        item.unlock = t["unlock"].is<std::string>() ? t["unlock"].get<std::string>() : std::string();
        if (!rt::lua::profile::isUnlockName(item.unlock))
            throw sol::error(what + ": unlock is one of " + rt::lua::profile::unlockNames());
    }
    item.iconX = percent(t["icon_x"], what.c_str(), "icon_x");
    return item;
}

// A board's caption or column: { x = .., text = .., align = .., scale = .., color = .., offset = { x, y },
// y = .., slide = 1 / -1 / 0, visible = .. }
LuaScreen::Cell parseCell(const sol::object& v, const std::string& what) {
    if (v.get_type() != sol::type::table) throw sol::error(what + " is a table { x = .., text = .. }");
    const sol::table t = v.as<sol::table>();
    LuaScreen::Cell cell;
    cell.text = parseText(t["text"], what.c_str());
    if (t["x"].get_type() == sol::type::function) cell.xFn = makeCallback(t["x"].get<sol::protected_function>());
    else cell.x = percent(t["x"], what.c_str(), "x");
    cell.y = percent(t["y"], what.c_str(), "y");
    cell.align = parseAlign(t["align"], what);
    if (given(t["scale"])) {
        if (t["scale"].get_type() != sol::type::number) throw sol::error(what + ": scale is a number");
        cell.scale = std::clamp(t["scale"].get<double>(), 0.05, 8.0);
    }
    cell.color = parseColor(t["color"], what);
    if (given(t["offset"])) {
        if (t["offset"].get_type() != sol::type::table) throw sol::error(what + ": offset is { x, y } (percent)");
        const sol::table o = t["offset"];
        const std::optional<double> ox = percent(o[1], what.c_str(), "offset"), oy = percent(o[2], what.c_str(), "offset");
        if (!ox || !oy) throw sol::error(what + ": offset is { x, y } (percent)");
        cell.offset = std::array<double, 2>{*ox, *oy};
    }
    if (given(t["slide"])) {
        if (t["slide"].get_type() != sol::type::number) throw sol::error(what + ": slide is 1, -1 or 0");
        cell.slide = std::clamp(t["slide"].get<double>(), -2.0, 2.0);
    }
    if (t["visible"].get_type() == sol::type::function) cell.visibleFn = makeCallback(t["visible"].get<sol::protected_function>());
    else if (given(t["visible"])) cell.visible = t["visible"].get<bool>();
    return cell;
}

std::optional<LuaScreen::Board> parseBoard(const sol::object& v, const std::string& what) {
    if (!given(v)) return std::nullopt;
    if (v.get_type() != sol::type::table) throw sol::error(what + ": board is a table { rows = .., columns = { .. } }");
    const sol::table t = v.as<sol::table>();
    LuaScreen::Board b;
    b.pages = int(whole(t["pages"], what, "board.pages", 1, 99).value_or(1));
    if (t["page"].get_type() == sol::type::function) b.pageFn = makeCallback(t["page"].get<sol::protected_function>());
    else if (given(t["page"])) b.firstPage = int(*whole(t["page"], what, "board.page", 1, 99));
    if (given(t["auto_turn"])) {
        const sol::object a = t["auto_turn"];
        if (a.is<bool>() && !a.as<bool>()) b.autoTurn = 0;
        else if (a.get_type() == sol::type::number) b.autoTurn = std::clamp(a.as<double>(), 0.0, 3600.0);
        else throw sol::error(what + ": board.auto_turn is seconds, or false");
    }
    b.rows = int(whole(t["rows"], what, "board.rows", 1, 20).value_or(5));
    b.y = percent(t["y"], what.c_str(), "board.y").value_or(b.y);
    b.spacing = percent(t["spacing"], what.c_str(), "board.spacing").value_or(b.spacing);
    b.slide = percent(t["slide"], what.c_str(), "board.slide").value_or(b.slide);
    if (given(t["caption"])) b.caption = parseCell(t["caption"], what + " board.caption");
    if (t["columns"].get_type() != sol::type::table) throw sol::error(what + ": board.columns is a list of { x = .., text = .. }");
    const sol::table cols = t["columns"];
    for (size_t i = 1; i <= cols.size(); i++) b.columns.push_back(parseCell(cols[i], what + " board column " + std::to_string(i)));
    if (b.columns.empty()) throw sol::error(what + ": board.columns is empty");
    const size_t slots = (b.caption ? 1 : 0) + b.columns.size() * size_t(b.rows);
    if (slots > kMaxBoardSlots - 2)
        throw sol::error(what + ": the board has " + std::to_string(slots) + " texts (rows x columns), " + std::to_string(kMaxBoardSlots - 2) + " at most");
    return b;
}

// menu.screen's and menu.replace's table
LuaScreen parseScreen(const std::string& name, const sol::table& def, const std::string& what, bool replacing) {
    LuaScreen s;
    s.name = name;
    s.mod = currentMod();
    s.title = parseText(def["title"], (what + " title").c_str());
    s.titleKey = parseKey(def["title_key"], what, "title_key");
    s.titleNode = whole(def["title_node"], what, "title_node", 0, 63);
    if (sol::optional<sol::table> items = def["items"]) {
        for (size_t i = 1; i <= items->size(); i++) {
            sol::optional<sol::table> it = (*items)[i];
            if (!it) throw sol::error(what + ": items are tables {text = ..., on_select = ...}");
            s.items.push_back(parseItem(*it, what, true));
        }
    }
    const bool backItem = std::any_of(s.items.begin(), s.items.end(), [](const Item& i) { return i.isBack; });
    s.backRow = def.get_or("back", !replacing && !backItem);
    s.x = percent(def["x"], what.c_str(), "x");
    s.y = percent(def["y"], what.c_str(), "y");
    s.spacing = percent(def["spacing"], what.c_str(), "spacing");
    s.titleX = percent(def["title_x"], what.c_str(), "title_x");
    s.titleY = percent(def["title_y"], what.c_str(), "title_y");
    s.align = parseAlign(def["align"], what);
    // the layout: "panel" (the default) or "free"; a screen giving x or y without saying is free
    // (they are its list's place on the screen; on a panel they move the panel)
    const sol::object layout = def["layout"];
    if (given(layout)) {
        const std::string l = layout.is<std::string>() ? layout.as<std::string>() : std::string();
        if (l != "panel" && l != "free") throw sol::error(what + ": layout is \"panel\" or \"free\"");
        s.panel = l == "panel";
    } else {
        s.panel = !s.x && !s.y;
    }
    if (sol::optional<sol::table> b = def["backdrop"]) {
        std::array<u32, 3> layers{};
        for (int i = 0; i < 3; i++) {
            const std::optional<u32> v = whole((*b)[i + 1], what, "backdrop", 0, 0x3F);
            if (!v) throw sol::error(what + ": backdrop is three numbers, as { 6, 11, 24 }");
            layers[size_t(i)] = *v;
        }
        s.backdrop = layers;
    }
    if (def["music"].get_type() == sol::type::number) {  // music = music.HYPERSPACE (lua_constants: its group looked up)
        const std::optional<u32> song = whole(def["music"], what, "music", 0, 255);
        const r2const::Song* known = song ? r2const::findSong(int(*song)) : nullptr;
        if (!known) throw sol::error(what + ": music: no song " + std::to_string(song.value_or(0)) + " (the names: music.* in CONSTANTS.md)");
        s.music = LuaScreen::Music{u32(known->group), *song, 0x74};
    } else if (sol::optional<sol::table> mu = def["music"]) {
        std::optional<u32> group = whole((*mu)["group"], what, "music.group", 0, 255);
        const std::optional<u32> song = whole((*mu)["song"], what, "music.song", 0, 255);
        if (!group && song)  // { song = music.HYPERSPACE, volume = 100 }: the group from the song
            if (const r2const::Song* known = r2const::findSong(int(*song))) group = u32(known->group);
        const std::optional<u32> volume = whole((*mu)["volume"], what, "music.volume", 0, 127);
        if (!group || !song) throw sol::error(what + ": music is { group = .., song = .., volume = .. }");
        s.music = LuaScreen::Music{*group, *song, volume.value_or(0x74)};
    }
    if (given(def["parent"])) {
        const int p = screenNumber(def["parent"]);
        if (!safeScreen(p)) throw sol::error(what + ": parent: screen " + std::to_string(p) + " is not one mods can open");
        s.parent = p;
    }
    s.parentRow = int(whole(def["parent_row"], what, "parent_row", 1, kMaxRows).value_or(1)) - 1;
    s.wrap = def.get_or("wrap", true);
    s.newClipOnSelect = def.get_or("new_clip_on_select", false);
    if (given(def["idle_seconds"])) {
        if (def["idle_seconds"].get_type() != sol::type::number) throw sol::error(what + ": idle_seconds is a number");
        s.idleSeconds = std::clamp(def["idle_seconds"].get<double>(), 0.0, 3600.0);
    }
    s.idleGo = parseTarget(def["idle_go"], what, "idle_go");
    s.onIdle = parseFunction(def["on_idle"], (what + " on_idle").c_str(), false);
    s.onEnter = parseFunction(def["on_enter"], (what + " on_enter").c_str(), false);
    s.onBack = parseFunction(def["on_back"], (what + " on_back").c_str(), false);
    if (given(def["labels"])) {
        if (def["labels"].get_type() != sol::type::table) throw sol::error(what + ": labels is a list of { text = .., x = .., y = .. }");
        const sol::table list = def["labels"];
        for (size_t i = 1; i <= list.size(); i++) {
            sol::optional<sol::table> t = list[i];
            if (!t) throw sol::error(what + ": labels are tables { text = .., x = .., y = .. }");
            LuaScreen::Label l;
            l.text = parseText((*t)["text"], (what + " label").c_str());
            l.key = parseKey((*t)["key"], what, "label key");
            if (!l.text.given() && l.key.empty()) throw sol::error(what + ": a label needs a text (or a game text key)");
            l.x = percent((*t)["x"], what.c_str(), "label x");
            l.y = percent((*t)["y"], what.c_str(), "label y");
            l.node = whole((*t)["node"], what, "label node", 0, 63);
            if (!l.node && (!l.x || !l.y)) throw sol::error(what + ": a label needs x and y (percent), or a node");
            if (given((*t)["scale"])) {
                if ((*t)["scale"].get_type() != sol::type::number) throw sol::error(what + ": a label's scale is a number");
                l.scale = std::clamp((*t)["scale"].get<double>(), 0.05, 8.0);
            }
            l.align = parseAlign((*t)["align"], what);
            l.color = parseColor((*t)["color"], what);
            s.labels.push_back(std::move(l));
        }
    }
    s.board = parseBoard(def["board"], what);
    const size_t rows = s.items.size() + (s.backRow ? 1 : 0);
    if (rows > size_t(kMaxRows)) throw sol::error(what + ": " + std::to_string(kMaxRows) + " rows at most (BACK counts)");
    if (rows == 0) throw sol::error(what + ": no items");
    return s;
}

}  // namespace

// ---- the game's texts and the Rogue Leaders list (game.text, game.leaders) ------------------------------------
// The game's text table (TextLookup 0x7FD58DD8): at 0x7FE1CB00, the count and a list of entries
// (gaddr::textTableCount / textTableList), each starting with its key; keys compare without case and with / and _ the same
// (0x7FD58C38). An entry's text is UTF-16 at +0x94.
constexpr u32 kEntryText = 0x94;
bool sameKey(u32 name, const std::string& key) {
    auto norm = [](u32 ch) { ch = (ch >= 'a' && ch <= 'z') ? ch - 0x20 : ch; return ch == '/' ? u32('_') : ch; };
    for (size_t i = 0; i < 128; i++) {
        const u32 a = rd8(name + u32(i)), b = i < key.size() ? u8(key[i]) : 0u;
        if (norm(a) != norm(b)) return false;
        if (a == 0) return true;
    }
    return false;
}
u32 findTextEntry(const std::string& key) {
    const int count = int(rd32(gaddr::textTableCount()));
    const u32 list = rd32(gaddr::textTableList());
    if (count <= 0 || count > 50000 || !guestPtr(list)) return 0;  // (not loaded yet; the list is in the game's heap)
    for (int i = 0; i < count; i++) {
        const u32 e = rd32(list + u32(i) * 4);
        if (guestPtr(e) && sameKey(e, key)) return e;
    }
    return 0;
}
u32 textEntry(const std::string& key) {
    if (auto it = s_textEntries.find(key); it != s_textEntries.end()) return it->second;
    const u32 e = findTextEntry(key);
    if (e) s_textEntries[key] = e;  // (0 not cached: the table may still be loading)
    return e;
}
// A UTF-16 text as ASCII (the game's font has no other letters; anything else is "?")
std::string utf16Text(u32 a, u32 max = 512) {
    std::string out;
    if (a < kVmBase) return out;  // (entries live in the game's heap too, 0x7F1C....)
    for (u32 i = 0; i < max; i++) {
        const u32 ch = rd16(a + i * 2);
        if (ch == 0) break;
        out += (ch < 0x80) ? char(ch) : '?';
    }
    return out;
}
std::string gameText(const std::string& key) {
    const u32 e = textEntry(key);
    return e ? utf16Text(e + kEntryText) : std::string();
}

// The Rogue Leaders list (decoded 2026-11-30, 0x7FD7853C fills the board from it, 0x7FD58328 keeps
// it): ten entries of 16 bytes at the options block +0x5A4, best first.
//   +0x0 a word from the pilot's record (+4: which save it came from?)   +0x4 the name (3 letters)
//   +0x7 the mission shown (an index into the keys at 0x7FDE2A1C: frntend/rbr/lvl/l00 ..)
//   +0x8 / +0x9 / +0xA bronze / silver / gold medals   +0xB aces (the 4th column, with ace mode on)
//   +0xC flags (any of 0x3C: one rank higher at the top)
// The rank: 3 per bronze + 6 per silver + 10 per gold, the highest of 17 ranks whose score it
// reaches (scores 0x800613EC, names 0x800613A8: Trainee .. Galactic Allied Commander); 150 or more
// is Fleet Admiral, +1 with a flag of 0x3C, +1 with 15 aces. The list itself is sorted by 2 / 4 / 8
// per medal (+1 with a flag). r13-0x4AAE: the entry of the pilot just played (after a game over),
// else -1; the board then opens on that entry's page and the game marks its row.
constexpr gaddr::GameAddr kLeaders = kOptionsBlock + 0x5A4;
constexpr u32 kLeaderSize = 0x10, kLeaderCount = 10;
constexpr gaddr::GameAddr kLeaderYou = gaddr::kLeaderYou;
constexpr gaddr::GameAddr kRankNames = gaddr::kRankNames, kRankScores = gaddr::kRankScores;
constexpr int kRanks = 17;
constexpr gaddr::GameAddr kLevelKeys = gaddr::kLevelTextKeys;
constexpr u32 kLevelKeyCount = 20;
constexpr gaddr::GameAddr kUnlocks = kOptionsBlock + 0x658;
constexpr u32 kAceModeOn = 0x200;

int rankOf(int bronze, int silver, int gold, int aces, u32 flags) {
    const int score = 3 * bronze + 6 * silver + 10 * gold;
    int r = kRanks - 1;
    while (r > 0 && score < int(rd8(kRankScores + u32(r)))) r--;
    if (r == kRanks - 1) r = 14 + ((flags & 0x3C) ? 1 : 0) + (aces == 15 ? 1 : 0);
    return r;
}

// ---- lua_menu.h ----------------------------------------------------------------------------------------
// level.load(n) for an original level (custom_level.cpp; API 2.0: was game.load_level): leaves the menus and starts
// level n (l00-l16) without the hangar.
std::string launchLevel(int level) {
    if (level < 0 || level > kMaxLevel) return "level " + std::to_string(level) + " is not 0-" + std::to_string(kMaxLevel);
    s_launchLevel = level;
    return {};
}

void bind(sol::state& lua) {
    sol::table menu = lua.create_named_table("menu");
    sol::table screens = lua.create_table();
    for (const NamedScreen& s : kScreens) screens[s.name] = s.screen;
    menu["SCREEN"] = screens;

    // the EXTRAS page's entries (menus\extras.lua fills it with extras.add / remove / list / open). Made here so the
    // table is in the shared globals: every built-in tool and mod sees what the menus file put in it.
    lua.create_named_table("extras");

    menu["extend"] = [](sol::object screen, sol::table item, sol::this_state ts) -> sol::object {
        if (screen.is<std::string>() && screen.as<std::string>() == "extras") {
            // menu.extend("extras", item) = extras.add(item)
            sol::state_view lv(ts);
            sol::object add = lv["extras"]["add"];
            if (add.get_type() != sol::type::function) throw sol::error("menu.extend: the EXTRAS page is not there (menus\\extras.lua missing or failed)");
            sol::protected_function_result r = add.as<sol::protected_function>()(item);
            if (!r.valid()) throw sol::error("menu.extend \"extras\": " + std::string(r.get<sol::error>().what()));
            if (r.get_type(0) == sol::type::boolean && !r.get<bool>(0))
                throw sol::error("menu.extend \"extras\": " + (r.return_count() > 1 ? r.get<std::string>(1) : std::string("refused")));
            return sol::make_object(ts, true);
        }
        const int n = screenNumber(screen);
        if (n != kMainScreen) throw sol::error("menu.extend: for now only the main menu (\"main\") takes new items");
        const sol::object order = item["order"];
        if (given(order) && !order.is<double>()) throw sol::error("menu.extend: order is a number");
        s_extensions.push_back({n, parseItem(item, "menu.extend", true), given(order) ? order.as<double>() : 0.0, currentMod()});
        return sol::make_object(ts, true);
    };
    menu["screen"] = [](const std::string& name, sol::table def) {
        if (name.empty()) throw sol::error("menu.screen: a screen needs a name");
        if (findScreen(name)) throw sol::error("menu.screen: there is already a screen \"" + name + "\"");
        s_screens.push_back(parseScreen(name, def, "menu.screen \"" + name + "\"", false));
    };
    menu["replace"] = [](sol::object screen, sol::table def) {
        const int n = screenNumber(screen);
        if (!replaceable(n)) throw sol::error("menu.replace: for now \"main\", \"options\", \"rogue_leaders\", \"game_settings\" and \"sound_settings\"");
        const std::string name = screen.is<std::string>() ? screen.as<std::string>() : "screen " + std::to_string(n);
        for (const LuaScreen& s : s_screens)
            if (s.gameScreen == n) throw sol::error("menu.replace: " + name + " is already replaced (by " + modName(s.mod) + ")");
        if (findScreen(name)) throw sol::error("menu.replace: there is already a screen \"" + name + "\"");
        LuaScreen s = parseScreen(name, def, "menu.replace \"" + name + "\"", true);
        s.gameScreen = n;
        s_screens.push_back(std::move(s));
    };
    menu["open"] = [](const std::string& name) {
        const LuaScreen* s = findScreen(name);
        if (!s) throw sol::error("menu.open: no screen \"" + name + "\" (menu.screen makes one)");
        if (s->gameScreen >= 0) s_backStack.clear(), s_change = ScreenChange{s->gameScreen};
        else openLuaScreen(name, true);
    };
    menu["back"] = [] { goBack(); };
    menu["go"] = [](sol::object screen) {
        const int n = screenNumber(screen);
        if (!safeScreen(n)) throw sol::error("menu.go: screen " + std::to_string(n) + " is not one mods can open (see menu.SCREEN)");
        Target t;
        t.screen = n;
        goTo(t);  // (the game's screen has its own way back; a question goes over this screen)
    };
    menu["refresh"] = [] {
        const LuaScreen* s = findScreen(s_shown);
        if (!s || s_shownScreen != int(rd8(kScreenByte))) return;
        const u32 m = rd32(kMenuPtr);
        s_wantCursor = menuObjectOk(m) ? int(s8(rd8(m + kCursor))) : -1;
        s_rebuilding = true;
        s_change = ScreenChange{s_shownScreen, std::max(s_wantCursor, 0)};
    };
    menu["current"] = [] { return int(rd8(kScreenByte)); };
    menu["is_multiplayer"] = [] { return coopnet::available(); };
    menu["lua_screen"] = [](sol::this_state ts) -> sol::object {
        if (!s_shown.empty() && s_shownScreen == int(rd8(kScreenByte))) return sol::make_object(ts, s_shown);
        return sol::make_object(ts, sol::lua_nil);
    };
    menu["cursor"] = [] {
        const u32 m = rd32(kMenuPtr);
        return menuObjectOk(m) ? int(s8(rd8(m + kCursor))) + 1 : 0;
    };

    // menu.passcode("XWINGS", function() ... end): a code of the mod's own for the Passcodes
    // screen (1-8 of A-Z ! ?). It is checked before the game's codes: accepted with the game's
    // accept sound, the letters cleared, then the function runs.
    menu["passcode"] = [](const std::string& text, sol::object fn) {
        std::string code;
        for (char ch : text) code += char(toupper(u8(ch)));
        bool ok = !code.empty() && code.size() <= kCodeMax;
        for (char ch : code) ok = ok && ((ch >= 'A' && ch <= 'Z') || ch == '!' || ch == '?');
        if (!ok) throw sol::error("menu.passcode: a code is 1-8 of the letters A-Z ! ? (\"" + text + "\")");
        for (const ModPasscode& p : s_passcodes)
            if (p.code == code) throw sol::error("menu.passcode: " + code + " is already " + modName(p.fn.mod) + "'s");
        s_passcodes.push_back({code, parseFunction(fn, "menu.passcode", true)});
    };

    sol::table sfx = lua["sfx"];  // (made by lua_constants.cpp, with every named sound)
    sfx["SELECT"] = kSfxSelect, sfx["BACK"] = kSfxBack, sfx["MOVE"] = kSfxMove;
    sfx["ACCEPT"] = kSfxAccept, sfx["REJECT"] = kSfxReject;
    sfx["play"] = [](int id, sol::optional<int> volume) {
        if (id < 0 || u32(id) >= kSfxCount) throw sol::error("sfx.play: sound " + std::to_string(id) + " is not a sound (0-" + std::to_string(kSfxCount - 1) + ")");
        s_sounds.push_back({u32(id), u32(std::clamp(volume.value_or(int(kSfxVolume)), 0, 0x7F))});
    };

    // music.play(music.HYPERSPACE [, volume]): a song by its MusyX song id (music.* names them,
    // lua_constants.cpp); its group is looked up. Plays from the front-end menus' hook.
    sol::table music = lua["music"];
    music["play"] = [](int song, sol::optional<int> volume) {
        const r2const::Song* s = r2const::findSong(song);
        if (!s) throw sol::error("music.play: no song " + std::to_string(song) + " (the names: music.* in CONSTANTS.md)");
        s_music = QueuedMusic{u32(s->group), u32(s->song), u32(std::clamp(volume.value_or(0x74), 0, 0x7F))};
    };
    // music.set(music.DOGFIGHT_ACTION [, { volume = 80, fade = 0.5 }]): as music.play, but the song playing fades out
    // and this one in over `fade` seconds (default 0.5; 0 = a cut), as an official level's script switches its music
    // (action 0x19, MusicSet? 7FD4D264: Ison Corridor goes to Dogfight Action 5 s after its intro, fade 0.5 s)
    music["set"] = [](int song, sol::optional<sol::table> opts) {
        const r2const::Song* s = r2const::findSong(song);
        if (!s) throw sol::error("music.set: no song " + std::to_string(song) + " (the names: music.* in CONSTANTS.md)");
        const int volume = opts ? opts->get_or("volume", 0x74) : 0x74;
        const double fade = opts ? opts->get_or("fade", 0.5) : 0.5;
        s_music = QueuedMusic{u32(s->group), u32(s->song), u32(std::clamp(volume, 0, 0x7F)),
                              u32(std::clamp(fade, 0.0, 30.0) * 1000.0 + 0.5)};
    };

    // music.stop(): in a mission the music stops now, until the next song (the pause a cutscene without music uses)
    music["stop"] = [] { s_music.reset(), s_musicStop = true; };

    sol::table game = lua.create_named_table("game");
    game["save_settings"] = [] { s_saveSettings = true; };
    // game.state() -> game_state.* (the word at 0x7FDE8668: 0 playing, 1 loading / cutscene, 2 paused, 3 front end)
    game["state"] = [] { return int(rd32(gaddr::kGameState)); };
    // game.is_developer(): developer mode is on (the developer tools' setting). Mods put their test keys and debug texts
    // behind it; switching it reloads the mods, so a check at load time is enough.
    game["is_developer"] = [] { return ext::developer(); };  // (false without the developer tools)
    // settings.get_game("rumble") -> true / false; settings.set_game("rumble", false). The names: cockpit,
    // enemy_cam, roll, level, crosshair, rumble (Game Settings) and stereo (Sound Settings)
    ::rt::lua::apiTable(game.lua_state(), "settings")["get_game"] = [](const std::string& name) {
        if (name == "stereo") return rd32(kOptionStereo) != 0;
        const OptionBit* o = optionBit(name);
        if (!o) throw sol::error("settings.get_game: no option \"" + name + "\" (cockpit, enemy_cam, roll, level, crosshair, rumble, stereo)");
        return (rd8(kOptionFlags) & o->mask) != 0;
    };
    ::rt::lua::apiTable(game.lua_state(), "settings")["set_game"] = [](const std::string& name, bool on) {
        if (name == "stereo") {
            if ((rd32(kOptionStereo) != 0) == on) return;
            wr32(kOptionStereo, on ? 1u : 0u), wr8(kOptionsBlock, 1);
            s_stereoChanged = on;
            return;
        }
        const OptionBit* o = optionBit(name);
        if (!o) throw sol::error("settings.set_game: no option \"" + name + "\" (cockpit, enemy_cam, roll, level, crosshair, rumble, stereo)");
        const u8 flags = u8(rd8(kOptionFlags));
        if (((flags & o->mask) != 0) == on) return;  // (unchanged: not marked as changed, as the game)
        wr8(kOptionFlags, on ? u8(flags | o->mask) : u8(flags & ~o->mask));
        wr8(kOptionsBlock, 1);
    };
    // game.volume("music") -> the volume the slider shows ("music", "fx", "speech")
    game["volume"] = [](const std::string& name) {
        const int i = name == "music" ? 0 : name == "fx" ? 1 : name == "speech" ? 2 : -1;
        if (i < 0) throw sol::error("game.volume: \"music\", \"fx\" or \"speech\"");
        return int(rd8(kOptionVolumes + u32(i)));
    };
    // level.load(3): leaves the menus and starts level l03 (Battle of Hoth) straight away,
    // without the hangar or briefing (0-16: the level numbers of the disc's lvlPackNN files)
    // game.text("FrntEnd_opts_leaders_firstFive") -> "FIRST FIVE": the game's own text of a key (nil
    // when it has none). Letters outside ASCII come back as "?".
    game["text"] = [](const std::string& key, sol::this_state ts) -> sol::object {
        if (key.empty() || key.size() > 120) throw sol::error("game.text: a text key such as \"FrntEnd_opts_main_options\"");
        if (std::string t = lang::gameKey(key); !t.empty()) return sol::make_object(ts, t);  // (menus\text, lang.h)
        const u32 e = textEntry(key);
        if (!e) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, utf16Text(e + kEntryText));
    };
    // game.leaders() -> the Rogue Leaders list, best first: { { name = "ACE", mission = "..",
    // rank = "Commander", rank_level = 11, bronze = 3, silver = 2, gold = 1, aces = 0, ... }, ...,
    // you = n (the entry of the pilot just played, or nil), ace_mode = true / false }
    game["leaders"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table list = lua.create_table();
        const int you = int(s8(rd8(kLeaderYou)));
        for (u32 i = 0; i < kLeaderCount; i++) {
            const u32 e = kLeaders + i * kLeaderSize;
            sol::table t = lua.create_table();
            std::string name;
            for (u32 k = 0; k < 3; k++) {
                const u32 ch = rd8(e + 4 + k);
                if (ch == 0) break;
                name += (ch >= 0x20 && ch < 0x7F) ? char(ch) : '?';
            }
            const int level = int(rd8(e + 7)), bronze = int(rd8(e + 8)), silver = int(rd8(e + 9)), gold = int(rd8(e + 10));
            const int aces = int(rd8(e + 11));
            const u32 flags = rd8(e + 12);
            t["name"] = name;
            t["level"] = level;
            std::string mission;
            if (u32(level) < kLevelKeyCount) {
                const u32 key = rd32(kLevelKeys + u32(level) * 4);
                if (key >= 0x7FC00000u) {
                    std::string k;
                    for (u32 n = 0; n < 64; n++) {
                        const u32 ch = rd8(key + n);
                        if (!ch) break;
                        k += char(ch);
                    }
                    mission = gameText(k);
                }
            }
            t["mission"] = mission;
            t["bronze"] = bronze, t["silver"] = silver, t["gold"] = gold, t["aces"] = aces;
            t["flags"] = flags;
            t["score"] = 3 * bronze + 6 * silver + 10 * gold;
            const int rank = rankOf(bronze, silver, gold, aces, flags);
            t["rank_level"] = rank + 1;
            t["rank"] = utf16Text(rd32(kRankNames + u32(rank) * 4), 64);
            t["you"] = int(i) == you;
            list[i + 1] = t;
        }
        if (you >= 0 && you < int(kLeaderCount)) list["you"] = you + 1;
        list["ace_mode"] = (rd32(kUnlocks) & kAceModeOn) != 0;
        return list;
    };

    sol::table events = lua.create_named_table("events");
    events["on"] = [](const std::string& name, sol::object fn) {
        if (play::isEvent(name)) {  // (the mission's events: lua_play.cpp)
            play::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (pause::isEvent(name)) {  // (the pause menu's: lua_pause.cpp)
            pause::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (level::isEvent(name)) {  // (custom levels': custom_level.cpp)
            level::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (player::isEvent(name)) {  // (gameplay: lua_player.cpp)
            player::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (config::isEvent(name)) {  // (mod settings: lua_config.cpp)
            config::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (voice::isEvent(name)) {  // (voice lines: lua_voice.cpp)
            voice::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (pickup::isEvent(name)) {  // (pickup cones flown through: pickup.cpp)
            pickup::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (trigzone::isEvent(name)) {  // (trigger zones flown into / out of: trigger_zones.cpp)
            trigzone::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (boltend::isEvent(name)) {  // (laser bolts that ended: bolt_end.cpp)
            boltend::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (sfxevent::isEvent(name)) {  // (sound effects starting: sfx_event.cpp)
            sfxevent::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (distantfire::isEvent(name)) {  // (background battles' bolts: distant_fire.cpp)
            distantfire::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (cutscene::isEvent(name)) {  // (custom cutscenes: cutscene.cpp)
            cutscene::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (atat::isEvent(name)) {  // (AT-ATs: lua_atat.cpp)
            atat::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (route::isEvent(name)) {  // (riders of the game's path records: route.cpp)
            route::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (update::isEvent(name)) {  // (every frame: lua_update.cpp)
            update::addEvent(name, parseFunction(fn, "events.on", true));
            return;
        }
        if (name != "menu.enter")
            throw sol::error("events.on: unknown event \"" + name +
                             "\" (menu.enter, craft_swapped, swap_failed, mission_start, mission_end, pause_open, pause_close, level_start, level_end, update, config_changed, voice_start, voice_end, player_hit, player_died, player_respawn, player_state, lives_changed, object_destroyed, wingman_hit, wingman_died, pickup, trigger, bolt_end, distant_fire, sfx, atat_fell, atat_down, cutscene_start, scene_start, scene_end, cutscene_end)");
        s_events.push_back({name, parseFunction(fn, "events.on", true)});
    };
}

void reset() {
    s_passcodes.clear();
    s_extensions.clear();
    s_screens.clear();
    s_events.clear();
    s_shownExtensions.clear();
    s_rows.clear();
    s_shownScreen = -1;
    s_sounds.clear();
    s_saveSettings = false;
    s_stereoChanged.reset();
    s_launchLevel = -1;
    s_change.reset();
    s_board = BoardRun{};
    s_textEntries.clear();
    // (s_open, s_hostActive and the way back stay: the reloaded mods' screen of that name opens)
}

void queueSong(int song) {
    if (const r2const::Song* s = r2const::findSong(song)) s_music = QueuedMusic{u32(s->group), u32(s->song), 0x74u};
}

void setSong(int song, double fade) {
    if (const r2const::Song* s = r2const::findSong(song))
        s_music = QueuedMusic{u32(s->group), u32(s->song), 0x74u, u32(std::clamp(std::isfinite(fade) ? fade : 0.5, 0.0, 30.0) * 1000.0 + 0.5)};
}

void queueSound(int id, int volume) {
    if (id >= 0 && u32(id) < kSfxCount && s_sounds.size() < 32) s_sounds.push_back({u32(id), u32(std::clamp(volume, 0, 0x7F))});
}

void missionFrame(Ctx& c) {
    if (!s_sounds.empty()) {  // (sfx.play and the cutscene graph's SOUND, 2026-12-10)
        ::rt::control::GuestScope g(c);
        for (const Sound& s : s_sounds) playSound(c, s.id, s.volume);
        s_sounds.clear();
    }
    if (s_musicStop) {
        s_musicStop = false;
        if (rd8(GA(0x8009628Au)) == 0) {  // (MusicPause's flag, below)
            ::rt::control::GuestScope g(c);
            c.r[3] = 1;
            gfn::MusicPause(c);
        }
    }
    if (!s_music) return;
    ::rt::control::GuestScope g(c);
    // MusicPlay does nothing while the music is paused: byte [r13 - 0x4B16], set / cleared by MusicPause? 7FD4C050
    // (r3 1 pause, 0 resume; LevelRun resumes it with 0). In the emptied Hangar it stayed set (2026-12-02: no song
    // played, though MusicPlay was called), so resume it first.
    const u32 paused = GA(0x8009628Au) /* r13-0x4B16 */;
    if (rd8(paused) != 0) {
        lua::log("music.play: the game's music was paused; resuming it (MusicPause? 7FD4C050(0))");
        c.r[3] = 0;
        gfn::MusicPause(c);
    }
    soundmem::allowSong(s_music->group, s_music->song);  // (any song: sound_memory.cpp)
    // In a mission every song goes to the mission's music channel (music block 0x7FE1A348 +0x200), as the level
    // scripts' action 0x19 (MusicSet? 7FD4D264) and a cutscene's music key (SceneMusicEvent 7FD55900) do:
    // MissionMusicPlay? 7FD4D144 (group, song, volume, fade ms, f1 0) leaves a song that already plays there alone,
    // else the old one fades out and the new one in over the fade (MusicQueue 7FD4C6FC -> MusicChannelPlay?
    // 7FD4C14C -> MusicCrossfade? 7FD4B254). The front end's MusicPlay uses channel +0x80: a second song beside the
    // level's, which nothing fades (2026-12-10: a custom mission's music must switch as Ison's does).
    c.r[3] = s_music->group, c.r[4] = s_music->song, c.r[5] = s_music->volume, c.r[6] = s_music->fadeMs;
    setF(c, 1, 0.f);
    gfn::MissionMusicPlay(c);
    lua::log("music in a mission: group %u song %u, fade %u ms (paused flag %u)", s_music->group, s_music->song,
             s_music->fadeMs, u32(rd8(paused)));
    s_music.reset();
}


// ---- for nav.cpp (lua_menu.h) --------------------------------------------------------------------------------------
std::string shownScreen() { return !s_shown.empty() && s_shownScreen == int(rd8(kScreenByte)) ? s_shown : std::string(); }
int cursorRow() { return currentRow(); }
std::string gameScreenName(int screen) {
    for (const NamedScreen& s : kScreens)
        if (s.screen == screen) return s.name;
    return "";
}
int gameScreenNumber(const std::string& name) {
    for (const NamedScreen& s : kScreens)
        if (name == s.name) return s.screen;
    return -1;
}
bool luaScreenExists(const std::string& name) {
    const LuaScreen* s = findScreen(name);
    return s && s->gameScreen < 0;
}
std::string backName() {
    if (shownScreen().empty()) return "";
    if (int(rd8(kScreenByte)) == kHostScreen) {
        if (s_backStack.empty()) return "main";
        const Parent& p = s_backStack.back();
        return !p.luaScreen.empty() ? p.luaScreen : gameScreenName(p.screen);
    }
    const LuaScreen* s = findScreen(s_shown);
    return s && s->parent ? gameScreenName(*s->parent) : std::string();
}
bool boardShown() {
    const LuaScreen* s = findScreen(shownScreen());
    return s_board.active && s && s->board;
}
void returnTo(const std::string& luaScreen, int screen, int row) { s_return = MenuReturn{luaScreen, screen, row}; }
}  // namespace lua::menu

// menu_keys.h: the input layer that gives the Passcodes screen the keyboard (input.cpp's init).
// Above the game's layer (its keyboard bindings) and below the debug menu's (ImGui).
void lua::menu::registerKeyboardLayer() {
    (void)aurora::input::register_layer({
        .label = "red_two.passcode_keys",
        .priority = aurora::input::kGameLayerPriority + 10,
        .onEvent = onKeyboard,
        .capturesSource = capturesKeyboard,
    });
}

// ---- the hook ----------------------------------------------------------------------------------------
// __ptmf_scall (0x8004DDD0): calls a C++ member pointer (r12) on an object (r3). See the top.
void hle_PtmfScall(Ctx& c) {
    using namespace lua::menu;
    if (c.lr != kEnterReturn && c.lr != kUpdateReturn) return gfn::PtmfScall_orig(c);
    const u32 m = rd32(kMenuPtr);
    const int screen = int(rd8(kScreenByte));
    if (!menuObjectOk(m)) return gfn::PtmfScall_orig(c);
    lua::ensureStarted();

    if (c.lr == kEnterReturn) {
        // a screen opens
        s_shown.clear();
        if (screen != kPasscodes) s_passcodesWas = false;
        {
            std::lock_guard<std::mutex> lock(s_typedMutex);
            s_typed.clear();  // (keys typed for the screen before)
        }
        s_restoreCursor = -1;
        {
            // a custom level won / lost: its award screen on screen 28 (award_screen.h), not the game's Enter
            bool built;
            {
                ::rt::control::GuestScope g(c);
                built = award::enter(c, m, screen);
            }
            if (built) {
                s_hostActive = false;
                s_open.clear();
                s_backStack.clear();
                ::rt::control::GuestScope g(c);
                emit("menu.enter", screen, "");
                flush(c);
                return;
            }
        }
        if (screen == kSelectMission && s_launchLevel >= 0) {
            // (level.load: in place of Select Mission's Enter; its own Update ends the front end)
            const int level = s_launchLevel;
            s_launchLevel = -1;
            ::rt::control::GuestScope g(c);
            launchEnter(c, m, level);
            return;
        }
        if (screen == kHostScreen && !s_open.empty()) {
            if (LuaScreen* s = findScreen(s_open); s && s->gameScreen < 0) {
                ::rt::control::GuestScope g(c);
                buildScreen(c, m, *s);
                emit("menu.enter", screen, s_open);
                flush(c);
                return;  // (not screen 3's own Enter: it jumps to the title screen)
            }
            lua::log("no Lua screen \"%s\" any more (after a reload?): back to the game's menus", s_open.c_str());
        }
        s_hostActive = false;
        s_open.clear();
        if (screen != kHostScreen) s_backStack.clear();
        // (one of co-op's pages: OPTIONS' own setup builds it, never the Lua OPTIONS, nor items added to it)
        const bool coopPage = screen == kOptionsScreen && coopmenu::opening();
        if (LuaScreen* s = coopPage ? nullptr : replacementFor(screen)) {
            // the game screen built by Lua (menu.replace). Should its Lua fail while building it,
            // the game's own Enter builds it after all (from no text slots).
            const std::string name = s->name;
            const int mod = s->mod;
            {
                ::rt::control::GuestScope g(c);
                buildScreen(c, m, *s);
            }
            if (!lua::modFailed(mod)) {
                ::rt::control::GuestScope g(c);
                emit("menu.enter", screen, name);
                flush(c);
                return;
            }
            lua::log("%s: its Lua failed, the game's own screen instead", name.c_str());
            s_shown.clear();
            wr8(m + kSlotsUsed, 0), wr8(m + kRowsEnd, 0);
        }
        gfn::PtmfScall_orig(c);
        ::rt::control::GuestScope g(c);
        if (screen == kVolumeSlider) sliderEnterFix(c, m);
        if (!coopPage) addExtensions(c, m, screen);
        emit("menu.enter", screen, "");
        flush(c);
        return;
    }

    // a screen's frame
    {
        // the award screen's own frame (award_screen.h), in place of screen 28's Update
        bool ran;
        {
            ::rt::control::GuestScope g(c);
            ran = award::update(c, m, screen);
        }
        if (ran) {
            ::rt::control::GuestScope g(c);
            flush(c);
            return;
        }
    }
    {
        // a mod's 3D ship (menu.ship: menu_ship.h): loaded, placed in front of the camera, its S-foils moved
        ::rt::control::GuestScope g(c);
        menuship::frame(c);
    }
    const bool shownByLua = !s_shown.empty() && s_shownScreen == screen;
    const bool left = lua::mapActive();  // (a level with its own mods didn't end the usual way: a save state)
    if (lua::reloadKeyPressed() || left) {
        if (left) lua::endMap();
        else lua::reload();
        // the screen shown opens again with the reloaded mods
        if (shownByLua || replaceable(screen)) {
            s_wantCursor = currentRow();
            s_rebuilding = true;
            s_change = ScreenChange{screen, s_wantCursor};
        }
    } else if (lua::originalKeyPressed() && replaceable(screen)) {
        // Ctrl+O: the game's own screens instead of the Lua ones (or back), to compare them
        s_original = !s_original;
        lua::log("Ctrl+O: the %s menu screens", s_original ? "game's own" : "Lua");
        s_wantCursor = currentRow();
        s_rebuilding = true;
        s_change = ScreenChange{screen, s_wantCursor};
    }
    if (screen == kHostScreen) {
        // (screen 3 without its Lua screen: a save state made on one, loaded in a later session,
        // where the mods start over. Its own Update does nothing: back to the main menu.)
        if (!s_hostActive && rd8(m + kPending) == kNoScreenChange && !s_change) s_change = ScreenChange{kMainScreen};
        ::rt::control::GuestScope g(c);
        if (s_hostActive && shownByLua) screenUpdate(c, m);
        flush(c);
        return;  // (screen 3's own Update does nothing)
    }
    if (shownByLua) {
        const LuaScreen* s = findScreen(s_shown);
        if (s && !lua::modFailed(s->mod)) {
            ::rt::control::GuestScope g(c);
            screenUpdate(c, m);
            flush(c);
            return;  // (in place of the game screen's own Update)
        }
        // (its Lua failed since it was built: the game's own screen, built again)
        s_shown.clear();
        if (rd8(m + kPending) == kNoScreenChange) {
            ::rt::control::GuestScope g(c);
            goToScreen(c, m, screen, currentRow());
        }
        return;
    }
    {
        ::rt::control::GuestScope g(c);
        if (screen == kPasscodes) passcodesUpdate(c, m);
        if (screen == kVolumeSlider) sliderDrag(m);
        extensionsUpdate(c, m, screen);
        flush(c);
    }
    gfn::PtmfScall_orig(c);
}

}  // namespace rt

namespace rt {
// OBJfrontendFlashy::Draw 0x7FD7A14C (hooks.txt; layer r3, pass r4): a menu ship card's draw goes inside the bridge's
// card window (lua_menu.cpp cardMarker: never taken for widescreen background tiles)
void hle_OBJfrontendFlashyDraw(Ctx& c) {
    // (the menu's backdrop layers are OBJfrontendFlashy too, and their mosaic must stay tiled: ship cards only,
    // models 21-28 at +0xE0)
    const u32 model = rd8(c.r[3] + 0xE0);
    const bool card = model >= 21 && model <= 28;
    if (card) lua::menu::cardMarker(true);
    gfn::OBJfrontendFlashyDraw_orig(c);
    if (card) lua::menu::cardMarker(false);
}

// MovieDraw? 0x7FD30D98 (hooks.txt): the menu's background video. The bridge draws the backdrop looks (model_look.h
// layer "backdrop", the menu holograms) that came after it last frame just before it, so they stay under the video
void hle_MovieDraw(Ctx& c) {
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | gfx::kMovieMagic);
    gfn::MovieDraw_orig(c);
}
}  // namespace rt
