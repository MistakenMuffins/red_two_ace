// Lua mods in a mission: the player's craft (swaps), holding the game still, a window of buttons
// drawn over the game, key bindings and in-mission events. See lua_play.h / mod_ui.h, and
// mods/LUA-API.md for what mods call:
//
//   player.craft()                      "speeder" (the craft you fly), nil outside a mission
//   player.can_swap()                   true, or false and why ("paused", "loading", ...)
//   player.swap_craft("ywing" [, {keep_health = true, wingmen = "keep"}])  true, or false and why
//   player.swapping()                   a swap is loading
//   crafts.list()                       { {id = "xwing", name = "X-WING", index = 0, swappable = true}, ... }
//   game.set_hold(true / false), game.get_hold()
//   game.set_pause(true / false [, {speed, time, dim, hud, run, delay}]), game.get_pause()   the game's own pause slowdown and fade
//   input.bind("open_swap", {key = "Tab", pad = "back + dpdown"}, function() ... end)
//   ui.window("swap", {title = .., items = {{text = .., on_select = fn}, ..}, on_cancel = fn, ..})
//   ui.close([id]), ui.is_open([id])
//   ui.toolbar("editor", {anchor = "top", buttons = {{text = .., hint = .., on_click = fn}, ..}}), ui.close_toolbar([id])
//   ui.tray("cards", {tabs = .., cards = {{text = .., icon = .., on_click = fn, on_drop = fn}, ..}}), ui.close_tray([id])
//   events.on("craft_swapped", fn(old, new)), "swap_failed" fn(craft, why), "mission_start" fn(level),
//   "wingmen_swapped" fn(craft, n),
//   "mission_end" fn()
//
// The hold: the game's frame time (GameFrameDelta's result) is made next to nothing while a mod holds,
// so nothing moves, no timer runs, and the game goes on drawing and reading files (a craft's files load
// while it holds). Its sound is muted and it sees idle controllers. A hold ends when the mod lets go,
// when its mod fails or is reloaded, and when the mission ends.
#include "lua_play.h"
#include "control.h"
#include "game_sky.h"
#include "lua_core.h"
#include "ext.h"
#include "play_mode.h"
#include "lua_profile.h"

#include "craft_swap.h"
#include "craft_variant.h"
#include "locking_rocket.h"
#include "cutscene.h"
#include "lua_menu.h"
#include "lua_voice.h"
#include "scene_graph.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "hotkeys.h"
#include "hud_panels.h"
#include "camera_api.h"
#include "hangar_bay.h"
#include "mod_ui.h"
#include "custom_level.h"
#include "level_thumb.h"
#include "mission_select.h"
#include "model_settings.h"
#include "mods.h"
#include "settings.h"
#include "runtime.h"
#include "skybox_files.h"
#include "sky_objects.h"
#include "weapon_models.h"

#include <aurora/input.hpp>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <filesystem>
#include <map>
#include <cctype>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace rt {
namespace {

// ---- shared with the render thread / hotkeys (mod_ui.h) ------------------------------------------
std::mutex s_mu;
std::atomic<bool> s_hold{false};
// The hold leaves the game's sound on: the music keeps playing and the panel's menu sounds are heard.
// (Calling the pause menu's 7FD462B4(0) + 7FD47034 instead, 2026-11-30, did not pause the sound:
// 0x7FE0C418 is not the audio, and the game drew its picture twice, squashed, until they were undone.)
std::atomic<bool> s_luaStarted{false};  // play::bind ran (mods are loading / loaded)
// menu sounds (SfxPlay 0x7FD5123C: id r3, volume r4; as lua_menu.cpp), queued by the panel (render
// thread) under s_mu, played on the guest thread
// In a mission only the pause menu's two sounds are loaded (PauseMenuUpdate 7FCD9888 plays just 0x1E5
// and 0x1E1): 0x1E2 back / 0x1E4 reject crashed the game there (2026-11-30), so cancel uses select.
constexpr u32 kSfxSelect = 0x1E1, kSfxMove = 0x1E5, kSfxVolume = 0x40;
std::vector<u32> s_sounds;  // (s_mu)
std::atomic<bool> s_windowOpen{false};
std::atomic<bool> s_windowMouseOnly{false};  // the open window takes only the mouse (input = "mouse")
modui::WindowView s_view;  // (s_mu) what the render thread draws
int s_selected = 0;        // (s_mu)
int s_serial = 0;          // (s_mu)
struct Action {
    int serial;
    bool cancel;
    int index;
    bool edit = false;  // a text field's typing ended: text is its new value
    std::string text;
    bool slide = false;  // a slider row moved: num is its new value
    float num = 0.f;
    bool drop = false;   // a drop row was let go over the world (on_drop)
    bool infoBtn = false;  // the info panel's button (on_info_button)
    bool right = false;    // a right click on a row with on_right (2026-12-20)
};
std::vector<Action> s_actions;   // (s_mu) the render thread's choices, for the next game frame
std::vector<modui::Bind> s_binds;  // (s_mu)
int s_bindGen = 0;                 // (s_mu)
std::vector<std::string> s_fired;  // (s_mu) bindings fired, for the next game frame
std::atomic<u64> s_windowShownMs{0};
// toolbars (ui.toolbar): what the render thread draws, its clicks, and where they are on screen (all s_mu)
std::vector<modui::ToolbarView> s_toolViews;
struct ToolAction {
    std::string id;
    int serial, index;
    bool hover = false;  // on_hover, not on_click
    float rect[4] = {0, 0, 0, 0};  // (on_hover: the button, fractions of the screen)
};
std::vector<ToolAction> s_toolActions;
std::vector<std::array<float, 4>> s_toolRects;
std::atomic<u64> s_toolShownMs{0};

// the card tray (ui.tray): what the render thread draws and its actions (s_mu), where it is on screen, the card carried
modui::TrayView s_trayView;  // (s_mu) id empty: none
struct TrayAction {
    int serial;
    modui::TrayOp op;
    int index;
};
std::vector<TrayAction> s_trayActions;  // (s_mu)
std::atomic<u64> s_trayShownMs{0};
std::array<std::array<std::atomic<float>, 4>, 2> s_trayRect{};  // (it, its side box)
std::atomic<int> s_trayCarry{-1};
std::atomic<bool> s_trayCarryOver{false};

// ---- the Lua side (guest thread only) -------------------------------------------------------------
struct LuaItem {
    lua::Callback onSelect;
    lua::Callback onChange;  // a text field's (field = "..."): its new text; a slider's: its new value
    lua::Callback onDrop;    // a drop row's (drop = true): let go over the world, where the pointer is
    lua::Callback onInfoButton;  // info_button's: the button at the foot of the info panel was clicked
    lua::Callback onRight;       // on_right: a right click on the row (instead of the window's cancel; 2026-12-20)
};
struct LuaWindow {
    std::string id;
    int mod = -1;
    int serial = 0;
    std::vector<LuaItem> items;
    lua::Callback onSelect, onCancel;
};
LuaWindow s_window;  // id empty: none
struct LuaToolbar {
    std::string id;
    int mod = -1;
    int serial = 0;
    std::vector<lua::Callback> clicks;
    std::vector<lua::Callback> hovers;  // each button's on_hover (2026-12-19)
    lua::Callback onClick;
};
std::vector<LuaToolbar> s_toolbars;
struct LuaTray {
    std::string id;  // empty: none
    int mod = -1;
    int serial = 0;
    std::vector<lua::Callback> tabs, buttons, clicks, drops;
    lua::Callback onCollapse;
} s_tray;
// (8: the level editor alone has 4 bars in its cutscene mode, and its right-click menu is a 5th; 2026-12-10)
constexpr size_t kMaxToolbars = 8, kMaxToolButtons = 24;
struct LuaBind {
    std::string name;
    lua::Callback fn;
};
std::vector<LuaBind> s_luaBinds;
struct LuaEvent {
    std::string name;
    lua::Callback fn;
};
std::vector<LuaEvent> s_events;
std::atomic<bool> s_stateLoaded{false};  // a save state was loaded: "state_loaded" goes out on the next frame
int s_holdMod = -1;
int s_lastResult = 0;     // craftswap's result serial already reported
std::string s_swapFrom;   // the craft (or variant) flown when player.swap_craft asked for the swap: craft_swapped's old
std::string s_sameFrom, s_sameTo;  // a swap between craft variants of one base craft (no load): craft_swapped next frame
int s_lastWing = 0;       // craftswap's wingmen serial already reported
bool s_inMission = false;

constexpr float kHoldStep = 1e-5f;  // the frame time while holding (not 0: some code divides by it)
constexpr double kMaxSpeed = 4.0;   // game.set_speed's top (faster: big frame steps, things pass through walls)

// Game speed (slow motion): the frame time the game gets is scaled by speed x hold, each eased
// (smoothstep over real seconds) to its target. hold is 1 running, 0 held. Guest thread only, except
// s_scale (read by anyone).
struct Ease {
    double from = 1, to = 1, t = 0, dur = 0;
    double value() const {
        if (t < 0) return from;  // (a delay before the easing starts)
        if (dur <= 0 || t >= dur) return to;
        double x = t / dur;
        x = x * x * (3 - 2 * x);
        return from + (to - from) * x;
    }
    void set(double target, double seconds, double delay = 0) {
        from = value(), to = target, t = -std::max(delay, 0.0), dur = std::max(seconds, 0.0);
    }
    void now(double v) { from = to = v, t = dur = 0; }
};
Ease s_speedEase, s_holdEase;
std::atomic<double> s_scale{1.0};

// ---- the mod pause (game.set_pause): a copy of the game's own pause slowdown and fade -------------------
// How the game pauses (Start; decoded 2026-12-01, API\research\pause-menu\MOD-PAUSE.md): PauseBegin
// 7FCD9820 starts a ramp t (pause state 0x7FDF7E98 +8) from 0; each frame PauseUpdate 7FCD93D0 raises it
// by 4 x the frame time (0.25 s to 1), multiplies the frame time 0x7FDE8288 by (1 - t) (at least 0.001 s)
// and sets the HUD's fade 0x7FDF6314 to 1 - t; after the frame is drawn PauseScreenFade 7FCDA380 darkens
// the picture, ScreenDim 7FD43434(255 - 255 x 0.5 x t). At t = 1 it copies the picture and the pause menu
// opens; unpausing runs t back to 0 the same way. The mod pause does the same three things (slowdown, HUD
// fade, dim) on its own t, without the menu, the picture copy, GameStateSet(2) or the pause music.
// Guest thread only.
struct ModPause {
    bool on = false;       // a mod wants the pause in (t goes to 1), else out (t goes to 0)
    bool run = false;      // "keep the game running": no slowdown, no fade (the pause is only a state)
    double t = 0;          // 0 running .. 1 paused in (linear, as the game's)
    double seconds = 0.25; // time for t to go 0 -> 1 or back (the game's: 4 / s)
    double delay = 0;      // real seconds left before t starts moving
    double speed = 0;      // the game's speed at t = 1 (0: stands still, as the game's pause)
    double dim = 0.5;      // how dark the picture gets at t = 1 (the game's: 0.5)
    bool hud = true;       // fade the HUD out with t (the game's pause does)
    int mod = -1;
};
ModPause s_pause;
constexpr double kPauseSeconds = 0.25, kPauseDim = 0.5;  // the game's (PauseUpdate's 4.0 / s, [r13-0x6EA8])

// game.set_fade(amount, seconds): a mod's fade of the picture to black (0 none .. 1 black), on real time,
// drawn with the pause dim's ScreenDim (HUD included; mod windows stay bright on top). The Hangar fades
// through black while its camera glides between Hoth and space. Cleared at the mission's end and on reload.
struct ScreenFade {
    double from = 0, to = 0, start = 0, seconds = 0;
};
ScreenFade s_fade;
bool s_fadeTail = false;  // the mission ended with a fade on: kept while a custom level's host fades out (leavingHost)
// game.set_hud(false): the game's own HUD (radar, map, targeting, the wingman menu) and the mod HUD panels hidden
bool s_hudHidden = false;
double fadeNow() { return double(SDL_GetTicks()) / 1000.0; }
double fadeAmount() {
    if (s_fade.seconds <= 0) return s_fade.to;
    const double k = std::clamp((fadeNow() - s_fade.start) / s_fade.seconds, 0.0, 1.0);
    return s_fade.from + (s_fade.to - s_fade.from) * k;
}
void fadeTo(double to, double seconds) {
    s_fadeTail = false;
    s_fade.from = fadeAmount();
    s_fade.to = to, s_fade.start = fadeNow(), s_fade.seconds = seconds;
}

// the game's own pause is pausing, paused or unpausing: it does the fade and dim itself then
bool gamePauseBusy() {
    return rd8(gaddr::kPauseState + 0) || rd8(gaddr::kPauseState + 1) || rd8(gaddr::kPauseState + 4);
}
// the game's speed factor from the mod pause (1 running)
double pauseScale() {
    if (s_pause.run || s_pause.t <= 0) return 1.0;
    return 1.0 - s_pause.t * (1.0 - s_pause.speed);
}
void pauseAdvance(double dt) {
    if (s_pause.delay > 0) {
        s_pause.delay -= dt;
        if (s_pause.delay > 0) return;
        dt = -s_pause.delay, s_pause.delay = 0;
    }
    const double step = s_pause.seconds > 0 ? dt / s_pause.seconds : 1.0;
    s_pause.t = std::clamp(s_pause.t + (s_pause.on ? step : -step), 0.0, 1.0);
}
void pauseRelease(const char* why, bool now) {
    if (!s_pause.on && s_pause.t <= 0) return;
    s_pause.on = false, s_pause.delay = 0, s_pause.mod = -1;
    if (now) s_pause.t = 0;
    logf("lua", "mod pause out (%s)", why);
}
constexpr gaddr::GameAddr kGameState = gaddr::kGameState, kLevel = gaddr::kMission;

void closeWindow(const char* why) {
    if (s_window.id.empty()) return;
    logf("lua", "window \"%s\" closed (%s)", s_window.id.c_str(), why);
    s_window = LuaWindow{};
    std::lock_guard lk(s_mu);
    s_view = modui::WindowView{};
    s_actions.clear();
    s_windowOpen = false;
    s_windowMouseOnly = false;
}

// Mod GUIs follow the HUD (hud_panels.h) and close with it: the HUD went for a movie cutscene, or the player's craft
// dying, dead, out of bounds or respawning; not for the game's own pause menu. (To DO 12-15 A: the cheats panel's
// slow motion ran on through cutscenes and the death camera, as the window only stopped drawing.)
bool hudGone(bool cutsceneOk = false) { return !gamePauseBusy() && !hudui::windowShown(cutsceneOk); }

void setHold(bool on, int mod, const char* why, double ease = 0) {
    if (on == s_hold.load()) {
        if (on) s_holdMod = mod;
        return;
    }
    s_holdEase.set(on ? 0.0 : 1.0, ease);
    s_hold = on;
    s_holdMod = on ? mod : -1;
    if (!on) hotkeys::muteHeldPad();  // (the A / B that closed the panel is not also the game's)
    logf("lua", "game %s (%s)", on ? "held" : "let go", why);
}

template <class... A>
void emit(const char* name, A&&... args) {
    for (size_t i = 0; i < s_events.size(); i++)  // (by index: a handler may add handlers)
        if (s_events[i].name == name) {
            const lua::Callback cb = s_events[i].fn;
            lua::call(cb, args...);
        }
}

std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}

