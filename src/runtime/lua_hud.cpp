// HUD panels from Lua mods: see lua_hud.h and API\LUA-API.md "HUD panels".
//
//   hud.panel(name, { anchor = "top_left", x = 16, y = 70, scale = 1, box = true, alpha = 1,
//                     rows = { { {text = "WINGMEN"}, {text = "2/2", color = "white"}, {icon = "chevron", color = "green"} } } })
//   hud.close_panel(name), hud.is_panel_open(name)
//   columns = true: part i of every row lines up (column i = the widest part i); a part's align = "left" / "center" /
//   "right" places it in its column; a row with span = true stays out of the columns (a title row). (2026-12-12)
//   hud.world_bar(name, { x, y, z, value = 0..1, color, width = 40, range = 0, label, bar = true }) / hud.close_world_bar([name]):
//   a small health bar floating over a world point (the challenge maps' objectives, 2026-12-13). Projected
//   with the flight camera (mouse::view, as the wingman lock icon); drawn like the F3 overlay's label bars (green,
//   yellow below 60 %, red below 30 % unless a color is given).
//
//   Part icon = "laser" (2026-12-20): a laser-tube gauge, value = its fill 0..1, length = icon sizes long (default 8;
//   "bar" takes length too, default 4).
//
// Positions are in HUD units: the game's picture is 640 x 448 of them whatever the window size (the picture is
// the flight camera's, centred in the window), so a panel keeps its place next to the game's own HUD.
#include "lua_hud.h"
#include "lua_core.h"
#include "hud_panels.h"
#include "cutscene.h"
#include "ext.h"
#include "play_mode.h"

