// What Lua mods put on screen and hold in a mission (lua_play.cpp), seen from the rest of the
// runtime without sol2: the game hold, the mod's window (ui.window) and the mod's key bindings
// (input.bind). The Lua side is lua_play.h.
//
// Threads: the Lua code runs on the guest thread (lua_play.cpp frame, from hle_GameFrameDelta).
// The window is drawn and driven on the render thread (gfx/menu.cpp drawModWindow); its choices
// come back through choose / cancel and are handed to Lua at the next game frame. Bindings are
// checked by hotkeys.cpp (guest thread, once per presented frame) and fired through fireBind.
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rt {
struct Ctx;
}
namespace rt::scenegraph {
struct Line;
}

namespace rt::modui {

// Guest thread, once per game frame (hle_GameFrameDelta, after craftswap::frame): the Lua mods'
// bindings, window choices and in-mission events (lua_play.cpp lua::play::frame).
void frame(Ctx& c);

// --- the hold (game.set_hold) ----------------------------------------------------------------------------
// The game stands still (its frame time is next to nothing, hle_game.cpp), keeps drawing and loading
// files, plays no sound and sees idle controllers (input.cpp). No pause menu.
bool holding();
float holdStep();  // the smallest frame time the game gets (seconds; held = this)
// Once per game frame (hle_game.cpp): advances the game speed's easing by `real` seconds and gives
// the factor for the frame time (1 normal, 0 held: game.set_speed x game.set_hold, lua_play.cpp)
double timeScale(double real);  // (also game.set_pause's slowdown and HUD fade)
// --- the mod pause (game.set_pause) ----------------------------------------------------------------------
// The screen dim for this frame, as ScreenDim 7FD43434 takes it (255 none .. 0 black); drawn by
// hle_PauseScreenFade (lua_play.cpp) after the game's own. 255 while the game's own pause runs.
int pauseDim();
// The mod pause's HUD fade now, 0 .. 1 (1: none), as it writes the game's HUD fade (guest thread; lua_hud.cpp
// fades the mods' HUD GUIs with it)
float hudFade();

// --- the window (ui.window) ----------------------------------------------------------------------------
// One cell of a table row (item cells = {...}, 2026-12-18): its text in the window's column, its own colour (0: the row's),
// badge 1 = a filled tag (the colour behind dark text), 2 = an outlined tag; centre = centred in its column
struct Cell {
    std::string text;
    uint32_t color = 0;
    int badge = 0;
    bool centre = false;
};
struct Item {
    std::string text;
    bool current = false;   // drawn as "you have this" (dashed, dim)
    bool disabled = false;  // can't be chosen
    bool cancel = false;    // the cancel button (B does the same)
    std::string info;       // text for the info panel; any item with info puts the panel up beside the list
    std::string image;      // a PNG for the info panel's picture space (full path, UTF-8; checked by lua_play.cpp)
    bool field = false;       // a text field (field = "..."): chosen, it takes typing; text is its label
    std::string value;        // the field's text
    std::string placeholder;  // shown dim while the field is empty
    bool colour = false;      // colour = true on a field (2026-12-19: "colors need work, not a #number"): a colour
                              // swatch; chosen, a picker opens (hue / shade, recent colours, the placeholder's word); OK
                              // gives on_change "#rrggbb" ("" for the placeholder's word, e.g. "default")
    int maxLen = 48;          // the field's longest text (bytes)
    bool slider = false;      // a slider row (slider = {min, max, step, value, unit}): text is its label (2026-12-05)
    float smin = 0.f, smax = 100.f, sstep = 1.f, svalue = 0.f;
    std::string unit;         // shown after the value ("%", " deg", ...)
    bool heading = false;     // heading = true: a line of text over a group of rows, not a button (2026-12-05)
    std::string icon;         // icon = "destroy" ...: an objective card picture at the row's left, the text after it, the
    uint32_t iconColor = 0;   // rows taller (card_icons.h; 2026-12-19, the level editor's CARDS panel); icon_color its colour
    std::string iconCaption;  // (0: the style's orange), icon_caption small text on its foot. Carried with a drop row's drag
    bool drop = false;        // drop = true: the row can be dragged off the window and let go over the world (on_drop;
                              // the editor's UNITS / OBJECTS, 2026-12-05). A click on it is still a click
    uint32_t textColor = 0;   // text_color = "#rrggbb": the button's text in that colour while it isn't lit (0: the
                              // style's own; 2026-12-13: challenge maps orange in the Custom Missions list). In the orange
                              // style the button gets the darkened fill so the colour reads (2026-12-17)
    std::string infoButton;   // info_button = "CONFIRM": a button at the foot of the info panel while it shows this item
                              // (on_info_button; 2026-12-12: LOAD MISSION's CONFIRM beside the picked mission)
    // 2026-12-18 (the OBJECTIVES & MEDALS window): tab = true: a tab button in the title strip (the window's first items;
    // current = the open tab, lit). cells: a table row, its cells in the window's columns (widths). header = true: the
    // column names over a table (dim, not a button)
    bool tab = false;
    bool header = false;
    std::vector<Cell> cells;
    // check = true / false (2026-12-19: "basic checkmark boxes" instead of lit on/off buttons): a checkbox row, a small
    // box on the left (ticked = on) and the text after it; a click is a plain choose (on_select flips it). 0 none, 1 off, 2 on
    int check = 0;
    // on_right (2026-12-20: the event card's THEN rows "click to play, right click to remove"): a right click on
    // the row is its on_right, not the window's cancel
    bool right = false;
};
struct WindowView {
    int serial = 0;          // changes each time Lua opens or changes a window
    std::string id, title, status;
    std::string style = "preflight";   // the look: "preflight" (orange), "hologram" (blue, animated), "elite" (black, orange
                                       // text) or "dark" (flat dark grey, rounded, orange = on: a tool window, 2026-12-18)
    std::string anchor = "bottom_left";
    std::string corners = "preflight";  // "preflight" (top-left, bottom-right cut) or "mirror"
    int columns = 3;
    bool mouseOnly = false;  // input = "mouse": the window takes only the mouse; the controllers and
                             // keyboard keep flying the craft (the game keeps running)
    bool cutscene = false;   // cutscene = true: stays up in movie cutscenes (every mod GUI hides then: hud_panels.h)
    bool titleTop = false;   // title_top = true: the title over the room at the top of the screen, not in the window
    // detail = true (2026-12-20, the Custom Missions mission screen): the info panel is the screen's middle, wide and as
    // tall as there is room, sliding in from the right; the window (its buttons) sits under it at the bottom centre; the
    // panel shows no item name (title_top names it). leave = true: the window and its info panel slide off to the left
    // (a list making way for the next screen; Lua opens that one a moment later)
    bool detail = false;
    bool leave = false;
    bool hint = true;        // hint = false: no "ENTER / CLICK  SELECT ..." line along the bottom
    std::string hintSelect, hintBack;  // hint = { select = "START", back = "BACK" }: what A / B do, the short hint (2026-12-11)
    float size = 1.f;        // size: buttons and texts this many times bigger (0.5 - 3)
    // density = "compact": small rows and text for tools with many rows (the level editor, 2026-12-11), times
    // the F1 "Editor GUI size"; "normal" (default) = the usual size
    bool compact = false;
    int minRows = 0;         // min_rows: the list's space is at least this many rows tall
    bool busy = false;       // choices are off (e.g. while a craft loads); B still cancels unless busy_locks
    std::string key;         // "<mod folder>/<id>": where a dragged window is remembered (gui_positions.ini)
    int drag = 0;            // draggable: 1 = true, -1 = false, 0 (nil) = the F1 setting "Drag mod GUIs by the title"
    std::vector<Item> items;
    // list = {title, status, items}: items from listFrom on are a list in a box of its own under the window (the level
    // editor's FLOCK / PATHS lists, 2026-12-05); -1 none. Their indices go on from the window's own (choose, select)
    int listFrom = -1;
    std::string listTitle, listStatus;
    // list side = "right" (2026-12-22, the MULTIPLAYER screen's open games): the list box beside the window instead of under it,
    // listWidth px wide rows (at 1080p); left / right move between the two. Such a window has no info panel
    bool listSide = false;
    float listWidth = 420.f;
    std::vector<float> widths;  // widths = {2, 1, 1}: the table columns' shares of a row (a cell past them: 1)
    float width = 0.f;          // width = px (at 1080p): every row this wide (0: the usual; table rows 860, compact 640)
};
bool windowOpen();                 // any thread
// Mod windows and toolbars tuck away (not drawn, take no input; they stay open) while the mouse steers something:
// an object driven with the mouse (DRIVE), the free camera's orbit / pan / zoom drag, or an object or path point
// moved, turned or scaled (G / R / S or a drag). 2026-12-07: the pointer ran into the windows and stopped it.
bool guiTucked();                  // any thread
void setDriving(bool on);          // control.cpp, game thread: an object is pad-driven now (DRIVE)
bool windowMouseOnly();            // the open window takes only the mouse (ui.window input = "mouse"); any thread
// gfx/menu.cpp, each frame it draws the window: where it is, as fractions of the display (0..1). With the editor
// camera on, a mouse-only window takes only the mouse that is over it (the camera keeps the rest).
void setWindowRect(float x0, float y0, float x1, float y1);
bool view(WindowView& out);        // render thread: the window to draw now; false: none
int selected();                    // the highlighted item (index), render thread
void select(int index);            // render thread: the highlight moved (keys, pad or mouse)
void choose(int index);            // render thread: A / Enter / click on an item
void cancel();                     // render thread: B / Esc / right click
void fieldDone(int index, const std::string& text);  // render thread: typing in a text field ended (Enter / click away)
void slide(int index, float value);                  // render thread: a slider row was moved to value (dragged, keys, pad)
void drop(int index);                                // render thread: a drop row was dragged off the window and let go
// render thread, every frame a drop row is carried (index; -1: none now) and whether the pointer is back over the
// window: Lua's ui.carrying() (2026-12-19: an objective card shows over the unit it passes)
void setCarry(int index, bool overWindow);
void infoButton(int index);                          // render thread: the info panel's button (item index's info_button)
void rightClick(int index);                          // render thread: a right click on an item with on_right
// A window's text field is taking typing (render thread sets it): the hotkeys and mod key bindings stay quiet
void setTyping(bool on);
bool typing();                     // any thread

// --- toolbars (ui.toolbar) ---------------------------------------------------------------------------------
// A strip of buttons at an edge of the screen (the level editor's top bar), up to 4 at once, beside the one
// window. Mouse only: the keyboard and controllers stay with the game / the free camera. Each button's hint
// fades in under it once the pointer has rested on it for hintDelay seconds.
struct ToolButton {
    std::string text, hint;
    bool active = false;     // lit (its panel is open, the mode it names is on)
    bool disabled = false;   // greyed, can't be clicked
    bool gapBefore = false;  // a wider gap before it (button groups)
    bool label = false;      // text only, no button box, never clicked (a readout: the level editor's OBJECTS n)
    int check = 0;           // check = true / false: a checkbox before the text instead of the lit look (0 none, 1 off, 2 on)
    bool hover = false;      // on_hover: the pointer resting on it (no button down) calls it once, with where the button is
                             // (2026-12-19: the level editor's menus and the right-click menu's submenus open on hover)
};
struct ToolbarView {
    int serial = 0;
    std::string id;
    std::string anchor = "top";  // top, bottom, top_left, top_right, bottom_left, bottom_right
    float size = 1.f;            // 0.5 - 3
    bool compact = false;        // density = "compact" (as WindowView::compact)
    float hintDelay = 0.6f;      // seconds on a button before its hint shows
    bool cutscene = false;       // also shown in movie cutscenes (hud_panels.h)
    std::string key;             // "<mod folder>/<id>" (gui_positions.ini)
    int drag = 0;                // draggable: 1 / -1 / 0 = the F1 setting (as WindowView::drag)
    // at = {x, y} (fractions of the display, 0..1): its top-left corner there instead of the anchor, kept on screen (the
    // level editor's right-click menu at the pointer, 2026-12-09); -1 = the anchor. vertical: the buttons in a
    // column, as wide as the widest, hints to their right
    float atX = -1.f, atY = -1.f;
    bool vertical = false;
    bool elite = false;  // style = "elite": black buttons with orange text and edges (ui.window's elite look)
    std::vector<ToolButton> buttons;
};
std::vector<ToolbarView> toolbars();  // render thread: the toolbars to draw now (none while mod GUIs hide)
void toolbarClick(const std::string& id, int serial, int index, bool hover = false,
                  const float* rect = nullptr);  // hover: its on_hover, rect: the button (x0, y0, x1, y1, fractions of the screen)
// --- the card tray (ui.tray) --------------------------------------------------------------------------------
// A wide box at the bottom centre beside the window and the toolbars: category tabs, a row of picture cards, small buttons.
// Mouse only. A card is clicked, or dragged off and let go over the world. One at a time. Drawn by gfx/mod_tray.cpp.
struct TrayButton {  // a tab (active: the one shown) or a button at the right end (active: lit)
    std::string text, hint;
    bool active = false, disabled = false;
};
struct TrayCard {
    std::string text, hint;     // its name (shown over it under the pointer) and a longer note
    std::string icon, caption;  // card_icons.h symbol and the small text at its foot
    std::string image;          // a PNG (full path) instead of the symbol, drawn in its colour (white on transparent, 360 x 500)
    uint32_t color = 0;         // 0: orange
    bool drop = false, active = false, disabled = false;
    bool gapBefore = false;     // a divider before it (card groups)
};
struct TrayView {
    int serial = 0;
    std::string id;
    std::vector<TrayButton> tabs, buttons;
    std::vector<TrayCard> cards;
    size_t sideCards = 0;       // the last so many of `cards` are in a small box of their own beside it, with this title
    std::string sideTitle;
    std::string message;        // shown while there are no cards
    bool canCollapse = false, collapsed = false;  // on_collapse: the fold arrow; folded: only the tabs show
    std::string collapseHint;
    bool cutscene = false;      // also shown in movie cutscenes (hud_panels.h)
};
enum class TrayOp { Tab, Card, Drop, Button, Collapse };
bool tray(TrayView& out);                               // render thread: the tray to draw now (false: none)
void trayAction(int serial, TrayOp op, int index);      // render thread: what was clicked or dropped
void setTrayRect(int which, float x0, float y0, float x1, float y1);  // render thread, each frame: where it (0) and its side box (1) are (fractions; all 0: none)
void setTrayCarry(int index, bool overGui);             // render thread: the card being dragged (-1 none), over a mod GUI
bool pointerOnTray();                                   // any thread
struct PointerOn {
    bool any = false, window = false;  // on a toolbar, the tray or the window / on the window itself
};
PointerOn pointerOnGui();                               // any thread

// --- the list picker (ui.pick): the SOUND BROWSER (scene_graph.h browse, 2026-12-18; before it a black box with FIND
// and a list, 2026-12-11): tabs of rows (voice lines, sounds, songs or a mod's own list), FIND, SPEAKER / MISSION
// filters, FAVOURITES / RECENT, a play button per row. One at a time
struct PickTab {
    std::string name, kind;  // the tab's title; "voice" / "sound" / "music" (the game's lists) or "" (the mod's items)
    std::shared_ptr<const std::vector<scenegraph::Line>> rows;
    int numbers = 0;         // the number column: 0 none, 1 decimal, 2 hex
    int current = -1;        // the row picked now (shown lit, scrolled to), -1 none
};
struct PickView {
    int serial = 0;
    std::string title, status;
    std::vector<PickTab> tabs;
    int tab = 0;        // the tab it opens on
    bool hear = false;  // a row can be played (on_hear, or a game list's own sound)
};
bool pickView(PickView& out);  // render thread: the picker to draw now (false: none)
// render thread: op 0 = hear (tab, row), 1 = pick, 2 = cancel, 3 = stop the voice line playing
void pickAction(int serial, int op, int tab, int index);
// gfx/menu.cpp, each frame: where the toolbars are (fractions of the display; empty: none). Clicks over them are the
// toolbar's, not the free camera's or the game's.
void setToolbarRects(std::vector<std::array<float, 4>> rects);
// gfx/menu.cpp: the lowest edge of this frame's toolbars at the top of the screen (px, 0 none). The free camera's
// panels sit under it.
float topToolbarBottom();

// --- dragging GUIs by the title (2026-12-03; off by default) -------------------------------------------------
// A window is dragged by its title strip, a toolbar by its frame (anywhere not on a button); a double click there puts
// it back at its anchor. Where each GUI was left (its top-left corner, as fractions of the display) is kept per key
// ("<mod folder>/<id>") in gui_positions.ini in the user folder, so it comes back there next time. All render thread
// except where noted.
bool dragAllowed(int drag);                         // drag 1 / -1, or 0: the F1 setting (settings guiDrag)
bool position(const std::string& key, float& x, float& y);  // the remembered spot, if any
void setPosition(const std::string& key, float x, float y, bool save);  // (save: written to the file now)
void forgetPosition(const std::string& key);        // back to the anchor; "" = every GUI (any thread)
void setDragging(bool on);                          // a drag is on: the mouse is the GUI's until it is let go
bool dragging();                                    // any thread

// The game's controllers, keyboard and mouse are the window's while it is open (input.cpp and the
// input layer registered from input.cpp init).
bool capturesInput();  // (false while a mouse-only window shows, unless the game is held)
void registerInputLayer();

// --- key bindings (input.bind) -------------------------------------------------------------------------
struct Bind {
    std::string name;  // "open_swap"
    std::string keys;  // SDL key names joined with " + " ("Tab"), empty none
    std::string pad;   // SDL controller names joined with " + " ("back + dpdown"), empty none
    std::string mod;   // the mod that bound it ("ship_swap")
    std::string label; // shown in the launcher's Controls > MOD INPUTS ("Open the ship swap panel")
    bool editor = false;  // its keys work while the free camera has the keyboard too (input.bind editor = true)
};
bool modsStarted();              // Lua has started this run (before that binds() is empty, not "no mods")
int bindGeneration();               // changes when the list changes (hotkeys.cpp re-parses then)
std::vector<Bind> binds();          // a copy
void fireBind(const std::string& name);  // hotkeys.cpp: its keys or buttons went down
void setBindsHeld(std::vector<std::string> names);  // hotkeys.cpp, each tick: the bindings held down now
bool bindHeld(const std::string& name);              // (input.held)

// Lua's thread, inside a mod's call: an `image` (as ui.window's item image) as the picture's path for modlist::thumbnail;
// "" none. A path outside the mod's folder is a Lua error
std::string imagePath(const std::string& spec);
}  // namespace rt::modui