// "Tab", "back + dpdown": SDL names joined with " + "; a list {"back", "dpdown"} is joined too
std::string comboText(const sol::object& v, const char* what) {
    if (!v.valid() || v.get_type() == sol::type::lua_nil) return "";
    if (v.is<std::string>()) return v.as<std::string>();
    if (v.get_type() == sol::type::table) {
        std::string out;
        for (const auto& [k, x] : v.as<sol::table>()) {
            if (!x.is<std::string>()) throw sol::error(std::string("input.bind: ") + what + " names are strings");
            out += (out.empty() ? "" : " + ") + x.as<std::string>();
        }
        return out;
    }
    throw sol::error(std::string("input.bind: ") + what + " is a string such as \"Tab\" or \"back + dpdown\"");
}

lua::Callback callbackOf(const sol::object& v, const std::string& what, bool required) {
    if (!v.valid() || v.get_type() == sol::type::lua_nil) {
        if (required) throw sol::error(what + ": a function is required");
        return {};
    }
    if (v.get_type() != sol::type::function) throw sol::error(what + ": not a function");
    return lua::makeCallback(v.as<sol::protected_function>());
}

std::string optString(const sol::table& t, const char* key, const std::string& def = "", const char* what = "ui.window") {
    const sol::object v = sol::object(t[key]);
    if (!v.valid() || v.get_type() == sol::type::lua_nil) return def;
    if (v.is<std::string>()) return v.as<std::string>();
    throw sol::error(std::string(what) + ": " + key + " is text");
}
bool optBool(const sol::table& t, const char* key, bool def = false, const char* what = "ui.window") {
    const sol::object v = sol::object(t[key]);
    if (!v.valid() || v.get_type() == sol::type::lua_nil) return def;
    if (v.get_type() == sol::type::boolean) return v.as<bool>();
    throw sol::error(std::string(what) + ": " + key + " is true or false");
}

// ui.window item image: "sky:<name>" (that sky's picture, sky.list() preview), "skypic:<pick>" (a sky object picture,
// sky.get_pictures()), "model:<name>" (a custom model's Thumbnail, model_settings.h) or a .png inside the mod's own folder
// (a relative path such as "assets/pictures/base.png"). Nothing outside those can be shown. "" = no picture (a sky
// without a preview, a file that isn't there: the picture space stays empty).
std::string resolveImage(const std::string& spec, int mod) {
    namespace fs = std::filesystem;
    if (spec.empty()) return "";
    if (spec.rfind("sky:", 0) == 0) {
        const std::string name = spec.substr(4);
        for (const skybox::Entry& e : skybox::entries())
            if (e.id == name) return e.preview;
        return gamesky::preview(name);  // (a game sky's picture, leveleditor\skyboxes)
    }
    if (spec.rfind("level:", 0) == 0) return level::thumbnailPath(spec.substr(6));  // (a level's thumbnail.png)
    if (spec.rfind("skypic:", 0) == 0) return skyobj::picturePath(spec.substr(7));  // (a sky object picture, sky.get_pictures)
    if (spec.rfind("model:", 0) == 0) return msettings::thumbnailPath(spec.substr(6));  // (a custom model's Thumbnail)
    const fs::path rel(std::u8string(spec.begin(), spec.end()));
    std::string ext = rel.extension().string();
    for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    bool up = false;
    for (const fs::path& part : rel) up |= part == "..";
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory() || up || ext != ".png")
        throw sol::error("ui.window: image is \"sky:<name>\" or a .png path inside your mod's folder (\"" + spec + "\")");
    if (std::string_view(lua::modName(mod)).find('/') != std::string_view::npos) return "";  // (a menus\ file)
    const fs::path dir = lua::modDir(mod);
    if (dir.empty()) return "";
    const fs::path full = dir / rel;
    const std::u8string u = full.u8string();
    return std::string(u.begin(), u.end());
}

// "#rrggbb" or 0xRRGGBB -> an ImGui colour (ABGR, opaque); what names the field in the error
uint32_t colourOf(const sol::object& c, const std::string& what) {
    unsigned rgb = 0;
    if (c.get_type() == sol::type::number) rgb = unsigned(c.as<double>());
    else if (c.get_type() == sol::type::string) {
        const std::string s = c.as<std::string>();
        if (s.size() != 7 || s[0] != '#' || std::sscanf(s.c_str() + 1, "%6x", &rgb) != 1) throw sol::error(what + " is \"#rrggbb\"");
    } else throw sol::error(what + " is \"#rrggbb\"");
    return 0xFF000000u | ((rgb & 0xFFu) << 16) | (rgb & 0xFF00u) | ((rgb >> 16) & 0xFFu);
}

// draggable = true / false (nil: the F1 setting "Drag mod GUIs by the title"): 1 / -1 / 0 as WindowView::drag
int optDrag(const sol::table& def, const char* what) {
    const sol::object o = sol::object(def["draggable"]);
    if (!o.valid() || o.get_type() == sol::type::lua_nil) return 0;
    if (o.get_type() != sol::type::boolean) throw sol::error(std::string(what) + ": draggable is true or false (nil: the F1 setting)");
    return o.as<bool>() ? 1 : -1;
}