#include "game_addrs.h"
#include "mod_list.h"
#include "mod_ui.h"
#include "mouse_flight.h"
#include "runtime.h"
#include "savestate.h"  // (gfx::toast)
#include "custom_level_def.h"  // (utf8Of)

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace rt {
namespace hudui::detail {
enum class Icon { None, Chevron, Dot, Ring, Diamond, Cross, Bar, Laser };
struct Part {
    std::string text;  // (a text part when icon is None)
    Icon icon = Icon::None;
    ImU32 color = 0;
    float size = 1.f;   // x the panel's text / icon size
    float value = 1.f;  // a bar's fill 0 .. 1
    bool pulse = false; // blinks gently
    float length = 0.f; // bar / laser: icon sizes long (0: bar 4, laser 8)
    uint8_t align = 0;  // inside its column (panel columns = true): 0 left, 1 center, 2 right
};
struct Panel {
    int mod = -1;
    std::string id, anchor = "top_left";
    float x = 16, y = 70, scale = 1, alpha = 1;
    bool box = true;
    bool cutscene = false;  // also shown in movie cutscenes (hud_panels.h)
    std::string align;      // rows: "left", "center", "right" ("": hug the anchor's side)
    ImU32 border = 0;  // 0: none
    bool columns = false;    // parts line up in columns across the rows (part i of every row = column i)
    std::vector<std::vector<Part>> rows;
    std::vector<char> span;  // per row: true = left out of the columns (a title row)
    ImFont* font = nullptr;  // font = "fonts/x.ttf" (a mod's own, loadModFonts); null: the app's
};
// a bar over a world point (hud.world_bar)
struct WorldBar {
    int mod = -1;
    std::string id, label;
    float pos[3] = {0, 0, 0};
    float value = 1.f;  // 0 .. 1
    ImU32 color = 0;    // 0: by the value, as the F3 overlay's bars
    float width = 40.f; // HUD units (the picture is 640 x 448 of them)
    float range = 0.f;  // hidden farther than this from the camera (0: any distance)
    bool cutscene = false;
    bool bar = true;    // bar = false (2026-12-20, the challenge bonus cones' names): only the label, bigger, in color
};
// the mods' own fonts (loadModFonts, at start), by "<mod folder>/fonts/<file>" in lower case
std::map<std::string, ImFont*> s_fonts;
std::atomic<bool> s_fontsLoaded{false};
std::string fontKey(std::string k) {
    for (char& ch : k) ch = ch == '\\' ? '/' : char(std::tolower(static_cast<unsigned char>(ch)));
    return k;
}
std::mutex s_mu;
std::vector<Panel> s_panels;  // (s_mu)
std::vector<WorldBar> s_bars; // (s_mu)
// the HUD rule (hud_panels.h), made once a game frame on the guest thread (frame)
std::atomic<bool> s_play{false};      // in a mission, flying: not paused / loading, not dying, dead, out of bounds, respawning
std::atomic<bool> s_cutscene{false};  // a movie cutscene
std::atomic<float> s_fade{1.f};       // the mod pause's HUD fade
std::atomic<bool> s_blocked{false};   // the game's pause menu, or the player's craft dying / dead / out of bounds / respawning
std::atomic<bool> s_radarHidden{false};  // hud.set_radar(false) (hud_panels.h radarHidden)
std::atomic<bool> s_cockpitOnly{false};  // hud.set_cockpit_only(true) (hud_panels.h cockpitOnly)

constexpr ImU32 kHud = IM_COL32(232, 236, 226, 255);  // "hud": the HUD's pale text
}  // namespace hudui::detail

namespace lua::hudui {
namespace {
namespace hd = rt::hudui::detail;


constexpr size_t kMaxPanels = 32, kMaxPerMod = 8, kMaxRows = 12, kMaxParts = 16, kMaxText = 48;
const char* const kAnchors[] = {"top_left", "top", "top_right", "left", "center", "right", "bottom_left", "bottom", "bottom_right"};

int hexDigit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

// "red" / "#RRGGBB" / {r, g, b [, a]} (0-255)
ImU32 colorOf(const sol::object& v, ImU32 def, const std::string& where) {
    if (!v.valid() || v.get_type() == sol::type::lua_nil) return def;
    if (v.is<std::string>()) {
        const std::string s = v.as<std::string>();
        struct Named { const char* n; ImU32 c; };
        static const Named kNamed[] = {
            {"hud", hd::kHud},
            {"white", IM_COL32(255, 255, 255, 255)},
            {"red", IM_COL32(232, 78, 78, 255)},        // (the lock's red)
            {"green", IM_COL32(90, 220, 120, 255)},     // (the friendly lock's green)
            {"orange", IM_COL32(255, 156, 48, 255)},
            {"yellow", IM_COL32(250, 220, 80, 255)},
            {"blue", IM_COL32(100, 170, 255, 255)},
            {"grey", IM_COL32(140, 140, 140, 255)},
            {"gray", IM_COL32(140, 140, 140, 255)},
        };
        for (const Named& n : kNamed)
            if (s == n.n) return n.c;
        if (s.size() == 7 && s[0] == '#') {
            int c[6];
            bool ok = true;
            for (int i = 0; i < 6; i++) ok &= (c[i] = hexDigit(s[1 + i])) >= 0;
            if (ok) return IM_COL32(c[0] * 16 + c[1], c[2] * 16 + c[3], c[4] * 16 + c[5], 255);
        }
        throw sol::error(where + ": color \"" + s + "\" (hud, white, red, green, orange, yellow, blue, grey, \"#RRGGBB\" or {r, g, b})");
    }
    if (v.is<sol::table>()) {
        sol::table t = v.as<sol::table>();
        auto ch = [&](int i, int d) { return std::clamp(int(t.get_or(i, double(d))), 0, 255); };
        return IM_COL32(ch(1, 255), ch(2, 255), ch(3, 255), ch(4, 255));
    }
    throw sol::error(where + ": a color is a name, \"#RRGGBB\" or {r, g, b}");
}

hd::Icon iconOf(const std::string& n, const std::string& where) {
    if (n == "chevron") return hd::Icon::Chevron;
    if (n == "dot") return hd::Icon::Dot;
    if (n == "ring") return hd::Icon::Ring;
    if (n == "diamond") return hd::Icon::Diamond;
    if (n == "cross") return hd::Icon::Cross;
    if (n == "bar") return hd::Icon::Bar;
    if (n == "laser") return hd::Icon::Laser;
    throw sol::error(where + ": icon \"" + n + "\" (chevron, dot, ring, diamond, cross, bar, laser)");
}

hd::Part partOf(const sol::object& o, const std::string& where) {
    hd::Part p;
    p.color = hd::kHud;
    if (o.is<std::string>()) {
        p.text = o.as<std::string>();
    } else if (o.is<sol::table>()) {
        sol::table t = o.as<sol::table>();
        const sol::object icon = t["icon"], text = t["text"];
        if (icon.is<std::string>()) p.icon = iconOf(icon.as<std::string>(), where);
        else if (text.is<std::string>() || text.is<double>()) p.text = text.is<std::string>() ? text.as<std::string>() : std::to_string(int64_t(text.as<double>()));
        else throw sol::error(where + ": a part is {text = ..} or {icon = ..}");
        p.color = colorOf(t["color"], hd::kHud, where);
        p.size = float(std::clamp(t.get_or("size", 1.0), 0.25, 4.0));
        p.value = float(std::clamp(t.get_or("value", 1.0), 0.0, 1.0));
        p.pulse = t.get_or("pulse", false);
        p.length = float(std::clamp(t.get_or("length", 0.0), 0.0, 30.0));
        if (sol::object al = t["align"]; al.is<std::string>()) {
            const std::string a = al.as<std::string>();
            if (a == "left") p.align = 0;
            else if (a == "center") p.align = 1;
            else if (a == "right") p.align = 2;
            else throw sol::error(where + ": align \"" + a + "\" (left, center, right)");
        }
    } else {
        throw sol::error(where + ": a part is text or {text = ..} / {icon = ..}");
    }
    if (p.text.size() > kMaxText) p.text.resize(kMaxText);
    return p;
}

void openPanel(const std::string& id, sol::table def) {
    if (id.empty() || id.size() > 64) throw sol::error("hud.panel: a panel needs a name (up to 64 characters)");
    hd::Panel v;
    v.mod = currentMod();
    v.id = id;
    if (sol::object a = def["anchor"]; a.is<std::string>()) {
        v.anchor = a.as<std::string>();
        if (std::find(std::begin(kAnchors), std::end(kAnchors), v.anchor) == std::end(kAnchors))
            throw sol::error("hud.panel: anchor \"" + v.anchor + "\" (top_left, top, top_right, left, center, right, bottom_left, bottom, bottom_right)");
    }
    v.x = float(std::clamp(def.get_or("x", double(v.x)), -640.0, 640.0));
    v.y = float(std::clamp(def.get_or("y", double(v.y)), -448.0, 448.0));
    v.scale = float(std::clamp(def.get_or("scale", 1.0), 0.25, 4.0));
    v.alpha = float(std::clamp(def.get_or("alpha", 1.0), 0.0, 1.0));
    v.box = def.get_or("box", true);
    v.cutscene = def.get_or("cutscene", false);
    if (sol::object al = def["align"]; al.is<std::string>()) {
        v.align = al.as<std::string>();
        if (v.align != "left" && v.align != "center" && v.align != "right")
            throw sol::error("hud.panel: align \"" + v.align + "\" (left, center, right)");
    }
    v.border = colorOf(def["border"], 0, "hud.panel border");
    v.columns = def.get_or("columns", false);
    if (sol::object fo = def["font"]; fo.valid() && fo != sol::lua_nil) {
        if (!fo.is<std::string>()) throw sol::error("hud.panel: font is a file in the mod's fonts folder (\"fonts/x.ttf\")");
        std::string f = fo.as<std::string>();
        const std::string key = hd::fontKey(::rt::level::utf8Of(modDir(v.mod).filename()) + "/" + f);
        const auto it = hd::s_fontsLoaded ? hd::s_fonts.find(key) : hd::s_fonts.end();
        if (it == hd::s_fonts.end())
            throw sol::error("hud.panel: font \"" + fo.as<std::string>() + "\" not found (a .ttf / .otf in the mod's fonts folder, read when the game starts)");
        v.font = it->second;
    }
    sol::object rows = def["rows"];
    if (!rows.is<sol::table>()) throw sol::error("hud.panel: rows is a list of rows (each a list of parts)");
    for (auto& kv : rows.as<sol::table>()) {
        if (v.rows.size() >= kMaxRows) throw sol::error("hud.panel: 12 rows at most");
        const std::string where = "hud.panel row " + std::to_string(v.rows.size() + 1);
        std::vector<hd::Part> row;
        bool span = false;
        if (kv.second.is<std::string>()) {
            row.push_back(partOf(kv.second, where));
        } else if (kv.second.is<sol::table>()) {
            sol::table r = kv.second.as<sol::table>();
            span = r.get_or("span", false);
            // a single part ({text = ..} / {icon = ..}) or a list of them
            if (r["text"].valid() || r["icon"].valid()) row.push_back(partOf(kv.second, where));
            else
                for (auto& p : r) {
                    if (p.first.get_type() != sol::type::number) continue;  // (span = true etc.)
                    if (row.size() >= kMaxParts) throw sol::error(where + ": 16 parts at most");
                    row.push_back(partOf(p.second, where));
                }
        } else {
            throw sol::error(where + ": a row is text, a part or a list of parts");
        }
        v.rows.push_back(std::move(row));
        v.span.push_back(span ? 1 : 0);
    }
    std::lock_guard lk(hd::s_mu);
    for (hd::Panel& p : hd::s_panels)
        if (p.mod == v.mod && p.id == id) {
            p = std::move(v);
            return;
        }
    const size_t mine = size_t(std::count_if(hd::s_panels.begin(), hd::s_panels.end(), [&](const hd::Panel& p) { return p.mod == v.mod; }));
    if (mine >= kMaxPerMod) throw sol::error("hud.panel: 8 panels per mod at most");
    if (hd::s_panels.size() >= kMaxPanels) throw sol::error("hud.panel: too many panels on the HUD");
    hd::s_panels.push_back(std::move(v));
}

constexpr size_t kMaxBars = 64, kMaxBarsPerMod = 32;
void openBar(const std::string& id, sol::table def) {
    if (id.empty() || id.size() > 64) throw sol::error("hud.world_bar: a bar needs a name (up to 64 characters)");
    hd::WorldBar b;
    b.mod = currentMod();
    b.id = id;
    const char* axes[] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++) {
        sol::object o = def[axes[i]];
        if (!o.is<double>() || !std::isfinite(o.as<double>())) throw sol::error(std::string("hud.world_bar: ") + axes[i] + " (the world point) is a number");
        b.pos[i] = float(o.as<double>());
    }
    const double v = def.get_or("value", 1.0);
    b.value = float(std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0);
    b.color = colorOf(def["color"], 0, "hud.world_bar color");
    b.width = float(std::clamp(def.get_or("width", 40.0), 4.0, 320.0));
    b.range = float(std::clamp(def.get_or("range", 0.0), 0.0, 1e6));
    b.cutscene = def.get_or("cutscene", false);
    if (sol::object l = def["label"]; l.is<std::string>()) b.label = l.as<std::string>().substr(0, kMaxText);
    b.bar = def.get_or("bar", true);
    std::lock_guard lk(hd::s_mu);
    for (hd::WorldBar& o : hd::s_bars)
        if (o.mod == b.mod && o.id == id) {
            o = std::move(b);
            return;
        }
    const size_t mine = size_t(std::count_if(hd::s_bars.begin(), hd::s_bars.end(), [&](const hd::WorldBar& o) { return o.mod == b.mod; }));
    if (mine >= kMaxBarsPerMod) throw sol::error("hud.world_bar: 32 bars per mod at most");
    if (hd::s_bars.size() >= kMaxBars) throw sol::error("hud.world_bar: too many bars");
    hd::s_bars.push_back(std::move(b));
}
}  // namespace

void bind(sol::state& lua) {
    sol::table hud = lua["hud"].get_type() == sol::type::table ? lua["hud"].get<sol::table>() : lua.create_named_table("hud");
    // hud.panel(name, def): opens or changes this mod's panel of that name
    hud["panel"] = [](const std::string& id, sol::table def) { openPanel(id, def); };
    // hud.close_panel([name]): that panel goes (no name: every panel of this mod)
    hud["close_panel"] = [](sol::optional<std::string> id) {
        const int m = currentMod();
        std::lock_guard lk(hd::s_mu);
        std::erase_if(hd::s_panels, [&](const hd::Panel& p) { return p.mod == m && (!id || p.id == *id); });
    };
    // hud.is_panel_open(name) -> true while this mod's panel of that name is up (it may be hidden: paused, cutscene)
    // game.is_hud_shown() -> true while mod GUIs may show (the player's HUD does); game.cutscene() -> a movie cutscene plays
    sol::table game = lua["game"].get_type() == sol::type::table ? lua["game"].get<sol::table>() : lua.create_named_table("game");
    game["is_hud_shown"] = []() { return rt::hudui::shown(false); };
    game["cutscene"] = []() { return rt::hudui::cutscene(); };
    // hud.set_radar([on]) -> shown: hides (false) or shows (true) the game's radar; no argument: only asks. Back on when
    // the mods reload (Rogue Elites' no-radar rule, 2026-12-06)
    ::rt::lua::getSet(hud, "radar", [](sol::optional<bool> on) {
        if (on) hd::s_radarHidden = !*on;
        return !hd::s_radarHidden.load();
    });
    // hud.set_cockpit_only([on]) -> on: the game's HUD only in the cockpit view (the outside views draw none of it); no
    // argument: only asks. Off again when the mods reload
    ::rt::lua::getSet(hud, "cockpit_only", [](sol::optional<bool> on) {
        if (on) hd::s_cockpitOnly = *on;
        return hd::s_cockpitOnly.load();
    });
    // hud.toast(text): the short message the game's own swaps and the debug keys show (gfx::toast; none over a
    // cutscene). Added 2026-12-08 for the rs1_crafts mod
    hud["toast"] = [](const std::string& text) { rt::gfx::toast(text.substr(0, 120)); };
    // hud.world_bar(name, def): opens or moves this mod's bar of that name over a world point; hud.close_world_bar([name])
    hud["world_bar"] = [](const std::string& id, sol::table def) { openBar(id, def); };
    hud["close_world_bar"] = [](sol::optional<std::string> id) {
        const int m = currentMod();
        std::lock_guard lk(hd::s_mu);
        std::erase_if(hd::s_bars, [&](const hd::WorldBar& b) { return b.mod == m && (!id || b.id == *id); });
    };
    hud["is_panel_open"] = [](const std::string& id) {
        const int m = currentMod();
        std::lock_guard lk(hd::s_mu);
        return std::any_of(hd::s_panels.begin(), hd::s_panels.end(), [&](const hd::Panel& p) { return p.mod == m && p.id == id; });
    };
}

void reset() {
    hd::s_radarHidden = false;
    hd::s_cockpitOnly = false;
    std::lock_guard lk(hd::s_mu);
    hd::s_panels.clear();
    hd::s_bars.clear();
}

void frame(bool inMission) {
    // the HUD rule (hud_panels.h). Craft state +0x370: 0 flying, 1 destroyed, 2 dead, 3 docking, 4 undocking,
    // 5 docked, 6 out of bounds, 7 cutscene, 8 respawn fly-in (debug overlay FINDINGS).
    const u32 craft = pk32(gaddr::kPlayer);
    const u32 gs = pk32(gaddr::kGameState);  // 0 play, 1 loading / cutscene, 2 paused, 3 front end
    const u32 st = guestPtr(craft) ? pk32(craft + 0x370) : 0xFFFFFFFFu;
    const bool sceneFlag = (pk32(gaddr::kWingmen + 0x10) >> 24) != 0;  // (+0x10 byte: WingmenSetCutscene?)
    const bool sceneState = st == 3 || st == 4 || st == 5 || st == 7;
    // (a custom cutscene counts too, with or without a craft: cutscene.cpp)
    const bool cut = inMission && ((guestPtr(craft) && (sceneFlag || sceneState || gs == 1)) || rt::cutscene::playing());
    const bool playerOk = st == 0 || sceneState;  // (1, 2, 6, 8: dying, dead, out of bounds, respawning)
    const bool was = hd::s_play.load(), wasCut = hd::s_cutscene.load();
    // (a custom level in edit mode has no craft: mod GUIs show there)
    hd::s_play = inMission && (guestPtr(craft) ? playerOk : rt::playmode::inLevel()) && gs != 2 && gs != 3;
    hd::s_cutscene = cut;
    // (a screen covering the game's pause, ext::pauseCovered, is the pause without its texts: its window shows there)
    hd::s_blocked = inMission && ((gs == 2 && !rt::ext::pauseCovered()) || st == 1 || st == 2 || st == 6 || st == 8);
    hd::s_fade = std::clamp(rt::modui::hudFade(), 0.f, 1.f);
    if (inMission && (was != hd::s_play.load() || wasCut != cut))
        log("mod GUIs: %s (game state %u, craft state %d, scene flag %d)", !hd::s_play ? "hidden" : cut ? "cutscene only" : "shown",
            gs, int(st), int(sceneFlag));
    std::lock_guard lk(hd::s_mu);
    if (!inMission) {
        hd::s_panels.clear();
        hd::s_bars.clear();
        return;
    }
    std::erase_if(hd::s_panels, [](const hd::Panel& p) { return p.mod >= 0 && modFailed(p.mod); });
    std::erase_if(hd::s_bars, [](const hd::WorldBar& b) { return b.mod >= 0 && modFailed(b.mod); });
}
}  // namespace lua::hudui

// --- render thread ---------------------------------------------------------------------------------------------
namespace hudui {
namespace hd = detail;
bool radarHidden() { return hd::s_radarHidden.load(); }
bool cockpitOnly() { return hd::s_cockpitOnly.load(); }
namespace {
ImU32 fade(ImU32 c, float a) {
    const float al = float((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.f, 1.f);
    return (c & 0x00FFFFFFu) | (u32(al) << IM_COL32_A_SHIFT);
}

// a bar's / laser gauge's length in icon sizes (length = 0: bar 4, laser 8)
float barLen(const hd::Part& q) { return q.length > 0.f ? q.length : q.icon == hd::Icon::Laser ? 8.f : 4.f; }

// icon = "laser" (2026-12-20, B-wing focus cannon part 2): a small laser-tube gauge, x0 its left end, s the icon size,
// len icon sizes long. A dark tube with ticks every 10 %; the filled part glows in its colour with a white-hot core and
// a bright head; it shimmers gently while it moves
void laserGauge(ImDrawList* dl, float x0, float cy, float s, float len, float value, ImU32 col, float A, float ui, float t) {
    const float w = s * len, h = s * 0.34f, r = h;
    const ImVec2 a(x0, cy - h), b(x0 + w, cy + h);
    const int cr = int((col >> IM_COL32_R_SHIFT) & 0xFF), cg = int((col >> IM_COL32_G_SHIFT) & 0xFF), cb = int((col >> IM_COL32_B_SHIFT) & 0xFF);
    const auto c = [&](float k, float al) { return IM_COL32(cr, cg, cb, int(std::clamp(al, 0.f, 1.f) * 255.f * A * k)); };
    dl->AddRectFilled(ImVec2(a.x - 1.f * ui, a.y - 1.f * ui), ImVec2(b.x + 1.f * ui, b.y + 1.f * ui), IM_COL32(0, 0, 0, int(150 * A)), r + 1.f * ui);
    dl->AddRectFilled(a, b, IM_COL32(int(cr * 0.18f), int(cg * 0.18f), int(cb * 0.18f), int(200 * A)), r);
    const float fx = x0 + w * std::clamp(value, 0.f, 1.f);
    if (value > 0.003f) {
        for (int g = 3; g >= 1; g--) {  // the glow round the filled part, widest faintest
            const float e = h * 0.55f * g;
            dl->AddRectFilled(ImVec2(a.x - e * 0.3f, a.y - e), ImVec2(fx + e * 0.3f, b.y + e), c(1.f, 0.10f), r + e);
        }
        dl->AddRectFilled(a, ImVec2(std::max(fx, a.x + 2.f * r), b.y), c(1.f, 0.95f), r);
        const float shim = 0.75f + 0.25f * std::sin(t * 23.f) * std::sin(t * 7.f);
        dl->AddRectFilled(ImVec2(a.x + r * 0.5f, cy - h * 0.28f), ImVec2(std::max(fx - r * 0.5f, a.x + r), cy + h * 0.28f),
                          IM_COL32(255, 240, 230, int(230 * A * shim)), h * 0.28f);
        dl->AddCircleFilled(ImVec2(fx, cy), h * 1.9f, c(1.f, 0.25f));
        dl->AddCircleFilled(ImVec2(fx, cy), h * 1.05f, IM_COL32(255, 245, 240, int(235 * A)));
    }
    for (int i = 1; i < 10; i++) {  // ticks every 10 %
        const float x = x0 + w * i / 10.f;
        dl->AddLine(ImVec2(x, a.y + h * 0.25f), ImVec2(x, b.y - h * 0.25f), IM_COL32(0, 0, 0, int((i == 5 ? 150 : 90) * A)), 1.f * ui);
    }
    dl->AddRect(a, b, c(1.f, 0.55f), r, 0, 1.f * ui);
}

void icon(ImDrawList* dl, hd::Icon kind, ImVec2 c, float s, float value, ImU32 col, ImU32 shade, float ui, float len = 4.f) {
    const float h = s * 0.5f;
    switch (kind) {
    case hd::Icon::Chevron: {  // a small craft seen from above: a delta, nose up, notched tail
        const ImVec2 nose(c.x, c.y - h), l(c.x - h, c.y + h), r(c.x + h, c.y + h), n(c.x, c.y + h * 0.35f);
        const ImVec2 off(1.f * ui, 1.f * ui);
        dl->AddTriangleFilled(ImVec2(nose.x + off.x, nose.y + off.y), ImVec2(l.x + off.x, l.y + off.y), ImVec2(n.x + off.x, n.y + off.y), shade);
        dl->AddTriangleFilled(ImVec2(nose.x + off.x, nose.y + off.y), ImVec2(n.x + off.x, n.y + off.y), ImVec2(r.x + off.x, r.y + off.y), shade);
        dl->AddTriangleFilled(nose, l, n, col);
        dl->AddTriangleFilled(nose, n, r, col);
        break;
    }
    case hd::Icon::Dot:
        dl->AddCircleFilled(c, h * 0.8f + 1.f * ui, shade, 16);
        dl->AddCircleFilled(c, h * 0.8f, col, 16);
        break;
    case hd::Icon::Ring:
        dl->AddCircle(c, h * 0.8f, shade, 20, 3.f * ui);
        dl->AddCircle(c, h * 0.8f, col, 20, 1.6f * ui);
        break;
    case hd::Icon::Diamond:
        dl->AddQuadFilled(ImVec2(c.x, c.y - h - 1.f * ui), ImVec2(c.x + h + 1.f * ui, c.y), ImVec2(c.x, c.y + h + 1.f * ui), ImVec2(c.x - h - 1.f * ui, c.y), shade);
        dl->AddQuadFilled(ImVec2(c.x, c.y - h), ImVec2(c.x + h, c.y), ImVec2(c.x, c.y + h), ImVec2(c.x - h, c.y), col);
        break;
    case hd::Icon::Cross: {
        const float k = h * 0.75f;
        dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), shade, 3.4f * ui);
        dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), shade, 3.4f * ui);
        dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), col, 1.8f * ui);
        dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), col, 1.8f * ui);
        break;
    }
    case hd::Icon::Bar: {  // 4 icon sizes wide (length)
        const ImVec2 a(c.x - h, c.y - h * 0.35f), b(c.x - h + s * len, c.y + h * 0.35f);
        dl->AddRectFilled(a, b, shade);
        dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * value, b.y), col);
        dl->AddRect(a, b, fade(col, 0.6f), 0.f, 0, 1.f * ui);
        break;
    }
    default: break;
    }
}