void openWindow(const std::string& id, const sol::table& def) {
    if (id.empty()) throw sol::error("ui.window: a window needs a name");
    modui::WindowView v;
    v.id = id;
    v.title = optString(def, "title");
    v.status = optString(def, "status");
    v.style = optString(def, "style", "preflight");
    v.anchor = optString(def, "anchor", "bottom_left");
    v.corners = optString(def, "corners", "preflight");
    v.busy = optBool(def, "busy");
    v.titleTop = optBool(def, "title_top");
    v.detail = optBool(def, "detail");  // (2026-12-20: the info panel as the screen's middle, the buttons under it)
    v.leave = optBool(def, "leave");    // (2026-12-20: slides off to the left)
    // hint: true (default) / false, or { select = "START", back = "BACK" }: the line along the bottom names what A / B
    // do, for the controller or the mouse, whichever is in use (a player window needs no hard-coded "A START B BACK")
    if (const sol::object o = sol::object(def["hint"]); o.valid() && o.get_type() == sol::type::table) {
        const sol::table h = o.as<sol::table>();
        v.hint = true;
        v.hintSelect = optString(h, "select", "", "ui.window hint");
        v.hintBack = optString(h, "back", "", "ui.window hint");
    } else {
        v.hint = optBool(def, "hint", true);
    }
    v.drag = optDrag(def, "ui.window");
    v.key = std::string(lua::modName(lua::currentMod())) + "/" + id;
    if (const sol::object o = sol::object(def["size"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::number) throw sol::error("ui.window: size is a number (1 normal)");
        v.size = std::clamp(o.as<float>(), 0.5f, 3.f);
    }
    if (const std::string d = optString(def, "density", "normal"); d == "compact") v.compact = true;
    else if (d != "normal") throw sol::error("ui.window: density \"" + d + "\" (normal, compact)");
    if (const sol::object o = sol::object(def["min_rows"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (!o.is<int>()) throw sol::error("ui.window: min_rows is a number");
        v.minRows = std::clamp(o.as<int>(), 0, 20);
    }
    if (v.style != "preflight" && v.style != "hologram" && v.style != "elite" && v.style != "dark")
        throw sol::error("ui.window: style is \"preflight\", \"hologram\", \"elite\" or \"dark\"");
    // widths = {2, 1, 1}: a table's column shares; width = px: the rows' width (2026-12-18)
    if (const sol::object o = sol::object(def["widths"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::table) throw sol::error("ui.window: widths is a list of numbers");
        const sol::table wt = o.as<sol::table>();
        for (size_t k = 1; k <= wt.size() && k <= 16; k++) {
            const sol::object x = sol::object(wt[k]);
            if (x.get_type() != sol::type::number) throw sol::error("ui.window: widths is a list of numbers");
            v.widths.push_back(std::clamp(x.as<float>(), 0.f, 100.f));
        }
    }
    if (const sol::object o = sol::object(def["width"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::number) throw sol::error("ui.window: width is a number (px at 1080p)");
        v.width = std::clamp(o.as<float>(), 0.f, 1800.f);
    }
    static const char* const kAnchors[] = {"bottom_left", "bottom_right", "top_left", "top_right", "center", "left", "right", "top"};
    if (std::find_if(std::begin(kAnchors), std::end(kAnchors), [&](const char* a) { return v.anchor == a; }) == std::end(kAnchors))
        throw sol::error("ui.window: anchor \"" + v.anchor + "\" (bottom_left, bottom_right, top_left, top_right, center, left, right, top)");
    if (v.corners != "preflight" && v.corners != "mirror") throw sol::error("ui.window: corners is \"preflight\" or \"mirror\"");
    {
        const std::string input = optString(def, "input", "all");
        if (input != "all" && input != "mouse") throw sol::error("ui.window: input is \"all\" or \"mouse\"");
        v.mouseOnly = input == "mouse";
    }
    v.cutscene = def.get_or("cutscene", false);
    if (const sol::object c = sol::object(def["columns"]); c.valid() && c.get_type() != sol::type::lua_nil) {
        if (!c.is<int>()) throw sol::error("ui.window: columns is a number");
        v.columns = std::clamp(c.as<int>(), 1, 6);
    }
    LuaWindow w;
    w.id = id;
    w.mod = lua::currentMod();
    const sol::object items = sol::object(def["items"]);
    if (items.get_type() != sol::type::table) throw sol::error("ui.window: items is a list of {text = ..}");
    // the items of a list (the window's own, then its list box's: their numbers go on, as on_select / on_change get them)
    auto addItems = [&](const sol::table& list) {
        for (size_t i = 1; i <= list.size(); i++) {
            const sol::object o = sol::object(list[i]);
            if (o.get_type() != sol::type::table) throw sol::error("ui.window: item " + std::to_string(i) + " is not a table");
            const sol::table t = o.as<sol::table>();
            modui::Item it;
            it.text = optString(t, "text");
            it.current = optBool(t, "current");
            it.disabled = optBool(t, "disabled");
            it.cancel = optBool(t, "cancel");
            it.info = optString(t, "info");
            it.image = resolveImage(optString(t, "image"), lua::currentMod());
            // a table row (2026-12-18): cells = { "text", { text, color = "#rrggbb", badge = true / "outline", align =
            // "center" }, ... } in the window's widths; header = true: the column names (not a button); tab = true: a
            // tab in the title strip (tabs come first)
            if (const sol::object co = sol::object(t["cells"]); co.valid() && co.get_type() != sol::type::lua_nil) {
                const std::string at = "ui.window: item " + std::to_string(i) + "'s cells";
                if (co.get_type() != sol::type::table) throw sol::error(at + " is a list");
                const sol::table ct = co.as<sol::table>();
                for (size_t k = 1; k <= ct.size() && k <= 16; k++) {
                    const sol::object x = sol::object(ct[k]);
                    modui::Cell cell;
                    if (x.is<std::string>()) cell.text = x.as<std::string>();
                    else if (x.get_type() == sol::type::table) {
                        const sol::table xt = x.as<sol::table>();
                        cell.text = optString(xt, "text", "", "ui.window cell");
                        if (const sol::object c = sol::object(xt["color"]); c.valid() && c.get_type() != sol::type::lua_nil)
                            cell.color = colourOf(c, at + " color");
                        if (const sol::object b = sol::object(xt["badge"]); b.valid() && b.get_type() != sol::type::lua_nil) {
                            if (b.get_type() == sol::type::boolean) cell.badge = b.as<bool>() ? 1 : 0;
                            else if (b.is<std::string>() && b.as<std::string>() == "outline") cell.badge = 2;
                            else throw sol::error(at + " badge is true or \"outline\"");
                        }
                        const std::string al = optString(xt, "align", "left", "ui.window cell");
                        if (al != "left" && al != "center") throw sol::error(at + " align is \"left\" or \"center\"");
                        cell.centre = al == "center";
                    } else throw sol::error(at + ": a cell is text or {text = ..}");
                    it.cells.push_back(std::move(cell));
                }
                if (it.text.empty() && !it.cells.empty()) it.text = it.cells[0].text;  // (its name: tips, logs)
            }
            it.header = optBool(t, "header");
            if (it.header) it.disabled = true;  // (only text, as a heading)
            it.tab = optBool(t, "tab");
            if (it.tab && !v.items.empty() && !v.items.back().tab && v.listFrom < 0)
                throw sol::error("ui.window: item " + std::to_string(i) + ": tabs come first");
            if (it.tab && v.listFrom >= 0) throw sol::error("ui.window: a list's items can't be tabs");
            if (it.text.empty()) throw sol::error("ui.window: item " + std::to_string(i) + " has no text");
            // a text field: field = its text now, max = longest (default 48 letters), lines = true: Enter starts a new line
            if (const sol::object f = sol::object(t["field"]); f.valid() && f.get_type() != sol::type::lua_nil) {
                if (f.get_type() != sol::type::string) throw sol::error("ui.window: item " + std::to_string(i) + "'s field is a string");
                it.field = true;
                it.value = f.as<std::string>();
                if (const sol::object m = sol::object(t["max"]); m.valid() && m.get_type() != sol::type::lua_nil) {
                    if (!m.is<int>()) throw sol::error("ui.window: item " + std::to_string(i) + "'s max is a number");
                    it.maxLen = std::clamp(m.as<int>(), 1, 1000);
                }
                if (int(it.value.size()) > it.maxLen) it.value.resize(size_t(it.maxLen));
                it.placeholder = optString(t, "placeholder");
                it.colour = optBool(t, "colour");  // (a colour swatch + picker; 2026-12-19)
            }
            // a slider row (2026-12-05, the editor design: "sliders only"): slider = {min, max, step, value, unit}
            if (const sol::object sl = sol::object(t["slider"]); sl.valid() && sl.get_type() != sol::type::lua_nil) {
                const std::string at = "ui.window: item " + std::to_string(i) + "'s slider";
                if (sl.get_type() != sol::type::table) throw sol::error(at + " is a table {min, max, step, value}");
                const sol::table st = sl.as<sol::table>();
                auto num = [&](const char* k, float def) {
                    const sol::object o = sol::object(st[k]);
                    if (!o.valid() || o.get_type() == sol::type::lua_nil) return def;
                    if (o.get_type() != sol::type::number) throw sol::error(at + " " + k + " is a number");
                    return o.as<float>();
                };
                it.slider = true;
                it.smin = num("min", 0.f), it.smax = num("max", 100.f), it.sstep = num("step", 1.f);
                if (!(it.smax > it.smin)) throw sol::error(at + ": max must be more than min");
                if (!(it.sstep > 0.f)) it.sstep = 0.f;  // (0: no snapping)
                it.svalue = std::clamp(num("value", it.smin), it.smin, it.smax);
                it.unit = optString(st, "unit");
                if (it.field) throw sol::error(at + ": an item is a field or a slider, not both");
            }
            it.heading = optBool(t, "heading");
            if (it.heading) it.disabled = true;  // (a heading is only text: never chosen, the pad skips over it)
            // check = true / false: a checkbox row (2026-12-19); absent = not a checkbox
            if (const sol::object ck = sol::object(t["check"]); ck.valid() && ck.get_type() != sol::type::lua_nil) {
                if (ck.get_type() != sol::type::boolean) throw sol::error("ui.window: item " + std::to_string(i) + "'s check is true or false");
                if (it.field || it.slider || it.heading || !it.cells.empty())
                    throw sol::error("ui.window: item " + std::to_string(i) + ": a checkbox is a plain row (no field, slider, heading or cells)");
                it.check = ck.as<bool>() ? 2 : 1;
            }
            const std::string at = "ui.window item " + std::to_string(i);
            // drop = true + on_drop: the row can be dragged out of the window onto the world (2026-12-05)
            it.drop = optBool(t, "drop") && !it.field && !it.slider && !it.heading;
            // text_color = "#rrggbb" (or 0xRRGGBB): the text's colour while the button isn't lit or disabled
            if (const sol::object c = sol::object(t["text_color"]); c.valid() && c.get_type() != sol::type::lua_nil)
                it.textColor = colourOf(c, "ui.window: item " + std::to_string(i) + "'s text_color");
            // icon = "destroy" ... (+ icon_color, icon_caption): an objective card picture on the row (2026-12-19)
            it.icon = optString(t, "icon");
            if (it.icon.size() > 16) it.icon.resize(16);
            if (const sol::object c = sol::object(t["icon_color"]); c.valid() && c.get_type() != sol::type::lua_nil)
                it.iconColor = colourOf(c, "ui.window: item " + std::to_string(i) + "'s icon_color");
            it.iconCaption = optString(t, "icon_caption");
            if (it.iconCaption.size() > 12) it.iconCaption.resize(12);
            // info_button = "TEXT" + on_info_button: a button at the foot of the info panel while it shows this item
            it.infoButton = optString(t, "info_button");
            // on_right = function(i): a right click on the row calls it (not the window's cancel); 2026-12-20
            lua::Callback onRight = callbackOf(sol::object(t["on_right"]), at + " on_right", false);
            it.right = bool(onRight) && !it.heading && !it.field && !it.slider;
            w.items.push_back({callbackOf(sol::object(t["on_select"]), at + " on_select", false),
                               callbackOf(sol::object(t["on_change"]), at + " on_change", false),
                               callbackOf(sol::object(t["on_drop"]), at + " on_drop", false),
                               callbackOf(sol::object(t["on_info_button"]), at + " on_info_button", false), onRight});
            v.items.push_back(std::move(it));
        }
    };
    addItems(items.as<sol::table>());
    if (v.items.empty()) throw sol::error("ui.window: no items");
    if (std::all_of(v.items.begin(), v.items.end(), [](const modui::Item& it) { return it.tab; }))
        throw sol::error("ui.window: tabs need at least one other item under them");
    // list = {title = .., status = .., items = {..}}: a list in a box of its own right under the window (2026-12-05, the
    // level editor's FLOCK / PATHS lists); its items are numbered on from the window's own
    if (const sol::object lo = sol::object(def["list"]); lo.valid() && lo.get_type() != sol::type::lua_nil) {
        if (lo.get_type() != sol::type::table) throw sol::error("ui.window: list is a table {title, status, items}");
        const sol::table lt = lo.as<sol::table>();
        v.listFrom = int(v.items.size());
        v.listTitle = optString(lt, "title");
        v.listStatus = optString(lt, "status");
        // side = "right": beside the window instead of under it; width = px (at 1080p): its rows' width there (2026-12-22)
        const std::string side = optString(lt, "side", "under", "ui.window list");
        if (side != "under" && side != "right") throw sol::error("ui.window: list.side is \"under\" or \"right\"");
        v.listSide = side == "right";
        if (const sol::object o = sol::object(lt["width"]); o.valid() && o.get_type() != sol::type::lua_nil) {
            if (o.get_type() != sol::type::number) throw sol::error("ui.window: list.width is a number (px at 1080p)");
            v.listWidth = std::clamp(o.as<float>(), 120.f, 1200.f);
        }
        if (const sol::object li = sol::object(lt["items"]); li.valid() && li.get_type() != sol::type::lua_nil) {
            if (li.get_type() != sol::type::table) throw sol::error("ui.window: list.items is a list of {text = ..}");
            addItems(li.as<sol::table>());
        }
    }
    if (v.items.size() > 500) throw sol::error("ui.window: 500 items at most");  // (more than fit on screen scroll)
    w.onSelect = callbackOf(sol::object(def["on_select"]), "ui.window on_select", false);
    w.onCancel = callbackOf(sol::object(def["on_cancel"]), "ui.window on_cancel", false);
    const bool same = s_window.id == id;
    if (!s_window.id.empty() && !same) logf("lua", "window \"%s\" replaced by \"%s\"", s_window.id.c_str(), id.c_str());
    std::lock_guard lk(s_mu);
    v.serial = w.serial = ++s_serial;
    if (!same) {
        // the first item that can be chosen and is not the current one, else the first
        s_selected = 0;
        for (size_t i = 0; i < v.items.size(); i++)
            if (!v.items[i].disabled && !v.items[i].current && !v.items[i].cancel && !v.items[i].tab) {
                s_selected = int(i);
                break;
            }
        s_actions.clear();
        logf("lua", "window \"%s\" open (%s, %zu items)", id.c_str(), lua::modName(w.mod), v.items.size());
    } else {
        s_selected = std::clamp(s_selected, 0, int(v.items.size()) - 1);
    }
    s_windowMouseOnly = v.mouseOnly;
    s_view = std::move(v);
    s_window = std::move(w);
    s_windowOpen = true;
}

// The window's choices from the render thread, in this game frame.
void runActions() {
    std::vector<Action> acts;
    {
        std::lock_guard lk(s_mu);
        acts.swap(s_actions);
    }
    for (const Action& a : acts) {
        if (s_window.id.empty() || a.serial != s_window.serial) continue;  // (an older window's)
        if (lua::modFailed(s_window.mod)) {
            closeWindow("its mod failed");
            break;
        }
        const std::string id = s_window.id;
        if (a.cancel) {
            // (a copy: the callback usually closes the window, which frees s_window.onCancel while it
            // runs; calling it by reference crashed the game on CANCEL, 2026-11-30)
            const lua::Callback cancel = s_window.onCancel;
            if (cancel) lua::call(cancel);
            else closeWindow("cancelled");
        } else if (a.edit) {
            if (a.index >= 0 && size_t(a.index) < s_window.items.size())
                if (const lua::Callback change = s_window.items[size_t(a.index)].onChange) lua::call(change, a.text, a.index + 1);
        } else if (a.slide) {
            if (a.index >= 0 && size_t(a.index) < s_window.items.size())
                if (const lua::Callback change = s_window.items[size_t(a.index)].onChange) lua::call(change, a.num, a.index + 1);
        } else if (a.drop) {
            if (a.index >= 0 && size_t(a.index) < s_window.items.size())
                if (const lua::Callback dropped = s_window.items[size_t(a.index)].onDrop) lua::call(dropped, a.index + 1);
        } else if (a.infoBtn) {
            if (a.index >= 0 && size_t(a.index) < s_window.items.size())
                if (const lua::Callback pressed = s_window.items[size_t(a.index)].onInfoButton) lua::call(pressed, a.index + 1);
        } else if (a.right) {
            if (a.index >= 0 && size_t(a.index) < s_window.items.size())
                if (const lua::Callback r = s_window.items[size_t(a.index)].onRight) lua::call(r, a.index + 1);
        } else if (a.index >= 0 && size_t(a.index) < s_window.items.size()) {
            const lua::Callback item = s_window.items[size_t(a.index)].onSelect;
            const lua::Callback any = s_window.onSelect;
            if (item) lua::call(item, a.index + 1);
            else if (any) lua::call(any, a.index + 1);
        }
        if (s_window.id != id) break;  // (closed or replaced by the callback)
    }
}

// ---- toolbars (ui.toolbar) ----
// closes one toolbar (id), or every toolbar of a mod (id empty, mod >= 0), or all (id empty, mod < 0)
void closeToolbars(const std::string& id, int mod, const char* why) {
    std::lock_guard lk(s_mu);
    for (size_t i = s_toolbars.size(); i-- > 0;) {
        const LuaToolbar& t = s_toolbars[i];
        if (!id.empty() ? t.id != id : (mod >= 0 && t.mod != mod)) continue;
        logf("lua", "toolbar \"%s\" closed (%s)", t.id.c_str(), why);
        const std::string tid = t.id;
        s_toolViews.erase(std::remove_if(s_toolViews.begin(), s_toolViews.end(), [&](const modui::ToolbarView& v) { return v.id == tid; }),
                          s_toolViews.end());
        s_toolbars.erase(s_toolbars.begin() + std::ptrdiff_t(i));
    }
    if (s_toolbars.empty()) s_toolRects.clear();
}

void openToolbar(const std::string& id, const sol::table& def) {
    constexpr const char* W = "ui.toolbar";
    if (id.empty()) throw sol::error("ui.toolbar: a toolbar needs a name");
    modui::ToolbarView v;
    v.id = id;
    v.anchor = optString(def, "anchor", "top", W);
    static const char* const kAnchors[] = {"top", "bottom", "top_left", "top_right", "bottom_left", "bottom_right"};
    if (std::find_if(std::begin(kAnchors), std::end(kAnchors), [&](const char* a) { return v.anchor == a; }) == std::end(kAnchors))
        throw sol::error("ui.toolbar: anchor \"" + v.anchor + "\" (top, bottom, top_left, top_right, bottom_left, bottom_right)");
    if (const sol::object o = sol::object(def["size"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::number) throw sol::error("ui.toolbar: size is a number (1 normal)");
        v.size = std::clamp(o.as<float>(), 0.5f, 3.f);
    }
    if (const std::string d = optString(def, "density", "normal", W); d == "compact") v.compact = true;
    else if (d != "normal") throw sol::error("ui.toolbar: density \"" + d + "\" (normal, compact)");
    if (const sol::object o = sol::object(def["hint_delay"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::number) throw sol::error("ui.toolbar: hint_delay is seconds (a number)");
        v.hintDelay = std::clamp(o.as<float>(), 0.f, 5.f);
    }
    v.cutscene = optBool(def, "cutscene", false, W);
    v.drag = optDrag(def, W);
    v.key = std::string(lua::modName(lua::currentMod())) + "/" + id;
    v.vertical = optBool(def, "vertical", false, W);
    if (const std::string st = optString(def, "style", "preflight", W); st == "elite") v.elite = true;
    else if (st != "preflight") throw sol::error("ui.toolbar: style \"" + st + "\" (preflight, elite)");
    if (const sol::object o = sol::object(def["at"]); o.valid() && o.get_type() != sol::type::lua_nil) {
        if (o.get_type() != sol::type::table) throw sol::error("ui.toolbar: at is {x, y} (fractions of the screen, 0 to 1)");
        const sol::table at = o.as<sol::table>();
        const sol::object x = at["x"].valid() ? sol::object(at["x"]) : sol::object(at[1]);
        const sol::object y = at["y"].valid() ? sol::object(at["y"]) : sol::object(at[2]);
        if (x.get_type() != sol::type::number || y.get_type() != sol::type::number)
            throw sol::error("ui.toolbar: at is {x, y} (fractions of the screen, 0 to 1)");
        v.atX = std::clamp(x.as<float>(), 0.f, 1.f), v.atY = std::clamp(y.as<float>(), 0.f, 1.f);
    }
    LuaToolbar t;
    t.id = id;
    t.mod = lua::currentMod();
    const sol::object list = sol::object(def["buttons"]);
    if (list.get_type() != sol::type::table) throw sol::error("ui.toolbar: buttons is a list of {text = .., on_click = ..}");
    const sol::table bt = list.as<sol::table>();
    for (size_t i = 1; i <= bt.size(); i++) {
        const sol::object o = sol::object(bt[i]);
        if (o.get_type() != sol::type::table) throw sol::error("ui.toolbar: button " + std::to_string(i) + " is not a table");
        const sol::table b = o.as<sol::table>();
        modui::ToolButton tb;
        tb.text = optString(b, "text", "", W);
        if (tb.text.empty()) throw sol::error("ui.toolbar: button " + std::to_string(i) + " has no text");
        tb.hint = optString(b, "hint", "", W);
        tb.active = optBool(b, "active", false, W);
        tb.disabled = optBool(b, "disabled", false, W);
        tb.gapBefore = optBool(b, "gap", false, W);
        tb.label = optBool(b, "label", false, W);
        // check = true / false: a checkbox before the text (2026-12-19); absent = not a checkbox
        if (const sol::object ck = sol::object(b["check"]); ck.valid() && ck.get_type() != sol::type::lua_nil) {
            if (ck.get_type() != sol::type::boolean) throw sol::error("ui.toolbar: button " + std::to_string(i) + "'s check is true or false");
            tb.check = ck.as<bool>() ? 2 : 1;
        }
        t.hovers.push_back(callbackOf(sol::object(b["on_hover"]), "ui.toolbar button " + std::to_string(i) + " on_hover", false));
        tb.hover = bool(t.hovers.back());
        v.buttons.push_back(std::move(tb));
        t.clicks.push_back(callbackOf(sol::object(b["on_click"]), "ui.toolbar button " + std::to_string(i) + " on_click", false));
    }
    if (v.buttons.empty()) throw sol::error("ui.toolbar: no buttons");
    if (v.buttons.size() > kMaxToolButtons) throw sol::error("ui.toolbar: 24 buttons at most");
    t.onClick = callbackOf(sol::object(def["on_click"]), "ui.toolbar on_click", false);
    std::lock_guard lk(s_mu);
    v.serial = t.serial = ++s_serial;
    auto it = std::find_if(s_toolbars.begin(), s_toolbars.end(), [&](const LuaToolbar& x) { return x.id == id; });
    if (it == s_toolbars.end()) {
        if (s_toolbars.size() >= kMaxToolbars) throw sol::error("ui.toolbar: 8 toolbars at most");
        logf("lua", "toolbar \"%s\" open (%s, %zu buttons)", id.c_str(), lua::modName(t.mod), v.buttons.size());
        s_toolbars.push_back(std::move(t));
        s_toolViews.push_back(std::move(v));
    } else {
        *it = std::move(t);
        for (modui::ToolbarView& x : s_toolViews)
            if (x.id == id) x = v;
    }
}

void closeTray(const char* why) {
    if (s_tray.id.empty()) return;
    logf("lua", "tray \"%s\" closed (%s)", s_tray.id.c_str(), why);
    s_tray = LuaTray{};
    std::lock_guard lk(s_mu);
    s_trayView = modui::TrayView{};
    s_trayActions.clear();
}
void openTray(const std::string& id, const sol::table& def) {
    constexpr const char* W = "ui.tray";
    constexpr size_t kMaxTabs = 8, kMaxButtons = 6, kMaxCards = 64, kMaxSideCards = 8;
    if (id.empty()) throw sol::error("ui.tray: a tray needs a name");
    modui::TrayView v;
    LuaTray t;
    v.id = t.id = id;
    t.mod = lua::currentMod();
    v.message = optString(def, "message", "", W);
    v.collapsed = optBool(def, "collapsed", false, W);
    v.collapseHint = optString(def, "collapse_hint", "", W);
    v.cutscene = optBool(def, "cutscene", false, W);
    t.onCollapse = callbackOf(sol::object(def["on_collapse"]), "ui.tray on_collapse", false);
    v.canCollapse = bool(t.onCollapse);
    // a list of tables, each handed to one(entry, "ui.tray <list> <n>")
    auto each = [&](const char* list, size_t most, auto&& one) {
        const sol::object o = sol::object(def[list]);
        if (!o.valid() || o.get_type() == sol::type::lua_nil) return;
        if (o.get_type() != sol::type::table) throw sol::error(std::string("ui.tray: ") + list + " is a list of tables");
        const sol::table l = o.as<sol::table>();
        if (l.size() > most) throw sol::error(std::string("ui.tray: ") + list + ": " + std::to_string(most) + " at most");
        for (size_t i = 1; i <= l.size(); i++) {
            const std::string what = std::string("ui.tray ") + list + " " + std::to_string(i);
            const sol::object e = sol::object(l[i]);
            if (e.get_type() != sol::type::table) throw sol::error(what + " is not a table");
            const sol::table b = e.as<sol::table>();
            if (optString(b, "text", "", W).empty()) throw sol::error(what + " has no text");
            one(b, what);
        }
    };
    auto button = [&](const sol::table& b, const std::string& what, std::vector<modui::TrayButton>& views, std::vector<lua::Callback>& fns) {
        views.push_back({optString(b, "text", "", W), optString(b, "hint", "", W), optBool(b, "active", false, W), optBool(b, "disabled", false, W)});
        fns.push_back(callbackOf(sol::object(b["on_click"]), what + " on_click", false));
    };
    each("tabs", kMaxTabs, [&](const sol::table& b, const std::string& what) { button(b, what, v.tabs, t.tabs); });
    each("buttons", kMaxButtons, [&](const sol::table& b, const std::string& what) { button(b, what, v.buttons, t.buttons); });
    auto card = [&](const sol::table& b, const std::string& what) {
        modui::TrayCard c;
        c.text = optString(b, "text", "", W), c.hint = optString(b, "hint", "", W);
        c.icon = optString(b, "icon", "", W), c.caption = optString(b, "caption", "", W);
        c.image = resolveImage(optString(b, "image", "", W), t.mod);
        if (const sol::object col = sol::object(b["color"]); col.valid() && col.get_type() != sol::type::lua_nil) c.color = colourOf(col, what + ": color");
        c.active = optBool(b, "active", false, W), c.disabled = optBool(b, "disabled", false, W), c.gapBefore = optBool(b, "gap", false, W);
        t.clicks.push_back(callbackOf(sol::object(b["on_click"]), what + " on_click", false));
        t.drops.push_back(callbackOf(sol::object(b["on_drop"]), what + " on_drop", false));
        c.drop = bool(t.drops.back());
        v.cards.push_back(std::move(c));
    };
    each("cards", kMaxCards, card);
    v.sideTitle = optString(def, "side_title", "", W);
    const size_t before = v.cards.size();
    each("side_cards", kMaxSideCards, card);
    v.sideCards = v.cards.size() - before;
    if (s_tray.id != id) logf("lua", "tray \"%s\" open (%s, %zu cards)", id.c_str(), lua::modName(t.mod), v.cards.size());
    std::lock_guard lk(s_mu);
    v.serial = t.serial = ++s_serial;
    s_tray = std::move(t);
    s_trayView = std::move(v);
}
// the tray's clicks and drops from the render thread, in this game frame
void runTrayActions() {
    std::vector<TrayAction> acts;
    {
        std::lock_guard lk(s_mu);
        acts.swap(s_trayActions);
    }
    for (const TrayAction& a : acts) {
        if (s_tray.id.empty() || a.serial != s_tray.serial) continue;  // (closed or changed since)
        if (a.op == modui::TrayOp::Collapse) {
            const lua::Callback fn = s_tray.onCollapse;  // (copies: the callback usually rebuilds the tray)
            if (fn) lua::call(fn);
            continue;
        }
        const std::vector<lua::Callback>& fns = a.op == modui::TrayOp::Tab      ? s_tray.tabs
                                                : a.op == modui::TrayOp::Button ? s_tray.buttons
                                                : a.op == modui::TrayOp::Drop   ? s_tray.drops
                                                                                : s_tray.clicks;
        if (a.index < 0 || size_t(a.index) >= fns.size()) continue;
        const lua::Callback fn = fns[size_t(a.index)];
        if (fn) lua::call(fn, a.index + 1);
    }
}

// the toolbars' clicks from the render thread, in this game frame
void runToolActions() {
    std::vector<ToolAction> acts;
    {
        std::lock_guard lk(s_mu);
        acts.swap(s_toolActions);
    }
    for (const ToolAction& a : acts) {
        const auto it = std::find_if(s_toolbars.begin(), s_toolbars.end(), [&](const LuaToolbar& t) { return t.id == a.id; });
        if (it == s_toolbars.end() || it->serial != a.serial) continue;  // (closed or changed since)
        if (lua::modFailed(it->mod)) {
            closeToolbars(a.id, -1, "its mod failed");
            continue;
        }
        if (a.index < 0 || size_t(a.index) >= it->clicks.size()) continue;
        if (a.hover) {  // (on_hover: the pointer rested on it)
            const lua::Callback h = size_t(a.index) < it->hovers.size() ? it->hovers[size_t(a.index)] : lua::Callback{};
            if (h) lua::call(h, a.index + 1, double(a.rect[0]), double(a.rect[1]), double(a.rect[2]), double(a.rect[3]));
            continue;
        }
        // (copies: the callback usually rebuilds the toolbar, which replaces these)
        const lua::Callback one = it->clicks[size_t(a.index)], any = it->onClick;
        if (one) lua::call(one, a.index + 1);
        else if (any) lua::call(any, a.index + 1);
    }
}

void runBinds() {
    std::vector<std::string> fired;
    {
        std::lock_guard lk(s_mu);
        fired.swap(s_fired);
    }
    for (const std::string& name : fired)
        for (const LuaBind& b : s_luaBinds)
            if (b.name == name) {
                logf("lua", "binding \"%s\" (%s)", name.c_str(), lua::modName(b.fn.mod));
                const lua::Callback fn = b.fn;  // (a copy: the callback may bind more, moving s_luaBinds)
                lua::call(fn);
                break;
            }
}

// The swap results craft_swap.cpp reports, as events.
void runSwapEvents() {
    if (!s_sameTo.empty()) {  // (next frame, as a swap's: 2026-12-15, the Ship Swap panel showed LOADING after the event)
        const std::string from = std::move(s_sameFrom), to = std::move(s_sameTo);
        s_sameFrom.clear(), s_sameTo.clear();
        emit("craft_swapped", from, to);
    }
    {
        int serial = 0, craft = -1;
        const int n = craftswap::wingmenChanged(&serial, &craft);
        if (serial != s_lastWing) {
            s_lastWing = serial;
            // wingmen_swapped(craft, n): n wingmen now fly it; n = 0 none alive, -1 the level has none of it
            emit("wingmen_swapped", craft >= 0 ? sol::make_object(lua::state(), craftswap::luaName(craft)) : sol::make_object(lua::state(), sol::lua_nil), n);
        }
    }
    const craftswap::Result r = craftswap::lastResult();
    if (r.serial == s_lastResult) return;
    s_lastResult = r.serial;
    sol::state& L = lua::state();
    // (craft variants: the variant's id for its base craft, craft_variant.h)
    auto name = [&](int i) -> sol::object {
        return i >= 0 ? sol::make_object(L, variants::nameFor(i, true)) : sol::make_object(L, sol::lua_nil);
    };
    const std::string from = std::move(s_swapFrom);
    s_swapFrom.clear();
    const sol::object old = from.empty() ? name(r.from) : sol::make_object(L, from);
    if (r.ok) emit("craft_swapped", old, name(r.to));
    else {
        emit("swap_failed", name(r.to), r.why);
        variants::arm(-1);
    }
}

// modui's input layer: the keyboard and mouse are the window's while it shows (a frame drawn in the
// last 250 ms); a mouse-only window (input = "mouse") takes just the mouse. Controllers are held back from the game by input.cpp (capturesInput).
bool windowShown() { return s_windowOpen.load() && SDL_GetTicks() - s_windowShownMs.load() < 250; }
// where the window is drawn (fractions of the display; gfx/menu.cpp) and the pointer last seen (fractions of the window)
std::atomic<float> s_wr0{0}, s_wr1{0}, s_wr2{0}, s_wr3{0};
std::atomic<float> s_ptrX{-1}, s_ptrY{-1};
// a mouse-only window with the free camera on (or a hangar bay open: hangar_bay.h): the camera keeps the mouse unless
// the pointer is over the window (2026-12-01: free cam while the spawner is open)
bool worldCamActive() { return cam::active() || hangarbay::active(); }
bool worldCamBusy() { return (cam::active() && cam::pointerBusy()) || hangarbay::pointerBusy(); }
std::atomic<bool> s_dragging{false};  // a GUI is being dragged by its title (modui::setDragging)
std::atomic<int> s_carry{-1};          // the drop row being carried (modui::setCarry), -1 none
std::atomic<bool> s_carryOver{false};  // and the pointer is over the window
bool editorOwnsMouse() {  // (no side effects: also the capture query)
    if (!s_windowMouseOnly.load() || !worldCamActive() || s_dragging.load()) return false;
    if (worldCamBusy()) return true;  // (free cam, a drag, moving an object: all of it is the camera's)
    const float x = s_ptrX.load(), y = s_ptrY.load();
    const bool over = x >= s_wr0.load() && x <= s_wr2.load() && y >= s_wr1.load() && y <= s_wr3.load();
    return !over;
}
// the pointer, as fractions of the window (every mouse event: for the window and the toolbars)
void trackPointer(const aurora::input::InputEvent& e) {
    if (const auto* p = e.payload.get_if<aurora::input::InputEvent::PointerChanged>()) {
        if (SDL_Window* win = SDL_GetMouseFocus()) {
            int w = 0, h = 0;
            SDL_GetWindowSize(win, &w, &h);
            if (w > 0 && h > 0) s_ptrX = p->position.x / float(w), s_ptrY = p->position.y / float(h);
        }
    }
}
bool mouseForEditor() { return s_windowMouseOnly.load() && worldCamActive() && editorOwnsMouse(); }
// a toolbar or the tray drawn in the last 250 ms is under the pointer: its clicks and wheel are the GUI's. Not while the free camera
// has the pointer (free cam, a drag, moving an object).
bool overToolbar() {
    if (s_dragging.load()) return true;  // (a drag of a window or toolbar: the mouse is the GUI's until it is let go)
    if (worldCamBusy()) return false;
    if (modui::pointerOnTray()) return true;
    if (SDL_GetTicks() - s_toolShownMs.load() >= 250) return false;
    const float x = s_ptrX.load(), y = s_ptrY.load();
    std::lock_guard lk(s_mu);
    for (const auto& r : s_toolRects)
        if (x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]) return true;
    return false;
}
std::atomic<int> s_wheel{0};  // mouse wheel notches since Lua last asked (input.wheel), + = up
aurora::input::EventResult onInput(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    using Kind = aurora::input::InputSource::Kind;
    if (const auto* w = e.payload.get_if<aurora::input::InputEvent::Scroll>())  // (delta: positive down)
        s_wheel += w->delta.y < 0.f ? 1 : w->delta.y > 0.f ? -1 : 0;
    if (e.source.kind == Kind::Mouse) {
        trackPointer(e);
        // (a toolbar's click is not the free camera's or the game's; a button let go still passes, so a drag that
        //  ends over the toolbar ends for the camera too)
        const auto* p = e.payload.get_if<aurora::input::InputEvent::PointerChanged>();
        const bool up = p && p->phase == aurora::input::InputEvent::PointerChanged::Phase::Up;
        if (!up && overToolbar()) return EventResult::Consume;
    }
    if (!windowShown()) return EventResult::Pass;
    // (a mouse-only window leaves the keyboard to the game: 2026-11-30, the cheats panel)
    if (e.source.kind == Kind::Mouse && mouseForEditor()) return EventResult::Pass;
    if (e.source.kind == Kind::Mouse || (e.source.kind == Kind::Keyboard && !s_windowMouseOnly.load())) return EventResult::Consume;
    return EventResult::Pass;
}
bool capturesSource(const aurora::input::InputSource& src, void*) {
    using Kind = aurora::input::InputSource::Kind;
    // (the mouse is not captured while the free camera has it, or the camera's layer below never sees it:
    //  2026-12-01, the spawn window still locked the camera)
    if (src.kind == Kind::Mouse) return (windowShown() && !editorOwnsMouse()) || overToolbar();
    return windowShown() && src.kind == Kind::Keyboard && !s_windowMouseOnly.load();
}

// ui.pick: the list picker, the SOUND BROWSER (guest thread: ids + callbacks; s_mu: the view and the render thread's
// choices)
struct LuaPick {
    int mod = -1;
    int serial = 0;  // 0: none open
    std::vector<std::vector<sol::object>> ids;  // per tab: each row's id (empty: a game list, its rows' own ids)
    std::vector<modui::PickTab> tabs;
    lua::Callback onPick, onHear, onCancel;
} s_pick;
modui::PickView s_pickView;  // (s_mu) serial 0: none
struct PickAction {
    int serial, op, tab, index;
};
std::vector<PickAction> s_pickActions;  // (s_mu)
void closePick() {
    s_pick = LuaPick{};
    std::lock_guard lk(s_mu);
    s_pickView = modui::PickView{};
    s_pickActions.clear();
}
std::string pickKey(const sol::object& o) {  // (current = an item's id: numbers and text compared by value)
    if (o.get_type() == sol::type::number) {
        char b[32];
        std::snprintf(b, sizeof b, "n%.17g", o.as<double>());
        return b;
    }
    if (o.get_type() == sol::type::string) return "s" + o.as<std::string>();
    return {};
}
// a game list's row id as Lua sees it: a voice line's or sound's number, a song's music name
sol::object gameRowId(lua_State* L, const modui::PickTab& t, const scenegraph::Line& l) {
    if (t.kind == "music") return sol::make_object(L, l.text);
    return sol::make_object(L, l.id);
}
// one tab: a game list (kind voice / sound / music and no items) or the mod's items
void pickTab(const sol::table& def, const sol::object& cur, LuaPick& p, modui::PickView& v, sol::this_state ts) {  // (v.title set)
    constexpr const char* W = "ui.pick";
    modui::PickTab tab;
    tab.kind = optString(def, "kind", "", W);
    tab.name = optString(def, "name", "", W);
    const sol::object list = sol::object(def["items"]);
    std::vector<sol::object> ids;
    const std::string want = pickKey(cur);
    if (list.get_type() != sol::type::table) {
        std::shared_ptr<const std::vector<scenegraph::Line>> voices, sounds, songs;
        rt::cutscene::soundLists(voices, sounds, songs);
        if (tab.kind == "voice") tab.rows = voices, tab.numbers = 1;
        else if (tab.kind == "sound") tab.rows = sounds, tab.numbers = 2;
        else if (tab.kind == "music") tab.rows = songs;
        else throw sol::error("ui.pick: items is a list of {id = .., text = ..}, or kind is \"voice\", \"sound\" or \"music\"");
        if (tab.name.empty()) tab.name = tab.kind;
        if (tab.rows && !want.empty())
            for (size_t i = 0; i < tab.rows->size(); i++)
                if (pickKey(gameRowId(ts, tab, (*tab.rows)[i])) == want) tab.current = int(i);
    } else {
        auto rows = std::make_shared<std::vector<scenegraph::Line>>();
        const sol::table it = list.as<sol::table>();
        bool numbered = tab.kind == "voice" || tab.kind == "sound";
        for (size_t i = 1; i <= it.size(); i++) {
            const sol::object o = sol::object(it[i]);
            if (o.get_type() != sol::type::table) throw sol::error("ui.pick: item " + std::to_string(i) + " is not a table");
            const sol::table t = o.as<sol::table>();
            const sol::object id = sol::object(t["id"]);
            if (id.get_type() != sol::type::number && id.get_type() != sol::type::string)
                throw sol::error("ui.pick: item " + std::to_string(i) + " has no id (a number or text)");
            scenegraph::Line l;
            l.text = optString(t, "text", "", W), l.who = optString(t, "who", "", W), l.tag = optString(t, "tag", "", W);
            if (l.text.empty()) l.text = id.get_type() == sol::type::number ? std::to_string(id.as<long long>()) : id.as<std::string>();
            l.id = id.get_type() == sol::type::number ? int(id.as<double>()) : int(i);
            numbered = numbered && id.get_type() == sol::type::number;
            if (const sol::optional<double> secs = t["secs"]; secs) l.secs = *secs;
            if (!want.empty() && tab.current < 0 && pickKey(id) == want) tab.current = int(rows->size());
            ids.push_back(id);
            rows->push_back(std::move(l));
            if (rows->size() >= 20000) break;
        }
        if (numbered) tab.numbers = tab.kind == "sound" ? 2 : 1;
        tab.rows = std::move(rows);
        if (tab.name.empty()) tab.name = v.title;  // (FAVOURITES / RECENT go by the tab's name when it has no kind)
    }
    p.ids.push_back(std::move(ids));
    p.tabs.push_back(tab);
    v.tabs.push_back(std::move(tab));
}
void openPick(const sol::table& def, sol::this_state ts) {
    constexpr const char* W = "ui.pick";
    LuaPick p;
    modui::PickView v;
    v.title = optString(def, "title", "", W);
    if (v.title.empty()) throw sol::error("ui.pick: title is required");
    v.status = optString(def, "status", "", W);
    const sol::object cur = sol::object(def["current"]);
    if (const sol::object tabs = sol::object(def["tabs"]); tabs.get_type() == sol::type::table) {
        const sol::table tt = tabs.as<sol::table>();
        for (size_t i = 1; i <= tt.size(); i++) {
            const sol::object o = sol::object(tt[i]);
            if (o.get_type() != sol::type::table) throw sol::error("ui.pick: tab " + std::to_string(i) + " is not a table");
            const sol::table t = o.as<sol::table>();
            const sol::object tc = sol::object(t["current"]);
            pickTab(t, tc.valid() && tc.get_type() != sol::type::lua_nil ? tc : cur, p, v, ts);
        }
        if (v.tabs.empty()) throw sol::error("ui.pick: tabs is empty");
    } else {
        pickTab(def, cur, p, v, ts);
    }
    v.tab = std::clamp(int(def.get_or("tab", 1.0)) - 1, 0, int(v.tabs.size()) - 1);
    p.onPick = callbackOf(sol::object(def["on_pick"]), "ui.pick on_pick", true);
    p.onHear = callbackOf(sol::object(def["on_hear"]), "ui.pick on_hear", false);
    p.onCancel = callbackOf(sol::object(def["on_cancel"]), "ui.pick on_cancel", false);
    v.hear = bool(p.onHear) || std::any_of(v.tabs.begin(), v.tabs.end(), [](const modui::PickTab& t) { return !t.kind.empty(); });
    p.mod = lua::currentMod();
    std::lock_guard lk(s_mu);
    p.serial = v.serial = ++s_serial;
    s_pick = std::move(p);
    s_pickView = std::move(v);
    s_pickActions.clear();
}
// the picker's clicks from the render thread, in this game frame
void runPickActions() {
    lua_State* L = lua::state().lua_state();
    std::vector<PickAction> acts;
    {
        std::lock_guard lk(s_mu);
        acts.swap(s_pickActions);
    }
    for (const PickAction& a : acts) {
        if (!s_pick.serial || a.serial != s_pick.serial) continue;  // (closed or opened again since)
        if (lua::modFailed(s_pick.mod)) {
            closePick();
            return;
        }
        if (a.op == 2) {
            const lua::Callback cancel = s_pick.onCancel;
            closePick();
            if (cancel) lua::call(cancel);
            return;
        }
        if (a.op == 3) {  // (STOP: the voice line playing)
            lua::voice::stopNow();
            continue;
        }
        if (a.tab < 0 || size_t(a.tab) >= s_pick.tabs.size()) continue;
        const modui::PickTab& t = s_pick.tabs[size_t(a.tab)];
        if (!t.rows || a.index < 0 || size_t(a.index) >= t.rows->size()) continue;
        const scenegraph::Line& row = (*t.rows)[size_t(a.index)];
        const std::vector<sol::object>& ids = s_pick.ids[size_t(a.tab)];
        const sol::object id = ids.empty() ? gameRowId(L, t, row) : ids[size_t(a.index)];
        const std::string kind = t.kind;
        if (a.op == 0) {
            if (const lua::Callback hear = s_pick.onHear) {
                lua::call(hear, id, kind);
            } else if (kind == "voice") {  // (a game list with no on_hear: heard as the graph's TEST does)
                lua::voice::playNow(u32(row.id));
            } else if (kind == "sound") {
                lua::menu::queueSound(row.id, 100);
            } else if (kind == "music") {
                lua::menu::setSong(row.id, 0.5);
            }
            continue;
        }
        const lua::Callback pick = s_pick.onPick;  // (closed first: on_pick may open another picker)
        closePick();
        lua::call(pick, id, kind);
        return;
    }
}

// ui.snapshot's picture (level_thumb.cpp, owner "ui"): done(ok, why) once it is written (guest thread)
struct Snapshot {
    int mod = -1;
    lua::Callback done;
    bool on = false;
} s_snapshot;
void pollSnapshot() {
    if (!s_snapshot.on) return;
    thumb::Result res;
    if (!thumb::poll(res, "ui")) return;
    const Snapshot s = s_snapshot;
    s_snapshot = Snapshot{};
    if (s.done && !lua::modFailed(s.mod)) lua::call(s.done, res.ok, res.why);
}
}  // namespace

// ---- mod_ui.h ------------------------------------------------------------------------------------------
namespace modui {
void frame(Ctx& c) { lua::play::frame(c); }
bool holding() { return s_hold.load(); }
float holdStep() { return kHoldStep; }
double timeScale(double real) {
    if (craftswap::currentIndex() < 0 && !rt::playmode::inLevel()) {  // (missions only: out of one, everything back to normal)
        s_speedEase.now(1.0);
        s_holdEase.now(s_hold.load() ? 0.0 : 1.0);
        s_pause.t = 0, s_pause.on = false;
        s_scale = 1.0;
        return 1.0;
    }
    // (at most a 30th of a second a frame: a long frame, such as a craft's files loading, must not
    // use up the easing at once; 2026-11-30: the speed jumped back after a swap)
    const double dt = std::clamp(real, 0.0, 1.0 / 30.0);
    s_speedEase.t += dt, s_holdEase.t += dt;
    pauseAdvance(dt);
    // the mod pause's HUD fade, as PauseUpdate writes it (HudDraw multiplies its alpha by it this frame,
    // then sets it back to 1); the game's own pause writes it itself
    if (s_pause.t > 0 && s_pause.hud && !s_pause.run && !gamePauseBusy())
        wr32(gaddr::kHudFade, d2s(rsingle(1.0 - s_pause.t)));
    if ((s_hudHidden || cutscene::playing()) && !gamePauseBusy()) wr32(gaddr::kHudFade, d2s(rsingle(0.0)));  // game.set_hud(false), a custom cutscene
    // (a mod's game.set_speed counts only while the HUD shows: movie cutscenes and the death camera run at 1x even if a
    //  mod forgot to put it back; To DO 12-15 A. A custom cutscene hides the HUD but keeps game.set_speed: its clock slows.)
    const double k = (hudGone() && !cutscene::playing() ? 1.0 : s_speedEase.value()) * s_holdEase.value() * pauseScale();
    s_scale = k;
    return k;
}
bool windowOpen() { return s_windowOpen.load(); }
std::atomic<bool> s_driving{false};
void setDriving(bool on) { s_driving = on; }
bool guiTucked() { return s_driving.load() || cam::moving(); }
bool windowMouseOnly() { return s_windowOpen.load() && s_windowMouseOnly.load(); }
void setWindowRect(float x0, float y0, float x1, float y1) { s_wr0 = x0, s_wr1 = y0, s_wr2 = x1, s_wr3 = y1; }
bool view(WindowView& out) {
    if (!s_windowOpen.load()) return false;
    std::lock_guard lk(s_mu);
    if (s_view.id.empty()) return false;
    if (!hudui::windowShown(s_view.cutscene)) return false;  // (hidden: a cutscene, dying, ...; input goes back to the game too)
    if (guiTucked()) return false;  // (tucked away while the mouse steers: its input goes past it too, after 250 ms)
    out = s_view;
    s_windowShownMs = SDL_GetTicks();
    return true;
}
int selected() {
    std::lock_guard lk(s_mu);
    return s_selected;
}
void select(int index) {
    std::lock_guard lk(s_mu);
    if (index >= 0 && size_t(index) < s_view.items.size() && index != s_selected) {
        s_selected = index;
        if (s_sounds.size() < 8) s_sounds.push_back(kSfxMove);
    }
}
void choose(int index) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || s_view.busy || index < 0 || size_t(index) >= s_view.items.size()) return;
    const Item& it = s_view.items[size_t(index)];
    if (it.disabled) return;
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    s_actions.push_back({s_view.serial, it.cancel, index});
}
void fieldDone(int index, const std::string& text) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || index < 0 || size_t(index) >= s_view.items.size() || !s_view.items[size_t(index)].field) return;
    Item& it = s_view.items[size_t(index)];
    it.value = text;  // (shown at once; Lua's on_change may change the window again)
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    s_actions.push_back({s_view.serial, false, index, true, text});
}
void slide(int index, float value) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || index < 0 || size_t(index) >= s_view.items.size() || !s_view.items[size_t(index)].slider) return;
    Item& it = s_view.items[size_t(index)];
    if (it.disabled || s_view.busy) return;
    it.svalue = value;  // (shown at once; Lua's on_change may change the window again)
    // (a drag moves it many times a frame: one action per slider per frame, with its newest value)
    if (!s_actions.empty() && s_actions.back().slide && s_actions.back().index == index && s_actions.back().serial == s_view.serial) {
        s_actions.back().num = value;
        return;
    }
    Action a{s_view.serial, false, index};
    a.slide = true, a.num = value;
    s_actions.push_back(a);
}
void drop(int index) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || s_view.busy || index < 0 || size_t(index) >= s_view.items.size()) return;
    const Item& it = s_view.items[size_t(index)];
    if (!it.drop || it.disabled) return;
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    Action a{s_view.serial, false, index};
    a.drop = true;
    s_actions.push_back(a);
}
void infoButton(int index) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || s_view.busy || index < 0 || size_t(index) >= s_view.items.size()) return;
    if (s_view.items[size_t(index)].infoButton.empty()) return;
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    Action a{s_view.serial, false, index};
    a.infoBtn = true;
    s_actions.push_back(a);
}
void rightClick(int index) {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty() || s_view.busy || index < 0 || size_t(index) >= s_view.items.size()) return;
    const Item& it = s_view.items[size_t(index)];
    if (!it.right || it.disabled) return;
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    Action a{s_view.serial, false, index};
    a.right = true;
    s_actions.push_back(a);
}
std::atomic<bool> s_typing{false};
void setTyping(bool on) { s_typing = on; }
bool typing() { return s_typing.load() || ext::typing(); }  // (a tool holds the keys too: ext.h typing)
void cancel() {
    std::lock_guard lk(s_mu);
    if (s_view.id.empty()) return;
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
    s_actions.push_back({s_view.serial, true, -1});
}
std::vector<ToolbarView> toolbars() {
    std::vector<ToolbarView> out;
    if (guiTucked()) return out;  // (tucked away while the mouse steers)
    {
        std::lock_guard lk(s_mu);
        for (const ToolbarView& v : s_toolViews)
            if (hudui::windowShown(v.cutscene) && !ext::pauseCovered()) out.push_back(v);  // (none over a covered pause)
    }
    if (!out.empty()) s_toolShownMs = SDL_GetTicks();
    return out;
}
void toolbarClick(const std::string& id, int serial, int index, bool hover, const float* rect) {
    std::lock_guard lk(s_mu);
    if (s_toolActions.size() >= 16) return;
    ToolAction a{id, serial, index, hover};
    if (rect) std::copy(rect, rect + 4, a.rect);
    s_toolActions.push_back(std::move(a));
    if (!hover && s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
}
bool tray(TrayView& out) {
    if (guiTucked()) return false;  // (tucked away while the mouse steers)
    std::lock_guard lk(s_mu);
    if (s_trayView.id.empty() || !hudui::windowShown(s_trayView.cutscene) || ext::pauseCovered()) return false;
    out = s_trayView;
    s_trayShownMs = SDL_GetTicks();
    return true;
}
void trayAction(int serial, TrayOp op, int index) {
    std::lock_guard lk(s_mu);
    if (s_trayActions.size() >= 16) return;
    s_trayActions.push_back({serial, op, index});
    if (s_sounds.size() < 8) s_sounds.push_back(kSfxSelect);
}
void setTrayRect(int which, float x0, float y0, float x1, float y1) {
    auto& r = s_trayRect[size_t(which)];
    r[0] = x0, r[1] = y0, r[2] = x1, r[3] = y1;
}
void setTrayCarry(int index, bool overGui) { s_trayCarry = index, s_trayCarryOver = overGui; }
bool pointerOnTray() {
    if (SDL_GetTicks() - s_trayShownMs.load() >= 250) return false;
    const float x = s_ptrX.load(), y = s_ptrY.load();
    for (const auto& r : s_trayRect) {
        if (r[2] > r[0] && x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]) return true;
    }
    return false;
}
PointerOn pointerOnGui() {
    const float x = s_ptrX.load(), y = s_ptrY.load();
    if (x < 0.f) return {};
    if (s_windowOpen && x >= s_wr0.load() && x <= s_wr2.load() && y >= s_wr1.load() && y <= s_wr3.load()) return {true, true};
    if (pointerOnTray()) return {true, false};
    if (SDL_GetTicks() - s_toolShownMs.load() < 250) {
        std::lock_guard lk(s_mu);
        for (const auto& r : s_toolRects)
            if (x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]) return {true, false};
    }
    return {};
}
bool pickView(PickView& out) {
    if (guiTucked()) return false;  // (tucked away while the mouse steers)
    std::lock_guard lk(s_mu);
    if (!s_pickView.serial || !hudui::windowShown(false)) return false;
    out = s_pickView;
    return true;
}
void pickAction(int serial, int op, int tab, int index) {
    std::lock_guard lk(s_mu);
    if (s_pickActions.size() >= 16) return;
    s_pickActions.push_back({serial, op, tab, index});
}
void setToolbarRects(std::vector<std::array<float, 4>> rects) {
    std::lock_guard lk(s_mu);
    s_toolRects = std::move(rects);
}
// ---- dragged GUIs' spots (gui_positions.ini in the user folder: "<mod>/<id>=x y", fractions of the display) ----
std::map<std::string, std::pair<float, float>> s_guiPos;  // (s_mu)
bool s_guiPosLoaded = false;                              // (s_mu)
std::string guiPosFile() {
    const std::string dir = mods::userDir();
    return dir.empty() ? std::string() : dir + "gui_positions.ini";
}
void loadGuiPos() {  // (s_mu held)
    if (s_guiPosLoaded) return;
    s_guiPosLoaded = true;
    const std::string path = guiPosFile();
    if (path.empty()) return;
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char buf[512];
    while (fgets(buf, sizeof buf, f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        const size_t eq = line.rfind('=');
        if (eq == std::string::npos || eq == 0 || line[0] == '#') continue;
        float x = 0, y = 0;
        if (sscanf(line.c_str() + eq + 1, "%f %f", &x, &y) == 2 && std::isfinite(x) && std::isfinite(y))
            s_guiPos[line.substr(0, eq)] = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f)};
    }
    fclose(f);
}
void saveGuiPos() {  // (s_mu held)
    const std::string path = guiPosFile();
    if (path.empty()) return;
    FILE* f = fopen(path.c_str(), "w");
    if (!f) {
        logf("lua", "can't write %s", path.c_str());
        return;
    }
    fprintf(f, "# where mod windows and toolbars were dragged to (F1 Gameplay > Drag mod GUIs by the title): top-left corner, as fractions of the screen\n");
    for (const auto& [key, p] : s_guiPos) fprintf(f, "%s=%.4f %.4f\n", key.c_str(), p.first, p.second);
    fclose(f);
}
bool dragAllowed(int drag) { return drag > 0 || (drag == 0 && settings::get().guiDrag); }
bool position(const std::string& key, float& x, float& y) {
    std::lock_guard lk(s_mu);
    loadGuiPos();
    const auto it = s_guiPos.find(key);
    if (it == s_guiPos.end()) return false;
    x = it->second.first, y = it->second.second;
    return true;
}
void setPosition(const std::string& key, float x, float y, bool save) {
    std::lock_guard lk(s_mu);
    loadGuiPos();
    s_guiPos[key] = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f)};
    if (save) saveGuiPos();
}
void forgetPosition(const std::string& key) {
    std::lock_guard lk(s_mu);
    loadGuiPos();
    if (key.empty()) s_guiPos.clear();
    else if (!s_guiPos.erase(key)) return;
    saveGuiPos();
}
void setDragging(bool on) { s_dragging = on; }
void setCarry(int index, bool overWindow) { s_carry = index, s_carryOver = overWindow; }
bool dragging() { return s_dragging.load(); }
float hudFade() {
    if (cutscene::playing()) return 0.f;  // (a custom cutscene: no HUD, cutscene.cpp)
    if (s_hudHidden && craftswap::currentIndex() >= 0) return 0.f;  // game.set_hud(false)
    if (s_pause.t <= 0 || s_pause.run || !s_pause.hud || gamePauseBusy()) return 1.f;
    return float(std::clamp(1.0 - s_pause.t, 0.0, 1.0));
}
int pauseDim() {
    if (s_fadeTail) return std::clamp(int(255.0 - 255.0 * fadeAmount()), 0, 255);  // (the host's fade-out)
    if (craftswap::currentIndex() < 0 && !rt::playmode::inLevel() && !rt::level::leavingHost()) return 255;
    int b = 255;
    if (!(s_pause.t <= 0 || s_pause.run || s_pause.dim <= 0 || gamePauseBusy()))
        b = std::clamp(int(255.0 - 255.0 * s_pause.dim * s_pause.t), 0, 255);
    if (const double f = fadeAmount(); f > 0) b = std::min(b, std::clamp(int(255.0 - 255.0 * f), 0, 255));  // game.set_fade
    if (const double f = cutscene::fade(); f > 0) b = std::min(b, std::clamp(int(255.0 - 255.0 * f), 0, 255));  // a custom cutscene's fades
    return b;
}
bool capturesInput() { return (windowShown() && !s_windowMouseOnly.load()) || s_hold.load(); }
void registerInputLayer() {
    (void)aurora::input::register_layer({
        .label = "red_two.mod_window",
        .priority = aurora::input::kGameLayerPriority + 20,
        .onEvent = onInput,
        .capturesSource = capturesSource,
        .pointerMode = [](void*) {  // (the free camera's free cam / drags hide and hold the pointer themselves)
            const bool editorMouse = s_windowMouseOnly.load() && worldCamBusy();
            return windowShown() && !editorMouse ? aurora::input::PointerMode::Visible : aurora::input::PointerMode::None;
        },
    });
}
bool modsStarted() { return s_luaStarted.load(); }
int bindGeneration() {
    std::lock_guard lk(s_mu);
    return s_bindGen;
}
std::vector<Bind> binds() {
    std::lock_guard lk(s_mu);
    return s_binds;
}
void fireBind(const std::string& name) {
    std::lock_guard lk(s_mu);
    if (s_fired.size() < 16) s_fired.push_back(name);
}
std::vector<std::string> s_bindsHeld;  // (s_mu) the bindings whose keys or buttons are all down now
void setBindsHeld(std::vector<std::string> names) {
    std::lock_guard lk(s_mu);
    s_bindsHeld = std::move(names);
}
bool bindHeld(const std::string& name) {
    std::lock_guard lk(s_mu);
    return std::find(s_bindsHeld.begin(), s_bindsHeld.end(), name) != s_bindsHeld.end();
}
std::string imagePath(const std::string& spec) { return resolveImage(spec, lua::currentMod()); }
}  // namespace modui