// the world bars (hud.world_bar): each projected with the flight camera, as the wingman lock icon
// (wingman_cmd.cpp)
void drawBars(ImDrawList* dl, float ui, const std::vector<hd::WorldBar>& bars) {
    mouse::View v;
    if (!mouse::view(v) || !v.valid) return;
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
    const float pw = v.aspect > 0.3f ? std::min(W, H * v.aspect) : W, ph = v.aspect > 0.3f ? pw / v.aspect : H;
    const float ox = (W - pw) * 0.5f, oy = (H - ph) * 0.5f, k = ph / 448.f;
    ImFont* font = ImGui::GetFont();
    for (const hd::WorldBar& b : bars) {
        if (!hudui::shown(b.cutscene)) continue;
        const float A = hudui::fade();
        if (A <= 0.01f) continue;
        const float d[3] = {b.pos[0] - v.eye[0], b.pos[1] - v.eye[1], b.pos[2] - v.eye[2]};
        if (b.range > 0.f && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > b.range * b.range) continue;
        const float cam[3] = {d[0] * v.right[0] + d[1] * v.right[1] + d[2] * v.right[2], d[0] * v.up[0] + d[1] * v.up[1] + d[2] * v.up[2],
                              d[0] * v.back[0] + d[1] * v.back[1] + d[2] * v.back[2]};
        float clip[4];
        for (int r = 0; r < 4; r++) clip[r] = v.proj[r * 4] * cam[0] + v.proj[r * 4 + 1] * cam[1] + v.proj[r * 4 + 2] * cam[2] + v.proj[r * 4 + 3];
        if (clip[3] <= 0.f) continue;  // (behind the camera)
        const float nx = clip[0] / clip[3], ny = clip[1] / clip[3];
        if (std::fabs(nx) > 1.1f || std::fabs(ny) > 1.1f) continue;
        const float x = ox + (nx * 0.5f + 0.5f) * pw, y = oy + (0.5f - ny * 0.5f) * ph;
        if (!b.bar) {  // (a floating name only: centred on the point, its colour or white, a dark shadow)
            if (b.label.empty()) continue;
            const float fs = 13.f * k;
            const ImVec2 ts = font->CalcTextSizeA(fs, 1e9f, 0.f, b.label.c_str());
            const ImVec2 at(x - ts.x * 0.5f, y - ts.y * 0.5f);
            const ImU32 tc = b.color ? b.color : IM_COL32(232, 236, 226, 255);
            dl->AddText(font, fs, ImVec2(at.x + 1.5f * ui, at.y + 1.5f * ui), IM_COL32(0, 0, 0, int(200 * A)), b.label.c_str());
            dl->AddText(font, fs, at, fade(tc, A), b.label.c_str());
            continue;
        }
        const float w = b.width * k, h = std::max(3.f * ui, 4.f * k);
        const float bx0 = x - w * 0.5f, bx1 = x + w * 0.5f, by0 = y - h * 0.5f, by1 = y + h * 0.5f;
        const float frac = std::clamp(b.value, 0.f, 1.f);
        const ImU32 bc = b.color ? b.color : frac > 0.6f ? IM_COL32(70, 220, 90, 240) : frac > 0.3f ? IM_COL32(235, 200, 60, 240) : IM_COL32(235, 70, 60, 240);
        const float o = 1.f * ui;
        dl->AddRectFilled(ImVec2(bx0 - o, by0 - o), ImVec2(bx1 + o, by1 + o), IM_COL32(0, 0, 0, int(170 * A)));
        dl->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx1, by1), IM_COL32(60, 60, 60, int(200 * A)));
        if (frac > 0.f) dl->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + (bx1 - bx0) * frac, by1), fade(bc, A));
        if (!b.label.empty()) {
            const float fs = 9.f * k;
            const ImVec2 ts = font->CalcTextSizeA(fs, 1e9f, 0.f, b.label.c_str());
            const ImVec2 at(x - ts.x * 0.5f, by0 - o - 2.f * ui - ts.y);
            dl->AddText(font, fs, ImVec2(at.x + 1.f * ui, at.y + 1.f * ui), IM_COL32(0, 0, 0, int(170 * A)), b.label.c_str());
            dl->AddText(font, fs, at, fade(IM_COL32(232, 236, 226, 255), A), b.label.c_str());
        }
    }
}
}  // namespace

namespace {
std::atomic<bool> s_clean{false};  // the clean view (cleanView)
}  // namespace
bool cleanView() { return s_clean.load(std::memory_order_relaxed); }
void setCleanView(bool on) {
    if (s_clean.exchange(on) != on) logf("hud", "clean view %s", on ? "on: every overlay hidden" : "off");
}
bool shown(bool cutsceneOk) { return hd::s_play.load() && (cutsceneOk || !hd::s_cutscene.load()); }
bool cutscene() { return hd::s_cutscene.load(); }
bool windowShown(bool cutsceneOk) { return !hd::s_blocked.load() && (cutsceneOk || !hd::s_cutscene.load()); }
float fade() { return hd::s_cutscene.load() ? 1.f : hd::s_fade.load(); }

void loadModFonts() {
    namespace fs = std::filesystem;
    // the letters baked: Latin with its accents, Greek, Cyrillic, and Japanese (kana and the common kanji)
    static ImVector<ImWchar> ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder b;
        ImGuiIO& io = ImGui::GetIO();
        b.AddRanges(io.Fonts->GetGlyphRangesDefault());
        static const ImWchar more[] = {0x0100, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x1E00, 0x1EFF, 0x2000, 0x206F, 0};
        b.AddRanges(more);
        b.AddRanges(io.Fonts->GetGlyphRangesJapanese());
        b.BuildRanges(&ranges);
    }
    constexpr size_t kMaxFonts = 4;                 // a mod
    constexpr std::uintmax_t kMaxBytes = 24u << 20; // a font file
    std::error_code ec;
    for (const fs::path& root : modlist::roots()) {
        for (const auto& mod : fs::directory_iterator(root, ec)) {
            const fs::path dir = mod.path() / "fonts";
            if (!fs::is_directory(dir, ec)) continue;
            size_t n = 0;
            for (const auto& f : fs::directory_iterator(dir, ec)) {
                std::string ext = ::rt::level::utf8Of(f.path().extension());
                for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                if (!f.is_regular_file(ec) || (ext != ".ttf" && ext != ".otf")) continue;
                const std::string key = hd::fontKey(::rt::level::utf8Of(mod.path().filename()) + "/fonts/" + ::rt::level::utf8Of(f.path().filename()));
                if (hd::s_fonts.count(key)) continue;  // (the same mod in both mods folders: the first)
                if (n >= kMaxFonts || f.file_size(ec) > kMaxBytes) {
                    logf("hud", "mod font %s skipped (4 fonts a mod, 24 MB a font)", ::rt::level::utf8Of(f.path()).c_str());
                    continue;
                }
                ImFontConfig cfg;
                cfg.OversampleH = 1;  // (a big atlas otherwise: the Japanese ranges)
                ImFont* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(::rt::level::utf8Of(f.path()).c_str(), 34.f, &cfg, ranges.Data);
                if (!font) {
                    logf("hud", "mod font %s could not be read", ::rt::level::utf8Of(f.path()).c_str());
                    continue;
                }
                hd::s_fonts[key] = font, n++;
                logf("hud", "mod font %s", key.c_str());
            }
        }
    }
    hd::s_fontsLoaded = true;
}