// ---- lua_play.h ------------------------------------------------------------------------------------------
namespace lua::play {

bool isEvent(const std::string& name) {
    return name == "craft_swapped" || name == "swap_failed" || name == "mission_start" || name == "mission_end" ||
           name == "wingmen_swapped" || name == "state_loaded";
}
void stateLoaded() { s_stateLoaded = true; }
void addEvent(const std::string& name, const Callback& fn) { s_events.push_back({name, fn}); }

void bind(sol::state& lua) {
    s_luaStarted = true;
    // ---- player ----
    sol::table player = lua.create_named_table("player");
    player["craft"] = [](sol::this_state ts) -> sol::object {
        const int i = craftswap::currentIndex();
        return i >= 0 ? sol::make_object(ts, variants::nameFor(i, false)) : sol::make_object(ts, sol::lua_nil);
    };
    player["can_swap"] = [](sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = craftswap::whyNot();
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        return {false, sol::make_object(ts, why)};
    };
    player["swapping"] = [] { return craftswap::busy(); };
    // player.swap_wingmen(craft): both wingmen change to that craft now (true), or false and why
    player["swap_wingmen"] = [](const std::string& name, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const int index = craftswap::indexOf(name.c_str());
        if (index < 0) throw sol::error("player.swap_wingmen: no craft \"" + name + "\" (crafts.list() has them)");
        if (!s_inMission) return {false, sol::make_object(ts, std::string("not in a mission"))};
        if (!craftswap::wingmanCraft(index))
            return {false, sol::make_object(ts, std::string("no ") + craftswap::displayName(index) + " wingmen in this level")};
        if (!craftswap::requestWingmen(index)) return {false, sol::make_object(ts, std::string("can't"))};
        log("%s: wingmen to %s asked", modName(currentMod()), craftswap::luaName(index));
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // player.get_weapon_ammo(): the counts of your craft's own launchers (locking_rocket.h: a LockOn primary, a secondary
    // the game gave it none of), -1 unlimited, nil not one of ours (the game's HUD shows neither)
    player["get_weapon_ammo"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        int p = -2, q = -2;
        lockrocket::ownAmmo(p, q);
        auto one = [&](int n) { return n == -2 ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, n); };
        return {one(p), one(q)};
    };
    player["swap_craft"] = [](const std::string& name, sol::optional<sol::table> opts, sol::this_state ts) -> std::tuple<bool, sol::object> {
        // a craft variant (craft_variant.h): its base craft is swapped in (unless flown already), then its model put on
        const int variant = variants::find(name);
        const int index = variant >= 0 ? variants::get(variant)->base : craftswap::indexOf(name.c_str());
        if (index < 0) throw sol::error("player.swap_craft: no craft \"" + name + "\" (crafts.list() has them)");
        const int flown = craftswap::currentIndex();
        const std::string flownName = flown >= 0 ? variants::nameFor(flown, false) : "";
        if (!craftswap::swappable(index)) return {false, sol::make_object(ts, std::string("can't fly the ") + craftswap::displayName(index))};
        bool keepHealth = true;
        std::string wingmen = "keep";
        if (opts) {
            if (const sol::object k = sol::object((*opts)["keep_health"]); k.valid() && k.get_type() == sol::type::boolean) keepHealth = k.as<bool>();
            if (const sol::object w = sol::object((*opts)["wingmen"]); w.valid() && w.is<std::string>()) wingmen = lower(w.as<std::string>());
        }
        int wing = craftswap::kWingKeep;
        if (wingmen == "match") wing = craftswap::kWingMatch;
        else if (wingmen != "keep") {
            wing = craftswap::indexOf(wingmen.c_str());
            if (wing < 0) throw sol::error("player.swap_craft: wingmen is \"keep\", \"match\" or a craft (not \"" + wingmen + "\")");
        }
        const std::string why = craftswap::whyNot();
        if (!why.empty()) return {false, sol::make_object(ts, why)};
        if (flown == index) {  // (the same base craft: only its look changes, at once)
            if (variants::active() == variant) return {false, sol::make_object(ts, std::string("already flying it"))};
            variants::arm(-1);
            variants::select(variant);
            log("%s: craft %s -> %s (the same %s)", modName(currentMod()), flownName.c_str(), variants::nameFor(index, false).c_str(),
                craftswap::displayName(index));
            s_sameFrom = flownName, s_sameTo = variants::nameFor(index, false);  // (craft_swapped next frame)
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        if (!craftswap::request(index, keepHealth, wing)) return {false, sol::make_object(ts, std::string("a swap is loading"))};
        variants::arm(variant);
        s_swapFrom = flownName;
        log("%s: swap to %s asked", modName(currentMod()), variant >= 0 ? variants::get(variant)->id.c_str() : craftswap::luaName(index));
        return {true, sol::make_object(ts, sol::lua_nil)};
    };

    // ---- crafts.list() (crafts is the constants' table, lua_constants.cpp) ----
    sol::table crafts = lua["playable_crafts"];
    variants::all();  // (the built-in variants' stats files are known before the first level load writes them)
    crafts["list"] = [](sol::this_state ts) {
        sol::state_view L(ts);
        sol::table out = L.create_table();
        for (int i = 0; i < craftswap::kCount; i++) {
            std::string name = craftswap::displayName(i);
            for (char& ch : name) ch = char(std::toupper(u8(ch)));
            out[i + 1] = L.create_table_with("id", craftswap::luaName(i), "name", name, "index", i, "swappable", craftswap::swappable(i),
                                             "wingman", s_inMission && craftswap::wingmanCraft(i));
        }
        // the craft variants (craft_variant.h): base = the craft flown, variant = true
        int n = craftswap::kCount;
        for (const variants::Variant& v : variants::all())
            out[++n] = L.create_table_with("id", v.id, "name", v.name, "base", craftswap::luaName(v.base), "variant", true, "model", v.model,
                                           "stats", v.stats,
                                           "swappable", true, "wingman", false);
        return out;
    };
    // crafts.add_variant{ id, name, base, model, fallback, stats, scale, rotate = {x, y, z}, offset = {left, up, forward} }:
    // a craft the player can fly that is `base` (its cockpit, flight and weapons) drawn outside as `model` (as player.skin;
    // `fallback` when that one can't be had)
    crafts["add_variant"] = [](sol::table t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        variants::Variant v;
        v.id = t.get_or<std::string>("id", "");
        v.name = t.get_or<std::string>("name", "");
        v.model = t.get_or<std::string>("model", "");
        v.fallback = t.get_or<std::string>("fallback", "");
        v.base = craftswap::indexOf(t.get_or<std::string>("base", "").c_str());
        v.stats = t.get_or<std::string>("stats", "");
        v.scale = t.get_or("scale", 1.0);
        if (!std::isfinite(v.scale) || v.scale <= 0) v.scale = 1;
        const auto vec3 = [&](const char* key, double out[3]) {
            const sol::object o = t[key];
            if (!o.is<sol::table>()) return;
            const sol::table x = o.as<sol::table>();
            for (int i = 0; i < 3; i++) {
                const double d = x.get_or(i + 1, 0.0);
                out[i] = std::isfinite(d) ? d : 0.0;
            }
        };
        vec3("rotate", v.rot);
        vec3("offset", v.off);
        const std::string why = variants::add(v);
        if (!why.empty()) return {false, sol::make_object(ts, why)};
        log("%s: craft variant %s (%s as %s)", modName(currentMod()), v.id.c_str(), craftswap::luaName(v.base), v.model.c_str());
        return {true, sol::make_object(ts, sol::lua_nil)};
    };

    // ---- game.set_hold ----
    sol::table game = lua["game"];  // (lua_menu.cpp made it)
    game["set_hold"] = [](bool on, sol::optional<sol::table> opts) {
        if (on && !s_inMission) throw sol::error("game.set_hold: only in a mission (flying)");
        const double ease = opts ? std::clamp(opts->get_or("ease", 0.0), 0.0, 5.0) : 0.0;
        setHold(on, currentMod(), modName(currentMod()), ease);
    };
    // game.set_speed(x[, {ease = seconds}]): the game runs at x (0.25 quarter speed, 1 normal, up to 4);
    // game.get_speed() gives the speed now (while easing, the eased value; a hold is not counted)
    ::rt::lua::getSet(game, "speed", sol::overload(
        [] { return s_speedEase.value(); },
        [](double x, sol::optional<sol::table> opts) {
            if (!s_inMission) throw sol::error("game.set_speed: only in a mission (flying)");
            if (!(x >= 0)) throw sol::error("game.set_speed: the speed is a number, 0 or more");
            x = std::min(x, kMaxSpeed);
            const double ease = opts ? std::clamp(opts->get_or("ease", 0.0), 0.0, 10.0) : 0.0;
            const double delay = opts ? std::clamp(opts->get_or("delay", 0.0), 0.0, 10.0) : 0.0;
            s_speedEase.set(x, ease, delay);
            logf("lua", "game speed %.2f (ease %.2f s after %.2f s, %s)", x, ease, delay, modName(currentMod()));
        }));
    game["get_hold"] = [] { return s_hold.load(); };

    // game.set_pause(true [, {speed = 0, time = 0.25, dim = 0.5, hud = "fade", run = false, delay = 0}]):
    // the game's own pause slowdown and fade (Start's), without the pause menu. run = true keeps the game
    // running normally (no slowdown, fade or dim). game.set_pause(false [, {time, delay}]) brings it back.
    // game.get_pause() -> on (true while a mod pause is in or coming in), amount (0 running .. 1 paused in)
    game["set_pause"] = [](bool on, sol::optional<sol::table> opts) {
        const char* const fn = "game.set_pause";
        if (on && !s_inMission) throw sol::error("game.set_pause: only in a mission (flying)");
        auto num = [&](const char* key, double def, double lo, double hi) {
            if (!opts) return def;
            const sol::object v = sol::object((*opts)[key]);
            if (!v.valid() || v.get_type() == sol::type::lua_nil) return def;
            if (v.get_type() != sol::type::number) throw sol::error(std::string(fn) + ": " + key + " is a number");
            return std::clamp(v.as<double>(), lo, hi);
        };
        const double seconds = num("time", kPauseSeconds, 0.0, 10.0);
        const double delay = num("delay", 0.0, 0.0, 10.0);
        if (!on) {
            if (!s_pause.on && s_pause.t <= 0) return;
            s_pause.on = false, s_pause.seconds = seconds, s_pause.delay = delay, s_pause.mod = -1;
            logf("lua", "mod pause out (%.2f s after %.2f s, %s)", seconds, delay, modName(currentMod()));
            return;
        }
        bool run = false;
        std::string hud = "fade";
        if (opts) {
            if (const sol::object r = sol::object((*opts)["run"]); r.valid() && r.get_type() != sol::type::lua_nil) {
                if (r.get_type() != sol::type::boolean) throw sol::error("game.set_pause: run is true or false");
                run = r.as<bool>();
            }
            if (const sol::object h = sol::object((*opts)["hud"]); h.valid() && h.get_type() != sol::type::lua_nil) {
                if (!h.is<std::string>()) throw sol::error("game.set_pause: hud is \"fade\" or \"keep\"");
                hud = lower(h.as<std::string>());
                if (hud != "fade" && hud != "keep") throw sol::error("game.set_pause: hud is \"fade\" or \"keep\" (not \"" + hud + "\")");
            }
        }
        s_pause.on = true, s_pause.run = run, s_pause.seconds = seconds, s_pause.delay = delay;
        s_pause.speed = num("speed", 0.0, 0.0, 1.0);
        s_pause.dim = num("dim", kPauseDim, 0.0, 1.0);
        s_pause.hud = hud == "fade";
        s_pause.mod = currentMod();
        logf("lua", "mod pause in (%s: speed %.2f, %.2f s after %.2f s, dim %.2f, hud %s, %s)", run ? "running" : "pause style",
             s_pause.speed, seconds, delay, s_pause.dim, hud.c_str(), modName(currentMod()));
    };
    game["get_pause"] = [] { return std::make_tuple(s_pause.on, s_pause.t); };
    // game.set_fade(amount [, seconds]): the picture to black (1) or back (0) over seconds (default 0.25, real
    // time); game.get_fade(): how black it is now (0..1)
    game["set_fade"] = [](double amount, sol::optional<double> seconds) {
        if (!std::isfinite(amount)) throw sol::error("game.set_fade: amount is a number from 0 to 1");
        const double secs = seconds && std::isfinite(*seconds) ? std::clamp(*seconds, 0.0, 10.0) : 0.25;
        fadeTo(std::clamp(amount, 0.0, 1.0), secs);
    };
    game["get_fade"] = [] { return fadeAmount(); };
    // game.set_hud(on) / game.get_hud(): show or hide the game's own HUD (radar, map, targeting, wingman menu) and the mod
    // HUD panels; mod windows (ui.window) stay. Back on at the mission's end and on reload.
    ::rt::lua::getSet(game, "hud", sol::overload([] { return !s_hudHidden; }, [](bool on) {
        if (s_hudHidden == !on) return;
        s_hudHidden = !on;
        logf("lua", "game HUD %s (%s)", on ? "shown" : "hidden", modName(currentMod()));
    }));

    // ---- input.bind ----
    sol::table input = lua.create_named_table("input");
    input["bind"] = [](const std::string& name, sol::table keys, sol::object fn) {
        if (name.empty()) throw sol::error("input.bind: a binding needs a name");
        for (const LuaBind& b : s_luaBinds)
            if (b.name == name) throw sol::error("input.bind: \"" + name + "\" is already bound (by " + modName(b.fn.mod) + ")");
        modui::Bind b;
        b.name = name;
        b.keys = comboText(sol::object(keys["key"]), "key");
        b.pad = lower(comboText(sol::object(keys["pad"]), "pad"));
        if (b.keys.empty() && b.pad.empty()) throw sol::error("input.bind: give key = \"..\" and / or pad = \"..\"");
        b.mod = modName(currentMod());
        sol::object label = keys["label"];
        if (label.get_type() != sol::type::lua_nil && label.get_type() != sol::type::none) {
            if (!label.is<std::string>()) throw sol::error("input.bind: label is a string");
            b.label = label.as<std::string>();
        }
        if (b.label.empty()) b.label = name;
        b.editor = keys.get_or("editor", false);  // (also while the free camera has the keyboard: spawn_test)
        s_luaBinds.push_back({name, callbackOf(fn, "input.bind", true)});
        std::lock_guard lk(s_mu);
        s_binds.push_back(b);
        s_bindGen++;
    };

    // input.held(name): true while the binding's keys or controller buttons are all held down (hold-style inputs:
    // bind it with a function that does nothing and ask every frame)
    input["held"] = [](const std::string& name) { return modui::bindHeld(name); };
    // input.get_key(name) -> the binding's keys, its controller buttons ("End", "Left Ctrl + D"; "" none): the player's
    // own choice from Controls > MOD INPUTS, else the mod's default; nil when there is no such binding. Added
    // 2026-12-20 so a mod's text can name the key really in use (the editor's REC box: "PRESS END TO STOP")
    input["get_key"] = [](const std::string& name, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::string keys, pad;
        bool found = hotkeys::modInputKeys(name, keys, pad);
        if (!found) {  // (bound this run but not merged into the player's list yet: its default)
            std::lock_guard lk(s_mu);
            for (const modui::Bind& b : s_binds)
                if (b.name == name) keys = b.keys, pad = b.pad, found = true;
        }
        if (!found) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, keys), sol::make_object(ts, pad)};
    };
    // input.wheel() -> the mouse wheel's notches since the last call (+ up / away from you, - down); added 2026-12-02 for
    // the Hangar's zoom. Read only: whoever else uses the wheel still gets it.
    input["wheel"] = [] { return s_wheel.exchange(0); };
    // input.key_held(name) -> true while that keyboard key is down ("Left Shift", "Left Ctrl", "G": SDL key names);
    // added 2026-12-08 for the level editor's Shift + click tagging
    input["key_held"] = [](const std::string& name) {
        const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
        if (sc == SDL_SCANCODE_UNKNOWN) throw sol::error("input.key_held: no key called \"" + name + "\"");
        int n = 0;
        const bool* ks = SDL_GetKeyboardState(&n);
        return ks && int(sc) < n && ks[sc];
    };

    // ---- ui ----
    sol::table ui = lua.create_named_table("ui");
    ui["window"] = [](const std::string& id, sol::table def) { openWindow(id, def); };
    ui["close"] = [](sol::optional<std::string> id) {
        if (s_window.id.empty() || (id && *id != s_window.id)) return;
        closeWindow("ui.close");
    };
    ui["is_open"] = [](sol::optional<std::string> id) { return !s_window.id.empty() && (!id || *id == s_window.id); };
    // ui.is_clean_view() / ui.set_clean_view(on): every overlay hidden for recording (hud_panels.h cleanView)
    ui["is_clean_view"] = [] { return hudui::cleanView(); };
    ui["set_clean_view"] = [](bool on) { hudui::setCleanView(on); };
    // ui.typing(): a window's text field is taking typing now (a mod refreshing its window waits, so the typing isn't lost)
    ui["typing"] = []() { return modui::typing(); };
    // ui.toolbar(name, def): a strip of mouse-only buttons at an edge of the screen, beside the window
    // ui.snapshot(file, {width, height, done}): the game's next frame without any GUI (as level.thumbnail), its middle
    // at width x height (default 320 x 180) written as a PNG inside the mod's own folder (file: a relative .png path,
    // as ui.window's image); done(ok, why) once written. -> true, or false + why (one picture at a time). The level
    // editor's unit and object pictures (TAKE PICTURES, 2026-12-06)
    ui["snapshot"] = [](const std::string& file, sol::optional<sol::table> opt) -> std::tuple<bool, std::string> {
        namespace fs = std::filesystem;
        if (s_snapshot.on) return {false, "a picture is being taken"};
        if (file.rfind("sky:", 0) == 0 || file.rfind("level:", 0) == 0 || file.rfind("skypic:", 0) == 0)  // (pictures of others)
            return {false, "the file is a .png path inside your mod's folder"};
        const std::string full = resolveImage(file, lua::currentMod());
        if (full.empty()) return {false, "the mod's folder was not found"};
        int w = 320, h = 180;
        lua::Callback done;
        if (opt) {
            w = opt->get_or("width", 320), h = opt->get_or("height", 180);
            done = callbackOf(sol::object((*opt)["done"]), "ui.snapshot done", false);
        }
        std::error_code ec;
        fs::create_directories(fs::path(std::u8string(full.begin(), full.end())).parent_path(), ec);
        if (const std::string why = thumb::request(full, "ui", unsigned(std::max(w, 0)), unsigned(std::max(h, 0))); !why.empty())
            return {false, why};
        s_snapshot = Snapshot{lua::currentMod(), done, true};
        return {true, ""};
    };
    ui["toolbar"] = [](const std::string& id, sol::table def) { openToolbar(id, def); };
    // ui.pick{title, status, items = {{id, text, who, secs}} | kind = "voice" / "sound" / "music" | tabs = {{name, kind,
    // items, current}, ..}, tab, current, on_pick(id, kind), on_hear(id, kind), on_cancel()}: the SOUND BROWSER (tabs,
    // FIND, SPEAKER / MISSION filters, FAVOURITES / RECENT, play buttons), one at a time; ui.close_pick() closes it
    // (2026-12-11 the black list picker, 2026-12-18 the browser). A kind with no items is the game's own list.
    ui["pick"] = [](sol::table def, sol::this_state ts) { openPick(def, ts); };
    ui["close_pick"] = []() { closePick(); };
    ui["is_pick_open"] = []() { return s_pick.serial != 0; };
    ui["close_toolbar"] = [](sol::optional<std::string> id) { closeToolbars(id.value_or(""), lua::currentMod(), "ui.close_toolbar"); };
    // ui.reset_position([id]): a window or toolbar of this mod that was dragged goes back to its anchor (no id: all of
    // this mod's). Where GUIs were dragged to is kept in gui_positions.ini.
    ui["reset_position"] = [](sol::optional<std::string> id) {
        const std::string mod = lua::modName(lua::currentMod());
        if (id) return modui::forgetPosition(mod + "/" + *id);
        std::vector<std::string> keys;
        {
            std::lock_guard lk(s_mu);
            modui::loadGuiPos();
            for (const auto& kv : modui::s_guiPos)
                if (kv.first.rfind(mod + "/", 0) == 0) keys.push_back(kv.first);
        }
        for (const std::string& k : keys) modui::forgetPosition(k);
    };
    // ui.pointer() -> x, y: the mouse pointer as fractions of the window (0..1; -1 before it moved), e.g. to open a
    // drop-down list (a vertical ui.toolbar with `at`) under the button just clicked (2026-12-13)
    ui["pointer"] = [] { return std::make_tuple(double(s_ptrX.load()), double(s_ptrY.load())); };
    // ui.carrying() -> index, over_window: the open window's drop row (its item number) being dragged now, and whether
    // the pointer is back over the window (letting go there does nothing); nil when none. 2026-12-19: the level
    // editor's objective cards show over the unit they pass
    ui["carrying"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const int i = s_carry.load();
        if (i < 0) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, i + 1), sol::make_object(ts, s_carryOver.load())};
    };
    // (2026-12-19: the level editor closes a menu opened by hover when the pointer leaves without going into it)
    // ui.pointer_over_gui() -> any, window: the pointer is on a toolbar or the open window / on the window itself
    ui["pointer_over_gui"] = []() -> std::tuple<bool, bool> {
        const modui::PointerOn on = modui::pointerOnGui();
        return {on.any, on.window};
    };
    // ui.tray(name, def): the card tray, a wide box at the bottom centre with tabs and picture cards to click or drag
    // into the world, beside the window and the toolbars; one at a time (gfx/mod_tray.cpp draws it)
    ui["tray"] = [](const std::string& id, sol::table def) { openTray(id, def); };
    ui["close_tray"] = [](sol::optional<std::string> id) {
        if (!id || *id == s_tray.id) closeTray("ui.close_tray");
    };
    ui["is_tray_open"] = [](sol::optional<std::string> id) { return !s_tray.id.empty() && (!id || *id == s_tray.id); };
    // ui.get_tray_carry() -> index, over_gui: the tray's card being dragged now, and whether the pointer is over a mod GUI
    // (letting go there does nothing); nil when none
    ui["get_tray_carry"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const int i = s_trayCarry.load();
        if (i < 0) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, i + 1), sol::make_object(ts, s_trayCarryOver.load())};
    };
    ui["is_toolbar_open"] = [](const std::string& id) {
        return std::any_of(s_toolbars.begin(), s_toolbars.end(), [&](const LuaToolbar& t) { return t.id == id; });
    };
}