void draw(ImDrawList* dl, float ui) {
    if (!hd::s_play.load()) return;
    std::vector<hd::Panel> panels;
    std::vector<hd::WorldBar> bars;
    {
        std::lock_guard lk(hd::s_mu);
        if (hd::s_panels.empty() && hd::s_bars.empty()) return;
        panels = hd::s_panels;
        bars = hd::s_bars;
    }
    if (!bars.empty()) drawBars(dl, ui, bars);  // (under the panels)
    if (panels.empty()) return;
    // the game's picture (as the lock icon: the flight camera's aspect, centred), 640 x 448 HUD units
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
    mouse::View v;
    const float aspect = mouse::view(v) && v.valid && v.aspect > 0.3f ? v.aspect : W / H;
    const float pw = std::min(W, H * aspect), ph = pw / aspect;
    const float ox = (W - pw) * 0.5f, oy = (H - ph) * 0.5f, k = ph / 448.f;
    ImFont* const appFont = ImGui::GetFont();
    using clock = std::chrono::steady_clock;
    static const auto t0 = clock::now();
    const float t = std::chrono::duration<float>(clock::now() - t0).count();
    const float pulse = 0.55f + 0.45f * std::cos(t * 6.2832f * 1.6f);

    for (const hd::Panel& p : panels) {
        if (!shown(p.cutscene)) continue;
        const float s = k * p.scale;
        const float fs = 10.f * s, gap = 4.f * s, pad = 4.f * s, rowGap = 2.f * s;
        ImFont* const font = p.font ? p.font : appFont;
        // measure (columns: part i of every row that isn't a span row gets the widest part i's width)
        auto partW = [&](const hd::Part& q) {
            const float qs = fs * q.size;
            return q.icon == hd::Icon::None ? font->CalcTextSizeA(qs, 1e9f, 0.f, q.text.c_str()).x
                   : q.icon == hd::Icon::Bar || q.icon == hd::Icon::Laser ? qs * 0.8f * barLen(q)
                                             : qs * 0.8f;
        };
        auto inCols = [&](size_t r) { return p.columns && !(r < p.span.size() && p.span[r]); };
        std::vector<float> colW;
        for (size_t r = 0; r < p.rows.size(); r++)
            if (inCols(r)) {
                if (colW.size() < p.rows[r].size()) colW.resize(p.rows[r].size(), 0.f);
                for (size_t i = 0; i < p.rows[r].size(); i++) colW[i] = std::max(colW[i], partW(p.rows[r][i]));
            }
        std::vector<float> rowW, rowH;
        float boxW = 0, boxH = 0;
        for (size_t r = 0; r < p.rows.size(); r++) {
            const auto& row = p.rows[r];
            float w = 0, h = 0;
            for (size_t i = 0; i < row.size(); i++) {
                w += (inCols(r) ? colW[i] : partW(row[i])) + (i ? gap : 0.f);
                h = std::max(h, fs * row[i].size);
            }
            rowW.push_back(w), rowH.push_back(h);
            boxW = std::max(boxW, w);
            boxH += h + (rowH.size() > 1 ? rowGap : 0.f);
        }
        boxW += pad * 2, boxH += pad * 2;
        // place: the anchor's corner / edge of the picture, x / y inward from it
        const std::string& a = p.anchor;
        const bool right = a.find("right") != std::string::npos, left = a.find("left") != std::string::npos;
        const bool bottom = a.find("bottom") != std::string::npos, top = a.find("top") != std::string::npos;
        float x = left ? ox + p.x * k : right ? ox + pw - p.x * k - boxW : ox + (pw - boxW) * 0.5f + p.x * k;
        float y = top ? oy + p.y * k : bottom ? oy + ph - p.y * k - boxH : oy + (ph - boxH) * 0.5f + p.y * k;
        x = std::clamp(x, 0.f, std::max(0.f, W - boxW)), y = std::clamp(y, 0.f, std::max(0.f, H - boxH));
        const float A = p.alpha * fade();
        if (A <= 0.01f) continue;
        if (p.box) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + boxW, y + boxH), IM_COL32(0, 0, 0, int(110 * A)), 2.f * s);
        if (p.border) dl->AddRect(ImVec2(x, y), ImVec2(x + boxW, y + boxH), fade(p.border, 0.7f * A), 2.f * s, 0, 1.f * ui);
        const ImU32 shade = IM_COL32(0, 0, 0, int(170 * A));
        float ry = y + pad;
        for (size_t r = 0; r < p.rows.size(); r++) {
            float rx = x + pad;
            if (right) rx = x + boxW - pad - rowW[r];  // (rows hug the anchor's side)
            if (p.align == "left") rx = x + pad;
            else if (p.align == "center") rx = x + (boxW - rowW[r]) * 0.5f;
            else if (p.align == "right") rx = x + boxW - pad - rowW[r];
            for (size_t i = 0; i < p.rows[r].size(); i++) {
                const hd::Part& q = p.rows[r][i];
                if (i) rx += gap;
                // in a column: the part sits left / centred / right in its column's width, then rx moves past it
                float slotEnd = -1.f;
                if (inCols(r)) {
                    const float w = partW(q);
                    slotEnd = rx + colW[i];
                    if (q.align == 1) rx += (colW[i] - w) * 0.5f;
                    else if (q.align == 2) rx += colW[i] - w;
                }
                const float qs = fs * q.size;
                const ImU32 col = fade(q.color, A * (q.pulse ? pulse : 1.f));
                const float cy = ry + rowH[r] * 0.5f;
                if (q.icon == hd::Icon::None) {
                    const float tw = font->CalcTextSizeA(qs, 1e9f, 0.f, q.text.c_str()).x;
                    const ImVec2 at(rx, cy - qs * 0.5f);
                    dl->AddText(font, qs, ImVec2(at.x + 1.f * ui, at.y + 1.f * ui), shade, q.text.c_str());
                    dl->AddText(font, qs, at, col, q.text.c_str());
                    rx += tw;
                } else if (q.icon == hd::Icon::Laser) {
                    const float is = qs * 0.8f;
                    laserGauge(dl, rx, cy, is, barLen(q), q.value, fade(q.color, A), A, ui, t);
                    rx += is * barLen(q);
                } else {
                    const float is = qs * 0.8f;
                    icon(dl, q.icon, ImVec2(rx + is * 0.5f, cy), is, q.value, col, shade, ui, barLen(q));
                    rx += q.icon == hd::Icon::Bar ? is * barLen(q) : is;
                }
                if (slotEnd >= 0.f) rx = slotEnd;
            }
            ry += rowH[r] + rowGap;
        }
    }
}
}  // namespace hudui
}  // namespace rt