void reset() {
    s_window = LuaWindow{};
    closePick();
    closeToolbars("", -1, "mods reloaded");
    closeTray("mods reloaded");
    s_luaBinds.clear();
    s_events.clear();
    if (s_hold.load()) setHold(false, -1, "mods reloaded");
    s_speedEase.now(1.0);
    pauseRelease("mods reloaded", true);
    s_fade = ScreenFade{};
    s_hudHidden = false;
    std::lock_guard lk(s_mu);
    s_view = modui::WindowView{};
    s_actions.clear();
    s_windowOpen = false;
    s_windowMouseOnly = false;
    s_toolActions.clear();
    s_binds.clear();
    s_fired.clear();
    s_bindGen++;
}


void playSounds(Ctx& c) {
    std::vector<u32> sounds;
    {
        std::lock_guard lk(s_mu);
        sounds.swap(s_sounds);
    }
    for (const u32 id : sounds) {
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = id, t.r[4] = kSfxVolume; }, gfn::SfxPlay);
    }
}

void frame(Ctx& c) {
    rt::lua::profile::frame();  // mods' storage files (lua_profile.cpp)
    if (s_stateLoaded.exchange(false)) emit("state_loaded");  // (mods look their objects up again)
    pollSnapshot();             // (ui.snapshot)
    if (s_fadeTail && !rt::level::leavingHost()) s_fadeTail = false, s_fade = ScreenFade{};  // (the host is gone)
    const bool flying = craftswap::currentIndex() >= 0 || rt::playmode::inLevel();  // (a custom level in edit mode has no craft)
    // The Custom Missions room (mission_select.h): a mod's window lists the custom missions there
    static bool inRoom = false;
    // (and the game's own mission select while a picked mission asks for its play mode: menus\mission_modes.lua)
    if (!flying && !s_inMission && (rt::missionsel::inRoom() || rt::missionsel::prompting())) {
        ensureStarted();
        inRoom = true;
        if (rt::missionsel::inRoom()) rt::lua::level::roomFrame();
        if (!s_window.id.empty() && modFailed(s_window.mod)) closeWindow("its mod failed");
        runActions();
        playSounds(c);
        return;
    }
    if (inRoom) {
        inRoom = false;
        closeWindow("the custom missions room closed");
    }
    if (!flying && !s_inMission) {
        // (bindings and windows are for missions: drop what came meanwhile)
        std::lock_guard lk(s_mu);
        s_fired.clear();
        return;
    }
    ensureStarted();
    if (flying != s_inMission) {
        s_inMission = flying;
        if (flying) {
            s_lastResult = craftswap::lastResult().serial;  // (an older mission's)
            craftswap::wingmenChanged(&s_lastWing, nullptr);
            wmodels::detachPlayer();  // (a player skin from an earlier mission never carries over: mods put theirs on below)
            log("mission start (level %u, craft %s)", rd32(kLevel), craftswap::luaName(craftswap::currentIndex()));
            emit("mission_start", int(rd32(kLevel)));
        } else {
            closeWindow("the mission ended");
            closeToolbars("", -1, "the mission ended");
            closeTray("the mission ended");
            if (s_hold.load()) setHold(false, -1, "the mission ended");
            pauseRelease("the mission ended", true);
            // a custom level's host still draws its fade-out: a black mod fade stays over it until it is gone
            if (rt::level::leavingHost() && fadeAmount() > 0) s_fadeTail = true;
            else s_fade = ScreenFade{};
            s_hudHidden = false;
            // the player skin (player.skin, weapon_models attachPlayer) goes with the craft: left on, the next mission's
            // craft could take the same address / handle and wear it from its first frame (RS1 crafts, 2026-12-08)
            wmodels::detachPlayer();
            log("mission end");
            emit("mission_end");
            return;
        }
    }
    if (s_hold.load() && (s_holdMod >= 0 && modFailed(s_holdMod))) setHold(false, -1, "its mod failed");
    if (s_pause.on && s_pause.mod >= 0 && modFailed(s_pause.mod)) pauseRelease("its mod failed", false);
    if (!s_window.id.empty() && modFailed(s_window.mod)) closeWindow("its mod failed");
    for (size_t i = s_toolbars.size(); i-- > 0;)
        if (modFailed(s_toolbars[i].mod)) {
            const std::string id = s_toolbars[i].id;  // (a copy: closing erases it)
            closeToolbars(id, -1, "its mod failed");
        }
    if (!s_tray.id.empty() && modFailed(s_tray.mod)) closeTray("its mod failed");
    variants::frame();  // (a craft variant's model on its craft: craft_variant.h)
    runSwapEvents();
    if (hudGone()) {
        // the window is cancelled as its CANCEL would (its on_cancel puts game.set_speed back), else just closed; a
        // window with the cutscene flag stays through movie cutscenes. A game.set_hold is let go, and bindings pressed
        // now do nothing (no panel opened in a cutscene).
        bool cutsceneOk = false;
        {
            std::lock_guard lk(s_mu);
            cutsceneOk = s_view.cutscene;
            s_fired.clear();
        }
        if (!s_window.id.empty() && hudGone(cutsceneOk)) {
            const std::string id = s_window.id;
            logf("lua", "window \"%s\": the HUD went (cutscene, dying), cancelled", id.c_str());
            const lua::Callback cancel = s_window.onCancel;  // (a copy: the callback usually closes the window)
            if (cancel) lua::call(cancel);
            if (s_window.id == id) closeWindow("the HUD went");
        }
        if (s_hold.load()) setHold(false, -1, "the HUD went (cutscene, dying)");
    }
    runBinds();
    runActions();
    runToolActions();
    runTrayActions();
    runPickActions();
    playSounds(c);
    (void)kGameState;
}

}  // namespace lua::play

// PauseScreenFade 7FCDA380 (from FrameEnd, after the frame is drawn): the game's own pause dim, then the
// mod pause's the same way (ScreenDim 7FD43434: a black quad over the picture, HUD included)
void hle_PauseScreenFade(Ctx& c) {
    gfn::PauseScreenFade_orig(c);
    if (const int b = modui::pauseDim(); b < 255)
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = u32(b); }, gfn::ScreenDim);
}

}  // namespace rt
