// In-game settings menu: Dear ImGui (through Aurora), drawn over the game's frame. F1 or the
// controller's Back/Select button (the GameCube pad has none, so the game never sees it) opens
// and closes it - Back when it is let go without another button pressed meanwhile, since Back
// also starts the save state hotkeys (Back + RB); Escape or the controller's B closes it. While
// it is open the game sees idle controllers (input.cpp, which also keeps buttons held when it
// closes from the game).
//
// Tabs run along the top: LB / RB (Q / E, Tab) switch them. The d-pad or the left stick (arrow
// keys) moves through a page's rows and left / right changes the selected value; A (Enter)
// toggles or picks, X (Delete) clears a binding. The mouse works everywhere too.
//
// The look: a holo-display over a starfield - a chamfered navy panel with glowing gold edges,
// corner brackets and scanlines, Star Wars crawl gold for titles, the radar's amber for
// highlights, Bahnschrift (Windows' DIN-style face) for type.
#include "../coop.h"
#include "../coop_menu.h"
#include "../coop_net.h"
#include "gx_bridge.h"
#include "fog_volume.h"
#include "menu_rows.h"
#include "mod_tray.h"
#include "../ext.h"
#include "../mod_ui.h"
#include "../scene_graph.h"
#include "../card_icons.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <aurora/aurora.h>
#include <aurora/gfx.h>
#include <aurora/input.hpp>
#include <aurora/pad.hpp>
#include <dolphin/gx/GXAurora.h>
#include <dolphin/vi.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../hotkeys.h"
#include "../hw/musyx_dsp.h"
#include "../mods.h"
#include "../mod_list.h"
#include "../game_paths.h"
#include "../mod_config.h"
#include "../mod_package.h"
#include "../achievements.h"
#include "../cpu_speed.h"
#include "../discord.h"
#include "../update.h"
#include "../gyro.h"
#include "../mouse_flight.h"
#include "../wingman_hud.h"
#include "../target_comp.h"
#include "../hud_panels.h"
#include "../nav.h"
#include "../award_screen.h"
#include "../lang.h"
#include "../cutscene.h"
#include "../cam_keys.h"
#include "../camera_api.h"
#include "../free_cam.h"
#include "../hangar_bay.h"
#include "../terrain.h"
#include "../gfx_settings.h"
#include "../tunables.h"
#include "../runtime.h"
#include "../save_sync.h"
#include "../game_addrs.h"
#include "../savestate.h"
#include "../settings.h"

// (lua_core.h, without sol2 here: the in-game MODS page's RELOAD MODS row)
namespace rt::lua {
void requestReload();
}

namespace rt::gfx {
namespace {

// ---------------------------------------------------------------------------------------
// theme
// ---------------------------------------------------------------------------------------
constexpr ImU32 kGold = IM_COL32(255, 214, 70, 255);    // the crawl's yellow
constexpr ImU32 kAmber = IM_COL32(255, 150, 40, 255);   // the radar frame
constexpr ImU32 kHolo = IM_COL32(110, 205, 255, 255);   // hologram blue
constexpr ImU32 kText = IM_COL32(226, 233, 245, 255);
constexpr ImU32 kDim = IM_COL32(128, 146, 176, 255);
constexpr ImU32 kPanelTop = IM_COL32(10, 20, 40, 238);
constexpr ImU32 kPanelBottom = IM_COL32(2, 5, 13, 246);
constexpr ImU32 kFrame = IM_COL32(13, 28, 54, 235);

ImU32 alpha(ImU32 c, int a) { return (c & ~IM_COL32_A_MASK) | (ImU32(std::clamp(a, 0, 255)) << IM_COL32_A_SHIFT); }

// The co-op partner's locator: a solid arrow pointing down at tip, turning about its upright axis and seen a little from
// above, each side lit by how it faces. size: pixels for one unit of it; it is kLocatorHeight units high.
constexpr float kLocatorHeight = 2.2f;
void drawLocator(ImDrawList* dl, ImVec2 tip, float size, float turn, ImU32 col) {
    struct P {
        float x, y, z;
    };
    constexpr float kTilt = 0.35f;
    const float ct = std::cos(kTilt), st = std::sin(kTilt);
    const auto corner = [&](int k, float r, float y) {  // (a square's corner at that height, turned)
        const float a = turn + float(k) * 1.5707963f;
        return P{r * std::cos(a), y, r * std::sin(a)};
    };
    const auto face = [&](std::initializer_list<P> pts, P n) {  // n: outward
        const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        if (n.z * ct + n.y * st <= 0.f) return;  // (it faces away)
        const float lit = std::clamp(0.62f + 0.38f * (n.y * 0.6f - n.x * 0.5f + n.z * 0.6f) / len, 0.3f, 1.f);
        ImVec2 at[4];
        int count = 0;
        for (const P& p : pts) at[count++] = ImVec2(tip.x + p.x * size, tip.y - (p.y * ct - p.z * st) * size);
        float area = 0.f;
        for (int k = 0; k < count; k++) area += at[k].x * at[(k + 1) % count].y - at[(k + 1) % count].x * at[k].y;
        if (area < 0.f) std::reverse(at, at + count);  // (clockwise on the screen, as ImGui's fills want it)
        const auto shade = [&](int shift) { return int(float((col >> shift) & 0xFF) * lit); };
        dl->AddConvexPolyFilled(at, count, IM_COL32(shade(IM_COL32_R_SHIFT), shade(IM_COL32_G_SHIFT), shade(IM_COL32_B_SHIFT), 240));
        dl->AddPolyline(at, count, IM_COL32(0, 0, 0, 150), ImDrawFlags_Closed, std::max(1.f, size * 0.07f));
    };
    constexpr float kHead = 1.15f, kWide = 0.85f, kStem = 0.36f;
    const auto sides = [&](float r, float y0, float y1, bool point) {
        for (int k = 0; k < 4; k++) {
            const float a = turn + (float(k) + 0.5f) * 1.5707963f;
            const P n{std::cos(a), point ? -r * 0.7071f / (y1 - y0) : 0.f, std::sin(a)};
            if (point) face({{0.f, y0, 0.f}, corner(k, r, y1), corner(k + 1, r, y1)}, n);
            else face({corner(k, r, y0), corner(k, r, y1), corner(k + 1, r, y1), corner(k + 1, r, y0)}, n);
        }
        face({corner(0, r, y1), corner(1, r, y1), corner(2, r, y1), corner(3, r, y1)}, {0.f, 1.f, 0.f});
    };
    sides(kWide, 0.f, kHead, true);              // the head
    sides(kStem, kHead, kLocatorHeight, false);  // the stem, on it
}
ImVec4 vec(ImU32 c, float a = -1.f) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    if (a >= 0.f) v.w = a;
    return v;
}

ImFont* s_font = nullptr;      // body text
ImFont* s_fontBig = nullptr;   // titles
ImFont* s_fontGame = nullptr;  // overlays over the game: a condensed bold italic like its menus' (else s_font)
constexpr float kFontPx = 34.f, kBigPx = 72.f, kGameFontPx = 48.f;

void applyStyle() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.f;
    st.ChildRounding = 0.f;
    st.FrameRounding = 2.f;
    st.PopupRounding = 2.f;
    st.GrabRounding = 2.f;
    st.WindowBorderSize = 0.f;
    st.ChildBorderSize = 0.f;
    st.FrameBorderSize = 1.f;
    st.PopupBorderSize = 1.f;
    st.ScrollbarSize = 10.f;
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = vec(kText);
    c[ImGuiCol_TextDisabled] = vec(kDim);
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.03f, 0.07f, 0.14f, 0.98f);
    c[ImGuiCol_Border] = vec(kGold, 0.35f);
    c[ImGuiCol_FrameBg] = ImVec4(0.05f, 0.11f, 0.21f, 0.90f);
    c[ImGuiCol_FrameBgHovered] = vec(kHolo, 0.22f);
    c[ImGuiCol_FrameBgActive] = vec(kHolo, 0.35f);
    c[ImGuiCol_Button] = ImVec4(0.06f, 0.13f, 0.25f, 0.92f);
    c[ImGuiCol_ButtonHovered] = vec(kHolo, 0.30f);
    c[ImGuiCol_ButtonActive] = vec(kAmber, 0.65f);
    c[ImGuiCol_Header] = vec(kAmber, 0.22f);
    c[ImGuiCol_HeaderHovered] = vec(kHolo, 0.28f);
    c[ImGuiCol_HeaderActive] = vec(kAmber, 0.45f);
    c[ImGuiCol_CheckMark] = vec(kGold);
    c[ImGuiCol_SliderGrab] = vec(kAmber);
    c[ImGuiCol_Separator] = vec(kGold, 0.25f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.2f);
    c[ImGuiCol_ScrollbarGrab] = vec(kGold, 0.25f);
    c[ImGuiCol_ScrollbarGrabHovered] = vec(kGold, 0.45f);
    c[ImGuiCol_ScrollbarGrabActive] = vec(kAmber, 0.7f);
    c[ImGuiCol_NavCursor] = vec(kAmber);
    c[ImGuiCol_TextSelectedBg] = vec(kHolo, 0.35f);
}

// text with letter spacing (tracking) and an optional glow, at a size in pixels
void drawText(ImDrawList* dl, ImFont* font, float px, ImVec2 at, ImU32 col, const char* text, float tracking = 0.f,
              ImU32 glow = 0) {
    if (!font) font = ImGui::GetFont();
    auto pass = [&](ImVec2 p, ImU32 c) {
        for (const char* s = text; *s;) {
            char buf[5] = {*s++, 0};  // (a letter with an accent is more than one byte)
            for (int n = 1; n < 4 && (u8(*s) & 0xC0) == 0x80; n++) buf[n] = *s++;
            dl->AddText(font, px, p, c, buf);
            p.x += font->CalcTextSizeA(px, FLT_MAX, 0.f, buf).x + tracking;
        }
    };
    if (glow) {
        const float r = std::max(1.f, px * 0.05f);
        for (int i = 0; i < 8; i++) {
            const float a = float(i) * 0.785398f;
            pass(ImVec2(at.x + std::cos(a) * r, at.y + std::sin(a) * r), glow);
        }
    }
    pass(at, col);
}
float textWidth(ImFont* font, float px, const char* text, float tracking = 0.f) {
    if (!font) font = ImGui::GetFont();
    size_t n = 0;  // letters
    for (const char* s = text; *s; s++) n += (u8(*s) & 0xC0) != 0x80;
    return font->CalcTextSizeA(px, FLT_MAX, 0.f, text).x + tracking * float(n > 0 ? n - 1 : 0);
}

// a panel with two cut corners (top-left, bottom-right), a vertical gradient and a glowing edge
void panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 top, ImU32 bottom, ImU32 edge, float thick) {
    const ImVec2 pts[6] = {ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y - cut),
                           ImVec2(b.x - cut, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + cut)};
    const int start = dl->VtxBuffer.Size;
    dl->AddConvexPolyFilled(pts, 6, top);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, start, dl->VtxBuffer.Size, a, ImVec2(a.x, b.y), top, bottom);
    if (edge) {
        dl->AddPolyline(pts, 6, alpha(edge, 40), ImDrawFlags_Closed, thick * 5.f);
        dl->AddPolyline(pts, 6, alpha(edge, 70), ImDrawFlags_Closed, thick * 2.5f);
        dl->AddPolyline(pts, 6, edge, ImDrawFlags_Closed, thick);
    }
}

void brackets(ImDrawList* dl, ImVec2 a, ImVec2 b, float len, ImU32 col, float thick) {
    const float o = thick * 3.f;
    const ImVec2 tr[3] = {ImVec2(b.x - len, a.y - o), ImVec2(b.x + o, a.y - o), ImVec2(b.x + o, a.y + len)};
    const ImVec2 bl[3] = {ImVec2(a.x - o, b.y - len), ImVec2(a.x - o, b.y + o), ImVec2(a.x + len, b.y + o)};
    dl->AddPolyline(tr, 3, col, ImDrawFlags_None, thick);
    dl->AddPolyline(bl, 3, col, ImDrawFlags_None, thick);
}

// slowly drifting, twinkling stars behind the panel
void starfield(ImDrawList* dl, ImVec2 size, float t) {
    struct Star {
        float x, y, r, phase, speed;
    };
    static std::vector<Star> stars;
    if (stars.empty()) {
        u32 seed = 0x5EED2001;
        auto rnd = [&seed] {
            seed = seed * 1664525u + 1013904223u;
            return float(seed >> 8) / float(1 << 24);
        };
        for (int i = 0; i < 260; i++)
            stars.push_back({rnd(), rnd(), 0.4f + rnd() * rnd() * 1.6f, rnd() * 6.28f, 0.004f + rnd() * 0.012f});
    }
    const float scale = size.y / 1080.f;
    for (const Star& s : stars) {
        const float x = std::fmod(s.x + t * s.speed, 1.f) * size.x;
        const float tw = 0.55f + 0.45f * std::sin(t * 2.2f + s.phase);
        dl->AddCircleFilled(ImVec2(x, s.y * size.y), s.r * scale * (0.8f + 0.4f * tw), alpha(kText, int(200 * tw)), 8);
    }
}

// ---------------------------------------------------------------------------------------
// state
// ---------------------------------------------------------------------------------------
bool s_open = false;
bool s_focus = false;  // just opened: focus the window
// The launcher: this menu before the game boots (gx_bridge.cpp runLauncher), with the game's
// start on its first row; B / Esc / F1 / Back do not close it. s_launch: start was chosen.
bool s_launcher = false, s_launch = false;
u64 s_fpsFrames = 0, s_fpsTb = 0;
float s_fps = 0.f;
// automated runs: nobody's controller drives the menu (or opens it over a scripted test)
bool automatedRun() {
    static const bool automated = envFlag("R2_BACKGROUND") || envFlag("R2_HEADLESS") || getenv("R2_INPUT");
    return automated;
}
// R2_MENU_PAD_TEST=1 (automated runs): a virtual gamepad drives the menu (padSelfTest)
bool padTest() {
    static const bool on = envFlag("R2_MENU_PAD_TEST") && automatedRun();
    return on;
}

// GAME (start / reset, the disc, updates, Discord, Buy Me a Coffee in the launcher, quit) has its own tab since 2026-11-25 (issue #53;
// it was the top of DISPLAY): R2_MENU_SECTION numbers moved up by one from DISPLAY on.
enum Section { Game, Display, Gameplay, Audio, Controls, Cheats, Achievements, Mods, SectionCount };
const char* const kSectionNames[SectionCount] = {"GAME", "DISPLAY", "GAMEPLAY", "AUDIO", "CONTROLS", "CHEATS", "ACHIEVEMENTS", "MODS"};  // (logs)
const char* const kSectionKeys[SectionCount] = {"TAB_GAME",     "TAB_DISPLAY", "TAB_GAMEPLAY",     "TAB_AUDIO",
                                                "TAB_CONTROLS", "TAB_CHEATS",  "TAB_ACHIEVEMENTS", "TAB_MODS"};  // (menus\text)
int s_section = 0;
int s_rowSel[SectionCount] = {};    // each page's selected row
int s_rowCount[SectionCount] = {};  // the rows each page had when it was last drawn

// --- navigation: controllers and keyboard ------------------------------------------------
// The menu reads controllers itself: every gamepad SDL has open (Aurora opens each one as it
// connects). ImGui's SDL backend lists gamepads once and refreshes the list only on connection
// events, which Aurora's input router keeps from it, so a controller that showed up after
// startup (Steam Input's virtual pad, a wireless pad waking up) never reached the menu.
enum Nav { NavUp, NavDown, NavLeft, NavRight, NavAccept, NavBack, NavClear, NavPrevTab, NavNextTab, NavStart, NavCount };
struct NavKey {
    bool held = false;
    double next = 0.0;  // directions: when the held press repeats
};
NavKey s_navKey[NavCount];
bool s_nav[NavCount];    // this frame: pressed (or repeated, for directions)
bool s_padPress[NavCount] = {};  // this frame's controller presses, also while they are not for navigating (typing)
bool s_navFresh = true;  // just opened: buttons already held are not presses
bool s_usingPad = false; // the last input came from a controller (button hints)
bool s_usingTouch = false;  // ... from a touch screen (touchMenuEvent: the footer's hints)
float s_touchScroll = 0.f;  // a finger's drag: pixels the page moves (applied in the page window)
// that controller's type (the hints name a PlayStation controller's buttons): the last one
// pressed since the menu opened, else port 1's
SDL_GamepadType s_padType = SDL_GAMEPAD_TYPE_UNKNOWN;
bool s_padPsPressed = false;
// a button's name on that controller: Xbox, PlayStation, or Switch (its labels by position: the
// bottom face button is B, the right one A, L / R for the bumpers)
// A GameCube controller's labels for those positions: SDL's right face button is its X, the left
// one its B; L / R are the triggers' clicks (it has no bumpers but Z, which is RB). With
// gc_menu_b_back the menu's back / clear (Xbox B / X) are its own B / X (readPads).
bool s_gcConnected = false;  // a GameCube controller is connected (readPads; its row on Controls)
const char* gameCubeName(const char* xbox) {
    static const std::pair<const char*, const char*> kNames[] = {{"B", "X"}, {"X", "B"}, {"LB", "L"}, {"RB", "R"}, {"LB / RB", "L / R"}};
    const bool byLabel = settings::get().gcMenuBBack;
    for (const auto& [x, gc] : kNames)
        if (!strcmp(x, xbox)) return byLabel && x[1] == '\0' && (x[0] == 'B' || x[0] == 'X') ? xbox : gc;
    return xbox;
}
const char* padName(const char* xbox, const char* ps, const char* sw = nullptr) {
    if (input::isGameCube(s_padType)) return gameCubeName(xbox);
    if (input::isPlayStation(s_padType)) return ps;
    if (sw && input::isNintendoSwitch(s_padType)) return sw;
    return xbox;
}
const char* padBackName(bool upper = true) {  // the Back button's name on the controller
    return s_padType == SDL_GAMEPAD_TYPE_PS5 ? (upper ? "CREATE" : "Create")
         : s_padType == SDL_GAMEPAD_TYPE_PS4 ? (upper ? "SHARE" : "Share")
         : s_padType == SDL_GAMEPAD_TYPE_PS3 ? (upper ? "SELECT" : "Select")
         : input::isNintendoSwitch(s_padType) ? (upper ? "MINUS" : "Minus")
                                              : (upper ? "BACK" : "Back");
}
const char* padStartName() { return padName("START", s_padType == SDL_GAMEPAD_TYPE_PS3 ? "START" : "OPTIONS", "PLUS"); }
// this frame's press is a new one, not the repeat of a held direction: ON / OFF switches take
// only these (a held d-pad / stick / arrow key repeats every 0.09 s, and on a switch row it
// flipped the setting back and forth - the user's log: fast_disc 22 times in 1.4 s)
bool s_navFirst[NavCount];

void readPads(bool held[NavCount]) {
    static bool last[NavCount] = {};  // while the input thread updates the controllers (a device scan)
    input::JoystickAccess joy;
    if (!joy) {
        for (int k = 0; k < NavCount; k++) held[k] |= last[k];
        return;
    }
    struct Keep {  // what this read found, for the frames a scan blocks reading
        bool* held;
        ~Keep() { std::copy(held, held + NavCount, last); }
    } keep{held};
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (!ids) return;
    s_gcConnected = false;
    for (int i = 0; i < n; i++) {
        SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]);
        if (!g) continue;
        auto btn = [g](SDL_GamepadButton b) { return SDL_GetGamepadButton(g, b); };
        const bool gc = input::isGameCube(SDL_GetGamepadType(g));
        s_gcConnected |= gc;
        // gc_menu_b_back: a GameCube controller's own B (left) goes back and X (right) clears
        const bool gcLabels = gc && settings::get().gcMenuBBack;
        const bool stick = input::stickNavigates(ids[i]);  // (a joystick with a hat: the hat does)
        const int lx = stick ? SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX) : 0;
        const int ly = stick ? SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY) : 0;
        constexpr int kDead = 16000;
        const bool vertical = std::abs(ly) >= std::abs(lx);  // only the stick's main direction
        bool mine[NavCount] = {};
        mine[NavUp] = btn(SDL_GAMEPAD_BUTTON_DPAD_UP) || (vertical && ly < -kDead);
        mine[NavDown] = btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN) || (vertical && ly > kDead);
        mine[NavLeft] = btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT) || (!vertical && lx < -kDead);
        mine[NavRight] = btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || (!vertical && lx > kDead);
        mine[NavAccept] = btn(SDL_GAMEPAD_BUTTON_SOUTH);
        mine[NavBack] = btn(gcLabels ? SDL_GAMEPAD_BUTTON_WEST : SDL_GAMEPAD_BUTTON_EAST);
        mine[NavClear] = btn(gcLabels ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_WEST);
        mine[NavPrevTab] = btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        mine[NavNextTab] = btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (gc) {  // no LB (Z is RB): the triggers' clicks switch tabs
            mine[NavPrevTab] |= btn(SDL_GAMEPAD_BUTTON_MISC3);  // (a pull short of the click only moves the
            mine[NavNextTab] |= btn(SDL_GAMEPAD_BUTTON_MISC4);  //  Controls page's trigger bars)
        }
        mine[NavStart] = btn(SDL_GAMEPAD_BUTTON_START);  // (the launcher: start the game)
        bool any = false;
        for (int k = 0; k < NavCount; k++) {
            held[k] |= mine[k];
            any |= mine[k];
        }
        if (any) {  // (button hints: this controller's names)
            s_padType = SDL_GetGamepadType(g);
            s_padPsPressed = true;
        }
    }
    SDL_free(ids);
    if (!s_padPsPressed) {  // nothing pressed since the menu opened: port 1's controller
        const auto src = aurora::pad::port_controller(0);
        SDL_Gamepad* g = src ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
        s_padType = g ? SDL_GetGamepadType(g) : SDL_GAMEPAD_TYPE_UNKNOWN;
    }
}

// this frame's presses; `enabled` false (a rebind in progress) still tracks what is held
void pollNav(bool enabled) {
    bool held[NavCount] = {};
    if (!automatedRun() || padTest() || getenv("R2_HOTKEY_TEST")) readPads(held);
    const double now = double(SDL_GetTicksNS()) * 1e-9;
    for (int k = 0; k < NavCount; k++) {
        NavKey& st = s_navKey[k];
        const bool repeats = k <= NavRight;
        bool fire = false, again = false;
        if (held[k] && !st.held) {
            fire = !s_navFresh;
            st.next = now + 0.40;
        } else if (held[k] && repeats && now >= st.next) {
            fire = !s_navFresh;
            again = true;
            st.next = now + 0.09;
        }
        st.held = held[k];
        s_padPress[k] = fire;
        s_nav[k] = fire && enabled;
        s_navFirst[k] = s_nav[k] && !again;
        if (s_nav[k]) s_usingPad = true, s_usingTouch = false;
    }
    s_navFresh = false;
    if (!enabled) return;
    // keyboard (ImGui does the key repeat)
    const bool shift = ImGui::GetIO().KeyShift;
    bool kb[NavCount] = {};
    kb[NavUp] = ImGui::IsKeyPressed(ImGuiKey_UpArrow, true);
    kb[NavDown] = ImGui::IsKeyPressed(ImGuiKey_DownArrow, true);
    kb[NavLeft] = ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true);
    kb[NavRight] = ImGui::IsKeyPressed(ImGuiKey_RightArrow, true);
    kb[NavAccept] = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_Space, false);
    kb[NavClear] = ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
    kb[NavPrevTab] = ImGui::IsKeyPressed(ImGuiKey_Q, false) || (shift && ImGui::IsKeyPressed(ImGuiKey_Tab, false));
    kb[NavNextTab] = ImGui::IsKeyPressed(ImGuiKey_E, false) || (!shift && ImGui::IsKeyPressed(ImGuiKey_Tab, false));
    // (ImGui's repeats: pressed with repeat but not without it)
    const ImGuiKey dirKeys[] = {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow};
    for (int k = 0; k < NavCount; k++)
        if (kb[k]) {
            s_nav[k] = true;
            if (k > NavRight || ImGui::IsKeyPressed(dirKeys[k], false)) s_navFirst[k] = true;
            s_usingPad = s_usingTouch = false;
        }
}

// A / Enter / Space still down (a rebind starts once it is released, or it would bind it)
bool acceptHeld() {
    return s_navKey[NavAccept].held || ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter) ||
           ImGui::IsKeyDown(ImGuiKey_Space);
}

// --- control remapping ---------------------------------------------------------------------
struct ControlRow {
    const char* name;
    aurora::binding::ControlId control, second;  // second: the analog half of L/R
    int sign;                                    // stick directions: +1 / -1 (0: a button)
    bool half = false;                           // a half press: the trigger's analog axis alone (issue #83)
};

std::vector<ControlRow> controlRows() {
    const auto& c = aurora::pad::controls();
    return {
        {"A", c.a, 0, 0},
        {"B", c.b, 0, 0},
        {"X", c.x, 0, 0},
        {"Y", c.y, 0, 0},
        {"Z", c.z, 0, 0},
        {"START", c.start, 0, 0},
        {"L TRIGGER", c.l, c.triggerL, 0},
        {"R TRIGGER", c.r, c.triggerR, 0},
        {"L TRIGGER HALF", c.triggerL, 0, 0, true},
        {"R TRIGGER HALF", c.triggerR, 0, 0, true},
        {"D-PAD UP", c.up, 0, 0},
        {"D-PAD DOWN", c.down, 0, 0},
        {"D-PAD LEFT", c.left, 0, 0},
        {"D-PAD RIGHT", c.right, 0, 0},
        {"STICK UP", c.leftY, 0, +1},
        {"STICK DOWN", c.leftY, 0, -1},
        {"STICK LEFT", c.leftX, 0, -1},
        {"STICK RIGHT", c.leftX, 0, +1},
        {"C-STICK UP", c.rightY, 0, +1},
        {"C-STICK DOWN", c.rightY, 0, -1},
        {"C-STICK LEFT", c.rightX, 0, -1},
        {"C-STICK RIGHT", c.rightX, 0, +1},
    };
}

bool s_padDevice = false;  // controls page: false keyboard, true controller

aurora::pad::ProfileTarget profileTarget() {
    return s_padDevice ? aurora::pad::ProfileTarget::controller(aurora::pad::port_controller(0))
                       : aurora::pad::ProfileTarget::keyboard(0);
}
SDL_Gamepad* targetGamepad() {
    if (!s_padDevice) return nullptr;
    const auto src = aurora::pad::port_controller(0);
    return src ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
}


// what an input is called: a joystick's by number, the others' by Aurora's names
std::string inputLabel(const aurora::binding::PhysicalInput& in, SDL_Gamepad* pad) {
    using P = aurora::binding::PhysicalInput;
    const unsigned id = pad ? SDL_GetGamepadID(pad) : 0;
    if (id && input::isJoystick(id)) {
        std::string s;
        if (const auto* b = in.control.get_if<P::GamepadButton>()) s = input::joystickInputLabel(id, b->button, -1, 0);
        else if (const auto* ax = in.control.get_if<P::GamepadAxis>())
            s = input::joystickInputLabel(id, -1, ax->axis, ax->direction == P::GamepadAxis::Direction::Negative   ? -1
                                                            : ax->direction == P::GamepadAxis::Direction::Positive ? 1
                                                                                                                   : 0);
        if (!s.empty()) return s;
    }
    return aurora::binding::input_label(in, pad);
}

// which output sign a binding produces for an axis control (0: both)
int bindingSign(const aurora::binding::Binding& b) {
    using Dir = aurora::binding::PhysicalInput::GamepadAxis::Direction;
    if (const auto* ax = b.input.control.get_if<aurora::binding::PhysicalInput::GamepadAxis>()) {
        if (ax->direction == Dir::Full) return 0;
    }
    return b.scale < 0.f ? -1 : +1;
}

std::string bindingText(const ControlRow& row) {
    std::string out;
    SDL_Gamepad* pad = targetGamepad();
    for (const auto& b : aurora::pad::bindings_for_control(profileTarget(), row.control)) {
        if (row.sign != 0) {
            const int s = bindingSign(b);
            if (s != 0 && s != row.sign) continue;
        }
        if (row.half && !input::isHalfPress(b.scale)) continue;
        if (!out.empty()) out += " / ";
        out += inputLabel(b.input, pad);
    }
    return out.empty() ? std::string("-") : out;
}

// apply a captured input to a row
void bindRow(const ControlRow& row, const aurora::binding::PhysicalInput& in) {
    using namespace aurora::binding;
    using Dir = PhysicalInput::GamepadAxis::Direction;
    const auto target = profileTarget();
    if (!row.half && row.sign == 0 && in.control.get_if<PhysicalInput::MouseButton>()) {
        // a mouse button is added next to the row's keys (Space and left click both A), and taken
        // off any other row of the keyboard page
        const u8 mb = in.control.get_if<PhysicalInput::MouseButton>()->button;
        auto sameButton = [&](const Binding& b) {
            const auto* m = b.input.control.get_if<PhysicalInput::MouseButton>();
            return m && m->button == mb;
        };
        for (const ControlRow& other : controlRows()) {
            if (other.control == row.control) continue;
            auto list = aurora::pad::bindings_for_control(target, other.control);
            const size_t n = list.size();
            list.erase(std::remove_if(list.begin(), list.end(), sameButton), list.end());
            if (list.size() != n) aurora::pad::set_binding(target, other.control, std::vector<Binding>(list.begin(), list.end()));
        }
        auto list = aurora::pad::bindings_for_control(target, row.control);
        std::vector<Binding> keep(list.begin(), list.end());
        keep.erase(std::remove_if(keep.begin(), keep.end(), sameButton), keep.end());
        keep.push_back(Binding{.input = in, .target = row.control});
        aurora::pad::set_binding(target, row.control, std::move(keep));
        aurora::pad::save_profiles();
        return;
    }
    // a trigger's half presses (bindings of its analog axis below the full scale)
    auto halves = [&](ControlId control) {
        auto list = aurora::pad::bindings_for_control(target, control);
        std::erase_if(list, [&](const Binding& b) { return !input::isHalfPress(b.scale) || same_input(b.input, in); });
        return list;
    };
    // the input leaves every other control (as rebind does)
    auto leaveOthers = [&] {
        for (const auto other : aurora::pad::find_conflicts(target, row.control, in)) {
            auto list = aurora::pad::bindings_for_control(target, other);
            std::erase_if(list, [&](const Binding& b) { return same_input(b.input, in); });
            aurora::pad::set_binding(target, other, std::move(list));
        }
    };
    if (row.half) {
        leaveOthers();  // (the trigger's full presses stay)
        auto list = aurora::pad::bindings_for_control(target, row.control);
        std::erase_if(list, [&](const Binding& b) { return input::isHalfPress(b.scale) || same_input(b.input, in); });
        list.push_back(Binding{.input = in, .target = row.control, .scale = input::halfPressScale()});
        aurora::pad::set_binding(target, row.control, std::move(list));
    } else if (row.sign == 0) {
        // L / R on a controller's trigger: its click (the digital L / R) at the profile's trigger
        // threshold, as Aurora binds it by default - the binding's own 0.5 clicked at half travel
        // (issue #6; input.cpp setUpControllers mends older rebinds)
        Binding b{.input = in};
        const auto* ax = in.control.get_if<PhysicalInput::GamepadAxis>();
        if (row.second && ax) {  // (a trigger, or a throttle lever's or stick's half)
            const aurora::pad::Profile* prof = aurora::pad::profile(target);
            const aurora::pad::ProfileSettings s = prof ? prof->settings : aurora::pad::ProfileSettings{};
            b.threshold = row.control == aurora::pad::controls().l ? s.leftTriggerThreshold : s.rightTriggerThreshold;
        }
        const auto keep = row.second ? halves(row.second) : std::vector<Binding>{};
        aurora::pad::rebind(target, row.control, b);
        if (row.second) {
            aurora::pad::rebind(target, row.second, in, aurora::pad::ConflictPolicy::Allow);
            if (!keep.empty()) {  // (rebind leaves the trigger's axis this one input)
                auto list = aurora::pad::bindings_for_control(target, row.second);
                list.insert(list.end(), keep.begin(), keep.end());
                aurora::pad::set_binding(target, row.second, std::move(list));
            }
        }
    } else {
        // (a hat direction moved to the C-stick no longer presses the D-pad too; a stick's or lever's
        // half may drive more than one control)
        if (!in.control.get_if<PhysicalInput::GamepadAxis>()) leaveOthers();
        // keep the other direction's bindings (splitting a full axis into its other half)
        std::vector<Binding> list;
        for (auto b : aurora::pad::bindings_for_control(target, row.control)) {
            const int s = bindingSign(b);
            if (s == row.sign) continue;
            if (s == 0) {
                auto ax = *b.input.control.get_if<PhysicalInput::GamepadAxis>();
                const int other = -row.sign;
                ax.direction = float(other) * b.scale > 0.f ? Dir::Positive : Dir::Negative;
                b.input.control = ax;
                b.scale = float(other);
            }
            list.push_back(b);
        }
        Binding nb{.input = in, .target = row.control};
        nb.scale = float(row.sign);
        list.push_back(nb);
        aurora::pad::set_binding(target, row.control, std::move(list));
    }
    aurora::pad::save_profiles();
}

void clearRow(const ControlRow& row) {
    const auto target = profileTarget();
    std::vector<aurora::binding::Binding> keep;
    for (const auto& b : aurora::pad::bindings_for_control(target, row.control))
        if ((row.sign != 0 && bindingSign(b) == -row.sign) || (row.half && !input::isHalfPress(b.scale)))
            keep.push_back(b);
    aurora::pad::set_binding(target, row.control, std::move(keep));
    if (row.second) {  // (the trigger's half presses stay)
        auto halves = aurora::pad::bindings_for_control(target, row.second);
        std::erase_if(halves, [](const aurora::binding::Binding& b) { return !input::isHalfPress(b.scale); });
        aurora::pad::set_binding(target, row.second, std::move(halves));
    }
    aurora::pad::save_profiles();
}

// capture in progress: the row, and the input once it arrives (from the event loop)
int s_captureRow = -1;
int s_pendingCapture = -1;  // chosen with A / Enter: starts once that is released
bool s_captured = false, s_captureCancel = false, s_captureRearm = false;
aurora::binding::PhysicalInput s_capturedInput;
u64 s_navBackTb = 0;  // keyboard/controller navigation resumes after a capture (not on its press)

void startCapture(int row) {
    s_captureRow = row;
    s_captured = s_captureCancel = false;
    aurora::binding::capture_next([](const aurora::binding::PhysicalInput& in) {
        using namespace aurora::binding;
        if (const auto* k = in.control.get_if<PhysicalInput::Key>()) {
            if (k->scancode == SDL_SCANCODE_ESCAPE || k->scancode == SDL_SCANCODE_F1) {
                s_captureCancel = true;
                return;
            }
        }
        if (const auto* g = in.control.get_if<PhysicalInput::GamepadButton>()) {
            if (g->button == SDL_GAMEPAD_BUTTON_BACK) {
                s_captureCancel = true;
                return;
            }
        }
        // mouse buttons bind on the keyboard page (left / right / middle / side buttons: the mouse
        // fires and skips like A, the ask 2026-11-30); on the controller page a click cancels
        const bool isMouse = in.control.get_if<PhysicalInput::MouseButton>() != nullptr;
        if (isMouse && s_padDevice) {
            s_captureCancel = true;
            return;
        }
        // keys and mouse buttons for the keyboard page, buttons and sticks for the controller page
        const bool isKey = in.control.get_if<PhysicalInput::Key>() != nullptr || isMouse;
        if (isKey == s_padDevice) {
            s_captureRearm = true;
            return;
        }
        s_capturedInput = in;
        s_captured = true;
    });
}

void finishCapture(const std::vector<ControlRow>& rows) {
    if (s_captureRow >= 0 && s_captureRearm) {  // the other device's input: keep listening
        s_captureRearm = false;
        startCapture(s_captureRow);
        return;
    }
    if (s_captureRow < 0 || !(s_captured || s_captureCancel)) return;
    if (s_captured && s_captureRow < int(rows.size())) bindRow(rows[size_t(s_captureRow)], s_capturedInput);
    s_captureRow = -1;
    s_captured = s_captureCancel = false;
    s_navBackTb = tbNow() + kTbClock / 4;
}

// hotkey rows (hotkeys.cpp captures a combination: held together, then let go)
int s_pendingHotkey = -1;  // chosen with A / Enter: the capture starts once that is released
bool s_hotkeyWasCapturing = false;

void cancelCapture() {
    if (s_captureRow >= 0) aurora::binding::cancel_capture();
    s_captureRow = s_pendingCapture = -1;
    s_pendingHotkey = -1;
    hotkeys::captureCancel();
}

bool rebindingNow() {
    return s_captureRow >= 0 || s_pendingCapture >= 0 || s_pendingHotkey >= 0 || hotkeys::capturing() ||
           (s_navBackTb && tbNow() < s_navBackTb);
}

// ---------------------------------------------------------------------------------------
// rows
// ---------------------------------------------------------------------------------------
// A page is a list of rows: a label on the left, its value from s_valueX. One row is selected
// (the controller's and keyboard's cursor; hovering with a moving mouse selects too) and gets
// this frame's left/right, accept and clear presses.
float s_ui = 1.f;      // size of the UI: the display's height / 1080
float s_valueX = 0.f;  // where values start in a row
struct RowInput {
    int dx = 0;       // left -1 / right +1 (repeating while held)
    int dxFirst = 0;  // the same, new presses only
    bool accept = false, clear = false;
} s_in;
int s_row = 0;               // rows drawn so far on this page
bool s_scrollToSel = false;  // the selection moved: bring it into view
const char* s_help = nullptr;  // the selected row's description

void bodyFont(float px) { ImGui::SetWindowFontScale(px / kFontPx); }

bool rowBegin(const char* text, const char* help) {
    const int idx = s_row++;
    int& selRow = s_rowSel[s_section];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight(), padY = ImGui::GetStyle().ItemSpacing.y * 0.5f;
    const ImVec2 a(p.x, p.y - padY), b(p.x + ImGui::GetContentRegionAvail().x, p.y + h + padY);
    const ImGuiIO& io = ImGui::GetIO();
    // A touch screen's tap selects on its release: it has no movement (the pointer appears where it
    // lands), the switch or button tapped is still the active item then (hence AllowWhenBlocked...),
    // and a drag that scrolls lets go over nothing (touchMenuEvent), so it selects no row.
    const bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
    const bool tapped = io.MouseSource == ImGuiMouseSource_TouchScreen && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (((moved && ImGui::IsWindowHovered()) || (tapped && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))) &&
        ImGui::IsMouseHoveringRect(a, b))
        selRow = idx;
    const bool sel = idx == selRow;
    // a label wider than its column (a mod input's "mod: label (mod not loaded)") is cut short before the value
    // with "...", and the whole of it heads the row's description
    const float labelX = p.x + 20.f * s_ui;
    const float room = ImGui::GetWindowPos().x - ImGui::GetScrollX() + s_valueX - labelX - 14.f * s_ui;
    std::string shortText;
    const bool cut = room > 0.f && ImGui::CalcTextSize(text).x > room;
    if (cut) {
        const float dots = ImGui::CalcTextSize("...").x;
        const char* end = text;
        for (const char* q = text; *q;) {
            const char* next = q + 1;
            while ((u8(*next) & 0xC0) == 0x80) next++;  // (whole UTF-8 characters)
            if (ImGui::CalcTextSize(text, next).x + dots > room) break;
            end = q = next;
        }
        shortText.assign(text, end);
        while (!shortText.empty() && (shortText.back() == ' ' || shortText.back() == ':')) shortText.pop_back();
        shortText += "...";
    }
    if (sel) {
        dl->AddRectFilledMultiColor(a, b, alpha(kHolo, 50), alpha(kHolo, 4), alpha(kHolo, 4), alpha(kHolo, 50));
        dl->AddRectFilled(a, ImVec2(a.x + 4.f * s_ui, b.y), kAmber);
        // (copied: some pages build their descriptions on the fly)
        static std::string helpText;
        helpText = cut ? std::string(text) + (help ? "\n\n" + std::string(help) : std::string()) : (help ? help : "");
        s_help = cut || help ? helpText.c_str() : nullptr;
        if (s_scrollToSel) {
            s_scrollToSel = false;
            if (idx == 0) ImGui::SetScrollY(0.f);  // the page's first heading too
            else ImGui::ScrollToRect(ImGui::GetCurrentWindow(), ImRect(a, b), ImGuiScrollFlags_KeepVisibleEdgeY);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(labelX, p.y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, sel ? vec(kGold) : vec(kText));
    ImGui::TextUnformatted(cut ? shortText.c_str() : text);
    ImGui::PopStyleColor();
    ImGui::SameLine(s_valueX);
    return sel;
}

// a framed box for a value
void valueFrame(ImDrawList* dl, ImVec2 a, ImVec2 b, bool sel, bool hot) {
    dl->AddRectFilled(a, b, hot ? IM_COL32(24, 52, 92, 240) : kFrame, 2.f);
    dl->AddRect(a, b, sel ? alpha(kAmber, 220) : alpha(kGold, hot ? 140 : 70), 2.f, 0, 1.f);
}

// ON / OFF switch
bool onOff(const char* id, bool& v, bool sel) {
    const float w = 150.f * s_ui, h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##onoff", ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(p.x + w, p.y + h);
    if (v) {
        dl->AddRectFilledMultiColor(p, b, alpha(kAmber, 170), alpha(kAmber, 120), alpha(kAmber, 90), alpha(kAmber, 140));
        dl->AddRect(p, b, sel ? kGold : alpha(kAmber, 220), 2.f, 0, 1.f);
    } else {
        valueFrame(dl, p, b, sel, hot);
    }
    const std::string label = v ? lang::text("ON") : lang::text("OFF");
    const char* text = label.c_str();
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f),
                v ? IM_COL32(255, 245, 220, 255) : kDim, text);
    if (clicked) v = !v;
    return clicked;
}

bool toggleRow(const char* text, bool& v, const char* help = nullptr) {
    const bool sel = rowBegin(text, help);
    bool changed = onOff(text, v, sel);
    if (sel && (s_in.accept || s_in.dxFirst != 0)) {  // (held: once)
        v = !v;
        changed = true;
    }
    return changed;
}

// a value with arrows either side: the mouse clicks one half, the controller presses left/right.
// Returns the step clicked (-1 / +1, 0 none).
int selector(const char* id, const char* text, bool canPrev, bool canNext, bool sel) {
    const float w = 380.f * s_ui, h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##selector", ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    valueFrame(dl, p, ImVec2(p.x + w, p.y + h), sel, hot);
    const float ah = h * 0.2f, cy = p.y + h * 0.5f, inset = 18.f * s_ui;
    auto arrow = [&](float x, float dir, bool on) {
        const ImU32 c = on ? (sel ? kGold : kText) : alpha(kDim, 70);
        dl->AddTriangleFilled(ImVec2(x + dir * ah, cy), ImVec2(x - dir * ah, cy - ah * 1.3f), ImVec2(x - dir * ah, cy + ah * 1.3f), c);
    };
    arrow(p.x + inset, -1.f, canPrev);
    arrow(p.x + w - inset, +1.f, canNext);
    // long text fits between the arrows: shrink it a little, then cut it with "..."
    ImFont* font = ImGui::GetFont();
    const float room = w - 2.f * (inset + ah * 2.f);
    float fs = ImGui::GetFontSize();
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.f, text);
    if (ts.x > room) {
        fs *= std::max(0.8f, room / ts.x);
        ts = font->CalcTextSizeA(fs, FLT_MAX, 0.f, text);
    }
    std::string cut;
    if (ts.x > room) {
        cut = text;
        while (!cut.empty() && font->CalcTextSizeA(fs, FLT_MAX, 0.f, (cut + "...").c_str()).x > room) cut.pop_back();
        while (!cut.empty() && ((cut.back() & 0xC0) == 0x80 || cut.back() == ' ')) cut.pop_back();  // (no half UTF-8)
        if (!cut.empty() && (cut.back() & 0x80)) cut.pop_back();
        cut += "...";
        ts = font->CalcTextSizeA(fs, FLT_MAX, 0.f, cut.c_str());
    }
    dl->AddText(font, fs, ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), sel ? kGold : kText,
                cut.empty() ? text : cut.c_str());
    if (!clicked) return 0;
    return ImGui::GetIO().MousePos.x < p.x + w * 0.5f ? -1 : +1;
}

// one of `n` choices: left/right step (stopping at the ends), A goes round
int choiceStep(int cur, int n, int clickStep, bool sel) {
    int next = std::clamp(cur + clickStep + (sel ? s_in.dx : 0), 0, n - 1);
    if (sel && s_in.accept) next = (cur + 1) % n;
    return next;
}

template <typename E>
bool enumRow(const char* text, E& value, std::string (*name)(E), const char* help = nullptr) {
    const bool sel = rowBegin(text, help);
    const int n = int(E::Count), cur = int(value);
    const int next = choiceStep(cur, n, selector(text, name(value).c_str(), cur > 0, cur < n - 1, sel), sel);
    if (next == cur) return false;
    value = E(next);
    return true;
}

bool fpsRow(const char* text, int& fps, const char* help) {
    const bool sel = rowBegin(text, help);
    constexpr int n = int(std::size(settings::kFpsChoices));
    int cur = 0;
    for (int i = 0; i < n; i++)
        if (settings::kFpsChoices[i] == fps) cur = i;
    const std::string buf = lang::text("FPS_N", {std::to_string(fps)});
    const int next = choiceStep(cur, n, selector(text, buf.c_str(), cur > 0, cur < n - 1, sel), sel);
    if (settings::kFpsChoices[next] == fps) return false;
    fps = settings::kFpsChoices[next];
    return true;
}

// 0..100: a bar the mouse drags, left/right step 5
// The Controls page's stick meter: port 1's control stick as it is (dot), the deadzone (shaded)
// and what the game gets after the deadzone and sensitivity (gold), to tune both by eye.
std::string stickCurveLabel(settings::StickCurve c) {
    switch (c) {
    case settings::StickCurve::Linear: return lang::text("CTL_CURVE_LINEAR");
    case settings::StickCurve::GameCube: return lang::text("CTL_CURVE_GAMECUBE");
    default: return lang::text("CTL_CURVE_SMOOTH");
    }
}

// port 1's control stick (the controller's left stick) or C-stick (its right one): where it is, the
// deadzone, and what the game gets - the turn / pitch rate in flight for the control stick, the
// fraction of its range for the C-stick
void stickMeter(bool mainStick) {
    static float sx[2] = {}, sy[2] = {};
    static bool pads[2] = {};
    const int k = mainStick ? 0 : 1;
    float& rx = sx[k];
    float& ry = sy[k];
    bool& pad = pads[k];
    if (input::JoystickAccess joy; joy) {  // (else the last reading: the input thread is scanning)
        const auto src = aurora::pad::port_controller(0);
        SDL_Gamepad* g = src ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
        pad = g != nullptr;
        if (g) {
            rx = float(SDL_GetGamepadAxis(g, mainStick ? SDL_GAMEPAD_AXIS_LEFTX : SDL_GAMEPAD_AXIS_RIGHTX)) / 32767.f;
            ry = float(SDL_GetGamepadAxis(g, mainStick ? SDL_GAMEPAD_AXIS_LEFTY : SDL_GAMEPAD_AXIS_RIGHTY)) / 32767.f;
        }
    }
    if (static const char* test = getenv("R2_STICK_METER_TEST"); test) {  // "x,y[,cx,cy]" (screenshots)
        float v[4] = {};
        const int n = sscanf(test, "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]);
        if (n >= 2 * (k + 1)) {
            pad = true;
            rx = v[2 * k];
            ry = v[2 * k + 1];
        }
    }
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float r = 54.f * s_ui, size = 2.f * r + 16.f * s_ui;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + s_valueX + r + 8.f * s_ui, p.y + size * 0.5f);
    if (!pad) {
        dl->AddText(ImVec2(p.x + 18.f * s_ui, p.y), kDim,
                    (mainStick ? lang::text("CTL_METER_NO_STICK") : lang::text("CTL_METER_NO_CSTICK")).c_str());
        ImGui::Dummy(ImVec2(0.f, ImGui::GetFrameHeight()));
        return;
    }
    const auto& st = settings::get();
    const float dz = float(mainStick ? st.stickDeadzone : st.cStickDeadzone) / 100.f;
    // the dot: the turn / pitch rate the stick gives the craft in flight (0..1 of its maximum), or
    // the C-stick's fraction of its range
    float ox = 0.f, oy = 0.f;
    s8 gx = 0, gy = 0;
    if (mainStick) input::mainStickToGame(rx, ry, gx, gy, &ox, &oy);
    else input::cStickToGame(rx, ry, gx, gy, &ox, &oy);
    auto at = [&](float x, float y) {
        const float m = std::sqrt(x * x + y * y), k = m > 1.05f ? 1.05f / m : 1.f;  // (a keyboard's diagonal)
        return ImVec2(c.x + x * k * r, c.y + y * k * r);
    };
    dl->AddCircleFilled(c, r, IM_COL32(12, 22, 40, 220), 64);
    dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), alpha(kDim, 50), 1.f);
    dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), alpha(kDim, 50), 1.f);
    dl->AddCircle(c, r, alpha(kGold, 110), 64, 1.5f);
    if (dz > 0.f) {
        dl->AddCircleFilled(c, r * dz, alpha(kAmber, 45), 48);
        dl->AddCircle(c, r * dz, alpha(kAmber, 150), 48, 1.f);
    }
    dl->AddLine(c, at(ox, oy), alpha(kGold, 140), 2.f * s_ui);
    dl->AddCircleFilled(at(rx, ry), 4.f * s_ui, kText, 16);
    dl->AddCircleFilled(at(ox, oy), 6.f * s_ui, kGold, 16);
    auto pct = [](float f) {
        char b[16];
        snprintf(b, sizeof b, "%3.0f", f * 100.f);
        return std::string(b);
    };
    const std::string stick = pct(std::min(1.f, std::sqrt(rx * rx + ry * ry)));
    const std::string buf = mainStick ? lang::text("CTL_METER_STICK", {stick, pct(std::fabs(ox)), pct(std::fabs(oy))})
                                      : lang::text("CTL_METER_CSTICK", {stick, pct(std::min(1.f, std::sqrt(ox * ox + oy * oy)))});
    dl->AddText(ImVec2(c.x + r + 24.f * s_ui, c.y - ImGui::GetFontSize() * 0.5f), kDim, buf.c_str());
    ImGui::Dummy(ImVec2(0.f, size));
}

// Port 1's triggers, like Dolphin's controller page: how far each is pulled, where it clicks (the
// tick; none when the bumpers have the clicks), the click lighting up, and what the game gets
// (its PADClamp reads 30 and less as nothing and 170 as all: (v - 30) / 140).
void triggerMeter() {
    static input::TriggerView v{};
    static bool pad = false;
    static u64 lastTb = 0;
    if (const u64 now = tbNow(); now - lastTb > kTbClock / 120) {  // (read once a frame at most)
        lastTb = now;
        input::TriggerView n{};
        const int got = input::port1Triggers(n);
        if (got > 0) v = n;
        if (got >= 0) pad = got > 0;  // (-1: the input thread is scanning - the last reading)
    }
    if (static const char* test = getenv("R2_TRIGGER_METER_TEST"); test) {  // "l,r" travel (screenshots)
        float l = 0.f, r = 0.f;
        if (sscanf(test, "%f,%f", &l, &r) == 2) {
            pad = true;
            const float t[2] = {l, r};
            for (int i = 0; i < 2; i++) {
                v.travel[i] = t[i];
                v.clickAt[i] = settings::get().bumperClicks ? 0.f : 0.95f;
                v.click[i] = v.clickAt[i] > 0.f && t[i] >= v.clickAt[i];
                const float full = v.clickAt[i] > 0.f ? v.clickAt[i] : 1.f;
                v.analog[i] = v.click[i] ? 180 : t[i] <= 0.04f ? 0 : u8(std::lround(30.f + (t[i] - 0.04f) / (full - 0.04f) * 140.f));
            }
        }
    }
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!pad) {
        dl->AddText(ImVec2(p0.x + 18.f * s_ui, p0.y), kDim, lang::text("CTL_METER_NO_TRIGGERS").c_str());
        ImGui::Dummy(ImVec2(0.f, ImGui::GetFrameHeight()));
        return;
    }
    const float h = ImGui::GetFrameHeight(), w = 300.f * s_ui, gap = 6.f * s_ui;
    const std::string kNames[2] = {lang::text("CTL_METER_L_TRIGGER"), lang::text("CTL_METER_R_TRIGGER")};
    for (int i = 0; i < 2; i++) {
        const ImVec2 p(p0.x, p0.y + float(i) * (h + gap));
        const float cy = p.y + h * 0.5f;
        dl->AddText(ImVec2(p.x + 18.f * s_ui, cy - ImGui::GetFontSize() * 0.5f), kText, kNames[i].c_str());
        const float x0 = p.x + s_valueX + 14.f * s_ui, x1 = p.x + s_valueX + w - 14.f * s_ui;
        const float th = 12.f * s_ui, t = std::clamp(v.travel[i], 0.f, 1.f), fx = x0 + (x1 - x0) * t;
        dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), IM_COL32(30, 52, 86, 255), th * 0.3f);
        if (t > 0.f) {
            const ImU32 a = v.click[i] ? IM_COL32(255, 120, 60, 255) : alpha(kAmber, 200);
            const ImU32 b = v.click[i] ? IM_COL32(255, 70, 40, 255) : kGold;
            dl->AddRectFilledMultiColor(ImVec2(x0, cy - th * 0.5f), ImVec2(fx, cy + th * 0.5f), a, b, b, a);
        }
        if (v.clickAt[i] > 0.f) {  // where the click is
            const float cx = x0 + (x1 - x0) * v.clickAt[i];
            dl->AddLine(ImVec2(cx, cy - th * 1.1f), ImVec2(cx, cy + th * 1.1f), alpha(kText, 200), 2.f * s_ui);
        }
        dl->AddRect(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), alpha(kGold, 90), th * 0.3f, 0, 1.f);
        const float game = std::clamp((float(v.analog[i]) - 30.f) / 140.f, 0.f, 1.f);
        char tb[16], gb[16];
        snprintf(tb, sizeof tb, "%3.0f", t * 100.f);
        snprintf(gb, sizeof gb, "%3.0f", game * 100.f);
        const std::string buf = lang::text("CTL_METER_TRIGGER", {tb, gb});
        const float tx = p.x + s_valueX + w + 10.f * s_ui;
        dl->AddText(ImVec2(tx, cy - ImGui::GetFontSize() * 0.5f), kDim, buf.c_str());
        // the click: full brake / boost
        const std::string tagText = i ? lang::text("CTL_METER_BOOST") : lang::text("CTL_METER_BRAKE");
        const char* tag = tagText.c_str();
        const ImVec2 ts = ImGui::CalcTextSize(tag);
        const float bx = tx + ImGui::CalcTextSize(buf.c_str()).x + 14.f * s_ui, pad2 = 6.f * s_ui;
        const ImVec2 b0(bx, cy - ts.y * 0.5f - 2.f * s_ui), b1(bx + ts.x + 2.f * pad2, cy + ts.y * 0.5f + 2.f * s_ui);
        if (v.click[i]) dl->AddRectFilled(b0, b1, IM_COL32(255, 90, 50, 230), 3.f * s_ui);
        dl->AddRect(b0, b1, v.click[i] ? IM_COL32(255, 160, 120, 255) : alpha(kDim, 90), 3.f * s_ui, 0, 1.f);
        dl->AddText(ImVec2(bx + pad2, cy - ts.y * 0.5f), v.click[i] ? IM_COL32(255, 255, 255, 255) : alpha(kDim, 140), tag);
    }
    ImGui::Dummy(ImVec2(0.f, 2.f * h + gap));
}

// a bar from lo to hi percent (steps of `step` from the controller / keys, any value by mouse)
bool percentRow(const char* text, int& v, const char* help, int lo = 0, int hi = 100, int step = 5) {
    const bool sel = rowBegin(text, help);
    const float w = 380.f * s_ui, h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(text);
    ImGui::InvisibleButton("##bar", ImVec2(w, h));
    const bool active = ImGui::IsItemActive(), hot = ImGui::IsItemHovered();
    ImGui::PopID();
    const float x0 = p.x + 14.f * s_ui, x1 = p.x + w - 14.f * s_ui, cy = p.y + h * 0.5f;
    int nv = v;
    if (active)
        nv = lo + int(std::lround(std::clamp((ImGui::GetIO().MousePos.x - x0) / (x1 - x0), 0.f, 1.f) * float(hi - lo)));
    if (sel && s_in.dx > 0) nv = std::min(hi, lo + ((v - lo) / step + 1) * step);
    if (sel && s_in.dx < 0) nv = std::max(lo, lo + ((v - lo + step - 1) / step - 1) * step);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    valueFrame(dl, p, ImVec2(p.x + w, p.y + h), sel, hot || active);
    const float th = 6.f * s_ui, fx = x0 + (x1 - x0) * float(nv - lo) / float(hi - lo);
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), IM_COL32(30, 52, 86, 255), th * 0.5f);
    for (int i = 1; i < 10; i++) {
        const float x = x0 + (x1 - x0) * float(i) / 10.f;
        dl->AddLine(ImVec2(x, cy - th * 1.4f), ImVec2(x, cy + th * 1.4f), alpha(kDim, 60), 1.f);
    }
    if (nv > lo)
        dl->AddRectFilledMultiColor(ImVec2(x0, cy - th * 0.5f), ImVec2(fx, cy + th * 0.5f), alpha(kAmber, 200), kGold, kGold,
                                    alpha(kAmber, 200));
    dl->AddCircleFilled(ImVec2(fx, cy), th * 1.5f, sel || active ? kGold : kText, 16);
    dl->AddCircle(ImVec2(fx, cy), th * 2.4f, alpha(kAmber, sel ? 160 : 60), 20, 1.f);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, sel ? vec(kGold) : vec(kText));
    ImGui::Text("%d%%", nv);
    ImGui::PopStyleColor();
    if (nv == v) return false;
    v = nv;
    return true;
}

// gyro sensitivity: percent in steps of 10
bool gyroSpeedRow(const char* text, int& v, const char* help) {
    const bool sel = rowBegin(text, help);
    char buf[16];
    snprintf(buf, sizeof buf, "%d%%", v);
    int step = selector(text, buf, v > settings::kGyroSpeedMin, v < settings::kGyroSpeedMax, sel);
    if (sel) step += s_in.dx;
    const int nv = std::clamp(v + step * 10, settings::kGyroSpeedMin, settings::kGyroSpeedMax);
    if (nv == v) return false;
    v = nv;
    return true;
}

// a button with a caption; true when pressed (click or A)
bool buttonRow(const char* text, const char* caption, const char* help, ImU32 captionCol = kText) {
    const bool sel = rowBegin(text, help);
    const float w = 380.f * s_ui, h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(text);
    const bool clicked = ImGui::InvisibleButton("##button", ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    valueFrame(dl, p, ImVec2(p.x + w, p.y + h), sel, hot);
    const ImVec2 ts = ImGui::CalcTextSize(caption);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f),
                sel ? kGold : captionCol, caption);
    return clicked || (sel && s_in.accept);
}

// a gold heading with a rule after it
// (col: kDim greys out a section that has nothing in it yet)
void heading(const char* text, ImU32 col = kGold) {
    ImGui::Dummy(ImVec2(0, 4.f * s_ui));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float px = 21.f * s_ui;
    drawText(dl, s_font, px, p, col, text, 3.f * s_ui);
    const float w = textWidth(s_font, px, text, 3.f * s_ui);
    const float y = p.y + px * 0.55f;
    dl->AddLine(ImVec2(p.x + w + 12.f * s_ui, y), ImVec2(p.x + ImGui::GetContentRegionAvail().x, y), alpha(col, 70), 1.f);
    ImGui::Dummy(ImVec2(0, px + 4.f * s_ui));
}

// Folding groups (2026-12-20): a group's rows stay hidden until its heading or row is opened. Shut at
// start; open for the rest of the session. Click, A / Enter toggles, right opens, left closes.
std::map<std::string, bool> s_folds;

void foldKeys(bool& open, bool sel, bool clicked) {
    if (clicked || (sel && s_in.accept)) open = !open;
    else if (sel && s_in.dxFirst > 0) open = true;
    else if (sel && s_in.dxFirst < 0) open = false;
}

// a gold heading that is a row of its own, with an arrow and SHOW n / HIDE at its end; true while open
bool foldHeading(const char* text, int count) {
    bool& open = s_folds[std::string("h:") + text];
    ImGui::Dummy(ImVec2(0, 4.f * s_ui));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight(), full = std::max(ImGui::GetContentRegionAvail().x, 1.f);
    const std::string help = open ? lang::text("FOLD_HIDES_HELP", {std::to_string(count), text})
                                  : lang::text("FOLD_SHOWS_HELP", {std::to_string(count), text});
    const bool sel = rowBegin("", help.c_str());
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(text);
    const bool clicked = ImGui::InvisibleButton("##fold", ImVec2(full, h));
    const bool hot = ImGui::IsItemHovered();
    ImGui::PopID();
    foldKeys(open, sel, clicked);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float px = 21.f * s_ui, cy = p.y + h * 0.5f, r = 6.f * s_ui;
    const ImVec2 c(p.x + 20.f * s_ui + r, cy);
    const ImU32 col = sel || hot ? kGold : alpha(kGold, 225);
    if (open) dl->AddTriangleFilled(ImVec2(c.x - r, cy - r * 0.6f), ImVec2(c.x + r, cy - r * 0.6f), ImVec2(c.x, cy + r * 0.8f), col);
    else dl->AddTriangleFilled(ImVec2(c.x - r * 0.6f, cy - r), ImVec2(c.x - r * 0.6f, cy + r), ImVec2(c.x + r * 0.8f, cy), col);
    const float tx = c.x + r + 12.f * s_ui;
    drawText(dl, s_font, px, ImVec2(tx, cy - px * 0.55f), col, text, 3.f * s_ui);
    const std::string cap = open ? lang::text("FOLD_HIDE") : lang::text("FOLD_SHOW_N", {std::to_string(count)});
    const float cpx = 16.f * s_ui, cw = textWidth(s_font, cpx, cap.c_str(), 2.f * s_ui);
    const float cx = p.x + full - cw - 10.f * s_ui;
    drawText(dl, s_font, cpx, ImVec2(cx, cy - cpx * 0.55f), sel || hot ? kGold : kHolo, cap.c_str(), 2.f * s_ui);
    const float lx = tx + textWidth(s_font, px, text, 3.f * s_ui) + 12.f * s_ui;
    if (cx - 12.f * s_ui > lx) dl->AddLine(ImVec2(lx, cy), ImVec2(cx - 12.f * s_ui, cy), alpha(kGold, 70), 1.f);
    return open;
}

// a row with a SHOW / HIDE button that folds the rows under it (a mod's keys); true while open
bool foldRow(const char* text, const char* what, int count, const char* help, ImU32 col = kHolo) {
    bool& open = s_folds[std::string("r:") + text];
    const std::string cap = open ? lang::text("FOLD_HIDE_WHAT", {what}) : lang::text("FOLD_SHOW_N_WHAT", {std::to_string(count), what});
    const bool pressed = buttonRow(text, cap.c_str(), help, open ? kGold : col);
    const bool sel = s_rowSel[s_section] == s_row - 1;
    if (pressed) open = !open;
    else foldKeys(open, sel, false);
    return open;
}

// ---------------------------------------------------------------------------------------
// pages
// ---------------------------------------------------------------------------------------
bool s_changed = false, s_display = false;
bool s_confirmQuit = false;   // quitting asks for a second press
bool s_confirmReset = false;  // so does resetting
bool s_confirmRetry = false;  // and retrying the mission
bool s_confirmRefund = false;  // and refunding the bonus missions
void setOpen(bool open);
bool s_confirmLauncher = false;  // and going back to the launcher

// a button that asks for a second press (the selection moving away cancels it)
bool confirmRow(const char* text, const char* caption, const char* again, bool& armed, const char* help) {
    const int row = s_row;
    const bool pressed = buttonRow(text, armed ? again : caption, help, armed ? kAmber : kText);
    if (s_rowSel[s_section] != row) armed = false;
    if (!pressed) return false;
    if (!armed) {
        armed = true;
        return false;
    }
    armed = false;
    return true;
}

// (the game disc's page and the browser come further down)
bool discReady();
void discPageOpen();
void pageDisc();
void graphicsRows();
bool discPageShown();
bool discBrowserShown();
std::string discRowText();
void pageBrowse(settings::Settings& s);
bool pathsPageShown();  // GAME > Game paths (other games' files: game_paths.h)
void pathsPageOpen();
void pagePaths();
std::string pathsRowText();

void infoRow(const char* text, const std::string& value, const char* help, ImU32 col);  // (below)
void openUrl(const std::string& url) {
    if (!SDL_OpenURL(url.c_str())) logf("menu", "cannot open %s: %s", url.c_str(), SDL_GetError());
    else logf("menu", "opened %s", url.c_str());
}

// the launcher's GAME > Buy Me a Coffee: the project's support page (the README's badge)
constexpr const char* kSupportUrl = "https://buymeacoffee.com/rengar";

// --- save sync (save_sync.cpp): shown only when save_server.json set it up --------------------
bool s_confirmKeepLocal = false, s_confirmUseServer = false;

void wrappedText(const std::string& text, ImU32 col) {
    ImGui::PushStyleColor(ImGuiCol_Text, vec(col));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void saveSyncSection() {
    using P = savesync::Phase;
    const savesync::Status st = savesync::status();
    if (st.phase == P::Off) return;
    heading(lang::text("GAME_SAVE_SYNC").c_str());
    switch (st.phase) {
    case P::Conflict: {
        wrappedText(st.text, kAmber);
        infoRow(lang::text("GAME_SYNC_THIS_DEVICE").c_str(), st.localWhen.empty() ? lang::text("GAME_SYNC_ITS_CARD") : lang::text("GAME_SYNC_SAVED", {st.localWhen}),
                lang::text("GAME_SYNC_THIS_DEVICE_HELP").c_str(), kText);
        std::string server = (st.serverDevice.empty() ? std::string("?") : st.serverDevice) + ", " + st.serverWhen;
        if (!st.serverNote.empty()) server += ", " + st.serverNote;
        infoRow(lang::text("GAME_SYNC_SERVER").c_str(), server, lang::text("GAME_SYNC_SERVER_HELP").c_str(), kText);
        if (confirmRow(lang::text("GAME_SYNC_KEEP_LOCAL").c_str(), lang::text("GAME_SYNC_UPLOAD").c_str(), lang::text("GAME_SYNC_UPLOAD_AGAIN").c_str(), s_confirmKeepLocal,
                       lang::text("GAME_SYNC_KEEP_LOCAL_HELP").c_str()))
            savesync::keepLocal();
        if (!st.booted) {
            if (confirmRow(lang::text("GAME_SYNC_USE_SERVER").c_str(), lang::text("GAME_SYNC_DOWNLOAD").c_str(), lang::text("GAME_SYNC_DOWNLOAD_AGAIN").c_str(), s_confirmUseServer,
                           lang::text("GAME_SYNC_USE_SERVER_HELP").c_str()))
                savesync::useServer();
        } else {
            wrappedText(lang::text("GAME_SYNC_IN_LAUNCHER"), kDim);
        }
        break;
    }
    case P::Offline:  // (asked again by itself)
    case P::Failed:
        wrappedText(st.text, kAmber);
        break;
    default:  // checking, up to date, uploading, downloading
        wrappedText(st.text, st.phase == P::Synced ? kText : kHolo);
        break;
    }
}

// The save state slot and SAVE / LOAD, with both devices' hotkeys: on the GAME tab in game (the
// first page the menu opens on; issue #88) and on CONTROLS, next to the hotkeys.
void saveStateSection() {
    heading(lang::text("GAME_SAVE_STATES").c_str());
    {
        settings::Settings& st = settings::get();
        const bool sel = rowBegin(lang::text("GAME_STATE_SLOT").c_str(), lang::text("GAME_STATE_SLOT_HELP").c_str());
        const std::string info = state::slotInfo(st.stateSlot);
        const std::string buf = lang::text("GAME_SLOT_N", {std::to_string(st.stateSlot), info.empty() ? lang::text("GAME_SLOT_EMPTY") : info});
        const int cur = st.stateSlot - 1;
        const int next = choiceStep(cur, state::kSlots, selector("slot", buf.c_str(), cur > 0, cur < state::kSlots - 1, sel), sel);
        if (next != cur) {
            st.stateSlot = next + 1;
            s_changed = true;
        }
    }
    if (buttonRow(lang::text("GAME_SAVE_STATE_NOW").c_str(), lang::text("GAME_SAVE").c_str(), lang::text("GAME_SAVE_STATE_NOW_HELP").c_str()))
        state::request(state::Op::Save, settings::get().stateSlot);
    if (buttonRow(lang::text("GAME_LOAD_STATE_NOW").c_str(), lang::text("GAME_LOAD").c_str(), lang::text("GAME_LOAD_STATE_NOW_HELP").c_str()))
        state::request(state::Op::Load, settings::get().stateSlot);
    {  // both devices' hotkeys at a glance (Controls' HOTKEYS rows show and change one device's)
        const std::string padSave = hotkeys::label(settings::HkSaveState, true),
                          padLoad = hotkeys::label(settings::HkLoadState, true),
                          keySave = hotkeys::label(settings::HkSaveState, false),
                          keyLoad = hotkeys::label(settings::HkLoadState, false);
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kHolo));
        ImGui::TextUnformatted(("   " + lang::text("GAME_STATE_HOTKEYS", {padSave, padLoad, keySave, keyLoad})).c_str());
        ImGui::PopStyleColor();
    }
}

void pageGame(settings::Settings& s) {
    if (discBrowserShown()) {
        pageBrowse(s);
        return;
    }
    if (discPageShown()) {
        pageDisc();
        return;
    }
    if (pathsPageShown()) {
        pagePaths();
        return;
    }
    saveSyncSection();
    if (!s_launcher) saveStateSection();  // (nothing to save before the game runs)
    heading(lang::text("GAME_HEADING").c_str());
    if (s_launcher) {
        if (buttonRow(lang::text("GAME_START").c_str(), discReady() ? lang::text("GAME_LAUNCH").c_str() : lang::text("GAME_CHOOSE_DISC_FIRST").c_str(),
                      lang::text("GAME_START_HELP").c_str(),
                      kAmber)) {
            if (discReady()) {
                logf("menu", "launcher: start");
                s_launch = true;
            } else {
                discPageOpen();
            }
        }
        ext::settingsRows[int(ext::Page::Launcher)]();
    } else {
        // (only while a mission is flown: hle_game.cpp retryFrame)
        // (in co-op the host's: it starts over for both)
        if (mission::retryAvailable() && (!coopnet::linked() || coopnet::hosting()) &&
            confirmRow(lang::text("GAME_RETRY_MISSION").c_str(), lang::text("GAME_RETRY").c_str(), lang::text("GAME_RETRY_AGAIN").c_str(), s_confirmRetry,
                       lang::text("GAME_RETRY_MISSION_HELP").c_str())) {
            logf("menu", "retry mission");
            mission::retry();
            setOpen(false);
        }
        if (confirmRow(lang::text("GAME_RESET").c_str(), lang::text("GAME_RESET_CAPTION").c_str(), lang::text("GAME_RESET_AGAIN").c_str(), s_confirmReset,
                       lang::text("GAME_RESET_HELP").c_str())) {
            logf("menu", "reset");
            resetGame();
        }
        ext::settingsRows[int(ext::Page::InGame)]();
        if (confirmRow(lang::text("GAME_BACK_TO_LAUNCHER").c_str(), lang::text("GAME_RESTART").c_str(), lang::text("PRESS_AGAIN_RESTART").c_str(), s_confirmLauncher,
                       lang::text("GAME_BACK_TO_LAUNCHER_HELP").c_str())) {
            logf("menu", "back to launcher");
            resetGame(true);
        }
    }
    if (buttonRow(lang::text("GAME_DISC").c_str(), discRowText().c_str(),
                  s_launcher ? lang::text("GAME_DISC_HELP_LAUNCHER").c_str()
                             : lang::text("GAME_DISC_HELP").c_str(),
                  discReady() ? kText : kAmber))
        discPageOpen();
    if (buttonRow(lang::text("GAME_PATHS").c_str(), pathsRowText().c_str(),
                  lang::text("GAME_PATHS_HELP").c_str()))
        pathsPageOpen();
    if (toggleRow(lang::text("GAME_SHOW_LAUNCHER").c_str(), s.launcher,
                  s_launcher ? lang::text("GAME_SHOW_LAUNCHER_HELP_LAUNCHER").c_str()
                             : lang::text("GAME_SHOW_LAUNCHER_HELP").c_str()))
        s_changed = true;
#ifndef __ANDROID__
    {
        // Discord Rich Presence (discord.cpp): on and off at once
        const std::string help = lang::text("GAME_DISCORD_HELP") +
                                 discord::statusText();
        if (toggleRow(lang::text("GAME_DISCORD").c_str(), s.discordPresence, help.c_str())) s_changed = true;
    }
#endif
    {
        // the game's language (lang.h): every menu's and mod's texts; choosing one reloads Lua (as Ctrl+R)
        const auto& langs = lang::languages();
        const int n = int(langs.size());
        int cur = 0;
        for (int i = 0; i < n; i++)
            if (lang::code() == langs[size_t(i)].code) cur = i;
        const std::string help = lang::text("GAME_LANGUAGE_HELP");
        const bool sel = rowBegin(lang::text("GAME_LANGUAGE").c_str(), help.c_str());
        const int next = choiceStep(cur, n, selector("Language", langs[size_t(cur)].name, cur > 0, cur < n - 1, sel), sel);
        if (next != cur) lang::set(langs[size_t(next)].code);
    }
    if (s_launcher && buttonRow(lang::text("GAME_SUPPORT").c_str(), lang::text("GAME_SUPPORT_CAPTION").c_str(),
                                lang::text("GAME_SUPPORT_HELP").c_str())) {
        logf("menu", "launcher: opening Buy Me a Coffee");
        openUrl(kSupportUrl);
    }
    if (confirmRow(lang::text("GAME_QUIT").c_str(), lang::text("GAME_QUIT_CAPTION").c_str(), lang::text("GAME_QUIT_AGAIN").c_str(), s_confirmQuit,
                   lang::text("GAME_QUIT_HELP").c_str())) {
        logf("menu", "quit to desktop");
        quitToDesktop();
    }
}

// the settings' choice names in the menu's language (settings.cpp has their English names for settings.ini and logs)
std::string windowSizeText(settings::WindowSize w) {
    static const char* const k[] = {"GFX_WINDOW_DEFAULT", "GFX_WINDOW_720", "GFX_WINDOW_900", "GFX_WINDOW_1080", "GFX_WINDOW_1440",
                                    "GFX_WINDOW_2160"};
    const int i = int(w);
    return i >= 0 && i < int(std::size(k)) ? lang::text(k[i]) : std::string("?");
}
std::string resolutionText(settings::Resolution r) {
    static const char* const k[] = {"GFX_RES_WINDOW", "GFX_RES_X1", "GFX_RES_X2", "GFX_RES_X3", "GFX_RES_4K", "GFX_RES_5K", "GFX_RES_8K"};
    const int i = int(r);
    return i >= 0 && i < int(std::size(k)) ? lang::text(k[i]) : std::string("?");
}
std::string aspectText(settings::Aspect a) {
    static const char* const k[] = {"GFX_ASPECT_4_3",  "GFX_ASPECT_16_9", "GFX_ASPECT_16_10", "GFX_ASPECT_21_9",
                                    "GFX_ASPECT_32_9", "GFX_ASPECT_48_9", "GFX_ASPECT_WINDOW"};
    const int i = int(a);
    return i >= 0 && i < int(std::size(k)) ? lang::text(k[i]) : std::string("?");
}

void pageDisplay(settings::Settings& s) {
    heading(lang::text("GFX_SCREEN").c_str());
    {
        bool full = settings::fullscreenNow();  // (RecompLauncher's Big Picture: fullscreen for the session)
        if (toggleRow(lang::text("GFX_FULLSCREEN").c_str(), full, lang::text("GFX_FULLSCREEN_HELP").c_str())) {
            s.fullscreen = full;
            s.fullscreenSession = false;
            s_changed = s_display = true;
        }
    }
    if (enumRow(lang::text("GFX_WINDOW_SIZE").c_str(), s.windowSize, windowSizeText,
                lang::text("GFX_WINDOW_SIZE_HELP").c_str())) {
        s_changed = true;
        applyWindowSize();
    }
    if (enumRow(lang::text("GFX_RESOLUTION").c_str(), s.resolution, resolutionText,
                lang::text("GFX_RESOLUTION_HELP").c_str()))
        s_changed = s_display = true;
    {
        // MSAA: Aurora sets it up when it starts (WebGPU has 1 or 4 samples only)
        static const int startMsaa = s.msaa;  // (what this session runs with)
        const bool sel = rowBegin(lang::text("GFX_MSAA").c_str(), s.msaa != startMsaa
                                                       ? lang::text("GFX_MSAA_HELP_CHANGED").c_str()
                                                       : lang::text("GFX_MSAA_HELP").c_str());
        const int cur = s.msaa >= 4 ? 1 : 0;
        const std::string text = cur ? (startMsaa >= 4 ? lang::text("GFX_MSAA_4X") : lang::text("GFX_MSAA_4X_NEXT"))
                                     : (startMsaa >= 4 ? lang::text("GFX_MSAA_OFF_NEXT") : lang::text("OFF"));
        const int next = choiceStep(cur, 2, selector("msaa", text.c_str(), cur > 0, cur < 1, sel), sel);
        if (next != cur) {
            s.msaa = next ? 4 : 1;
            s_changed = true;
        }
    }
    {
        static const int kLevels[] = {1, 2, 4, 8, 16};
        static const char* const kNames[] = {"", "2x", "4x", "8x", "16x"};  // (0: OFF)
        const bool sel = rowBegin(lang::text("GFX_ANISO").c_str(),
                                  lang::text("GFX_ANISO_HELP").c_str());
        int cur = 0;
        while (cur < 4 && kLevels[cur] < s.anisotropy) cur++;
        const int next = choiceStep(cur, 5, selector("aniso", cur ? kNames[cur] : lang::text("OFF").c_str(), cur > 0, cur < 4, sel), sel);
        if (next != cur) {
            s.anisotropy = kLevels[next];
            s_changed = s_display = true;
        }
    }
    if (enumRow(lang::text("GFX_ASPECT").c_str(), s.aspect, aspectText,
                lang::text("GFX_ASPECT_HELP").c_str()))
        s_changed = s_display = true;
    if (toggleRow(lang::text("GFX_CINEMA_BARS").c_str(), s.cinemaBars,
                  lang::text("GFX_CINEMA_BARS_HELP").c_str()))
        s_changed = s_display = true;
    if (toggleRow(lang::text("GFX_CINEMA_BARS_WIDE").c_str(), s.cinemaBarsWide,
                  lang::text("GFX_CINEMA_BARS_WIDE_HELP").c_str()))
        s_changed = s_display = true;
    if (toggleRow(lang::text("GFX_HUD_EDGES").c_str(), s.hudEdges,
                  lang::text("GFX_HUD_EDGES_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("GFX_TILE_MENUS").c_str(), s.tileMenus,
                  lang::text("GFX_TILE_MENUS_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("GFX_DITHER").c_str(), s.gameDither,
                  lang::text("GFX_DITHER_HELP").c_str()))
        s_changed = true;
    {
        // (2026-12-21: the setting only for now; the split-screen engine reads it once it is wired in)

        const bool sel = rowBegin(lang::text("GFX_SPLITSCREEN").c_str(), lang::text("GFX_SPLITSCREEN_HELP").c_str());
        const int cur = std::clamp(s.splitScreen, 0, 1);
        const int next = choiceStep(cur, 2, selector("splitscreen", (cur ? lang::text("GFX_SPLIT_HORIZONTAL") : lang::text("GFX_SPLIT_VERTICAL")).c_str(), cur > 0, cur < 1, sel), sel);
        if (next != cur) {
            s.splitScreen = next;
            s_changed = true;
        }
    }
    heading(lang::text("GFX_PERFORMANCE").c_str());
    if (fpsRow(lang::text("GFX_FPS").c_str(), s.fps, lang::text("GFX_FPS_HELP").c_str()))
        s_changed = s_display = true;
    {
        const int hz = displayRefreshHz();
        std::string help = hz > 0 ? lang::text("GFX_VSYNC_HELP_HZ", {std::to_string(hz)}) : lang::text("GFX_VSYNC_HELP");
        if (hz > 0 && s.vsync && s.fps > hz + 1) help += lang::text("GFX_VSYNC_CAPPED", {std::to_string(hz)});
        if (toggleRow(lang::text("GFX_VSYNC").c_str(), s.vsync, help.c_str())) s_changed = s_display = true;
    }
    if (toggleRow(lang::text("GFX_SHOW_FPS").c_str(), s.showFps, lang::text("GFX_SHOW_FPS_HELP").c_str())) s_changed = true;
    if (toggleRow(lang::text("GFX_PRECOMPILE").c_str(), s.precompileShaders,
                  s_launcher ? lang::text("GFX_PRECOMPILE_HELP_LAUNCHER").c_str()
                             : lang::text("GFX_PRECOMPILE_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("GFX_UBERSHADERS").c_str(), s.ubershaders,
                  lang::text("GFX_UBERSHADERS_HELP").c_str()))
        s_changed = s_display = true;
    if (cpuspeed::available()) {  // (SteamOS)
        const std::string help = lang::text("GFX_FULL_CPU_HELP", {cpuspeed::statusText()});
        if (toggleRow(lang::text("GFX_FULL_CPU").c_str(), s.fullCpuSpeed, help.c_str())) {
            cpuspeed::apply(s.fullCpuSpeed);
            s_changed = true;
        }
    }
    graphicsRows();
}

// ---- GRAPHICS / GLOW AND BLOOM / LIGHTING / FOG (2026-12-05: "put our new graphics settings in the
// launcher"): graphics.json (gfx_settings.h) and the light sizes in engine_scripts (lighting.json, bloom.json).
// Each change counts at once; the files are written a moment after the last change (flush below).

// one of n named choices with arrows
// (name(i): choice i's name, made when drawn: a text in the menu's language)
template <typename F>
bool listRowF(const char* text, int& cur, int n, F name, const char* help) {
    const bool sel = rowBegin(text, help);
    const std::string shown = name(cur);
    const int next = choiceStep(cur, n, selector(text, shown.c_str(), cur > 0, cur < n - 1, sel), sel);
    if (next == cur) return false;
    cur = next;
    return true;
}
bool listRow(const char* text, int& cur, int n, const char* const* names, const char* help) {
    return listRowF(text, cur, n, [names](int i) { return std::string(names[i]); }, help);
}
// a choice list whose names are menus\text keys
bool listRowKeys(const char* text, int& cur, int n, const char* const* keys, const char* help) {
    return listRowF(text, cur, n, [keys](int i) { return lang::text(keys[i]); }, help);
}

// the choice nearest a value
template <size_t N>
int nearest(const double (&list)[N], double v) {
    int best = 0;
    for (int i = 1; i < int(N); i++)
        if (std::abs(list[i] - v) < std::abs(list[best] - v)) best = i;
    return best;
}

// a percentage of an engine_scripts value's default (100 % = the default)
bool tunePercentRow(const char* text, const char* group, const char* key, const char* help, int hi = 400) {
    const float def = tune::def(group, key), now = tune::get(group, key);
    if (!std::isfinite(def) || !std::isfinite(now) || def <= 0.f) return false;
    int pct = int(std::lround(now / def * 100.f));
    if (!percentRow(text, pct, help, 0, hi, 10)) return false;
    tune::set(group, key, def * float(pct) / 100.f);
    return true;
}

void graphicsRows() {
    if (s_launcher) tune::poll();  // (the game isn't running yet: nothing else reads engine_scripts)
    gfxsettings::Values v = gfxsettings::current();
    bool changed = false;

    // distances: 0 = "off" (never switch down), shown as MAX
    static const double kDist[] = {1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0, 0.0};
    static const char* const kDistNames[] = {"GFX_X1_ORIGINAL", "GFX_X1_5", "GFX_X2", "GFX_X3", "GFX_X4", "GFX_X6", "GFX_X8", "GFX_MAX"};
    auto distRow = [&](const char* text, double& value, const char* help) {
        int cur = value == 0 ? 7 : nearest(kDist, value);
        if (cur == 7 && value != 0) cur = 0;  // (under 1x: shown as 1x until changed)
        if (listRowKeys(text, cur, 8, kDistNames, help)) {
            value = kDist[cur];
            changed = true;
        }
    };
    auto pctRow = [&](const char* text, double& value, const char* help, int hi) {
        int pct = int(std::lround(value * 100.0));
        if (percentRow(text, pct, help, 0, hi, 10)) {
            value = pct / 100.0;
            changed = true;
        }
    };
    auto onRow = [&](const char* text, bool& value, const char* help) {
        if (toggleRow(text, value, help)) changed = true;
    };

    heading(lang::text("GFX_GRAPHICS").c_str());
    distRow(lang::text("GFX_MODEL_DETAIL_DISTANCE").c_str(), v.modelLod,
            lang::text("GFX_MODEL_DETAIL_DISTANCE_HELP").c_str());
    distRow(lang::text("GFX_GROUND_DETAIL_DISTANCE").c_str(), v.groundProps,
            lang::text("GFX_GROUND_DETAIL_DISTANCE_HELP").c_str());
    distRow(lang::text("GFX_TREE_DETAIL_DISTANCE").c_str(), v.treeDetail,
            lang::text("GFX_TREE_DETAIL_DISTANCE_HELP").c_str());
    distRow(lang::text("GFX_WALKER_ANIMATION_DISTANCE").c_str(), v.animation,
            lang::text("GFX_WALKER_ANIMATION_DISTANCE_HELP").c_str());
    onRow(lang::text("GFX_DEBRIS_FIELD_WIDE_VIEW").c_str(), v.debrisWide,
          lang::text("GFX_DEBRIS_FIELD_WIDE_VIEW_HELP").c_str());
    {
        static const double kRange[] = {1.0, 2.0, 3.0, 4.0};
        static const char* const kRangeNames[] = {"GFX_X1_ORIGINAL", "GFX_X2", "GFX_X3", "GFX_X4"};
        int cur = nearest(kRange, v.debrisRange);
        if (listRowKeys(lang::text("GFX_DEBRIS_FIELD_RANGE").c_str(), cur, 4, kRangeNames,
                    lang::text("GFX_DEBRIS_FIELD_RANGE_HELP").c_str())) {
            v.debrisRange = kRange[cur];
            changed = true;
        }
    }
    {
        static const double kLim[] = {1.0, 2.0, 4.0, 8.0};
        static const char* const kLimNames[] = {"GFX_X1_ORIGINAL", "GFX_X2", "GFX_X4", "GFX_X8"};
        int cur = nearest(kLim, v.effectLimits);
        if (listRowKeys(lang::text("GFX_EFFECT_AND_LASER_LIMITS").c_str(), cur, 4, kLimNames,
                    lang::text("GFX_EFFECT_AND_LASER_LIMITS_HELP").c_str())) {
            v.effectLimits = kLim[cur];
            changed = true;
        }
    }

    heading(lang::text("GFX_GLOW_AND_BLOOM").c_str());
    onRow(lang::text("GFX_GLOW_MASKS").c_str(), v.glowMasks, lang::text("GFX_GLOW_MASKS_HELP").c_str());
    pctRow(lang::text("GFX_GLOW_STRENGTH").c_str(), v.glowGain, lang::text("GFX_GLOW_STRENGTH_HELP").c_str(), 400);
    onRow(lang::text("GFX_BLOOM").c_str(), v.bloom, lang::text("GFX_BLOOM_HELP").c_str());
    pctRow(lang::text("GFX_BLOOM_STRENGTH").c_str(), v.bloomStrength, lang::text("GFX_BLOOM_STRENGTH_HELP").c_str(), 400);
    {
        static const char* const kSpread[] = {"GFX_BLOOM_SIZE_1", "GFX_BLOOM_SIZE_2", "GFX_BLOOM_SIZE_3",
                                              "GFX_BLOOM_SIZE_4", "GFX_BLOOM_SIZE_5", "GFX_BLOOM_SIZE_6"};
        const float now = tune::get("bloom", "levels");
        if (std::isfinite(now)) {
            int cur = std::clamp(int(std::lround(now)) - 1, 0, 5);
            if (listRowKeys(lang::text("GFX_BLOOM_SIZE").c_str(), cur, 6, kSpread, lang::text("GFX_BLOOM_SIZE_HELP").c_str()))
                tune::set("bloom", "levels", float(cur + 1));
        }
    }

    heading(lang::text("GFX_LIGHTING_CUSTOM_LEVELS").c_str());
    onRow(lang::text("GFX_LIGHTING").c_str(), v.lighting,
          lang::text("GFX_LIGHTING_HELP").c_str());
    pctRow(lang::text("GFX_LIGHT_STRENGTH").c_str(), v.lightStrength, lang::text("GFX_LIGHT_STRENGTH_HELP").c_str(), 400);
    tunePercentRow(lang::text("GFX_LASER_LIGHT_SIZE").c_str(), "lighting", "bolt_radius", lang::text("GFX_LASER_LIGHT_SIZE_HELP").c_str());
    tunePercentRow(lang::text("GFX_LASER_LIGHT_BRIGHTNESS").c_str(), "lighting", "bolt_brightness", lang::text("GFX_LASER_LIGHT_BRIGHTNESS_HELP").c_str());
    {
        // (engine light size: the per-size factor and the cap move together)
        const float defPer = tune::def("lighting", "engine_radius_per_size"), defMax = tune::def("lighting", "engine_radius_max");
        const float per = tune::get("lighting", "engine_radius_per_size");
        if (std::isfinite(per) && defPer > 0.f) {
            int pct = int(std::lround(per / defPer * 100.f));
            if (percentRow(lang::text("GFX_ENGINE_LIGHT_SIZE").c_str(), pct, lang::text("GFX_ENGINE_LIGHT_SIZE_HELP").c_str(), 0, 400, 10)) {
                tune::set("lighting", "engine_radius_per_size", defPer * float(pct) / 100.f);
                tune::set("lighting", "engine_radius_max", defMax * float(pct) / 100.f);
            }
        }
    }
    tunePercentRow(lang::text("GFX_ENGINE_LIGHT_BRIGHTNESS").c_str(), "lighting", "engine_brightness", lang::text("GFX_ENGINE_LIGHT_BRIGHTNESS_HELP").c_str());
    onRow(lang::text("GFX_SUN_RAYS").c_str(), v.godRays, lang::text("GFX_SUN_RAYS_HELP").c_str());
    pctRow(lang::text("GFX_SUN_RAY_STRENGTH").c_str(), v.godRaysStrength, lang::text("GFX_SUN_RAY_STRENGTH_HELP").c_str(), 400);
    onRow(lang::text("GFX_SHADOWS").c_str(), v.shadows, lang::text("GFX_SHADOWS_HELP").c_str());
    pctRow(lang::text("GFX_SHADOW_STRENGTH").c_str(), v.shadowStrength, lang::text("GFX_SHADOW_STRENGTH_HELP").c_str(), 100);
    {
        static const double kShadowDist[] = {1000, 2000, 3000, 5000, 8000, 10000};
        static const char* const kNames[] = {"GFX_SHADOW_DIST_1000", "GFX_SHADOW_DIST_2000", "GFX_SHADOW_DIST_3000",
                                             "GFX_SHADOW_DIST_5000", "GFX_SHADOW_DIST_8000", "GFX_SHADOW_DIST_10000"};
        int cur = nearest(kShadowDist, v.shadowDistance);
        if (listRowKeys(lang::text("GFX_SHADOW_DISTANCE").c_str(), cur, 6, kNames, lang::text("GFX_SHADOW_DISTANCE_HELP").c_str())) {
            v.shadowDistance = kShadowDist[cur];
            changed = true;
        }
    }
    {
        static const char* const kNames[] = {"GFX_SHADOW_LOW", "GFX_SHADOW_MEDIUM", "GFX_SHADOW_HIGH"};
        int cur = v.shadowSize <= 1024 ? 0 : v.shadowSize <= 2048 ? 1 : 2;
        if (listRowKeys(lang::text("GFX_SHADOW_QUALITY").c_str(), cur, 3, kNames, lang::text("GFX_SHADOW_QUALITY_HELP").c_str())) {
            v.shadowSize = 1024 << cur;
            changed = true;
        }
    }
    {
        static const double kLights[] = {16, 32, 64, 128, 256};
        static const char* const kNames[] = {"GFX_LIGHTS_16", "GFX_LIGHTS_32", "GFX_LIGHTS_64", "GFX_LIGHTS_128", "GFX_LIGHTS_256"};
        int cur = nearest(kLights, double(v.maxLights));
        if (listRowKeys(lang::text("GFX_MOST_LIGHTS_AT_ONCE").c_str(), cur, 5, kNames, lang::text("GFX_MOST_LIGHTS_AT_ONCE_HELP").c_str())) {
            v.maxLights = int(kLights[cur]);
            changed = true;
        }
    }

    heading(lang::text("GFX_HEAT_HAZE_CUSTOM_LEVELS").c_str());
    onRow(lang::text("GFX_HEAT_HAZE").c_str(), v.heatHaze,
          lang::text("GFX_HEAT_HAZE_HELP").c_str());

    // the volumetric fog rows (fog_quality, volume_clouds): parked with the volume (fog_volume.h kParked, 2026-12-10)
    if (!rt::fogvol::kParked) {
        heading(lang::text("GFX_FOG").c_str());
        {
            static const char* const kNames[] = {"OFF", "GFX_FOG_LOW", "GFX_FOG_MEDIUM", "GFX_FOG_HIGH"};
            int cur = std::clamp(v.fogQuality, 0, 3);
            if (listRowKeys(lang::text("GFX_FOG_QUALITY").c_str(), cur, 4, kNames,
                        lang::text("GFX_FOG_QUALITY_HELP").c_str())) {
                v.fogQuality = cur;
                changed = true;
            }
        }
        if (toggleRow(lang::text("GFX_VOLUME_CLOUDS").c_str(), v.volumeClouds,
                      lang::text("GFX_VOLUME_CLOUDS_HELP").c_str())) {
            changed = true;
        }
    }

    if (changed) gfxsettings::set(v);
    ext::settingsRows[int(ext::Page::Graphics)]();  // (their own values: gfxsettings::current / set)
    gfxsettings::flush();
    tune::flush();
}

bool textRow(const char* text, std::string& value, bool password, const char* help);  // (below)

void pageGameplay(settings::Settings& s) {
    heading(lang::text("PLAY_LOADING").c_str());
    if (toggleRow(lang::text("PLAY_FAST_LOADING").c_str(), s.fastDisc,
                  lang::text("PLAY_FAST_LOADING_HELP").c_str()))
        s_changed = true;
    heading(lang::text("PLAY_FLIGHT").c_str());
    if (toggleRow(lang::text("PLAY_PULL_BACK_TO_THE").c_str(), s.objectivePull,
                  lang::text("PLAY_PULL_BACK_TO_THE_HELP").c_str()))
        s_changed = true;
    if (foldHeading(lang::text("PLAY_CINEMATICS").c_str(), s.skipCutscenes ? 4 : 3)) {
        if (toggleRow(lang::text("PLAY_SKIP_INTRO_LOGOS").c_str(), s.skipLogos, lang::text("PLAY_SKIP_INTRO_LOGOS_HELP").c_str())) s_changed = true;
        if (toggleRow(lang::text("PLAY_SKIPPABLE_CUTSCENES").c_str(), s.skipCutscenes,
                      lang::text("PLAY_SKIPPABLE_CUTSCENES_HELP").c_str()))
            s_changed = true;
        if (s.skipCutscenes &&
            toggleRow(lang::text("PLAY_COMPLETE_SKIP").c_str(), s.completeSkip,
                      lang::text("PLAY_COMPLETE_SKIP_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_MISSION_TIME_WITHOUT_CUTSCENES").c_str(), s.missionTimeNoCutscenes,
                      lang::text("PLAY_MISSION_TIME_WITHOUT_CUTSCENES_HELP").c_str()))
            s_changed = true;
    }
    heading(lang::text("PLAY_MEDALS").c_str());
    const auto medalLabel = [](settings::MedalProgress m) -> std::string {
        switch (m) {
        case settings::MedalProgress::Paused: return lang::text("PLAY_MEDALS_PAUSED");
        case settings::MedalProgress::Always: return lang::text("PLAY_MEDALS_ALWAYS");
        default: return lang::text("PLAY_MEDALS_OFF");
        }
    };
    if (enumRow(lang::text("PLAY_MEDAL_PROGRESS").c_str(), s.medalProgress, +medalLabel,
                lang::text("PLAY_MEDAL_PROGRESS_HELP").c_str()))
        s_changed = true;
    heading(lang::text("PLAY_FLIGHT").c_str());
    if (toggleRow(lang::text("PLAY_AUTO_AIM").c_str(), s.autoAim,
                  lang::text("PLAY_AUTO_AIM_HELP").c_str()))
        s_changed = true;
    if (coopnet::available()) {
        heading(lang::text("MULTIPLAYER").c_str());
        std::string name = s.coopName;
        if (textRow(lang::text("PLAY_PILOT_NAME").c_str(), name, false, lang::text("PLAY_PILOT_NAME_HELP").c_str())) {
            s.coopName = settings::cleanPilotName(name);
            s_changed = true;
        }
        if (toggleRow(lang::text("PLAY_SHOW_POSITION").c_str(), s.coopShowPosition, lang::text("PLAY_SHOW_POSITION_HELP").c_str()))
            s_changed = true;
    }
    if (foldHeading(lang::text("PLAY_ORIGINAL_GAME_BUGS").c_str(), 8)) {
        if (toggleRow(lang::text("PLAY_MISSILES_CHASE_ENEMIES_ONLY").c_str(), s.fixMissileTargets,
                      lang::text("PLAY_MISSILES_CHASE_ENEMIES_ONLY_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_LAVA_SPLASHES").c_str(), s.fixLavaSplashes,
                      lang::text("PLAY_LAVA_SPLASHES_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_SHIP_SHADOW_STRIPES").c_str(), s.fixShadowStripes,
                      lang::text("PLAY_SHIP_SHADOW_STRIPES_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_LASER_BOLTS_CUT_OFF").c_str(), s.fixBoltCutoff,
                      lang::text("PLAY_LASER_BOLTS_CUT_OFF_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_CAPITAL_SHIP_AIM").c_str(), s.fixCapitalAim,
                      lang::text("PLAY_CAPITAL_SHIP_AIM_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_LET_VOICE_LINES_FINISH").c_str(), s.finishVoices,
                      lang::text("PLAY_LET_VOICE_LINES_FINISH_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_LET_CUTSCENE_LINES_FINISH").c_str(), s.cutsceneVoiceHold,
                      lang::text("PLAY_LET_CUTSCENE_LINES_FINISH_HELP").c_str()))
            s_changed = true;
        if (toggleRow(lang::text("PLAY_SOUND_SETTINGS_RESTORE_DEFAULTS").c_str(), s.fixSoundMenu,
                      lang::text("PLAY_SOUND_SETTINGS_RESTORE_DEFAULTS_HELP").c_str()))
            s_changed = true;
    }
    heading(lang::text("PLAY_MODDING").c_str());
    if (toggleRow(lang::text("PLAY_DRAG_MOD_GUIS_BY").c_str(), s.guiDrag,
                  lang::text("PLAY_DRAG_MOD_GUIS_BY_HELP").c_str()))
        s_changed = true;
    if (buttonRow(lang::text("PLAY_MOD_GUI_SPOTS").c_str(), lang::text("PLAY_PUT_ALL_BACK").c_str(), lang::text("PLAY_PUT_ALL_BACK_HELP").c_str()))
        modui::forgetPosition("");
    ext::settingsRows[int(ext::Page::Gameplay)]();
    // Friendly fire moved to the cheats mod (cheat friendly_fire; the saved F1 value is its start value).
}

std::string speakersLabel(settings::Speakers sp) {
    switch (sp) {
    case settings::Speakers::Stereo: return lang::text("SOUND_STEREO");
    case settings::Speakers::Surround51: return lang::text("SOUND_51");
    case settings::Speakers::Surround71: return lang::text("SOUND_71");
    default: {
        const int n = audio::outputChannels();
        return n == 8 ? lang::text("SOUND_AUTO_71") : n == 6 ? lang::text("SOUND_AUTO_51") : lang::text("SOUND_AUTO_STEREO");
    }
    }
}

void pageAudio(settings::Settings& s) {
    heading(lang::text("SOUND_VOLUME").c_str());
    if (percentRow(lang::text("SOUND_MASTER_VOLUME").c_str(), s.volume,
                   lang::text("SOUND_MASTER_VOLUME_HELP").c_str()))
        s_changed = true;
    heading(lang::text("SOUND_OUTPUT").c_str());
    if (enumRow(lang::text("SOUND_SPEAKERS").c_str(), s.speakers, speakersLabel,
                lang::text("SOUND_SPEAKERS_HELP").c_str())) {
        s_changed = true;
        audio::setSpeakers(int(s.speakers));
    }
    if (toggleRow(lang::text("SOUND_SOUND_IN_BACKGROUND").c_str(), s.backgroundAudio,
                  lang::text("SOUND_SOUND_IN_BACKGROUND_HELP").c_str()))
        s_changed = true;
}

void infoRow(const char* text, const std::string& value, const char* help, ImU32 col);  // (below)

void pageCheats(settings::Settings& s) {
    heading(lang::text("CHEAT_REBEL_ALLIANCE_CLEARANCE").c_str());
    if (toggleRow(lang::text("CHEAT_INVINCIBILITY").c_str(), s.invincible, lang::text("CHEAT_INVINCIBILITY_HELP").c_str())) s_changed = true;
    if (toggleRow(lang::text("CHEAT_INFINITE_LIVES").c_str(), s.infiniteLives, lang::text("CHEAT_INFINITE_LIVES_HELP").c_str())) s_changed = true;
    if (toggleRow(lang::text("CHEAT_INFINITE_BOMBS").c_str(), s.infiniteAmmo, lang::text("CHEAT_INFINITE_BOMBS_HELP").c_str())) s_changed = true;
    if (toggleRow(lang::text("CHEAT_PERFECT_MISSION_STATS").c_str(), s.perfectStats,
                  lang::text("CHEAT_PERFECT_MISSION_STATS_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("CHEAT_ALL_CRAFT").c_str(), s.allCraft,
                  lang::text("CHEAT_ALL_CRAFT_HELP").c_str()))
        s_changed = true;
    heading(lang::text("CHEAT_PASSCODES").c_str());
    if (s_launcher) {  // (the game loads its save at boot, over anything set now)
        infoRow(lang::text("CHEAT_PASSCODE_UNLOCKS").c_str(), lang::text("CHEAT_IN_THE_GAME").c_str(),
                lang::text("CHEAT_IN_THE_GAME_HELP").c_str(), kDim);
        return;
    }
    // the game's own unlocks: kept in its save like codes entered in Options > Passcodes
    for (int i = 0; i < unlocks::Count; i++) {
        bool v = unlocks::state(i) == 1;
        if (toggleRow(unlocks::name(i), v, unlocks::help(i))) unlocks::set(i, v);
    }
    // (issue #66; hle_game.cpp refundFrame: in the menus only, the game's save loaded)
    if (unlocks::state(0) >= 0 && !mission::retryAvailable()) {
        const std::string done = mission::refundResult();
        const std::string help = lang::text("CHEAT_REFUND_HELP") + (done.empty() ? std::string() : "\n" + done);
        if (confirmRow(lang::text("CHEAT_REFUND_BONUS_MISSIONS").c_str(), lang::text("CHEAT_REFUND").c_str(), lang::text("CHEAT_PRESS_AGAIN_REFUND").c_str(), s_confirmRefund, help.c_str())) {
            logf("menu", "refund bonus missions");
            mission::refundBonusMissions();
        }
    }
}

// --- achievements: RetroAchievements (achievements.cpp) ---------------------------------------
// A text value: A / Enter starts typing (a keyboard; Steam Deck's on-screen keyboard comes up
// with SDL's text input), Enter or the controller's A ends it, Esc or B cancels.
bool s_textEditing = false;
int s_textRow = -1, s_textSection = -1, s_textFrames = 0;
char s_textBuf[256] = {};

bool textRow(const char* text, std::string& value, bool password, const char* help) {
    const bool sel = rowBegin(text, help);
    const int idx = s_row - 1;
    const float w = 380.f * s_ui, h = ImGui::GetFrameHeight();
    const bool editing = s_textEditing && s_textRow == idx && s_textSection == s_section;
    ImGui::PushID(text);
    bool changed = false;
    if (editing) {
        ImGui::SetNextItemWidth(w);
        if (s_textFrames++ == 0) ImGui::SetKeyboardFocusHere();
        const ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll |
                                          (password ? ImGuiInputTextFlags_Password : 0);
        const bool enter = ImGui::InputText("##text", s_textBuf, sizeof s_textBuf, flags);
        const bool lost = s_textFrames > 2 && !ImGui::IsItemActive();
        if (enter || s_padPress[NavAccept]) {
            value = s_textBuf;
            changed = true;
            s_textEditing = false;
        } else if (lost || s_padPress[NavBack] || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            s_textEditing = false;
        }
        if (!s_textEditing) memset(s_textBuf, 0, sizeof s_textBuf);
    } else {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("##textbox", ImVec2(w, h));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        valueFrame(dl, p, ImVec2(p.x + w, p.y + h), sel, ImGui::IsItemHovered());
        std::string shown = value.empty() ? std::string(sel ? lang::text("TEXT_PRESS_TO_TYPE").c_str() : "-")
                                          : password ? std::string(std::min<size_t>(value.size(), 24), '*') : value;
        // a long value (a path) shows its end: "...\Rogue Leader (USA).rvz"
        const float room = w - 28.f * s_ui;
        if (ImGui::CalcTextSize(shown.c_str()).x > room) {
            size_t cut = 0;
            while (cut < shown.size() && ImGui::CalcTextSize(("..." + shown.substr(cut)).c_str()).x > room)
                do cut++;
                while (cut < shown.size() && (u8(shown[cut]) & 0xC0) == 0x80);  // (whole UTF-8 characters)
            shown = "..." + shown.substr(cut);
        }
        const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + 14.f * s_ui, p.y + (h - ts.y) * 0.5f),
                    value.empty() ? kDim : (sel ? kGold : kText), shown.c_str());
        if (clicked || (sel && s_in.accept)) {
            s_textEditing = true;
            s_textRow = idx;
            s_textSection = s_section;
            s_textFrames = 0;
            snprintf(s_textBuf, sizeof s_textBuf, "%s", value.c_str());
        }
    }
    ImGui::PopID();
    return changed;
}

// a row that only shows something
void infoRow(const char* text, const std::string& value, const char* help, ImU32 col = kText) {
    const bool sel = rowBegin(text, help);
    ImGui::PushStyleColor(ImGuiCol_Text, sel ? vec(kGold) : vec(col));
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
}

std::string s_raUser, s_raPassword;  // typed into the login rows (the password is never stored)
bool s_raUserInit = false;
std::string s_raNote;                // the menu's own message (Dolphin's login)
bool s_confirmLogout = false;
int s_raDolphin = -1;                // Dolphin has a login: -1 not looked yet

#ifndef __ANDROID__
// "Log in with your phone"'s QR code under its row (ra_phone.cpp): black on white with the 4 modules
// of white around it that readers need, each module whole pixels (sharp edges), and how it's going
// beside it. Scrolled into view once when it appears.
bool s_phoneCodeShown = false;
void phoneCode(const ra::PhoneLogin& ph) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fs = ImGui::GetFontSize();
    const float x0 = std::floor(p0.x + s_valueX), y0 = std::floor(p0.y + 6.f * s_ui);
    float side = 0.f;
    if (ph.size && ph.state == ra::PhoneLogin::Waiting) {
        const int total = ph.size + 8;
        const int m = std::max(3, int(std::floor(std::min(320.f * s_ui, fs * 15.f) / float(total))));
        side = float(m * total);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + side, y0 + side), IM_COL32_WHITE);
        for (int y = 0; y < ph.size; y++)
            for (int x = 0; x < ph.size;) {  // (a row's runs of dark modules, a rectangle each)
                if (!ra::phoneLoginDark(ph, x, y)) {
                    x++;
                    continue;
                }
                int x1 = x;
                while (x1 < ph.size && ra::phoneLoginDark(ph, x1, y)) x1++;
                dl->AddRectFilled(ImVec2(x0 + float((4 + x) * m), y0 + float((4 + y) * m)),
                                  ImVec2(x0 + float((4 + x1) * m), y0 + float((5 + y) * m)), IM_COL32_BLACK);
                x = x1;
            }
    }
    std::string text;
    if (ph.state == ra::PhoneLogin::LoggingIn) {
        text = lang::text("RA_LOGGING_IN_TEXT");
    } else if (!ph.size) {
        text = lang::text("RA_PHONE_MAKING_CODE");
    } else {
        if (!ph.msg.empty()) text = ph.msg + "\n\n";
        char left[16];
        snprintf(left, sizeof left, "%d:%02d", ph.secsLeft / 60, ph.secsLeft % 60);
        text += lang::text("RA_PHONE_SCAN", {ph.where, left});
    }
    const float tx = x0 + (side > 0.f ? side + 24.f * s_ui : 0.f);
    const float wrap = std::max(160.f * s_ui, p0.x + ImGui::GetContentRegionAvail().x - tx - 12.f * s_ui);
    dl->AddText(ImGui::GetFont(), fs, ImVec2(tx, y0), kText, text.c_str(), nullptr, wrap);
    const float textH = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap).y;
    ImGui::Dummy(ImVec2(0.f, std::max(side, textH) + 14.f * s_ui));
    if (!s_phoneCodeShown && side > 0.f) {
        s_phoneCodeShown = true;
        ImGui::ScrollToRect(ImGui::GetCurrentWindow(), ImRect(ImVec2(x0, p0.y), ImGui::GetItemRectMax()),
                            ImGuiScrollFlags_KeepVisibleEdgeY);
    }
}
#endif

void pageAchievements(settings::Settings& s) {
    const ra::Status st = ra::status();
    heading(lang::text("RA_HEADING").c_str());
    if (toggleRow(lang::text("RA_ACHIEVEMENTS").c_str(), s.achievements,
                  lang::text("RA_ACHIEVEMENTS_HELP").c_str())) {
        s_changed = true;
        ra::setEnabled(s.achievements);
    }
    if (!st.loggedIn) {
        if (!s_raUserInit) {
            s_raUser = s.raUser;
            s_raUserInit = true;
        }
        textRow(lang::text("RA_USERNAME").c_str(), s_raUser, false, lang::text("RA_USERNAME_HELP").c_str());
        textRow(lang::text("RA_PASSWORD").c_str(), s_raPassword, true,
                lang::text("RA_PASSWORD_HELP").c_str());
        if (buttonRow(lang::text("RA_LOG_IN").c_str(), st.busy ? lang::text("RA_LOGGING_IN").c_str() : lang::text("RA_LOG_IN_CAPTION").c_str(),
                      lang::text("RA_LOG_IN_HELP").c_str()) &&
            !st.busy) {
            if (s_raUser.empty() || s_raPassword.empty()) {
                s_raNote = lang::text("RA_TYPE_NAME_FIRST");
            } else {
                if (!s.achievements) {
                    s.achievements = true;
                    s_changed = true;
                }
                s_raNote.clear();
                ra::login(s_raUser, s_raPassword);
                s_raPassword.clear();
            }
        }
#ifndef __ANDROID__
        {
            // ra_web_login.cpp: the same login, typed on a page in the browser (a real keyboard,
            // the browser's password manager)
            const bool web = ra::webLoginRunning();
            if (buttonRow(lang::text("RA_WEB_LOGIN").c_str(), web ? lang::text("RA_WEB_OPEN_AGAIN").c_str() : lang::text("RA_WEB_OPEN").c_str(),
                          web ? lang::text("RA_WEB_LOGIN_HELP_WAITING").c_str()
                              : lang::text("RA_WEB_LOGIN_HELP").c_str())) {
                std::string url, err;
                if (ra::webLoginStart(url, err)) {
                    openUrl(url);
                    s_raNote = lang::text("RA_WEB_SIGN_IN");
                } else {
                    s_raNote = err;
                }
            }
        }
#endif
#ifndef __ANDROID__
        {
            // ra_phone.cpp: the same login, typed on the player's phone (its keyboard, its saved
            // passwords): a QR code opens a page Red Two serves on this network while it's shown
            const ra::PhoneLogin ph = ra::phoneLoginStatus();
            const bool active = ph.state == ra::PhoneLogin::Waiting || ph.state == ra::PhoneLogin::LoggingIn;
            const std::string caption = ph.state == ra::PhoneLogin::LoggingIn ? lang::text("RA_LOGGING_IN")
                                        : active && ph.whereCount > 1          ? lang::text("RA_PHONE_NEXT_ADDRESS")
                                        : active                               ? lang::text("RA_PHONE_CODE_BELOW")
                                                                               : lang::text("RA_PHONE_SHOW_CODE");
            std::string help =
                active ? lang::text("RA_PHONE_HELP_ACTIVE")
                       : lang::text("RA_PHONE_HELP");
            if (active && ph.whereCount > 1)
                help += lang::text("RA_PHONE_NEXT_HELP", {std::to_string(ph.whereN), std::to_string(ph.whereCount)});
#ifdef _WIN32
            help += lang::text("RA_PHONE_HELP_WINDOWS");
#endif
            if (buttonRow(lang::text("RA_PHONE_LOGIN").c_str(), caption.c_str(), help.c_str()) && ph.state != ra::PhoneLogin::LoggingIn) {
                if (!s.achievements) {
                    s.achievements = true;
                    s_changed = true;
                }
                ra::phoneLoginStart();
            }
            if (active) {
                phoneCode(ph);
            } else {
                s_phoneCodeShown = false;
                if (ph.state == ra::PhoneLogin::Failed && !ph.msg.empty())
                    infoRow(lang::text("RA_PHONE_LOGIN_FAILED").c_str(), ph.msg, ph.msg.c_str(), kAmber);
            }
        }
#endif
        if (s_raDolphin < 0) s_raDolphin = ra::dolphinLoginAvailable() ? 1 : 0;
        if (s_raDolphin == 1 && buttonRow(lang::text("RA_DOLPHIN_LOGIN").c_str(), lang::text("RA_DOLPHIN_IMPORT").c_str(),
                                          lang::text("RA_DOLPHIN_LOGIN_HELP").c_str())) {
            ra::importDolphinLogin(s_raNote);
            s_changed = false;  // (saved by the import)
        }
    } else {
        s_raNote.clear();  // (logged in: the Account row says it)
#ifndef __ANDROID__
        if (const ra::PhoneLogin ph = ra::phoneLoginStatus(); ph.state == ra::PhoneLogin::Waiting)
            ra::phoneLoginStop();  // (logged in another way meanwhile: the page goes)
#endif
        infoRow(lang::text("RA_ACCOUNT").c_str(), lang::text("RA_ACCOUNT_POINTS", {st.user, std::to_string(st.score)}), lang::text("RA_ACCOUNT_HELP").c_str());
        if (confirmRow(lang::text("RA_LOG_OUT").c_str(), lang::text("RA_LOG_OUT_CAPTION").c_str(), lang::text("RA_LOG_OUT_AGAIN").c_str(), s_confirmLogout,
                       lang::text("RA_LOG_OUT_HELP").c_str()))
            ra::logout();
    }
    if (toggleRow(lang::text("RA_NOTIFICATIONS").c_str(), s.raNotifications, lang::text("RA_NOTIFICATIONS_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("RA_ENCORE").c_str(), s.raEncore,
                  lang::text("RA_ENCORE_HELP").c_str()))
        s_changed = true;
    const std::string note = !s_raNote.empty() ? s_raNote : st.message;
    if (!note.empty()) infoRow(lang::text("RA_STATUS").c_str(), note, note.c_str(), kAmber);

    heading(lang::text("RA_THIS_GAME").c_str());
    if (!st.enabled) {
        infoRow(lang::text("RA_ACHIEVEMENTS").c_str(), lang::text("RA_OFF").c_str(), lang::text("RA_OFF_HELP").c_str(), kDim);
        return;
    }
    if (!st.gameLoaded) {
        infoRow(lang::text("RA_ACHIEVEMENTS").c_str(), st.busy ? lang::text("RA_LOADING").c_str() : st.loggedIn ? "-" : lang::text("RA_LOG_IN_TO_SEE").c_str(), nullptr, kDim);
        return;
    }
    const std::string sum = lang::text("RA_PROGRESS_TEXT", {std::to_string(st.unlocked), std::to_string(st.total),
                                                            std::to_string(st.points), std::to_string(st.pointsTotal)});
    infoRow(lang::text("RA_PROGRESS").c_str(), sum, st.game.c_str());
    for (const ra::Achievement& a : ra::achievements()) {
        static std::string help;
        help = a.description;
        const bool sel = rowBegin(a.title.c_str(), help.c_str());
        const float h = ImGui::GetFrameHeight();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (void* tex = ra::image(a.badgeUrl))
            dl->AddImage(ImTextureID(uintptr_t(tex)), p, ImVec2(p.x + h, p.y + h), ImVec2(0, 0), ImVec2(1, 1),
                         a.unlocked ? IM_COL32_WHITE : IM_COL32(150, 150, 150, 200));
        ImGui::Dummy(ImVec2(h, h));
        ImGui::SameLine();
        const std::string pts = std::to_string(a.points);
        const std::string v = a.unlocked ? lang::text("RA_UNLOCKED_POINTS", {pts})
                              : !a.progress.empty() ? lang::text("RA_PROGRESS_POINTS", {a.progress, pts})
                                                    : lang::text("RA_POINTS", {pts});
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, a.unlocked ? vec(kGold) : sel ? vec(kText) : vec(kDim));
        ImGui::TextUnformatted(v.c_str());
        ImGui::PopStyleColor();
    }
}

// --- mods: texture packs, codes, importing from Dolphin -------------------------------------
mods::DolphinScan s_dolphin;       // what Dolphin has for this game (the last scan's findings)
bool s_dolphinHave = false;        // a scan has finished
bool s_dolphinStale = true;        // scan again when the page shows next (menu opened, import done)
std::future<mods::DolphinScan> s_dolphinJob;
bool s_confirmSave = false;        // the save import asks for a second press

// Scanning Dolphin reads its folders, its texture packs file by file (and Red Two's copy of
// them): 1.4 s for the user's 6 GB pack, and on the game thread the game showed no frame
// meanwhile whenever the menu opened on the MODS page. A thread of its own scans now; the page
// shows the last scan's findings, or "looking", until it is done.
void dolphinScanPoll() {
    if (s_dolphinJob.valid() && s_dolphinJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        s_dolphin = s_dolphinJob.get();
        s_dolphinHave = true;
    }
    if (s_dolphinStale && !s_dolphinJob.valid()) {
        s_dolphinStale = false;
        s_dolphinJob = std::async(std::launch::async, [] {
            const u64 t0 = tbNow();
            mods::DolphinScan s;
            try {
                s = mods::scanDolphin();
            } catch (const std::exception& e) {
                logf("menu", "Dolphin scan failed: %s", e.what());
            }
            logf("menu", "Dolphin scan: %.0f ms, %s, %zu saves, %zu texture packs, %zu codes", double(tbNow() - t0) * 1000.0 / double(kTbClock),
                 s.found ? "found" : "not found", s.saves.size(), s.packs.size(), s.codes.size());
            return s;
        });
    }
}
std::string s_modsStatus;          // the last import's outcome

std::string gigabytes(uint64_t b) {
    char t[32];
    // (binary units, as Explorer shows them)
    snprintf(t, sizeof t, b >= (1ull << 30) ? "%.1f" : "%.0f", b >= (1ull << 30) ? double(b) / double(1ull << 30) : double(b) / double(1ull << 20));
    return b >= (1ull << 30) ? lang::text("UNIT_GB", {t}) : lang::text("UNIT_MB", {t});
}

// a folder in the system's file manager. Linux paths start with '/', so file:// + the path (it was
// "file:///" + "/home/...": four slashes); every byte but unreserved ones and separators is
// percent-encoded ("Red Two", non-ASCII names, '#', '%').
void openFolder(const std::string& dir) {
#ifdef _WIN32
    std::string url = "file:///";
#else
    std::string url = "file://";
#endif
    static const char kHex[] = "0123456789ABCDEF";
    for (const unsigned char c : dir) {
        if (c == '\\') url += '/';
        else if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') url += char(c);
        else {
            url += '%';
            url += kHex[c >> 4];
            url += kHex[c & 15];
        }
    }
    if (!SDL_OpenURL(url.c_str())) logf("menu", "cannot open %s: %s", url.c_str(), SDL_GetError());
    else logf("menu", "opened %s", url.c_str());
}

// text shortened with "..." to fit `w` pixels in the current font
std::string fitText(const std::string& text, float w) {
    if (ImGui::CalcTextSize(text.c_str()).x <= w) return text;
    std::string t = text;
    while (!t.empty() && ImGui::CalcTextSize((t + "...").c_str()).x > w) {
        t.pop_back();
        while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80) t.pop_back();  // (whole UTF-8 characters)
        if (!t.empty() && static_cast<unsigned char>(t.back()) >= 0xC0) t.pop_back();
    }
    return t + "...";
}

// --- choosing a texture pack folder ----------------------------------------------------------
// The MODS page's folder browser: a pack can stay where it was unpacked (~/Downloads, an SD card)
// instead of going into Red Two's own folder. It is part of the menu, driven like every page: a
// system file dialog or file manager does not show in the Steam Deck's Game Mode.
// A opens a folder (or picks "Use this folder"), X / Backspace goes up, B / Esc goes back.
struct BrowseEntry {
    std::string name, path;
    bool pack = false;  // named GSWE64 / GSW, or holding such a folder
    // the disc browser's image files: Rogue Leader (USA) or not, and what it is / why not
    bool file = false, ok = false;
    std::string help;
};
// what the browser picks: a texture pack folder (MODS) or the game disc image (GAME's disc page)
enum class BrowseMode { Textures, Disc };
BrowseMode s_browseMode = BrowseMode::Textures;
int s_browseSection = 0;                 // the page it is shown on (Mods / Game)
bool s_browsing = false;
std::string s_browseDir;                 // the folder shown
std::string s_browseParent;              // its parent ("" at a root)
std::vector<BrowseEntry> s_browseList;   // its folders
std::vector<BrowseEntry> s_browsePlaces; // home, Downloads, SD cards / drives
std::string s_browseNote;                // what choosing it loads
std::string s_browseError;               // why it could not be listed
int s_browseReturnRow = 0;               // the page's row to go back to
bool s_browseLeft = false;               // left this frame: the page's rows were the browser's

std::filesystem::path u8path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }
std::string u8str(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
// without a trailing separator, but for a root ("/", "C:\")
std::filesystem::path tidyPath(const std::string& dir) {
    std::filesystem::path p = u8path(dir).lexically_normal();
    if (!p.has_filename() && p != p.root_path()) p = p.parent_path();
    return p;
}

std::vector<BrowseEntry> browsePlaces() {
    namespace fs = std::filesystem;
    std::vector<BrowseEntry> out;
    std::vector<std::string> seen;  // canonical paths (an SD card can be reached through a link too)
    const auto add = [&](const std::string& name, const char* dir) {
        std::error_code ec;
        if (!dir || !*dir || !fs::is_directory(u8path(dir), ec)) return;
        const fs::path p = tidyPath(dir);
        const std::string key = u8str(fs::weakly_canonical(p, ec));
        for (const auto& s : seen)
            if (s == key) return;
        seen.push_back(key);
        out.push_back({name, u8str(p), false});
    };
    add(lang::text("BROWSE_HOME"), SDL_GetUserFolder(SDL_FOLDER_HOME));
    add(lang::text("BROWSE_DOWNLOADS"), SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS));
    add(lang::text("BROWSE_DESKTOP"), SDL_GetUserFolder(SDL_FOLDER_DESKTOP));
#ifdef _WIN32
    for (char d = 'C'; d <= 'Z'; d++) {
        const char root[4] = {d, ':', '\\', 0};
        add(lang::text("BROWSE_DRIVE", {std::string(1, d)}), root);
    }
#else
    // SD cards and USB drives: SteamOS (udisks) mounts them in /run/media/<user>/<label>
    const char* user = getenv("USER");
    for (const std::string base : {std::string("/run/media/") + (user ? user : ""), std::string("/run/media")}) {
        std::error_code ec;
        for (fs::directory_iterator it(u8path(base), fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            const std::string name = u8str(it->path().filename());
            if (!it->is_directory(e2) || name == "root" || (user && name == user)) continue;  // (users' mount folders)
            add(lang::text("BROWSE_SD_CARD", {name}), u8str(it->path()).c_str());
        }
    }
#endif
    add(lang::text("BROWSE_RED_TWO_FOLDER"), mods::userDir().c_str());
    return out;
}

void browseOpen(const std::string& dir) {
    namespace fs = std::filesystem;
    const fs::path p = tidyPath(dir);
    s_browseDir = u8str(p);
    s_browseParent = p.has_relative_path() ? u8str(p.parent_path()) : std::string();
    s_browseList.clear();
    s_browseError.clear();
    std::error_code ec;
    for (fs::directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code e2;
        const std::string name = u8str(it->path().filename());
        if (name.empty() || name[0] == '.') continue;  // hidden
        const std::string path = u8str(it->path());
        if (!it->is_directory(e2)) {  // (links to folders count)
            // the disc browser: image files, each looked at (its header: which game it is)
            if (s_browseMode != BrowseMode::Disc || !it->is_regular_file(e2)) continue;
            std::string ext = u8str(it->path().extension());
            for (auto& ch : ext) ch = char(tolower(static_cast<unsigned char>(ch)));
            if (ext != ".iso" && ext != ".gcm" && ext != ".ciso" && ext != ".rvz" && ext != ".wia") continue;
            BrowseEntry e{name, path};
            e.file = true;
            std::string what;
            const std::string problem = discProblem(path, &what);
            e.ok = problem.empty();
            e.help = e.ok ? what : problem;
            s_browseList.push_back(std::move(e));
            continue;
        }
        if (s_browseMode == BrowseMode::Disc) {
            s_browseList.push_back({name, path});
            continue;
        }
        const auto kind = mods::textureFolderKind(path);
        s_browseList.push_back({name, path, kind == mods::FolderKind::Pack || kind == mods::FolderKind::HoldsPack});
    }
    if (ec) s_browseError = lang::text("BROWSE_CANNOT_READ", {ec.message()});
    // (disc images first: Rogue Leader before the rest)
    std::sort(s_browseList.begin(), s_browseList.end(), [](const BrowseEntry& a, const BrowseEntry& b) {
        if (a.file != b.file) return a.file;
        if (a.ok != b.ok) return a.ok;
        return SDL_strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    s_rowSel[s_browseSection] = 0;
    s_scrollToSel = true;
    if (s_browseMode == BrowseMode::Disc) return;
    std::string pack;
    switch (mods::textureFolderKind(s_browseDir, &pack)) {
    case mods::FolderKind::Pack: s_browseNote = lang::text("BROWSE_IS_PACK"); break;
    case mods::FolderKind::HoldsPack: s_browseNote = lang::text("BROWSE_HOLDS_PACK", {pack}); break;
    default:
        s_browseNote = lang::text("BROWSE_NO_PACK");
        break;
    }
}

// the browser on a page (the folder given, else Downloads, else home)
void browseBegin(BrowseMode mode, int section, std::string start) {
    std::error_code ec;
    s_browseMode = mode;
    s_browseSection = section;
    s_browseReturnRow = s_rowSel[section];
    s_browsePlaces = browsePlaces();
    if (start.empty() || !std::filesystem::is_directory(u8path(start), ec)) {
        const char* dl = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
        const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
        start = dl && std::filesystem::is_directory(u8path(dl), ec) ? dl : home ? home : "/";
    }
    s_browsing = true;
    browseOpen(start);
}

void browseStart(const settings::Settings& s) { browseBegin(BrowseMode::Textures, Mods, s.texturesFolder); }

void browseClose() {
    if (!s_browsing) return;
    s_browsing = false;
    s_browseLeft = true;
    s_rowSel[s_browseSection] = s_browseReturnRow;
    s_scrollToSel = true;
}

// a full-width row: a name (shortened to fit) and a tag at the right; true when picked
bool folderRow(const char* text, const char* tag, const char* help, ImU32 tagCol = kText) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float rowW = ImGui::GetContentRegionAvail().x, h = ImGui::GetFrameHeight();
    const bool sel = rowBegin("", help);
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(text);
    const bool clicked = ImGui::InvisibleButton("##folder", ImVec2(rowW, h));
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float tagW = ImGui::CalcTextSize(tag).x, pad = 20.f * s_ui;
    const float ty = p.y + (h - ImGui::GetFontSize()) * 0.5f;
    const std::string label = fitText(text, rowW - tagW - 3.f * pad);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + pad, ty), sel ? kGold : kText, label.c_str());
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + rowW - tagW - pad, ty), sel ? kGold : tagCol, tag);
    return clicked || (sel && s_in.accept);
}

// 1175 -> "1,175"
std::string withCommas(size_t n) {
    std::string d = std::to_string(n);
    for (int i = int(d.size()) - 3; i > 0; i -= 3) d.insert(size_t(i), ",");
    return d;
}

// The textures loaded from the folder chosen in the menu, and why there are none (mods' note)
size_t chosenPackTextures(std::string* note = nullptr) {
    size_t n = 0;
    for (const auto& p : mods::loadedPacks())
        if (p.chosen) {
            n += p.textures;
            if (note && note->empty()) *note = p.note;
        }
    return n;
}

void browseChoose(settings::Settings& s) {
    s.texturesFolder = s_browseDir;
    s.customTextures = true;  // (a folder chosen: textures wanted)
    s_changed = true;
    browseClose();
    mods::setTexturesEnabled(true);  // (loads Red Two's folder and the chosen one again)
    std::string note;
    const size_t n = chosenPackTextures(&note);
    s_modsStatus = n ? lang::text("MODS_TEXTURES_LOADED", {withCommas(n), s.texturesFolder})
                     : note.empty() ? lang::text("MODS_NO_TEXTURES", {s.texturesFolder})
                                    : lang::text("MODS_NO_TEXTURES_WHY", {s.texturesFolder, note});
    logf("menu", "texture folder chosen: %s (%zu textures)", s.texturesFolder.c_str(), n);
}

// --- the game disc (GAME: the launcher's first page) ---------------------------------------
// The disc image the game boots from: --disc, else the one chosen here before (setting
// disc_path), else one found next to the program or in the user folder (main.cpp). With none (or
// one that is not Rogue Leader, USA, revision 0) the launcher opens on the disc page and the game
// cannot start until one is chosen: a path typed or pasted, the system's file dialog, or the
// browser (folders and disc images; it works with a controller and in the Steam Deck's Game
// Mode, where no system dialog shows). In game a new choice applies from the next start.
std::string s_discPath;     // the disc in use (the launcher: the one the game will start with)
std::string s_discWhat;     // what it is (discProblem)
std::string s_discProblem;  // why s_discPath cannot be used ("" if it can)
std::string s_discNote;     // why the launcher asks (main.cpp: a chosen disc that went away, ...)
std::string s_discError;    // the last choice that was refused, and why
std::string s_discEdit;     // the path row's text
bool s_discPage = false;    // the disc page instead of GAME's rows
bool s_discChanged = false; // chosen in game: for the next start
int s_discReturnRow = 0;

bool discReady() { return !s_discPath.empty() && s_discProblem.empty(); }

void discPageOpen() {
    if (s_discPage) return;
    s_discReturnRow = s_rowSel[Game];
    s_discPage = true;
    s_discError.clear();
    s_discEdit = s_discPath;
    s_rowSel[Game] = 0;
    s_scrollToSel = true;
    s_section = Game;
}

void discPageClose() {
    s_discPage = false;
    s_browseLeft = true;  // (GAME's own rows again next frame)
    s_rowSel[Game] = s_discReturnRow;
    s_scrollToSel = true;
}

// a path the player chose: kept when it is the disc (and remembered for the next starts)
bool discChoose(const std::string& path) {
    std::string what;
    std::string p = path;
    while (!p.empty() && (p.back() == ' ' || p.back() == '"')) p.pop_back();  // (a pasted "quoted path")
    while (!p.empty() && (p.front() == ' ' || p.front() == '"')) p.erase(p.begin());
    const std::string problem = discProblem(p, &what);
    if (!problem.empty()) {
        s_discError = p + ": " + problem;
        logf("menu", "disc refused: %s", s_discError.c_str());
        return false;
    }
    s_discError.clear();
    const bool changed = p != s_discPath;
    s_discPath = p;
    s_discWhat = what;
    s_discProblem.clear();
    s_discNote.clear();
    s_discEdit = p;
    settings::get().discPath = p;
    settings::save();
    if (changed && !s_launcher) s_discChanged = true;
    logf("menu", "disc chosen: %s (%s)", p.c_str(), what.c_str());
    if (s_launcher) s_rowSel[Game] = 0;  // (Start game, at the top of the disc page)
    return true;
}

// the system's file dialog (SDL_ShowOpenFileDialog: Windows' own, a desktop portal on Linux):
// its answer comes on another thread
std::mutex s_dialogMutex;
bool s_dialogOpen = false, s_dialogDone = false, s_dialogFailed = false;
std::string s_dialogFile, s_dialogErrorText;

void discDialogOpen() {
    if (s_dialogOpen) return;
    // (the names stay until the dialog answers: one dialog at a time)
    static std::string imagesName, allName;
    imagesName = lang::text("DISC_DIALOG_IMAGES");
    allName = lang::text("DIALOG_ALL_FILES");
    static SDL_DialogFileFilter filters[2];
    filters[0] = {imagesName.c_str(), "iso;gcm;ciso;rvz;wia"};
    filters[1] = {allName.c_str(), "*"};
    std::string start;
    if (!s_discPath.empty()) start = u8str(u8path(s_discPath).parent_path());
    if (start.empty()) {
        const char* dl = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
        start = dl ? dl : "";
    }
    s_dialogOpen = true;
    logf("menu", "disc: file dialog");
    SDL_ShowOpenFileDialog(
        [](void*, const char* const* files, int) {
            std::lock_guard lk(s_dialogMutex);
            s_dialogDone = true;
            s_dialogFailed = files == nullptr;
            if (!files) s_dialogErrorText = SDL_GetError();
            else s_dialogFile = files[0] ? files[0] : "";
        },
        nullptr, aurora_get_window(), filters, 2, start.empty() ? nullptr : start.c_str(), false);
}

void discDialogPoll() {
    std::string file;
    {
        std::lock_guard lk(s_dialogMutex);
        if (!s_dialogDone) return;
        s_dialogDone = s_dialogOpen = false;
        if (s_dialogFailed) {
            s_discError = lang::text("DISC_NO_DIALOG", {s_dialogErrorText});
            logf("menu", "disc: file dialog failed: %s", s_dialogErrorText.c_str());
            return;
        }
        file = s_dialogFile;
    }
    if (!file.empty()) discChoose(file);  // (empty: canceled)
}

// a disc drawn next to the status: gold when ready
void drawDiscIcon(ImDrawList* dl, ImVec2 c, float r, bool ready) {
    const ImU32 col = ready ? kGold : alpha(kDim, 160);
    dl->AddCircleFilled(c, r, ready ? IM_COL32(40, 34, 18, 255) : IM_COL32(20, 26, 40, 255), 48);
    for (int i = 1; i <= 3; i++) dl->AddCircle(c, r * (0.45f + 0.17f * float(i)), alpha(col, 40 + 25 * i), 48, 1.f);
    dl->PathArcTo(c, r * 0.82f, -2.4f, -1.3f, 16);
    dl->PathStroke(alpha(kText, ready ? 120 : 50), 0, 3.f * s_ui);  // (a highlight)
    dl->AddCircle(c, r, col, 48, 2.f * s_ui);
    dl->AddCircleFilled(c, r * 0.18f, IM_COL32(8, 12, 22, 255), 24);
    dl->AddCircle(c, r * 0.3f, alpha(col, 160), 24, 1.5f * s_ui);
}

void pageDisc() {
    discDialogPoll();
    const bool ready = discReady();
    heading(lang::text("DISC_HEADING").c_str());
    // the status: a disc, READY / what is wrong, what it is and where
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 118.f * s_ui, r = 42.f * s_ui;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(10, 18, 34, 200), 6.f * s_ui);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), alpha(ready ? kGold : kAmber, ready ? 110 : 70), 6.f * s_ui, 0, 1.f);
        drawDiscIcon(dl, ImVec2(p.x + 20.f * s_ui + r, p.y + h * 0.5f), r, ready);
        const float tx = p.x + 40.f * s_ui + 2.f * r, tw = w - (tx - p.x) - 16.f * s_ui;
        const std::string title = ready ? lang::text("DISC_READY")
                                  : s_discPath.empty() ? lang::text("DISC_NONE_YET")
                                                       : lang::text("DISC_NOT_THE_DISC");
        drawText(dl, s_fontBig ? s_fontBig : s_font, 30.f * s_ui, ImVec2(tx, p.y + 14.f * s_ui), ready ? kGold : kAmber,
                 title.c_str(), 3.f * s_ui);
        const std::string line1 = ready ? s_discWhat
                                  : s_discPath.empty() ? lang::text("DISC_CHOOSE_BELOW")
                                                       : s_discProblem;
        const float px1 = ImGui::GetFontSize() * 0.8f, px2 = ImGui::GetFontSize() * 0.7f;
        dl->AddText(ImGui::GetFont(), px1, ImVec2(tx, p.y + 56.f * s_ui), kText,
                    fitText(line1.c_str(), tw * ImGui::GetFontSize() / px1).c_str());
        dl->AddText(ImGui::GetFont(), px2, ImVec2(tx, p.y + 84.f * s_ui), kDim,
                    fitText(s_discPath.c_str(), tw * ImGui::GetFontSize() / px2).c_str());
        ImGui::Dummy(ImVec2(w, h + 6.f * s_ui));
    }
    const std::string message = !s_discError.empty() ? s_discError
                                : s_discChanged     ? lang::text("DISC_NEXT_START")
                                                    : s_discNote;
    if (!message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(!s_discError.empty() ? kAmber : kHolo));
        ImGui::TextWrapped("%s", message.c_str());
        ImGui::PopStyleColor();
    }
    if (s_launcher && ready &&
        buttonRow(lang::text("GAME_START").c_str(), lang::text("GAME_LAUNCH").c_str(), lang::text("DISC_START_HELP").c_str(), kAmber)) {
        logf("menu", "launcher: start (disc page)");
        s_launch = true;
    }
    if (textRow(lang::text("DISC_PATH").c_str(), s_discEdit, false,
                lang::text("DISC_PATH_HELP").c_str()))
        discChoose(s_discEdit);
    if (buttonRow(lang::text("DISC_CHOOSE_FILE").c_str(), s_dialogOpen ? lang::text("DIALOG_OPEN").c_str() : lang::text("DIALOG_BROWSE").c_str(),
                  lang::text("DISC_CHOOSE_FILE_HELP").c_str()))
        discDialogOpen();
    if (buttonRow(lang::text("DISC_FIND").c_str(), lang::text("BROWSE_OPEN").c_str(), lang::text("DISC_FIND_HELP").c_str()))
        browseBegin(BrowseMode::Disc, Game, s_discPath.empty() ? std::string() : u8str(u8path(s_discPath).parent_path()));
    if ((!s_launcher || ready) &&
        buttonRow(s_launcher ? lang::text("DISC_OTHER_SETTINGS").c_str() : lang::text("PAGE_BACK").c_str(), lang::text("PAGE_DONE").c_str(), lang::text("DISC_DONE_HELP").c_str()))
        discPageClose();
    ImGui::Dummy(ImVec2(0, 8.f * s_ui));
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kDim));
    ImGui::TextWrapped("%s", lang::text("DISC_ABOUT", {regionList()}).c_str());
    ImGui::PopStyleColor();
}

bool discPageShown() { return s_discPage; }
bool discBrowserShown() { return s_browsing && s_browseMode == BrowseMode::Disc; }

// the GAME row's value: the image's file name (or what is wrong)
std::string discRowText() {
    if (s_discPath.empty()) return lang::text("DISC_ROW_CHOOSE");
    if (!s_discProblem.empty()) return lang::text("DISC_ROW_NOT_USABLE");
    const std::string name = u8str(u8path(s_discPath).filename());
    return fitText(name, 330.f * s_ui);
}

// main.cpp (through gx_bridge.cpp): the disc the game starts with, and why the launcher asks for one
void discSet(const std::string& path, const std::string& note) {
    s_discPath = path;
    s_discNote = note;
    s_discWhat.clear();
    s_discProblem = path.empty() ? std::string() : discProblem(path, &s_discWhat);
    s_discEdit = path;
}

// --- GAME > Game paths: other games' files for mods (game_paths.h) ---------------------------
// The player's own Rebel Strike disc image and Rogue Squadron 3D (PC) folder, chosen once here: every mod and
// importer that uses those games' assets reads them from these paths (thread "Link a Rebel Strike disc path for
// mods", 2026-12-09). A path typed or pasted, or the system's file / folder dialog; Clear forgets it.
constexpr int kPathGames = int(gamepaths::Game::Count);
bool s_pathsPage = false;
int s_pathsReturnRow = 0;
std::string s_pathEdit[kPathGames];   // each path row's text
std::string s_pathError[kPathGames];  // the last choice that was refused, and why
std::mutex s_pathDialogMutex;         // the dialog's answer comes on another thread
bool s_pathDialogOpen = false, s_pathDialogDone = false, s_pathDialogFailed = false;
int s_pathDialogGame = 0;
std::string s_pathDialogFile, s_pathDialogError;

bool pathsPageShown() { return s_pathsPage; }

void pathsPageOpen() {
    if (s_pathsPage) return;
    s_pathsReturnRow = s_rowSel[Game];
    s_pathsPage = true;
    for (int i = 0; i < kPathGames; i++) {
        s_pathEdit[i] = gamepaths::path(gamepaths::Game(i));
        s_pathError[i].clear();
    }
    s_rowSel[Game] = 0;
    s_scrollToSel = true;
    s_section = Game;
}

void pathsPageClose() {
    s_pathsPage = false;
    s_browseLeft = true;  // (GAME's own rows again next frame)
    s_rowSel[Game] = s_pathsReturnRow;
    s_scrollToSel = true;
}

bool pathChoose(gamepaths::Game g, const std::string& path) {
    const int i = int(g);
    std::string why;
    if (!gamepaths::set(g, path, why)) {
        s_pathError[i] = path + ": " + why;
        return false;
    }
    s_pathError[i].clear();
    s_pathEdit[i] = gamepaths::path(g);
    return true;
}

void pathDialogOpen(gamepaths::Game g) {
    if (s_pathDialogOpen || s_dialogOpen) return;
    const std::string cur = gamepaths::path(g);
    std::string start;
    if (!cur.empty()) start = g == gamepaths::Game::Rs1 ? cur : u8str(u8path(cur).parent_path());
    if (start.empty()) {
        const char* dl = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS);
        start = dl ? dl : "";
    }
    s_pathDialogOpen = true;
    s_pathDialogGame = int(g);
    logf("menu", "game paths: %s dialog", gamepaths::id(g));
    const auto done = [](void*, const char* const* files, int) {
        std::lock_guard lk(s_pathDialogMutex);
        s_pathDialogDone = true;
        s_pathDialogFailed = files == nullptr;
        if (!files) s_pathDialogError = SDL_GetError();
        else s_pathDialogFile = files[0] ? files[0] : "";
    };
    if (g == gamepaths::Game::RebelStrike) {
        static std::string imagesName, allName;  // (until the dialog answers)
        imagesName = lang::text("PATHS_DIALOG_IMAGES");
        allName = lang::text("DIALOG_ALL_FILES");
        static SDL_DialogFileFilter filters[2];
        filters[0] = {imagesName.c_str(), "iso;gcm;rvz;wia"};
        filters[1] = {allName.c_str(), "*"};
        SDL_ShowOpenFileDialog(done, nullptr, aurora_get_window(), filters, 2, start.empty() ? nullptr : start.c_str(),
                               false);
    } else {
        SDL_ShowOpenFolderDialog(done, nullptr, aurora_get_window(), start.empty() ? nullptr : start.c_str(), false);
    }
}

void pathDialogPoll() {
    std::string file;
    int game;
    {
        std::lock_guard lk(s_pathDialogMutex);
        if (!s_pathDialogDone) return;
        s_pathDialogDone = s_pathDialogOpen = false;
        game = s_pathDialogGame;
        if (s_pathDialogFailed) {
            s_pathError[game] = lang::text("PATHS_NO_DIALOG", {s_pathDialogError});
            return;
        }
        file = s_pathDialogFile;
    }
    if (!file.empty()) pathChoose(gamepaths::Game(game), file);  // (empty: canceled)
}

void pagePaths() {
    pathDialogPoll();
    heading(lang::text("PATHS_HEADING").c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kDim));
    ImGui::TextWrapped("%s", lang::text("PATHS_ABOUT").c_str());
    ImGui::PopStyleColor();
    for (int i = 0; i < kPathGames; i++) {
        const auto g = gamepaths::Game(i);
        const bool rs = g == gamepaths::Game::RebelStrike;
        ImGui::PushID(i);
        heading(rs ? lang::text("PATHS_REBEL_STRIKE").c_str() : lang::text("PATHS_RS3D").c_str());
        std::string why, what;
        const std::string cur = gamepaths::path(g);
        const bool ok = gamepaths::available(g, &why, &what);
        ImGui::PushStyleColor(ImGuiCol_Text, vec(ok ? kHolo : cur.empty() ? kDim : kAmber));
        if (ok) ImGui::TextWrapped("%s", lang::text("PATHS_READY", {what}).c_str());
        else if (cur.empty()) ImGui::TextWrapped("%s", lang::text("PATHS_NOT_SET", {gamepaths::title(g)}).c_str());
        else ImGui::TextWrapped("%s", lang::text("PATHS_NOT_USABLE", {why}).c_str());
        ImGui::PopStyleColor();
        if (!s_pathError[i].empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(kAmber));
            ImGui::TextWrapped("%s", s_pathError[i].c_str());
            ImGui::PopStyleColor();
        }
        if (textRow(lang::text("DISC_PATH").c_str(), s_pathEdit[i], false,
                    rs ? lang::text("PATHS_REBEL_STRIKE_HELP").c_str()
                       : lang::text("PATHS_RS3D_HELP").c_str()))
            pathChoose(g, s_pathEdit[i]);
        if (buttonRow(rs ? lang::text("DISC_CHOOSE_FILE").c_str() : lang::text("PATHS_CHOOSE_FOLDER").c_str(),
                      s_pathDialogOpen && s_pathDialogGame == i ? lang::text("DIALOG_OPEN").c_str() : lang::text("DIALOG_BROWSE").c_str(),
                      rs ? lang::text("PATHS_CHOOSE_FILE_HELP").c_str()
                         : lang::text("PATHS_CHOOSE_FOLDER_HELP").c_str()))
            pathDialogOpen(g);
        if (!cur.empty() && buttonRow(lang::text("PATHS_CLEAR").c_str(), lang::text("PATHS_FORGET").c_str(),
                                      lang::text("PATHS_CLEAR_HELP").c_str()))
            pathChoose(g, "");
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 8.f * s_ui));
    if (buttonRow(lang::text("PAGE_BACK").c_str(), lang::text("PAGE_DONE").c_str(), lang::text("PATHS_DONE_HELP").c_str()))
        pathsPageClose();
}

// the GAME row's value: how many are set and usable
std::string pathsRowText() {
    int ready = 0;
    for (int i = 0; i < kPathGames; i++) ready += gamepaths::available(gamepaths::Game(i));
    if (!ready) return lang::text("PATHS_NONE_SET");
    return lang::text("PATHS_N_OF_M_SET", {std::to_string(ready), std::to_string(kPathGames)});
}

bool modConfigStepBack();  // (MODS > Mod settings: below)

// B / Esc inside the menu: out of the folder browser, then off the disc page (true: handled)
bool menuStepBack() {
    if (modConfigStepBack()) return true;  // (a mod's settings: back to the MODS list)
    if (s_browsing) {
        browseClose();
        return true;
    }
    if (s_discPage && (!s_launcher || discReady())) {
        discPageClose();
        return true;
    }
    if (pathsPageShown()) {
        pathsPageClose();
        return true;
    }
    return false;
}

void pageBrowse(settings::Settings& s) {
    const bool disc = s_browseMode == BrowseMode::Disc;
    heading(disc ? lang::text("BROWSE_DISC_HEADING").c_str() : lang::text("BROWSE_PACK_HEADING").c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kHolo));
    ImGui::TextWrapped("%s", s_browseDir.c_str());
    ImGui::PopStyleColor();
    std::string go;  // (opened after the rows: they read the list)
    if (!disc && folderRow(lang::text("BROWSE_USE_FOLDER").c_str(), lang::text("BROWSE_SELECT").c_str(), s_browseNote.c_str(), kAmber)) {
        browseChoose(s);
        return;
    }
    if (!s_browseParent.empty() && folderRow(lang::text("BROWSE_PARENT").c_str(), lang::text("BROWSE_UP").c_str(), lang::text("BROWSE_PARENT_HELP").c_str())) go = s_browseParent;
    size_t images = 0;
    for (const BrowseEntry& e : s_browseList) images += e.file;
    if (disc) {
        heading(lang::text("BROWSE_DISC_IMAGES").c_str());
        if (!images) ImGui::TextDisabled("%s", lang::text("BROWSE_NO_IMAGES").c_str());
        if (!s_discError.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(kAmber));
            ImGui::TextWrapped("%s", s_discError.c_str());
            ImGui::PopStyleColor();
        }
    }
    for (size_t i = 0; i < s_browseList.size(); i++) {
        const BrowseEntry& e = s_browseList[i];
        if (!e.file) continue;
        ImGui::PushID(int(i));
        const bool picked =
            folderRow(e.name.c_str(), e.ok ? lang::text("BROWSE_ROGUE_LEADER").c_str() : lang::text("BROWSE_NOT_THIS_ONE").c_str(), e.help.c_str(), e.ok ? kAmber : kDim);
        ImGui::PopID();
        if (picked && discChoose(e.path)) {
            browseClose();
            return;
        }
    }
    heading(lang::text("BROWSE_FOLDERS").c_str());
    if (s_browseList.size() == images)
        ImGui::TextDisabled("%s", s_browseError.empty() ? lang::text("BROWSE_NO_FOLDERS").c_str() : s_browseError.c_str());
    for (size_t i = 0; i < s_browseList.size(); i++) {
        const BrowseEntry& e = s_browseList[i];
        if (e.file) continue;
        ImGui::PushID(int(i));
        if (folderRow(e.name.c_str(), e.pack ? lang::text("BROWSE_TEXTURE_PACK").c_str() : lang::text("BROWSE_OPEN").c_str(),
                      e.pack ? lang::text("BROWSE_PACK_HELP").c_str() : lang::text("BROWSE_OPEN_HELP").c_str(),
                      e.pack ? kAmber : kDim))
            go = e.path;
        ImGui::PopID();
    }
    heading(lang::text("BROWSE_PLACES").c_str());
    for (size_t i = 0; i < s_browsePlaces.size(); i++) {
        const BrowseEntry& e = s_browsePlaces[i];
        ImGui::PushID(int(1000 + i));
        if (folderRow(e.name.c_str(), lang::text("BROWSE_GO").c_str(), e.path.c_str(), kDim)) go = e.path;
        ImGui::PopID();
    }
    if (s_in.clear && !s_browseParent.empty()) go = s_browseParent;
    if (!go.empty()) browseOpen(go);
}

// a texture pack copy finished (the menu may be closed by then): load what it brought
void modsPoll() {
    mods::CopyProgress& copy = mods::packCopy();
    if (!copy.done.exchange(false)) return;
    s_modsStatus = copy.message;
    if (!copy.failed) mods::reloadTextures();
    s_dolphinStale = true;  // (now up to date)
}

// ---- MODS INSTALLED: the Lua mods (mod_list.h), on / off and what each one is ------------------
std::vector<modlist::ModInfo> s_modList;
u64 s_modListTb = 0;       // when it was last read from disk (again every 2 seconds)
std::string s_modShown;    // the mod in the description panel (its folder): the picked one
std::string s_modPicked;   // the mod picked in the list (a click, or the keys / controller moving onto it):
                           // it stays picked while the mouse goes on to the Mod settings row
std::string s_modsNote;    // RELOAD MODS's outcome

// a mod's name and description in the chosen language (its text\<code>.lua MOD_NAME / MOD_DESCRIPTION, else mod.json's)
std::string modName(const modlist::ModInfo& m) { return lang::modText(m.dir, "MOD_NAME", m.name); }

// a mod's state in words, and its colour
std::string modStatus(const modlist::ModInfo& m, ImU32& col, bool shortForm) {
    std::string msg;
    const modlist::Status st = modlist::status(m.folder, &msg);
    const ImU32 red = IM_COL32(255, 110, 80, 255);
    if (!m.enabled) {
        col = kDim;
        if (st == modlist::Status::Loaded || st == modlist::Status::Failed) {
            col = kAmber;
            return shortForm ? lang::text("MODS_STATE_OFF_RUNNING_SHORT") : lang::text("MODS_STATE_OFF_RUNNING");
        }
        return shortForm ? lang::text("OFF") : lang::text("MODS_STATE_OFF");
    }
    switch (st) {
    case modlist::Status::Loaded: col = kHolo; return shortForm ? lang::text("ON") : lang::text("MODS_STATE_RUNNING");
    case modlist::Status::Failed:
        col = red;
        return shortForm ? lang::text("MODS_STATE_ERROR_SHORT")
                         : lang::text("MODS_STATE_ERROR", {msg.empty() ? lang::text("MODS_STATE_ERROR_SEE_LOG") : msg});
    case modlist::Status::Off:
        col = kAmber;
        return shortForm ? lang::text("MODS_STATE_ON_RELOAD_SHORT") : lang::text("MODS_STATE_ON_RELOAD");
    case modlist::Status::Skipped:  // (mod.json "needs" a game that is not set: game_paths.h)
        col = kAmber;
        // (msg: mod_list.cpp's reason, in English)
        if (msg.rfind("developer", 0) == 0)
            return shortForm ? lang::text("MODS_STATE_DEV_ONLY_SHORT") : lang::text("MODS_STATE_DEV_ONLY", {msg});
        return shortForm ? lang::text("MODS_STATE_NEEDS_GAME_SHORT")
                         : lang::text("MODS_STATE_NEEDS_GAME", {msg.empty() ? lang::text("MODS_STATE_NEEDS_ANOTHER_GAME") : msg});
    default:
        col = kText;
        if (!modlist::luaStarted()) return shortForm ? lang::text("ON") : lang::text("MODS_STATE_ON_START");
        col = kAmber;  // (installed after Lua started)
        return shortForm ? lang::text("MODS_STATE_ON_RELOAD_SHORT") : lang::text("MODS_STATE_NEW");
    }
}

// the description panel's contents (inside its child window)
void modDescription(const modlist::ModInfo& m, float w, float boxH) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 16.f * s_ui, inner = w - 2.f * pad;
    ImGui::SetCursorPos(ImVec2(pad, pad));
    ImGui::PushTextWrapPos(pad + inner);
    int tw = 0, th = 0;
    if (void* tex = modlist::thumbnail(m.thumbnail, &tw, &th); tex && tw > 0 && th > 0) {
        float iw = inner, ih = inner * float(th) / float(tw);
        if (const float maxH = boxH * 0.48f; ih > maxH) iw *= maxH / ih, ih = maxH;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddImage(ImTextureID(uintptr_t(tex)), p, ImVec2(p.x + iw, p.y + ih));
        dl->AddRect(p, ImVec2(p.x + iw, p.y + ih), alpha(kGold, 110), 0.f, 0, 1.f);
        ImGui::Dummy(ImVec2(iw, ih));
        ImGui::SetCursorPosX(pad);
    }
    {  // the name
        const float px = 27.f * s_ui;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        drawText(dl, s_font, px, p, kGold, fitText(modName(m), inner).c_str(), 1.5f * s_ui, alpha(kAmber, 40));
        ImGui::Dummy(ImVec2(0, px * 1.1f));
        ImGui::SetCursorPosX(pad);
    }
    ImGui::SetWindowFontScale(0.8f);
    std::string line;
    if (!m.version.empty()) line += lang::text("MODS_VERSION", {m.version});
    if (!m.author.empty()) line += (line.empty() ? "" : "   //   ") + lang::text("MODS_BY", {m.author});
    if (!line.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kHolo));
        ImGui::TextWrapped("%s", line.c_str());
        ImGui::PopStyleColor();
        ImGui::SetCursorPosX(pad);
    }
    ImU32 col = kText;
    const std::string st = modStatus(m, col, false);
    ImGui::PushStyleColor(ImGuiCol_Text, vec(col));
    ImGui::TextWrapped("%s", st.c_str());
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.f);
    ImGui::Dummy(ImVec2(0, 4.f * s_ui));
    ImGui::SetCursorPosX(pad);
    if (!m.description.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kText));
        ImGui::TextWrapped("%s", lang::modText(m.dir, "MOD_DESCRIPTION", m.description).c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kDim));
        ImGui::TextWrapped("%s", lang::text("MODS_NO_DESCRIPTION", {m.mainFile}).c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 4.f * s_ui));
    ImGui::SetWindowFontScale(0.8f);
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kDim));
    if (!m.dependencies.empty()) {
        std::string deps;
        for (const auto& d : m.dependencies) deps += (deps.empty() ? "" : ", ") + d;
        ImGui::SetCursorPosX(pad);
        ImGui::TextWrapped("%s", lang::text("MODS_NEEDS", {deps}).c_str());
    }
    if (!m.gameVersion.empty() || !m.apiVersion.empty()) {
        ImGui::SetCursorPosX(pad);
        std::string made = m.gameVersion.empty() ? std::string() : lang::text("MODS_MADE_FOR", {m.gameVersion});
        if (!m.apiVersion.empty()) made += (made.empty() ? "" : ", ") + lang::text("MODS_API_VERSION", {m.apiVersion});
        ImGui::TextWrapped("%s", made.c_str());
    }
    for (const auto& [k, v] : m.extra) {  // (website, license, ...: any other mod.json field)
        ImGui::SetCursorPosX(pad);
        ImGui::TextWrapped("%s: %s", k.c_str(), v.c_str());
    }
    if (!m.package.empty()) {
        ImGui::SetCursorPosX(pad);
        ImGui::TextWrapped("%s", (m.packageInstalled.empty() ? lang::text("MODS_INSTALLED_FROM", {m.package})
                                                             : lang::text("MODS_INSTALLED_FROM_ON", {m.package, m.packageInstalled}))
                                     .c_str());
    } else if (!m.defaulted.empty()) {
        std::string list;
        for (const auto& k : m.defaulted) list += (list.empty() ? "" : ", ") + k;
        ImGui::SetCursorPosX(pad);
        ImGui::TextWrapped("%s", lang::text("MODS_FROM_DEFAULTS", {list}).c_str());
    }
    ImGui::SetCursorPosX(pad);
    ImGui::TextWrapped("mods\\%s%s  (%s)", m.folder.c_str(), m.id.empty() || m.id == m.folder ? "" : ("  id " + m.id).c_str(),
                       (m.inUserFolder ? lang::text("MODS_IN_USER_FOLDER") : lang::text("MODS_NEXT_TO_EXE")).c_str());
    ImGui::PopStyleColor();
    if (!m.manifestError.empty()) {
        ImGui::SetCursorPosX(pad);
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kAmber));
        ImGui::TextWrapped("%s", lang::text("MODS_MANIFEST_ERROR", {m.manifestError}).c_str());
        ImGui::PopStyleColor();
    }
    ImGui::SetWindowFontScale(1.f);
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, pad));
}

// ---- MODS > Mod settings: one mod's mod.json "settings" as rows (mod_config.h) -----------------
// Opened from the MODS INSTALLED list (the Mod settings row under it, for the selected mod), shown
// in place of the MODS page; B / Esc or the BACK row goes back to the list. Each change is saved at
// once to <user folder>\mod_settings\<mod>.json. In the game, a running mod hears of a "live" one
// at once (config_changed); the launcher's choices are read when the game starts.
std::string s_cfgMod;              // the mod whose settings are shown (its folder), "" none
std::string s_cfgDir, s_cfgName;   // its folder's path (UTF-8) and its name
int s_cfgReturnRow = 0;            // the MODS page's row to go back to
bool s_cfgConfirmReset = false;

bool modConfigShown() { return !s_cfgMod.empty() && s_section == Mods; }

void modConfigOpen(const modlist::ModInfo& m) {
    s_cfgMod = m.folder;
    s_cfgDir = m.dir;
    s_cfgName = modName(m);
    s_cfgReturnRow = s_rowSel[Mods];
    s_cfgConfirmReset = false;
    s_rowSel[Mods] = 1;  // (the first setting: row 0 is BACK at the top, 2026-12-20; one row only: clamped to it)
    s_scrollToSel = true;
    logf("menu", "mod settings: %s", m.folder.c_str());
}

void modConfigClose() {
    s_cfgMod.clear();
    s_rowSel[Mods] = s_cfgReturnRow;
    s_scrollToSel = true;
    s_modListTb = 0;  // (the list again: its CHANGED marks)
}

bool modConfigStepBack() {
    if (!modConfigShown()) return false;
    modConfigClose();
    return true;
}

void pageModConfig() {
    const modconfig::Schema sc = modconfig::schema(s_cfgDir, s_cfgMod);
    std::string title = s_cfgName;
    for (char& ch : title) ch = char(std::toupper((unsigned char)ch));
    heading(lang::text("CFG_TITLE", {fitText(title, ImGui::GetContentRegionAvail().x * 0.6f)}).c_str());
    ImGui::SetWindowFontScale(0.8f);
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kDim));
    ImGui::TextWrapped("%s", (s_launcher ? lang::text("CFG_SAVED_LAUNCHER") : lang::text("CFG_SAVED")).c_str());
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.f);
    // BACK pinned at the top (2026-12-20, John: "so we don't have to scroll a huge list to go back"): the settings
    // scroll in a box of their own under it
    if (buttonRow(lang::text("PAGE_BACK").c_str(), lang::text("CFG_BACK_TO_MODS").c_str(), lang::text("CFG_BACK_HELP").c_str())) {
        modConfigClose();
        return;
    }
    ImGui::BeginChild("##cfgrows", ImVec2(0.f, 0.f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    if (sc.settings.empty() && sc.problems.empty())
        ImGui::TextDisabled("%s", lang::text("CFG_NO_SETTINGS").c_str());

    for (size_t i = 0; i < sc.settings.size(); i++) {
        const modconfig::Setting& st = sc.settings[i];
        if (st.type == modconfig::Type::Heading) {
            heading(modconfig::label(s_cfgDir, st).c_str());
            continue;
        }
        nlohmann::json v = modconfig::value(s_cfgMod, st);
        std::string help = modconfig::help(s_cfgDir, st);
        if (!s_launcher) help += std::string(help.empty() ? "" : " ") + (st.live ? lang::text("CFG_LIVE") : lang::text("CFG_ON_RELOAD"));
        const bool isDefault = v == st.def;
        if (!isDefault) help += lang::text("CFG_DEFAULT_IS", {modconfig::shown(s_cfgDir, st, st.def)});
        // (a mark after the label: changed from the default)
        const std::string label = modconfig::label(s_cfgDir, st) + (isDefault ? "" : "  *");
        ImGui::PushID(int(i));
        nlohmann::json nv = v;
        switch (st.type) {
        case modconfig::Type::Bool: {
            bool b = v.is_boolean() && v.get<bool>();
            if (toggleRow(label.c_str(), b, help.c_str())) nv = b;
            break;
        }
        case modconfig::Type::Choice: {
            const int n = int(st.choices.size());
            int cur = 0;
            for (int k = 0; k < n; k++)
                if (st.choices[size_t(k)].value == v) cur = k;
            // (the help names the whole choice: a long one is cut short in its box)
            const std::string curLabel = n > 0 ? modconfig::choiceLabel(s_cfgDir, st, st.choices[size_t(cur)]) : std::string();
            if (n > 0) help += std::string(help.empty() ? "" : "  ") + lang::text("CFG_NOW_IS", {curLabel});
            const bool sel = rowBegin(label.c_str(), help.c_str());
            const int next = choiceStep(cur, n, selector("##choice", curLabel.c_str(), cur > 0, cur < n - 1, sel), sel);
            if (next != cur) nv = st.choices[size_t(next)].value;
            break;
        }
        case modconfig::Type::Number: {
            const bool sel = rowBegin(label.c_str(), help.c_str());
            const double d = v.is_number() ? v.get<double>() : st.min;
            const std::string text = modconfig::shown(s_cfgDir, st, v);
            int step = selector("##number", text.c_str(), d > st.min, d < st.max, sel);
            if (sel) step += s_in.dx;
            if (step != 0) {
                nv = d + double(step) * st.step;
                modconfig::fit(st, nv);
            }
            break;
        }
        case modconfig::Type::Text: {
            std::string t = v.is_string() ? v.get<std::string>() : std::string();
            if (textRow(label.c_str(), t, false, help.c_str())) nv = t;
            break;
        }
        case modconfig::Type::Heading: break;
        }
        ImGui::PopID();
        if (nv != v) {
            std::string why;
            if (!modconfig::set(s_cfgMod, st, nv, &why)) logf("menu", "mod %s: %s %s", s_cfgMod.c_str(), st.key.c_str(), why.c_str());
        }
    }
    if (!sc.problems.empty()) {
        ImGui::Dummy(ImVec2(0, 4.f * s_ui));
        ImGui::SetWindowFontScale(0.8f);
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kAmber));
        ImGui::TextWrapped("%s", lang::text("CFG_PROBLEMS").c_str());
        for (const std::string& p : sc.problems) ImGui::TextWrapped("    %s", p.c_str());
        ImGui::PopStyleColor();
        ImGui::SetWindowFontScale(1.f);
    }
    ImGui::Dummy(ImVec2(0, 8.f * s_ui));
    if (sc.count() > 0 &&
        confirmRow(lang::text("CFG_RESET").c_str(), lang::text("GAME_RESET_CAPTION").c_str(), lang::text("CFG_RESET_AGAIN").c_str(),
                   s_cfgConfirmReset, lang::text("CFG_RESET_HELP", {modconfig::fileOf(s_cfgMod)}).c_str()))
        modconfig::reset(s_cfgMod);
    ImGui::EndChild();
}

void modsInstalled() {
    if (!s_modListTb || tbNow() - s_modListTb > kTbClock * 2) {
        s_modList = modlist::scan();
        s_modListTb = tbNow();
    }
    const auto roots = modlist::roots();
    if (s_modList.empty()) {
        ImGui::TextDisabled("%s", lang::text("MODS_NONE_INSTALLED").c_str());
        for (const auto& r : roots) ImGui::TextDisabled("    %s", u8str(r).c_str());
    } else {
        const int n = int(s_modList.size()), first = s_row;
        int& selRow = s_rowSel[s_section];
        const float rowH = ImGui::GetFrameHeight() + 6.f * s_ui;
        const float avail = ImGui::GetContentRegionAvail().x, gap = 16.f * s_ui;
        const float listW = std::floor(avail * 0.4f), descW = avail - listW - gap;
        const float boxH = std::clamp(rowH * float(n), rowH * 8.f, rowH * 10.f) + 12.f * s_ui;
        // (the list sits at the page's top: the page scrolls up to it when its selection moves there)
        if (s_scrollToSel && selRow >= first && selRow < first + n) ImGui::SetScrollY(0.f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        panel(dl, p0, ImVec2(p0.x + listW, p0.y + boxH), 10.f * s_ui, IM_COL32(8, 18, 38, 200), IM_COL32(2, 6, 14, 220),
              alpha(kGold, 110), 1.f * s_ui);
        panel(dl, ImVec2(p0.x + listW + gap, p0.y), ImVec2(p0.x + avail, p0.y + boxH), 10.f * s_ui, IM_COL32(8, 18, 38, 200),
              IM_COL32(2, 6, 14, 220), alpha(kGold, 110), 1.f * s_ui);

        ImGui::BeginChild("##modlist", ImVec2(listW, boxH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.f * s_ui));  // (rows close together)
        ImGui::Dummy(ImVec2(0, 4.f * s_ui));
        const ImGuiIO& io = ImGui::GetIO();
        if (std::none_of(s_modList.begin(), s_modList.end(), [](const modlist::ModInfo& m) { return m.folder == s_modPicked; }))
            s_modPicked = s_modList.front().folder;  // (none yet, or that mod is gone)
        for (int i = 0; i < n; i++) {
            modlist::ModInfo& m = s_modList[size_t(i)];
            const int idx = s_row++;
            ImDrawList* ld = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            const ImVec2 b(a.x + w, a.y + rowH);
            ImGui::PushID(i);
            const bool clicked = ImGui::InvisibleButton("##mod", ImVec2(w, rowH));
            const bool hot = ImGui::IsItemHovered();
            ImGui::PopID();
            if ((hot && (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f)) || clicked) selRow = idx;
            const bool sel = selRow == idx;
            // picked: a click, or the keys / controller moving onto it (s_scrollToSel); a hover alone does not
            if (clicked || (sel && (s_scrollToSel || s_in.accept))) s_modPicked = m.folder;
            const bool picked = s_modPicked == m.folder;
            const float box = rowH * 0.48f;
            const ImVec2 c0(a.x + 18.f * s_ui, a.y + (rowH - box) * 0.5f), c1(c0.x + box, c0.y + box);
            // the box (or a double-click anywhere on the row) switches it; A / Enter on the selected row too
            const bool onBox = clicked && io.MousePos.x <= c1.x + 10.f * s_ui;
            if (onBox || (hot && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) || (sel && s_in.accept)) {
                m.enabled = !m.enabled;
                modlist::setEnabled(m.folder, m.enabled);
            }
            if (picked && !sel) {  // (the picked mod stays marked while the selection is elsewhere)
                ld->AddRectFilledMultiColor(a, b, alpha(kAmber, 40), alpha(kAmber, 3), alpha(kAmber, 3), alpha(kAmber, 40));
                ld->AddRectFilled(a, ImVec2(a.x + 4.f * s_ui, b.y), alpha(kAmber, 200));
            }
            if (sel) {
                ld->AddRectFilledMultiColor(a, b, alpha(kHolo, 50), alpha(kHolo, 4), alpha(kHolo, 4), alpha(kHolo, 50));
                ld->AddRectFilled(a, ImVec2(a.x + 4.f * s_ui, b.y), kAmber);
                static std::string help;
                help = lang::text(s_launcher ? "MODS_LIST_HELP_LAUNCHER" : "MODS_LIST_HELP",
                                  {s_usingPad ? std::string(padName("A", "Cross", "B")) : lang::text("KEY_ENTER")});
                if (const modconfig::Schema sc = modconfig::schema(m.dir, m.folder); sc.count() > 0 || !sc.problems.empty()) {
                    help += s_usingPad ? lang::text("MODS_LIST_SETTINGS_PAD") : lang::text("MODS_LIST_SETTINGS_KEYS");
                    if (s_in.dxFirst > 0) modConfigOpen(m);  // (keys / controller: straight to the mod's settings)
                }
                s_help = help.c_str();
                if (s_scrollToSel) {
                    s_scrollToSel = false;
                    ImGui::ScrollToRect(ImGui::GetCurrentWindow(), ImRect(a, b), ImGuiScrollFlags_KeepVisibleEdgeY);
                }
            }
            // the check box
            if (m.enabled) {
                ld->AddRectFilledMultiColor(c0, c1, alpha(kAmber, 190), alpha(kAmber, 140), alpha(kAmber, 110), alpha(kAmber, 160));
                ld->AddRect(c0, c1, sel ? kGold : alpha(kAmber, 230), 2.f, 0, 1.f);
                const ImVec2 t[3] = {ImVec2(c0.x + box * 0.2f, c0.y + box * 0.52f), ImVec2(c0.x + box * 0.42f, c0.y + box * 0.74f),
                                     ImVec2(c0.x + box * 0.8f, c0.y + box * 0.26f)};
                ld->AddPolyline(t, 3, IM_COL32(255, 245, 220, 255), 0, 2.2f * s_ui);
            } else {
                valueFrame(ld, c0, c1, sel, hot);
            }
            // the name, and its state at the right
            ImU32 col = kText;
            const std::string tag = modStatus(m, col, true);
            const float fs = ImGui::GetFontSize(), tagPx = fs * 0.72f;
            const float tagW = ImGui::GetFont()->CalcTextSizeA(tagPx, FLT_MAX, 0.f, tag.c_str()).x;
            const float nameX = c1.x + 14.f * s_ui, nameW = b.x - nameX - tagW - 24.f * s_ui;
            ld->AddText(ImGui::GetFont(), fs, ImVec2(nameX, a.y + (rowH - fs) * 0.5f),
                        sel || picked ? kGold : (m.enabled ? kText : kDim), fitText(modName(m), nameW).c_str());
            ld->AddText(ImGui::GetFont(), tagPx, ImVec2(b.x - tagW - 14.f * s_ui, a.y + (rowH - tagPx) * 0.5f), col, tag.c_str());
        }
        ImGui::Dummy(ImVec2(0, 4.f * s_ui));
        ImGui::PopStyleVar();
        ImGui::EndChild();
        s_modShown = s_modPicked;

        ImGui::SameLine(0.f, gap);
        ImGui::BeginChild("##moddesc", ImVec2(descW, boxH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const modlist::ModInfo* shown = &s_modList.front();
        for (const auto& m : s_modList)
            if (m.folder == s_modShown) shown = &m;
        modDescription(*shown, descW, boxH);
        ImGui::EndChild();
        ImGui::Dummy(ImVec2(0, 2.f * s_ui));
    }
    // .r2mod packages installed or refused this session (mod_package.h; details in debug\r2mod.log)
    if (const auto pk = modpkg::results(); !pk.empty()) {
        ImGui::Dummy(ImVec2(0, 2.f * s_ui));
        ImGui::SetWindowFontScale(0.8f);
        for (auto it = pk.rbegin(); it != pk.rend() && it - pk.rbegin() < 6; ++it) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(it->ok ? kHolo : IM_COL32(255, 110, 80, 255)));
            ImGui::TextWrapped("%s  %s: %s%s", it->when.c_str(), it->package.c_str(),
                               it->ok ? "" : lang::text("MODS_PACKAGE_NOT_INSTALLED").c_str(), it->message.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::SetWindowFontScale(1.f);
    }
    // the selected mod's settings (mod.json "settings": mod_config.h), in a window of their own
    if (!s_modList.empty()) {
        const modlist::ModInfo* shown = &s_modList.front();
        for (const auto& m : s_modList)
            if (m.folder == s_modShown) shown = &m;
        const modconfig::Schema sc = modconfig::schema(shown->dir, shown->folder);
        if (const int n = sc.count(); n > 0 || !sc.problems.empty()) {
            static std::string caption, help;
            caption = n == 1 ? lang::text("MODS_ONE_SETTING") : lang::text("MODS_N_SETTINGS", {std::to_string(n)});
            if (modconfig::changed(shown->folder)) caption += lang::text("MODS_SETTINGS_CHANGED");
            help = lang::text("MODS_SETTINGS_HELP", {modName(*shown), modconfig::fileOf(shown->folder)});
            if (buttonRow(lang::text("MODS_SETTINGS").c_str(), caption.c_str(), help.c_str(), kAmber)) modConfigOpen(*shown);
        } else {
            infoRow(lang::text("MODS_SETTINGS").c_str(), lang::text("MODS_SETTINGS_NONE"), lang::text("MODS_SETTINGS_NONE_HELP").c_str(), kDim);
        }
    }
    if (buttonRow(lang::text("MODS_FOLDER").c_str(), lang::text("BROWSE_OPEN").c_str(),
                  lang::text("MODS_FOLDER_HELP").c_str())) {
        std::string dir;
        std::error_code ec;
        for (const auto& r : roots)
            if (dir.empty() && std::filesystem::is_directory(r, ec)) dir = u8str(r);
        if (dir.empty() && !roots.empty()) {
            std::filesystem::create_directories(roots.front(), ec);
            dir = u8str(roots.front());
        }
        if (!dir.empty()) openFolder(dir);
        s_modListTb = 0;  // (read again: something may be copied in)
    }
    if (!s_launcher) {
        if (buttonRow(lang::text("MODS_RELOAD").c_str(), lang::text("MODS_RELOAD_CAPTION").c_str(),
                      lang::text("MODS_RELOAD_HELP").c_str())) {
            lua::requestReload();
            s_modsNote = lang::text("MODS_RELOAD_NOTE");
        }
        if (!s_modsNote.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(kHolo));
            ImGui::TextWrapped("%s", s_modsNote.c_str());
            ImGui::PopStyleColor();
        }
    }
}

void pageMods(settings::Settings& s) {
    dolphinScanPoll();
    modsPoll();
    if (s_browsing && s_browseMode == BrowseMode::Textures) {
        pageBrowse(s);
        return;
    }
    if (modConfigShown()) {  // (a mod's settings instead of the page)
        pageModConfig();
        return;
    }
    heading(lang::text("MODS_INSTALLED_HEADING").c_str());
    modsInstalled();

    const mods::CopyProgress& copy = mods::packCopy();
    // the last import's / folder choice's outcome (also when Dolphin is not there: the page ends early then)
    const auto status = [] {
        if (s_modsStatus.empty()) return;
        ImGui::Dummy(ImVec2(0, 4.f * s_ui));
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kHolo));
        ImGui::TextWrapped("%s", s_modsStatus.c_str());
        ImGui::PopStyleColor();
    };

    heading(lang::text("MODS_TEXTURE_PACKS").c_str());
    {
        const auto& packs = mods::loadedPacks();
        std::string help;
        if (!s.customTextures) help = lang::text("MODS_TEXTURES_HELP");
        else if (packs.empty()) help = lang::text("MODS_TEXTURES_HELP_NONE");
        else help = lang::text("MODS_TEXTURES_HELP_N", {std::to_string(mods::loadedTextureCount())});
        if (s.customTextures && !packs.empty())
            help += mods::texturesHidden() ? lang::text("MODS_TEXTURES_HIDDEN")
                                           : lang::text("MODS_TEXTURES_HOTKEY", {hotkeys::label(settings::HkToggleTextures, true),
                                                                                hotkeys::label(settings::HkToggleTextures, false)});
        if (toggleRow(lang::text("MODS_CUSTOM_TEXTURES").c_str(), s.customTextures, help.c_str())) {
            s_changed = true;
            mods::setTexturesEnabled(s.customTextures);
        }
    }
    if (toggleRow(lang::text("MODS_PREFETCH").c_str(), s.prefetchTextures,
                  s_launcher ? lang::text("MODS_PREFETCH_HELP_LAUNCHER").c_str()
                             : lang::text("MODS_PREFETCH_HELP").c_str())) {
        s_changed = true;
        if (s_launcher) mods::reloadTextures();  // (the game has not started: this start gets it)
    }
    {  // a pack wherever it was unpacked
        const int row = s_row;
        std::string caption = lang::text("DISC_ROW_CHOOSE"), help;
        if (s.texturesFolder.empty()) {
            help = lang::text("MODS_PACK_FOLDER_HELP");
        } else {
            // the folder's name and what loaded from it, on the row itself (issue #42: the count
            // was only in this row's description, and NONE FOUND further down - Dolphin's import -
            // read as "your pack was not found")
            std::string note;
            const size_t n = chosenPackTextures(&note);
            std::error_code ec;
            const bool there = std::filesystem::is_directory(u8path(s.texturesFolder), ec);
            const std::string count = !there ? lang::text("MODS_PACK_NOT_FOUND") : !s.customTextures ? ""
                                      : n ? lang::text("MODS_PACK_N_TEXTURES", {withCommas(n)}) : lang::text("MODS_PACK_NO_TEXTURES");
            const std::string name = tidyPath(s.texturesFolder).filename().empty() ? s.texturesFolder
                                                                                   : u8str(tidyPath(s.texturesFolder).filename());
            caption = count.empty() ? fitText(name, 360.f * s_ui) : fitText(name, 200.f * s_ui) + "  -  " + count;
            if (!there) help = lang::text("MODS_PACK_FOLDER_NOT_FOUND", {s.texturesFolder});
            else if (!s.customTextures) help = s.texturesFolder;
            else if (n) help = lang::text("MODS_PACK_FOLDER_LOADED", {s.texturesFolder, withCommas(n)});
            else if (note.empty()) help = lang::text("MODS_PACK_FOLDER_EMPTY", {s.texturesFolder});
            else help = lang::text("MODS_PACK_FOLDER_EMPTY_WHY", {s.texturesFolder, note});
            help += s_usingPad ? lang::text("MODS_PACK_FOLDER_KEYS_PAD") : lang::text("MODS_PACK_FOLDER_KEYS");
        }
        if (buttonRow(lang::text("MODS_PACK_FOLDER").c_str(), caption.c_str(), help.c_str(), s.texturesFolder.empty() ? kText : kAmber)) {
            browseStart(s);
            return;
        }
        if (s_rowSel[s_section] == row && s_in.clear && !s.texturesFolder.empty()) {
            logf("menu", "texture folder forgotten: %s", s.texturesFolder.c_str());
            s.texturesFolder.clear();
            s_changed = true;
            s_modsStatus.clear();
            mods::reloadTextures();
        }
    }
    std::string ownHelp = lang::text("MODS_OWN_FOLDER_HELP");
    if (s.customTextures) {  // what loaded from it
        const std::string own = mods::texturesDir();
        size_t n = 0, packs = 0;
        std::string note;
        for (const auto& p : mods::loadedPacks())
            if (p.path.size() >= own.size() && SDL_strncasecmp(p.path.c_str(), own.c_str(), own.size()) == 0) {
                packs++;
                n += p.textures;
                if (note.empty()) note = p.note;
            }
        ownHelp += !packs ? lang::text("MODS_OWN_FOLDER_EMPTY")
                   : n    ? lang::text("MODS_OWN_FOLDER_LOADED", {withCommas(n)})
                   : note.empty() ? lang::text("MODS_OWN_FOLDER_NONE")
                                  : lang::text("MODS_OWN_FOLDER_NONE_WHY", {note});
    }
    if (buttonRow(lang::text("MODS_OWN_FOLDER").c_str(), lang::text("BROWSE_OPEN").c_str(), ownHelp.c_str())) {
        const std::string dir = mods::texturesDir();  // (one string: begin and end of the same one)
        std::error_code ec;
        std::filesystem::create_directories(u8path(dir), ec);
        if (ec) logf("menu", "cannot create %s: %s", dir.c_str(), ec.message().c_str());
        openFolder(dir);
    }

    heading(lang::text("MODS_CODES").c_str());
    const auto list = mods::codesSnapshot();
    if (list.empty())
        ImGui::TextDisabled("%s", lang::text("MODS_CODES_NONE").c_str());
    for (size_t i = 0; i < list.size(); i++) {
        const mods::Code& c = list[i];
        ImGui::PushID(int(i));
        static const char* const kinds[] = {"MODS_CODE_GECKO", "MODS_CODE_AR", "MODS_CODE_PATCH"};
        const std::string kind = lang::text(kinds[int(c.kind)]);
        std::string help = c.creator.empty() ? kind : lang::text("MODS_CODE_BY", {kind, c.creator});
        help += c.notes.empty() ? std::string(".") : ": " + c.notes;
        if (c.supported) {
            bool v = c.enabled;
            if (toggleRow(c.name.c_str(), v, help.c_str())) mods::setCodeEnabled(i, v);
        } else {
            buttonRow(c.name.c_str(), lang::text("MODS_CODE_NOT_SUPPORTED").c_str(), c.why.c_str(), kDim);
        }
        ImGui::PopID();
    }

    heading(lang::text("MODS_DOLPHIN_HEADING").c_str());
    if (!s_dolphinHave) {
        ImGui::TextDisabled("%s", lang::text("MODS_DOLPHIN_LOOKING").c_str());
        status();
        return;
    }
    if (!s_dolphin.found) {
        ImGui::TextDisabled("%s", lang::text("MODS_DOLPHIN_NOT_FOUND").c_str());
        status();
        return;
    }
    {  // save
        const bool have = !s_dolphin.saves.empty();
        std::string help = lang::text("MODS_DOLPHIN_NO_SAVE");
        if (have) {
            const mods::DolphinSave& sv = s_dolphin.saves.front();
            help = lang::text("MODS_DOLPHIN_SAVE_HELP", {sv.when, sv.where});
        }
        const int row = s_row;
        const std::string caption = !have ? lang::text("MODS_DOLPHIN_NOT_THERE") : s_confirmSave ? lang::text("MODS_DOLPHIN_REPLACE_AGAIN")
                                                                                                   : lang::text("RA_DOLPHIN_IMPORT");
        const bool pressed = buttonRow(lang::text("MODS_DOLPHIN_SAVE").c_str(), caption.c_str(), help.c_str(),
                                       have ? (s_confirmSave ? kAmber : kText) : kDim);
        if (s_rowSel[s_section] != row) s_confirmSave = false;
        if (pressed && have) {
            if (!s_confirmSave) {
                s_confirmSave = true;
            } else {
                s_confirmSave = false;
                std::string msg;
                if (mods::importSave(s_dolphin.saves.front(), msg)) {
                    restartGame(s_launcher);  // (returns only if it could not start the new instance)
                    msg += lang::text("MODS_DOLPHIN_SAVE_RESTART");
                }
                s_modsStatus = msg;
            }
        }
    }
    {  // texture packs
        const bool have = !s_dolphin.packs.empty();
        size_t files = 0;
        uint64_t bytes = 0;
        for (const auto& p : s_dolphin.packs) files += p.files, bytes += p.bytes;
        bool imported = have;
        for (const auto& p : s_dolphin.packs) imported &= p.imported;
        std::string caption = !have ? lang::text("MODS_DOLPHIN_NOT_THERE") : imported ? lang::text("MODS_DOLPHIN_UP_TO_DATE")
                                                                                     : lang::text("RA_DOLPHIN_IMPORT");
        if (copy.running) {
            const uint64_t t = copy.bytesTotal, d = copy.bytesDone;
            caption = lang::text("MODS_DOLPHIN_COPYING", {std::to_string(t ? int(d * 100 / t) : 0)});
        }
        std::string help = lang::text("MODS_DOLPHIN_NO_PACK");
        if (have)
            help = lang::text(imported ? "MODS_DOLPHIN_PACK_COPIED" : "MODS_DOLPHIN_PACK",
                              {std::to_string(files), gigabytes(bytes), s_dolphin.packs.front().path});
        if (buttonRow(lang::text("MODS_DOLPHIN_PACK_ROW").c_str(), caption.c_str(), help.c_str(), have ? (copy.running ? kAmber : kText) : kDim) && have &&
            !copy.running) {
            s_modsStatus.clear();
            mods::startPackImport(s_dolphin.packs);
        }
    }
    {  // codes
        const bool have = !s_dolphin.codes.empty();
        size_t on = 0;
        for (const auto& c : s_dolphin.codes) on += c.enabled;
        const size_t n = s_dolphin.codes.size();
        const std::string help = !have ? lang::text("MODS_DOLPHIN_NO_CODES")
                                 : lang::text(n == 1 ? "MODS_DOLPHIN_CODE" : "MODS_DOLPHIN_CODES", {std::to_string(n), std::to_string(on)});
        if (buttonRow(lang::text("MODS_DOLPHIN_CODES_ROW").c_str(),
                      (have ? lang::text("RA_DOLPHIN_IMPORT") : lang::text("MODS_DOLPHIN_NOT_THERE")).c_str(), help.c_str(),
                      have ? kText : kDim) &&
            have) {
            std::string msg;
            mods::importCodes(s_dolphin, msg);
            s_modsStatus = msg;
        }
    }
    status();
}

// a GameCube control row's name (controlRows: the name is also its id) in the menu's language
std::string controlRowText(const char* name) {
    std::string key = "CTL_PAD_";
    for (const char* q = name; *q; q++) key += std::isalnum(static_cast<unsigned char>(*q)) ? *q : '_';
    return lang::textOr(key, name);
}
// a mouse button's choice (settings::kMouseTargets: its name is what settings.ini keeps)
std::string mouseTargetText(int i) {
    const settings::MouseTarget& t = settings::kMouseTargets[i];
    std::string key = "CTL_TARGET_";
    for (const char* q = *t.name ? t.name : "none"; *q; q++) key += char(std::toupper(static_cast<unsigned char>(*q)));
    return lang::textOr(key, t.label);
}

void pageControls() {
    const auto rows = controlRows();
    finishCapture(rows);
    if (s_pendingCapture >= 0 && !acceptHeld()) {
        startCapture(s_pendingCapture);
        s_pendingCapture = -1;
    }
    if (s_pendingHotkey >= 0 && !acceptHeld()) {
        hotkeys::captureStart(s_pendingHotkey, s_padDevice);
        s_pendingHotkey = -1;
    } else if (hotkeys::capturing() &&
               (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        hotkeys::captureCancel();  // a click elsewhere
    }
    hotkeys::captureTick();
    if (s_hotkeyWasCapturing && !hotkeys::capturing()) s_navBackTb = tbNow() + kTbClock / 4;  // (its release is no menu press)
    s_hotkeyWasCapturing = hotkeys::capturing();
    heading(lang::text("CTL_STICK_HEADING").c_str());
    {
        settings::Settings& st = settings::get();
        if (percentRow(lang::text("CTL_SENSITIVITY").c_str(), st.stickSensitivity,
                       lang::text("CTL_SENSITIVITY_HELP").c_str(),
                       25, 200, 5))
            s_changed = true;
        if (enumRow(lang::text("CTL_RESPONSE").c_str(), st.stickCurve, stickCurveLabel,
                    lang::text("CTL_RESPONSE_HELP").c_str()))
            s_changed = true;
        if (percentRow(lang::text("CTL_DEADZONE").c_str(), st.stickDeadzone,
                       lang::text("CTL_DEADZONE_HELP").c_str(),
                       0, 50, 1))
            s_changed = true;
        if (toggleRow(lang::text("CTL_INVERT_Y_AXIS").c_str(), st.invertY,
                      lang::text("CTL_INVERT_Y_AXIS_HELP").c_str()))
            s_changed = true;
        stickMeter(true);
    }
    heading(lang::text("CTL_CSTICK_HEADING").c_str());
    {
        settings::Settings& st = settings::get();
        if (percentRow(lang::text("CTL_C_STICK_SENSITIVITY").c_str(), st.cStickSensitivity,
                       lang::text("CTL_C_STICK_SENSITIVITY_HELP").c_str(),
                       25, 200, 5))
            s_changed = true;
        if (percentRow(lang::text("CTL_C_STICK_DEADZONE").c_str(), st.cStickDeadzone,
                       lang::text("CTL_C_STICK_DEADZONE_HELP").c_str(),
                       0, 50, 1))
            s_changed = true;
        stickMeter(false);
    }
    heading(lang::text("CTL_TRIGGERS_HEADING").c_str());
    if (s_padDevice && aurora::pad::port_controller(0) && !input::port1EmulatedTriggers())
        // a GameCube controller's triggers click by themselves, and it has no LB / RB
        ImGui::TextDisabled("%s", lang::text("CTL_TRIGGERS_GAMECUBE").c_str());
    else if (toggleRow(lang::text("CTL_MOVE_TRIGGER_CLICKS_TO").c_str(), settings::get().bumperClicks,
                  lang::text("CTL_MOVE_TRIGGER_CLICKS_TO_HELP").c_str()))
        s_changed = true;
    if (percentRow(lang::text("CTL_HALF_PRESS").c_str(), settings::get().triggerHalf,
                   lang::text("CTL_HALF_PRESS_HELP").c_str(),
                   settings::kTriggerHalfMin, settings::kTriggerHalfMax, 5)) {
        s_changed = true;
        input::rescaleHalfPresses();
    }
    if (toggleRow(lang::text("CTL_DOUBLE_TAP_R_HALF").c_str(), settings::get().halfDoubleTap,
                  lang::text("CTL_DOUBLE_TAP_R_HALF_HELP").c_str()))
        s_changed = true;
    triggerMeter();
    // (only with a GameCube controller connected, or the setting on so it can be turned off)
    if (s_gcConnected || settings::get().gcMenuBBack) {
        heading(lang::text("CTL_GC_HEADING").c_str());
        if (toggleRow(lang::text("CTL_B_GOES_BACK_IN").c_str(), settings::get().gcMenuBBack,
                      lang::text("CTL_B_GOES_BACK_IN_HELP").c_str()))
            s_changed = true;
    }
    heading(lang::text("CTL_GAME_MENUS").c_str());
    if (toggleRow(lang::text("CTL_A_ACCEPTS_B_GOES").c_str(), settings::get().menuButtons,
                  lang::text("CTL_A_ACCEPTS_B_GOES_HELP").c_str())) {
        s_changed = true;
        buttonIconsUpdate();
    }
    heading(lang::text("CTL_ON_SCREEN_BUTTONS").c_str());
    {
        settings::Settings& st = settings::get();
        const bool sel = rowBegin(lang::text("CTL_BUTTON_PROMPTS").c_str(), lang::text("CTL_BUTTON_PROMPTS_HELP").c_str());
        static const char* const kNames[] = {"CTL_PROMPTS_AUTO", "CTL_PROMPTS_XBOX", "CTL_PROMPTS_PLAYSTATION", "CTL_PROMPTS_SWITCH",
                                             "CTL_PROMPTS_GAMECUBE"};
        constexpr int n = int(settings::ButtonPrompts::Count);
        static_assert(std::size(kNames) == n);
        const int cur = int(st.buttonPrompts);
        const int next = choiceStep(cur, n, selector("prompts", lang::text(kNames[cur]).c_str(), cur > 0, cur < n - 1, sel), sel);
        if (next != cur) {
            st.buttonPrompts = settings::ButtonPrompts(next);
            s_changed = true;
            buttonIconsUpdate();
        }
    }
    heading(lang::text("CTL_GYRO_HEADING").c_str());
    {
        settings::Settings& st = settings::get();
        const std::string pad = gyro::controllerName();
        const std::string help = pad.empty() ? lang::text("CTL_GYRO_HELP_NONE") : lang::text("CTL_GYRO_HELP", {pad});
        const auto gyroLabel = [](settings::GyroMode m) -> std::string {
            switch (m) {
            case settings::GyroMode::Off: return lang::text("CTL_GYRO_OFF");
            case settings::GyroMode::Always: return lang::text("CTL_GYRO_ALWAYS");
            case settings::GyroMode::Held: return lang::text("CTL_GYRO_HELD");
            case settings::GyroMode::Toggle: return lang::text("CTL_GYRO_TOGGLE");
            case settings::GyroMode::Paused: return lang::text("CTL_GYRO_PAUSED");
            default: return "?";
            }
        };
        if (enumRow(lang::text("CTL_GYRO_AIMING").c_str(), st.gyroMode, +gyroLabel, help.c_str())) s_changed = true;
    }
    {
        settings::Settings& st = settings::get();
        const bool sel = rowBegin(lang::text("CTL_GYRO_BUTTON").c_str(), lang::text("CTL_GYRO_BUTTON_HELP").c_str());
        // the buttons the controller has (all of them while none is found), in kButtons' order
        const u32 avail = gyro::availableButtons();
        const int eff = gyro::effectiveButton();  // the setting's, or what stands in for it
        int list[gyro::kButtonCount], n = 0, shown = -1;
        for (int i = 0; i < gyro::kButtonCount; i++)
            if (avail >> i & 1) {
                if (i == eff) shown = n;
                list[n++] = i;
            }
        const std::string labelText = eff >= 0 ? gyro::buttonText(eff) : st.gyroButton;  // (one set in settings.ini)
        const char* label = labelText.c_str();
        const int cur = std::max(shown, 0);
        const int next = n ? choiceStep(cur, n, selector("gyrobutton", label, cur > 0, cur < n - 1, sel), sel) : cur;
        if (n && (next != cur || (shown < 0 && sel && (s_in.dx || s_in.accept)))) {
            st.gyroButton = gyro::kButtons[list[next]].sdlName;
            s_changed = true;
        }
    }
    if (gyroSpeedRow(lang::text("CTL_GYRO_TURNING").c_str(), settings::get().gyroSpeedX,
                     lang::text("CTL_GYRO_TURNING_HELP").c_str()))
        s_changed = true;
    if (gyroSpeedRow(lang::text("CTL_GYRO_PITCH").c_str(), settings::get().gyroSpeedY,
                     lang::text("CTL_GYRO_PITCH_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("CTL_INVERT_GYRO_PITCH").c_str(), settings::get().gyroInvertY,
                  lang::text("CTL_INVERT_GYRO_PITCH_HELP").c_str()))
        s_changed = true;
    heading(lang::text("CTL_MOUSE_AIMING_HEADING").c_str());
    const auto mouseLabel = [](settings::MouseAim m) -> std::string {
        switch (m) {
        case settings::MouseAim::Steer: return lang::text("CTL_MOUSE_AIM_STEER");
        case settings::MouseAim::Crosshair: return lang::text("CTL_MOUSE_AIM_CROSSHAIR");
        default: return lang::text("CTL_MOUSE_AIM_OFF");
        }
    };
    if (enumRow(lang::text("CTL_MOUSE_AIMING").c_str(), settings::get().mouseAim, +mouseLabel,
                lang::text("CTL_MOUSE_AIMING_HELP").c_str())) {
        if (settings::get().mouseAim != settings::MouseAim::Off) settings::get().mouseMode = settings::MouseMode::Off;
        s_changed = true;
    }
    if (gyroSpeedRow(lang::text("CTL_MOUSE_SPEED").c_str(), settings::get().mouseSpeed, lang::text("CTL_MOUSE_SPEED_HELP").c_str()))
        s_changed = true;
    if (toggleRow(lang::text("CTL_INVERT_MOUSE_Y").c_str(), settings::get().mouseInvertY,
                  lang::text("CTL_INVERT_MOUSE_Y_HELP").c_str()))
        s_changed = true;
    heading(lang::text("CTL_MOUSE_FLYING_HEADING").c_str());
    {
        settings::Settings& st = settings::get();
        const auto flyLabel = [](settings::MouseMode m) -> std::string {
            switch (m) {
            case settings::MouseMode::Stick: return lang::text("CTL_MOUSE_FLY_STICK");
            case settings::MouseMode::Move: return lang::text("CTL_MOUSE_FLY_MOVE");
            case settings::MouseMode::Aim: return lang::text("CTL_MOUSE_FLY_AIM");
            default: return lang::text("CTL_MOUSE_FLY_OFF");
            }
        };
        if (enumRow(lang::text("CTL_MOUSE_FLYING").c_str(), st.mouseMode, +flyLabel,
                    lang::text("CTL_MOUSE_FLYING_HELP").c_str())) {
            if (st.mouseMode != settings::MouseMode::Off) st.mouseAim = settings::MouseAim::Off;
            s_changed = true;
        }
        if (percentRow(lang::text("CTL_MOUSE_SENSITIVITY").c_str(), st.mouseSensitivity,
                       lang::text("CTL_MOUSE_SENSITIVITY_HELP").c_str(),
                       settings::kMouseSensitivityMin, settings::kMouseSensitivityMax, 10))
            s_changed = true;
        if (percentRow(lang::text("CTL_FOLLOW_STRENGTH").c_str(), st.mouseFollow,
                       lang::text("CTL_FOLLOW_STRENGTH_HELP").c_str(),
                       settings::kMouseFollowMin, settings::kMouseFollowMax, 5))
            s_changed = true;
    }
    heading(lang::text("GAME_SAVE_STATES").c_str());
    {
        // what each mouse button presses while the mouse aims (issue #81)
        static const char* const kLabels[] = {"CTL_MOUSE_LEFT", "CTL_MOUSE_RIGHT", "CTL_MOUSE_MIDDLE", "CTL_MOUSE_BACK", "CTL_MOUSE_FORWARD"};
        static_assert(std::size(kLabels) == std::size(settings::kMouseButtonNames));
        const std::string help = lang::text("CTL_MOUSE_BUTTON_HELP");
        constexpr int n = int(std::size(settings::kMouseTargets));
        for (int b = 0; b < int(std::size(kLabels)); b++) {
            std::string& v = settings::get().mouseButtons[b];
            const bool sel = rowBegin(lang::text(kLabels[b]).c_str(), help.c_str());
            int cur = 0;
            for (int i = 0; i < n; i++)
                if (v == settings::kMouseTargets[i].name) cur = i;
            ImGui::PushID(kLabels[b]);
            const int next = choiceStep(cur, n, selector("mousebutton", mouseTargetText(cur).c_str(), cur > 0, cur < n - 1, sel), sel);
            ImGui::PopID();
            if (next != cur) {
                v = settings::kMouseTargets[next].name;
                s_changed = true;
            }
        }
    }
    saveStateSection();
    heading(lang::text("CTL_INPUT_DEVICE").c_str());
    {
        const bool sel = rowBegin(lang::text("CTL_REMAP").c_str(), lang::text("CTL_REMAP_HELP").c_str());
        const int step = selector("device", (s_padDevice ? lang::text("CTL_DEVICE_CONTROLLER") : lang::text("CTL_DEVICE_KEYBOARD")).c_str(),
                                  s_padDevice, !s_padDevice, sel);
        if (step || (sel && (s_in.dx || s_in.accept)) ) {
            const bool want = step ? step > 0 : (s_in.dx ? s_in.dx > 0 : !s_padDevice);
            s_padDevice = want;
        }
    }
    const bool noPad = s_padDevice && !aurora::pad::port_controller(0);
    if (buttonRow(lang::text("CFG_RESET").c_str(), lang::text("GAME_RESET_CAPTION").c_str(), lang::text("CTL_RESET_HELP").c_str()) &&
        !noPad) {
        aurora::pad::reset_to_defaults(profileTarget());
        input::bindingsReset();
        aurora::pad::save_profiles();
        hotkeys::resetDefaults(s_padDevice);
    }
    if (noPad) {
        ImGui::TextDisabled("%s", lang::text("CTL_NO_CONTROLLER").c_str());
        return;
    }
    if (s_padDevice) {
        SDL_Gamepad* pad = targetGamepad();
        const char* name = pad ? SDL_GetGamepadName(pad) : nullptr;
        ImGui::TextDisabled("%s", name ? name : lang::text("CTL_CONTROLLER").c_str());
    }
    heading(lang::text("CTL_HOTKEYS").c_str());
    for (int a = 0; a < hotkeys::count(); a++) {
        if (!hotkeys::shown(a)) continue;  // (a registered hotkey switched off)
        ImGui::PushID(100 + a);
        const bool capturing = hotkeys::captureAction() == a || s_pendingHotkey == a;
        const std::string text = capturing ? lang::text("CTL_HOLD_THEN_LET_GO")
                                           : hotkeys::label(a, s_padDevice);
        const bool idle = !rebindingNow();
        const std::string help = s_padDevice ? lang::text("CTL_HOTKEY_HELP_PAD", {padName("A", "Cross", "B"), padBackName(false),
                                                                                  padName("RB", "R1", "R"), padName("X", "Square", "Y")})
                                             : lang::text("CTL_HOTKEY_HELP");
        const bool pressed = buttonRow(hotkeys::name(a), text.c_str(), help.c_str(), capturing ? kGold : kText);
        const bool sel = s_rowSel[s_section] == s_row - 1;
        if (pressed && idle) s_pendingHotkey = a;  // listens once the click / A / Enter is released
        if (idle && (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (sel && s_in.clear))) hotkeys::clear(a, s_padDevice);
        ImGui::PopID();
    }
    heading(lang::text("CTL_MOD_INPUTS").c_str());
    {  // keys that Lua mods bound with input.bind (hotkeys.cpp keeps them in mod_inputs.txt, so they show before Lua starts)
        const int count = hotkeys::modInputCount();
        if (count == 0)
            ImGui::TextDisabled("%s", lang::text("CTL_MOD_INPUTS_NONE").c_str());
        // one row per mod, its keys folded under it (2026-12-20)
        // a key's label without the mod's own name in front (2026-12-20, John: the mod's row already says it):
        // "Fog test: next look" under fog_test -> "Next look"; "Level editor: undo" under level_editor -> "Undo". Only
        // when the part before ": " is the mod's name (letters and digits, any case) or the start of it
        const auto plain = [](const std::string& s) {
            std::string o;
            for (const char ch : s)
                if (std::isalnum(static_cast<unsigned char>(ch))) o += char(std::tolower(static_cast<unsigned char>(ch)));
            return o;
        };
        const auto withoutMod = [&](const std::string& label, const std::string& mod) {
            const size_t colon = label.find(": ");
            if (colon == std::string::npos || colon == 0 || colon > 40) return label;
            const std::string pre = plain(label.substr(0, colon)), m = plain(mod);
            if (pre.empty() || m.empty() || (m.rfind(pre, 0) != 0 && pre != m)) return label;
            std::string rest = label.substr(colon + 2);
            if (rest.empty()) return label;
            rest[0] = char(std::toupper(static_cast<unsigned char>(rest[0])));
            return rest;
        };
        std::vector<std::string> mods;
        for (int i = 0; i < count; i++)
            if (std::find(mods.begin(), mods.end(), hotkeys::modInputMod(i)) == mods.end()) mods.push_back(hotkeys::modInputMod(i));
        for (const std::string& mod : mods) {
            int keys = 0;
            bool anyLoaded = false;
            for (int i = 0; i < count; i++)
                if (hotkeys::modInputMod(i) == mod) {
                    keys++;
                    anyLoaded |= !hotkeys::modInputsKnown() || hotkeys::modInputLoaded(i);
                }
            const std::string title = anyLoaded ? mod : lang::text("CTL_MOD_NOT_LOADED", {mod});
            ImGui::PushID(mod.c_str());
            const bool open = foldRow(title.c_str(), (keys == 1 ? lang::text("CTL_KEY") : lang::text("CTL_KEYS")).c_str(), keys,
                                      lang::text("CTL_MOD_KEYS_HELP").c_str(), anyLoaded ? kHolo : kDim);
            ImGui::PopID();
            if (!open) continue;
            ImGui::Indent(28.f * s_ui);
            for (int i = 0; i < count; i++) {
                if (hotkeys::modInputMod(i) != mod) continue;
                const int a = hotkeys::kModAction + i;
                ImGui::PushID(5000 + i);
                const bool capturing = hotkeys::captureAction() == a || s_pendingHotkey == a;
                const bool loaded = !hotkeys::modInputsKnown() || hotkeys::modInputLoaded(i);  // (unknown before Lua starts)
                const std::string label = withoutMod(hotkeys::modInputLabel(i), mod);
                const std::string name = loaded ? label : lang::text("CTL_MOD_KEY_NOT_LOADED", {label});
                const std::string text = capturing ? lang::text("CTL_HOLD_THEN_LET_GO") : hotkeys::label(a, s_padDevice);
                const bool idle = !rebindingNow();
                const std::string help = s_padDevice
                                             ? lang::text("CTL_MOD_KEY_HELP_PAD", {padName("A", "Cross", "B"), padName("X", "Square", "Y")})
                                             : lang::text("CTL_MOD_KEY_HELP");
                const bool pressed = buttonRow(name.c_str(), text.c_str(), help.c_str(), capturing ? kGold : (loaded ? kText : kDim));
                const bool sel = s_rowSel[s_section] == s_row - 1;
                if (pressed && idle) s_pendingHotkey = a;
                if (idle && (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (sel && s_in.clear))) hotkeys::clear(a, s_padDevice);
                ImGui::PopID();
            }
            ImGui::Unindent(28.f * s_ui);
        }
    }
    {  // the camera's keys (cam_keys.cpp, settings.ini): FREE CAM, then each tool's section; keyboard only
        // (2026-12-21: each section - FREE CAM, LEVEL EDITOR, ... - folds like CINEMATICS, shut at start)
        const int count = camkeys::count();
        const char* shown = nullptr;
        bool open = false;
        for (int i = 0; i < count; i++) {
            const char* sec = camkeys::section(i);
            if (!shown || strcmp(sec, shown) != 0) {
                shown = sec;
                int keys = 0;
                while (i + keys < count && strcmp(camkeys::section(i + keys), sec) == 0) keys++;
                open = foldHeading(sec, keys + 1);  // (+ its RESET row)
                if (!open) continue;
                if (i == 0) {
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
                    ImGui::TextDisabled("%s", lang::text("CTL_CAM_KEYS_ABOUT").c_str());
                    ImGui::PopTextWrapPos();
                }
                ImGui::PushID(6000 + i);
                const std::string reset = lang::text("CTL_CAM_RESET", {sec});
                if (buttonRow(reset.c_str(), lang::text("GAME_RESET_CAPTION").c_str(), lang::text("CTL_CAM_RESET_HELP").c_str()))
                    camkeys::resetDefaults(sec);
                ImGui::PopID();
            } else if (!open) {
                continue;
            }
            const int a = hotkeys::kCamKeyAction + i;
            ImGui::PushID(7000 + i);
            const bool capturing = hotkeys::captureAction() == a || s_pendingHotkey == a;
            const std::string text = capturing ? lang::text("CTL_HOLD_THEN_LET_GO") : hotkeys::label(a, false);
            const bool idle = !rebindingNow();
            const bool pressed = buttonRow(camkeys::description(i), text.c_str(), lang::text("CTL_CAM_KEY_HELP").c_str(),
                                           capturing ? kGold : kText);
            const bool sel = s_rowSel[s_section] == s_row - 1;
            if (pressed && idle) s_pendingHotkey = a;
            if (idle && (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (sel && s_in.clear))) hotkeys::clear(a, false);
            ImGui::PopID();
        }
    }
    heading(lang::text("CTL_PLAYER_1_HEADING").c_str());
    for (int i = 0; i < int(rows.size()); i++) {
        const ControlRow& row = rows[size_t(i)];
        ImGui::PushID(i);
        const bool capturing = s_captureRow == i || s_pendingCapture == i;
        const std::string text = capturing ? (s_padDevice ? lang::text("CTL_PRESS_BUTTON") : lang::text("CTL_PRESS_KEY"))
                                           : bindingText(row);
        const bool idle = s_captureRow < 0 && s_pendingCapture < 0 && s_pendingHotkey < 0 && !hotkeys::capturing();
        const std::string help = lang::text("CTL_BIND_HELP", {padName("A", "Cross", "B"), padName("X", "Square", "Y"), padBackName(false)});
        const bool pressed = buttonRow(controlRowText(row.name).c_str(), text.c_str(), help.c_str(), capturing ? kGold : kText);
        const bool sel = s_rowSel[s_section] == s_row - 1;
        if (pressed && idle) s_pendingCapture = i;  // listens once the click / A / Enter is released
        if (idle && (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (sel && s_in.clear))) clearRow(row);
        ImGui::PopID();
    }
    // (2026-12-21: a place for the second player's controls, greyed out and empty until split screen lands)
    heading(lang::text("CTL_PLAYER_2_HEADING").c_str(), kDim);
}

// ---------------------------------------------------------------------------------------
// the window
// ---------------------------------------------------------------------------------------
// The page's scroll bar (2026-12-21): a track the page's height with a grab sized to the part shown. Drag the
// grab, or press the track to jump there and keep dragging; the wheel over it scrolls too. Hidden when the page fits.
float s_barScrollTo = -1.f;  // the scroll the bar asks for (applied in the page window next frame)
void pageScrollBar(ImVec2 at, ImVec2 size, float scroll, float maxScroll) {
    static float grabOffset = 0.f;  // where in the grab the pointer took it
    if (maxScroll <= 0.5f || size.y <= 1.f) return;
    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton("##pagebar", size);
    const bool hot = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const float grabH = std::max(size.y * size.y / (size.y + maxScroll), 48.f * s_ui);
    const float travel = std::max(size.y - grabH, 1.f);
    const float grabY = at.y + travel * std::clamp(scroll / maxScroll, 0.f, 1.f);
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemActivated()) {
        const float my = io.MousePos.y;
        grabOffset = my >= grabY && my <= grabY + grabH ? my - grabY : grabH * 0.5f;  // (the track: jump, centred)
    }
    float shownY = grabY;
    if (held) {
        const float t = std::clamp((io.MousePos.y - grabOffset - at.y) / travel, 0.f, 1.f);
        s_barScrollTo = t * maxScroll;
        shownY = at.y + travel * t;
    } else if (hot && io.MouseWheel != 0.f) {
        s_barScrollTo = std::clamp(scroll - io.MouseWheel * 5.f * ImGui::GetTextLineHeightWithSpacing(), 0.f, maxScroll);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = size.x * 0.5f;
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), IM_COL32(0, 0, 0, hot || held ? 90 : 60), r);
    dl->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), alpha(kGold, hot || held ? 70 : 40), r, 0, 1.f);
    const float in = 3.f * s_ui;
    dl->AddRectFilled(ImVec2(at.x + in, shownY + in), ImVec2(at.x + size.x - in, shownY + grabH - in),
                      held ? alpha(kAmber, 220) : hot ? alpha(kGold, 170) : alpha(kGold, 110), r - in);
}

void switchSection(int i) {
    if (i == s_section) return;
    browseClose();
    s_section = i;
    s_scrollToSel = true;
    s_confirmQuit = false;
    s_confirmReset = false;
    s_confirmRetry = false;
    s_confirmRefund = false;
    s_confirmLauncher = false;
    s_textEditing = false;
    s_pendingCapture = -1;
    s_pendingHotkey = -1;
    hotkeys::captureCancel();
}

// the controller's Back: down now, and whether another button went down meanwhile (menuEvent)
bool s_backDown = false, s_backChord = false;
// GameCube controllers (on Nintendo's adapter, or Nintendo's USB one) have no Back: Start + Z
// opens and closes the menu, when the second of the two goes down while the other is held. Z
// first keeps Start from the game (it pauses); Start first may reach it before Z does. Once the
// menu closes, the buttons still held stay away from the game until let go (input.cpp poll).
std::vector<std::pair<SDL_JoystickID, u8>> s_gcHeld;  // per GameCube controller: 1 Start, 2 Z held
bool gcMenuChord(const SDL_GamepadButtonEvent& b, bool down) {
    if (b.button != SDL_GAMEPAD_BUTTON_START && b.button != SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) return false;
    const u8 bit = b.button == SDL_GAMEPAD_BUTTON_START ? 1 : 2;
    auto it = std::find_if(s_gcHeld.begin(), s_gcHeld.end(), [&](const auto& e) { return e.first == b.which; });
    if (!down) {
        if (it != s_gcHeld.end()) it->second &= u8(~bit);
        return false;
    }
    if (it == s_gcHeld.end()) {
        input::JoystickAccess joy;  // (the type asks SDL's joystick lock: not while a scan holds it)
        if (!joy || !input::isGameCube(SDL_GetGamepadTypeForID(b.which))) return false;
        it = s_gcHeld.emplace(s_gcHeld.end(), b.which, u8(0));
    }
    const bool chord = (it->second | bit) == 3 && !(it->second & bit);
    it->second |= bit;
    return chord;
}
// a short message at the top of the screen (save states)
std::string s_toast;
u64 s_toastTb = 0;

// a small key cap: the button that does something here
void keyCap(ImDrawList* dl, ImVec2 c, const char* text, bool lit) {
    const float px = 17.f * s_ui;
    const float tw = textWidth(s_font, px, text, 1.f * s_ui);
    const ImVec2 half(std::max(tw * 0.5f + 10.f * s_ui, 20.f * s_ui), 15.f * s_ui);
    const ImVec2 a(c.x - half.x, c.y - half.y), b(c.x + half.x, c.y + half.y);
    dl->AddRectFilled(a, b, lit ? alpha(kAmber, 200) : IM_COL32(10, 22, 44, 220), 6.f * s_ui);
    dl->AddRect(a, b, lit ? kGold : alpha(kGold, 140), 6.f * s_ui, 0, 1.5f * s_ui);
    drawText(dl, s_font, px, ImVec2(c.x - tw * 0.5f, c.y - px * 0.55f), lit ? IM_COL32(20, 12, 0, 255) : kGold, text, 1.f * s_ui);
}

// the tabs: across the top, LB / RB (Q / E) caps at the ends
void tabBar() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float h = 54.f * s_ui, capW = 64.f * s_ui, gap = 10.f * s_ui;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float tabsX = p.x + capW + gap, tabsW = avail - 2.f * (capW + gap);
    const float tw = (tabsW - gap * float(SectionCount - 1)) / float(SectionCount);
    for (int i = 0; i < SectionCount; i++) {
        const ImVec2 a(tabsX + float(i) * (tw + gap), p.y), b(a.x + tw, p.y + h);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##tab", ImVec2(tw, h)) && s_captureRow < 0) switchSection(i);
        const bool hot = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = s_section == i;
        panel(dl, a, b, 12.f * s_ui, on ? IM_COL32(74, 48, 10, 235) : IM_COL32(10, 22, 44, hot ? 230 : 170),
              on ? IM_COL32(30, 18, 4, 235) : IM_COL32(4, 10, 22, 200),
              on ? kAmber : (hot ? alpha(kHolo, 200) : alpha(kGold, 60)), 1.f * s_ui);
        if (on) dl->AddRectFilled(ImVec2(a.x + 14.f * s_ui, b.y - 4.f * s_ui), ImVec2(b.x - 14.f * s_ui, b.y), kAmber);
        // (smaller where a name does not fit: seven tabs on a narrow screen)
        float px = 22.f * s_ui, tr = 4.f * s_ui;
        const std::string name = lang::text(kSectionKeys[i]);
        const float fit = tw - 16.f * s_ui, full = textWidth(s_font, px, name.c_str(), tr);
        if (full > fit) px *= fit / full, tr *= fit / full;
        const float w = textWidth(s_font, px, name.c_str(), tr);
        drawText(dl, s_font, px, ImVec2(a.x + (tw - w) * 0.5f, a.y + h * 0.5f - px * 0.55f),
                 on ? kGold : (hot ? kText : kDim), name.c_str(), tr, on ? alpha(kAmber, 40) : 0);
    }
    const float cy = p.y + h * 0.5f;
    keyCap(dl, ImVec2(p.x + capW * 0.5f, cy), s_usingPad ? padName("LB", "L1", "L") : "Q",
           s_navKey[NavPrevTab].held || ImGui::IsKeyDown(ImGuiKey_Q));
    keyCap(dl, ImVec2(p.x + avail - capW * 0.5f, cy), s_usingPad ? padName("RB", "R1", "R") : "E",
           s_navKey[NavNextTab].held || ImGui::IsKeyDown(ImGuiKey_E));
    const float ruleY = p.y + h + 12.f * s_ui;
    dl->AddLine(ImVec2(p.x, ruleY), ImVec2(p.x + avail, ruleY), alpha(kGold, 60), 1.f);
    ImGui::SetCursorScreenPos(ImVec2(p.x, ruleY + 14.f * s_ui));
}

// returns false when the menu closed
bool drawMenu(settings::Settings& s, float t) {
    // input first: B closes, LB / RB switch tabs, up / down move the selection
    const bool rebinding = rebindingNow();
    pollNav(!rebinding && !s_textEditing);  // (typing: the text field takes the keys)
    if (s_nav[NavBack]) {
        // (the folder browser, then the disc page: back a step; the in-game menu otherwise closes)
        if (!menuStepBack() && !s_launcher) return false;
        s_nav[NavBack] = false;
    }
    if (s_launcher && s_nav[NavStart] && !s_textEditing) {
        logf("menu", "launcher: controller START");
        if (discReady()) s_launch = true;
        else discPageOpen();
    }
    if (s_nav[NavPrevTab]) switchSection((s_section + SectionCount - 1) % SectionCount);
    if (s_nav[NavNextTab]) switchSection((s_section + 1) % SectionCount);
    {
        const int count = s_rowCount[s_section];
        int& sel = s_rowSel[s_section];
        if (count > 0 && (s_nav[NavUp] || s_nav[NavDown])) {
            sel = (sel + (s_nav[NavUp] ? count - 1 : 1)) % count;
            s_scrollToSel = true;
        }
    }
    s_in = {};
    s_in.dx = (s_nav[NavRight] ? 1 : 0) - (s_nav[NavLeft] ? 1 : 0);
    s_in.dxFirst = (s_navFirst[NavRight] ? 1 : 0) - (s_navFirst[NavLeft] ? 1 : 0);
    s_in.accept = s_nav[NavAccept];
    s_in.clear = s_nav[NavClear];

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    s_ui = std::clamp(disp.y / 1080.f, 0.6f, 3.f);
    ImDrawList* bg = ImGui::GetBackgroundDrawList();

    // the game behind: dimmed, stars over it (the launcher: nothing behind yet)
    bg->AddRectFilled(ImVec2(0, 0), disp, IM_COL32(0, 3, 10, s_launcher ? 255 : 205));
    starfield(bg, disp, t);

    const float w = std::min(disp.x * 0.86f, disp.y * 1.45f), h = disp.y * 0.86f;
    const ImVec2 a((disp.x - w) * 0.5f, (disp.y - h) * 0.5f), b(a.x + w, a.y + h);
    panel(bg, a, b, 34.f * s_ui, kPanelTop, kPanelBottom, alpha(kGold, 200), 1.5f * s_ui);
    brackets(bg, a, b, 46.f * s_ui, kAmber, 2.f * s_ui);
    for (float y = a.y + 2.f; y < b.y; y += 4.f * s_ui)
        bg->AddLine(ImVec2(a.x + 2.f, y), ImVec2(b.x - 2.f, y), IM_COL32(120, 190, 255, 9), 1.f);
    // a slow scan line
    const float scanY = a.y + std::fmod(t * 0.12f, 1.f) * h;
    bg->AddRectFilledMultiColor(ImVec2(a.x, scanY - 18.f * s_ui), ImVec2(b.x, scanY), IM_COL32(110, 205, 255, 0),
                                IM_COL32(110, 205, 255, 0), IM_COL32(110, 205, 255, 22), IM_COL32(110, 205, 255, 22));

    // header
    const float pad = 44.f * s_ui;
    const float titlePx = 50.f * s_ui;
    const float titleY = a.y + pad * 0.55f;
    drawText(bg, s_fontBig, titlePx, ImVec2(a.x + pad, titleY), kGold, lang::text("MENU_TITLE").c_str(), 10.f * s_ui, alpha(kAmber, 50));
    drawText(bg, s_font, 18.f * s_ui, ImVec2(a.x + pad + 2.f, titleY + titlePx * 1.02f), kHolo,
             (s_launcher ? lang::text("MENU_SUBTITLE_LAUNCHER") : lang::text("MENU_SUBTITLE")).c_str(), 3.f * s_ui);
    const float blink = 0.5f + 0.5f * std::sin(t * 3.f);
    const ImVec2 lamp(b.x - pad - 8.f * s_ui, titleY + titlePx * 0.45f);
    bg->AddCircleFilled(lamp, 6.f * s_ui, alpha(kAmber, int(120 + 135 * blink)));
    bg->AddCircle(lamp, 11.f * s_ui, alpha(kAmber, 90), 24, 1.f);
    const std::string status = s_launcher ? lang::text("MENU_STATUS_LAUNCHER") : lang::text("MENU_STATUS");
    const float statusPx = 17.f * s_ui;
    drawText(bg, s_font, statusPx, ImVec2(lamp.x - 22.f * s_ui - textWidth(s_font, statusPx, status.c_str(), 2.f * s_ui), lamp.y - 9.f * s_ui),
             kDim, status.c_str(), 2.f * s_ui);
    {
        const std::string ver = lang::text("MENU_VERSION", {update::version()});
        const float vpx = 14.f * s_ui;
        drawText(bg, s_font, vpx, ImVec2(lamp.x - 22.f * s_ui - textWidth(s_font, vpx, ver.c_str(), 2.f * s_ui), lamp.y + 12.f * s_ui),
                 alpha(kDim, 150), ver.c_str(), 2.f * s_ui);
    }
    const float headerBottom = titleY + titlePx * 1.02f + 30.f * s_ui;

    // footer: the selected row's description, then the buttons
    const float footY = b.y - pad * 0.8f;
    const float helpY = footY - 40.f * s_ui;
    bg->AddLine(ImVec2(a.x + pad, helpY - 12.f * s_ui), ImVec2(b.x - pad, helpY - 12.f * s_ui), alpha(kGold, 50), 1.f);
    // (a PlayStation controller's buttons by their names: cross, circle, square, L1 / R1, ...)
    const std::string accept = padName("A", "CROSS", "B"), back = padName("B", "CIRCLE", "A"), clear = padName("X", "SQUARE", "Y");
    std::string hint = s_usingPad ? lang::text("MENU_HINT_PAD", {padName("LB / RB", "L1 / R1", "L / R"), accept})
                                  : lang::text("MENU_HINT_KEYS");
    if (s_section == Controls) hint += s_usingPad ? lang::text("MENU_HINT_CLEAR_PAD", {clear}) : lang::text("MENU_HINT_CLEAR_KEYS");
    if (s_launcher) hint += s_usingPad ? lang::text("MENU_HINT_LAUNCH_PAD", {padStartName()}) : "";
    else hint += s_usingPad ? lang::text("MENU_HINT_CLOSE_PAD", {back, input::isGameCube(s_padType) ? "START + Z" : padBackName()})
                            : lang::text("MENU_HINT_CLOSE_KEYS");
    if (s_browsing && s_section == s_browseSection)
        hint = s_usingPad ? lang::text("MENU_HINT_BROWSE_PAD", {accept, clear, back}) : lang::text("MENU_HINT_BROWSE_KEYS");
    if (s_usingTouch && !s_usingPad)  // (Android's back button / gesture: menuEvent)
        hint = s_browsing && s_section == s_browseSection ? lang::text("MENU_HINT_BROWSE_TOUCH")
               : s_launcher                               ? lang::text("MENU_HINT_TOUCH_LAUNCHER")
                                                          : lang::text("MENU_HINT_TOUCH");
    if (modConfigShown())
        hint = s_usingPad ? lang::text("MENU_HINT_CFG_PAD", {accept, back}) : lang::text("MENU_HINT_CFG_KEYS");
    drawText(bg, s_font, 16.f * s_ui, ImVec2(a.x + pad, footY), kDim, hint.c_str(), 2.f * s_ui);

    // the interactive part: an invisible window over the panel body
    const float top = headerBottom;
    ImGui::SetNextWindowPos(ImVec2(a.x + pad, top), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w - 2.f * pad, helpY - 24.f * s_ui - top), ImGuiCond_Always);
    if (s_focus) ImGui::SetNextWindowFocus();
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoScrollWithMouse;
    s_help = nullptr;
    if (ImGui::Begin("##redtwo_menu", nullptr, flags)) {
        // (a child's font scale multiplies its parent's: this window keeps 1, the page sets it)
        if (s_font) ImGui::PushFont(s_font);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.f * s_ui, 7.f * s_ui));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.f * s_ui, 10.f * s_ui));

        tabBar();

        // the page's scroll bar (2026-12-21: "bigger, and able to be dragged by mouse"): ImGui's own one is
        // off; a wide bar of ours sits right of the page (pageScrollBar), its drag lands here next frame
        const float barW = 18.f * s_ui, barGap = 8.f * s_ui;
        ImGui::BeginChild("##page", ImVec2(-(barW + barGap), 0.f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        if (s_touchScroll != 0.f) {  // (a finger dragged up moves the page up: scrolls down)
            ImGui::SetScrollY(ImGui::GetScrollY() - s_touchScroll);
            s_touchScroll = 0.f;
        }
        if (s_barScrollTo >= 0.f) {
            ImGui::SetScrollY(s_barScrollTo);
            s_barScrollTo = -1.f;
        }
        bodyFont(23.f * s_ui);
        s_valueX = std::min(380.f * s_ui, ImGui::GetContentRegionAvail().x * 0.42f);
        s_changed = s_display = false;
        s_row = 0;
        switch (s_section) {
        case Game: pageGame(s); break;
        case Display: pageDisplay(s); break;
        case Gameplay: pageGameplay(s); break;
        case Audio: pageAudio(s); break;
        case Controls: pageControls(); break;
        case Cheats: pageCheats(s); break;
        case Achievements: pageAchievements(s); break;
        case Mods: pageMods(s); break;
        }
        ImGui::Dummy(ImVec2(0, 8.f * s_ui));
        if (!s_browseLeft) {  // (left the folder browser mid-page: keep the MODS row to return to)
            s_rowCount[s_section] = s_row;
            if (s_row > 0) s_rowSel[s_section] = std::clamp(s_rowSel[s_section], 0, s_row - 1);
        }
        s_browseLeft = false;
        const ImVec2 pagePos = ImGui::GetWindowPos(), pageSize = ImGui::GetWindowSize();
        const float pageScroll = ImGui::GetScrollY(), pageMax = ImGui::GetScrollMaxY();
        ImGui::EndChild();
        pageScrollBar(ImVec2(pagePos.x + pageSize.x + barGap, pagePos.y), ImVec2(barW, pageSize.y), pageScroll, pageMax);

        ImGui::PopStyleVar(2);
        if (s_font) ImGui::PopFont();
        if (s_changed) settings::save();
        if (s_display) applyDisplaySettings();
    }
    ImGui::End();
    if (s_help) {
        // word-wrapped to the panel (a '\n' starts a new line): the biggest size whose lines fit the strip
        // between the rule and the key hints, up to 3 lines (2026-12-20: long ones ran off the panel's edge)
        const float avail = w - 2.f * pad, tr = 0.5f * s_ui, room = 44.f * s_ui;
        const auto wrap = [&](float px) {
            std::vector<std::string> lines;
            std::string line;
            for (const char* q = s_help; *q;) {
                if (*q == '\n' || *q == ' ') {
                    if (*q == '\n' && !line.empty()) lines.push_back(std::move(line)), line.clear();
                    q++;
                    continue;
                }
                const char* e = q;
                while (*e && *e != ' ' && *e != '\n') e++;
                std::string next = line.empty() ? std::string(q, e) : line + " " + std::string(q, e);
                if (!line.empty() && textWidth(s_font, px, next.c_str(), tr) > avail) {
                    lines.push_back(std::move(line));
                    line.assign(q, e);
                } else {
                    line = std::move(next);
                }
                q = e;
            }
            if (!line.empty()) lines.push_back(std::move(line));
            return lines;
        };
        float px = 19.f * s_ui;
        std::vector<std::string> lines = wrap(px);
        while (float(lines.size()) * px * 1.15f > room && px > 12.f * s_ui) lines = wrap(px -= 1.f * s_ui);
        const float lh = px * 1.15f;
        const size_t most = size_t(std::max(1.f, std::floor(room / lh)));
        if (lines.size() > most) {
            lines.resize(most);
            lines.back() += "...";
        }
        float y = helpY + 14.f * s_ui - float(lines.size()) * lh * 0.5f;
        for (const std::string& l : lines) {
            drawText(bg, s_font, px, ImVec2(a.x + pad, y), alpha(kHolo, 220), l.c_str(), tr);
            y += lh;
        }
    }
    s_focus = false;
    if (s_captureRow < 0 && s_navBackTb && tbNow() >= s_navBackTb) s_navBackTb = 0;
    return true;
}

// R2_MENU_BIND_TEST=1 (with R2_MENU=1 R2_MENU_SECTION=4, automated runs only: their bindings
// live in build/test_cache): rebinds A and STICK UP on the keyboard through synthetic key
// presses, logs the results, then resets the keyboard profile.
void pushKey(SDL_Scancode sc) {
    for (int down = 1; down >= 0; down--) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        e.key.timestamp = SDL_GetTicksNS();
        e.key.windowID = aurora_get_window() ? SDL_GetWindowID(aurora_get_window()) : 0;
        e.key.scancode = sc;
        e.key.key = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, false);
        e.key.down = down != 0;
        SDL_PushEvent(&e);
    }
}
// R2_MENU_TEXT_TEST=1 (with R2_MENU=1 R2_MENU_SECTION=6 R2_MENU_ROW=1 and R2_INPUT set): types
// into the achievements page's user name row through synthetic key and text events
void pushText(const char* text) {
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.timestamp = SDL_GetTicksNS();
    e.text.windowID = aurora_get_window() ? SDL_GetWindowID(aurora_get_window()) : 0;
    e.text.text = SDL_strdup(text);  // (SDL keeps it for the event's lifetime; a test, leaked)
    SDL_PushEvent(&e);
}
void textSelfTest() {
    static const bool on = envFlag("R2_MENU_TEXT_TEST") && getenv("R2_INPUT");
    if (!on) return;
    static int k = 0;
    switch (++k) {
    case 30: logf("menu", "text test: user '%s', editing %d", s_raUser.c_str(), s_textEditing); pushKey(SDL_SCANCODE_RETURN); break;
    case 40: logf("menu", "text test: editing %d after Enter", s_textEditing); pushText("Wedge"); break;
    case 50: pushText("Antilles"); break;
    case 60: pushKey(SDL_SCANCODE_RETURN); break;
    case 70: logf("menu", "text test: user '%s', editing %d", s_raUser.c_str(), s_textEditing); pushKey(SDL_SCANCODE_RETURN); break;
    case 80: pushText("x"); break;
    case 90: pushKey(SDL_SCANCODE_ESCAPE); break;
    case 100: logf("menu", "text test: after Esc: user '%s', editing %d, menu open %d", s_raUser.c_str(), s_textEditing, s_open); break;
    }
}

// R2_MENU_BIND_TEST=joy (with R2_JOYSTICK_TEST=<s>:hotas): issue #109's HOTAS, its throttle and pedals
// at an end of their travel and noisy, bound through the page's own captures
void bindTestJoystick() {
    static int k = 0;
    SDL_Gamepad* pad = targetGamepad();
    if (!k) s_padDevice = true;
    if (!pad || !input::isJoystick(SDL_GetGamepadID(pad))) return;
    const auto rows = controlRows();
    auto row = [&](const char* name) {
        for (size_t i = 0; i < rows.size(); i++)
            if (!strcmp(rows[i].name, name)) return int(i);
        return 0;
    };
    auto show = [&](const char* when) {
        std::string s;
        for (const char* n : {"A", "L TRIGGER", "R TRIGGER", "STICK LEFT", "STICK UP", "D-PAD UP", "C-STICK UP", "C-STICK LEFT"})
            s += std::string(s.empty() ? "" : ", ") + n + " = " + bindingText(rows[size_t(row(n))]);
        logf("menu", "joystick bind test %s: %s", when, s.c_str());
    };
    auto move = [](int axis, int value) { input::joystickTestMove(axis, value, -1, SDL_HAT_CENTERED); };
    switch (++k) {
    case 60: show("before"); startCapture(row("R TRIGGER")); break;
    case 120: logf("menu", "joystick bind test: after 1 s of the levers' noise: %s", s_captureRow >= 0 ? "still listening" : "TOOK IT"); break;
    case 121: move(2, -8000); break;
    case 124: move(2, 12000); break;
    case 127: move(2, 32767); break;
    case 150: show("throttle forward"); startCapture(row("L TRIGGER")); break;
    case 160: move(2, 0); break;
    case 165: move(2, -32768); break;
    case 190: show("throttle back"); startCapture(row("C-STICK UP")); break;
    case 200: input::joystickTestMove(-1, 0, -1, SDL_HAT_UP); break;
    case 210: move(-1, 0); break;
    case 220: show("hat up"); startCapture(row("A")); break;
    case 230: input::joystickTestMove(-1, 0, 11, SDL_HAT_CENTERED); break;
    case 240: move(-1, 0); break;
    case 250: show("button 12"); startCapture(row("C-STICK LEFT")); break;
    case 260: move(6, -32768); break;
    case 270: move(6, 0); break;
    case 280: show("rocker back"); move(2, 0); break;
    case 285: move(2, 32767); break;
    case 295: move(2, 0); break;
    case 305: move(2, -32768); break;
    case 315: move(2, 0); break;
    case 320: move(5, 32767); break;
    case 340: move(5, 0); break;
    case 360:
        aurora::pad::reset_to_defaults(profileTarget());
        input::bindingsReset();
        break;
    case 380: show("after reset"); move(5, 16384); break;
    case 400: move(5, 0); break;
    default: break;
    }
}

void bindSelfTest() {
    textSelfTest();
    if (static const char* e = getenv("R2_MENU_BIND_TEST"); e && !strcmp(e, "joy") && getenv("R2_INPUT")) {
        bindTestJoystick();
        return;
    }
    static const bool on = envFlag("R2_MENU_BIND_TEST") && getenv("R2_INPUT");
    if (!on) return;
    static int k = 0;
    const auto rows = controlRows();
    auto row = [&](const char* name) {
        for (size_t i = 0; i < rows.size(); i++)
            if (!strcmp(rows[i].name, name)) return int(i);
        return 0;
    };
    const int stickUp = row("STICK UP"), stickDown = row("STICK DOWN"), lTrig = row("L TRIGGER"), lHalf = row("L TRIGGER HALF");
    auto show = [&](const char* when) {
        logf("menu", "bind test %s: A = %s, STICK UP = %s, STICK DOWN = %s, L TRIGGER = %s, L TRIGGER HALF = %s", when,
             bindingText(rows[0]).c_str(), bindingText(rows[size_t(stickUp)]).c_str(), bindingText(rows[size_t(stickDown)]).c_str(),
             bindingText(rows[size_t(lTrig)]).c_str(), bindingText(rows[size_t(lHalf)]).c_str());
        std::string axis;
        for (const auto& b : aurora::pad::bindings_for_control(profileTarget(), aurora::pad::controls().triggerL)) {
            char t[64];
            snprintf(t, sizeof t, "%s%s x%.3f", axis.empty() ? "" : ", ", aurora::binding::input_label(b.input, nullptr).c_str(), b.scale);
            axis += t;
        }
        logf("menu", "bind test %s: the L trigger's analog axis: %s", when, axis.c_str());
    };
    switch (++k) {
    case 30: s_padDevice = false; show("before"); startCapture(0); break;
    case 40: pushKey(SDL_SCANCODE_K); break;
    case 60: show("after A=K"); startCapture(stickUp); break;
    case 70: pushKey(SDL_SCANCODE_I); break;
    case 90: show("after STICK UP=I"); startCapture(1); break;
    case 100: pushKey(SDL_SCANCODE_ESCAPE); break;
    case 120: show("after Esc (B unchanged)"); logf("menu", "bind test: B = %s, menu open %d", bindingText(rows[1]).c_str(), s_open); break;
    case 130: startCapture(lHalf); break;  // (issue #83: half presses beside the full trigger)
    case 140: pushKey(SDL_SCANCODE_5); break;
    case 160: show("after L TRIGGER HALF=5"); startCapture(lTrig); break;
    case 170: pushKey(SDL_SCANCODE_O); break;
    case 190: show("after L TRIGGER=O (the half press stays)"); clearRow(rows[size_t(lTrig)]); break;
    case 200: show("after L TRIGGER cleared (the half press stays)"); clearRow(rows[size_t(lHalf)]); break;
    case 210: show("after L TRIGGER HALF cleared"); break;
    case 220:
        aurora::pad::reset_to_defaults(profileTarget());
        input::bindingsReset();
        aurora::pad::save_profiles();
        show("after reset");
        break;
    default: break;
    }
}

// R2_MENU_PAD_TEST=1 (with R2_MENU=1, automated runs): an SDL virtual gamepad - the same path
// as a real controller - switches tabs, moves, changes the volume, toggles, then closes the
// menu with B; the log shows where each step got to.
// R2_MENU_PAD_TEST=gc: the pad has the GameCube adapter's ids (SDL types it a GameCube controller)
// and only presses its left face button (B), then its right one (X), on the page R2_MENU_SECTION
// opened: which of them goes back (closes the menu) follows gc_menu_b_back.
void padSelfTest() {
    if (!padTest()) return;
    static const bool gcPad = getenv("R2_MENU_PAD_TEST") && !strcmp(getenv("R2_MENU_PAD_TEST"), "gc");
    static SDL_Joystick* joy = nullptr;
    static int k = 0;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = gcPad ? "Red Two test GameCube pad" : "Red Two test pad";
        if (gcPad) desc.vendor_id = 0x057e, desc.product_id = 0x0337;
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("menu", "pad test: virtual gamepad %u %s (type %s)", unsigned(id), joy ? "attached" : SDL_GetError(),
             SDL_GetGamepadStringForType(SDL_GetGamepadTypeForID(id)));
        if (!joy) return;
    }
    if (gcPad) {
        k++;
        auto pressGc = [&](int at, SDL_GamepadButton b) {
            if (k == at) SDL_SetJoystickVirtualButton(joy, b, true);
            if (k == at + 4) SDL_SetJoystickVirtualButton(joy, b, false);
        };
        auto showGc = [&](const char* step) {
            logf("menu", "pad test %-12s: open %d, tab %s, row %d, hints: back %s, clear %s, gc row shown %d, gc_menu_b_back %d",
                 step, s_open, kSectionNames[s_section], s_rowSel[s_section], padName("B", "CIRCLE", "A"),
                 padName("X", "SQUARE", "Y"), s_gcConnected, settings::get().gcMenuBBack);
        };
        pressGc(20, SDL_GAMEPAD_BUTTON_DPAD_DOWN);  // (a press: the hints now name this pad's buttons)
        pressGc(40, SDL_GAMEPAD_BUTTON_WEST);       // its B
        pressGc(80, SDL_GAMEPAD_BUTTON_EAST);       // its X
        if (k == 35) showGc("d-pad down");
        if (k == 55) showGc("B (left)");
        if (k == 95) showGc("X (right)");
        return;
    }
    const settings::Settings& s = settings::get();
    auto show = [&](const char* step) {
        logf("menu", "pad test %-22s: open %d tab %s row %d volume %d background %d", step, s_open, kSectionNames[s_section],
             s_rowSel[s_section], s.volume, s.backgroundAudio);
    };
    auto press = [&](int at, SDL_GamepadButton b) {
        if (k == at) SDL_SetJoystickVirtualButton(joy, b, true);
        if (k == at + 4) SDL_SetJoystickVirtualButton(joy, b, false);
    };
    auto stick = [&](int at, SDL_GamepadAxis a, Sint16 v) {
        if (k == at) SDL_SetJoystickVirtualAxis(joy, a, v);
        if (k == at + 4) SDL_SetJoystickVirtualAxis(joy, a, 0);
    };
    if (k == 0) switchSection(Display);  // (the steps below start on DISPLAY; GAME comes before it since 1.3.1h)
    k++;
    press(40, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);   // Display -> Gameplay
    press(60, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);   // -> Audio
    press(80, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);    // -> Gameplay
    press(100, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);  // -> Audio
    stick(120, SDL_GAMEPAD_AXIS_LEFTY, 32767);      // stick down: row 1
    press(140, SDL_GAMEPAD_BUTTON_DPAD_UP);         // row 0, master volume
    press(160, SDL_GAMEPAD_BUTTON_DPAD_LEFT);       // 95
    stick(180, SDL_GAMEPAD_AXIS_LEFTX, -32768);     // 90
    press(200, SDL_GAMEPAD_BUTTON_DPAD_DOWN);       // row 1
    press(220, SDL_GAMEPAD_BUTTON_SOUTH);           // A: sound in background off
    press(260, SDL_GAMEPAD_BUTTON_EAST);            // B: close (the launcher stays)
    static bool launcherStart = false;               // the launcher (R2_LAUNCHER=1): START starts the game
    if (k == 300 && s_launcher) SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_START, launcherStart = true);
    if (k == 304 && launcherStart) SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_START, false);
    switch (k) {
    case 30: show("start"); break;
    case 55: show("RB"); break;
    case 75: show("RB"); break;
    case 95: show("LB"); break;
    case 115: show("RB"); break;
    case 135: show("stick down"); break;
    case 155: show("d-pad up"); break;
    case 175: show("d-pad left"); break;
    case 195: show("stick left"); break;
    case 215: show("d-pad down"); break;
    case 235: show("A"); break;
    case 275: show("B"); break;
    case 310: if (launcherStart) logf("menu", "pad test START: launcher %s", s_launcher ? "still open" : "closed, game started"); break;
    default: break;
    }
}

void setOpen(bool open) {
    if (!open) cancelCapture();
    if (!open) browseClose();
    if (!open && s_discPage) discPageClose();
    if (open) s_dolphinStale = true;  // Dolphin's files may have changed meanwhile
    s_confirmSave = false;
    s_confirmQuit = false;
    s_confirmReset = false;
    s_confirmRetry = false;
    s_confirmRefund = false;
    s_confirmLauncher = false;
    s_confirmLogout = false;
    s_textEditing = false;
    if (open) s_raDolphin = -1;  // (Dolphin may have logged in meanwhile)
    if (open) s_padPsPressed = false;  // (the hints name port 1's controller's buttons until a press)
    s_open = open;
    s_focus = open;
    s_navFresh = true;
    s_scrollToSel = open;
}

}  // namespace

// --- menu_rows.h: the row widgets for tools' rows (ext.h settingsRows) ---
namespace rows {
void heading(const char* text) { ::rt::gfx::heading(text); }
bool toggle(const char* text, bool& value, const char* help) { return toggleRow(text, value, help); }
bool list(const char* text, int& cur, int count, const char* const* names, const char* help) {
    return listRow(text, cur, count, names, help);
}
bool button(const char* text, const char* caption, const char* help) { return buttonRow(text, caption, help, kHolo); }
bool confirm(const char* text, const char* caption, const char* again, bool& armed, const char* help) {
    return confirmRow(text, caption, again, armed, help);
}
bool startGame() {
    if (!discReady()) {
        discPageOpen();
        return false;
    }
    s_launch = true;
    return true;
}
}  // namespace rows

// ---------------------------------------------------------------------------------------
// interface
// ---------------------------------------------------------------------------------------
bool menuOpen() { return s_open; }
bool launcherShowing() { return s_launcher; }

void launcherOpen() {
    s_launcher = true;
    s_launch = false;
    s_section = Game;
    s_rowSel[Game] = 0;  // Start game: Enter / A right away
    s_usingPad = SDL_HasGamepad();  // (button hints; the first input decides after that)
    s_padDevice = s_usingPad && aurora::pad::port_controller(0) != 0;  // (the Controls page's device)
    setOpen(true);
    if (!discReady()) discPageOpen();  // (no disc yet: that first)
}

void launcherSetDisc(const std::string& path, const std::string& note) { discSet(path, note); }
std::string launcherDisc() { return s_discPath; }

// one frame of the launcher, inside an ImGui frame; true: the player started the game
bool launcherFrame() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->WithinFrameScope) return false;
    modsPoll();
    const float t = float(double(SDL_GetTicks()) / 1000.0);
    drawMenu(settings::get(), t);
    if (s_open) bindSelfTest();
    padSelfTest();
    // R2_LAUNCHER_AUTO=<seconds> (tests): start the game that long after the launcher opened
    static const char* autoEnv = getenv("R2_LAUNCHER_AUTO");
    static const u64 openedTb = tbNow();
    // R2_LAUNCHER_DISC=<path> (tests): that path entered on the disc page 1 s after it opened
    static const char* discEnv = getenv("R2_LAUNCHER_DISC");
    static bool discDone = false;
    if (discEnv && !discDone && double(tbNow() - openedTb) / double(kTbClock) >= 1.0) {
        discDone = true;
        logf("menu", "launcher: R2_LAUNCHER_DISC %s: %s", discEnv, discChoose(discEnv) ? "taken" : "refused");
    }
    // R2_LAUNCHER_BROWSE=<folder> (screenshots): the disc browser on that folder
    static const char* browseEnv = getenv("R2_LAUNCHER_BROWSE");
    static bool browseDone = false;
    if (browseEnv && !browseDone) {
        browseDone = true;
        discPageOpen();
        browseBegin(BrowseMode::Disc, Game, browseEnv);
    }
    if (autoEnv && double(tbNow() - openedTb) / double(kTbClock) >= atof(autoEnv)) {
        logf("menu", "launcher: R2_LAUNCHER_AUTO start");
        s_launch = true;
    }
    if (s_launch && !discReady()) {  // (no game without its disc)
        s_launch = false;
        discPageOpen();
    }
    if (!s_launch) return false;
    s_launcher = s_launch = false;
    setOpen(false);
    return true;
}

// Three screens side by side (40.5:9 and wider: 48:9, 52:9 with bezel correction): the HUD goes
// to the edges of the middle one, a centered 16:9 area (Aurora patch 0041), not to the outer
// screens' far edges.
constexpr float kThreeScreens = 4.5f;

void setHudAnchoring(bool on) {
    static bool last = false;
    static float lastWidth = 0.f;
    if (on) {
        u32 w = 0, h = 0;
        AuroraGetRenderSize(&w, &h);
        const float width = h && float(w) / float(h) >= kThreeScreens ? (16.f / 9.f) / (4.f / 3.f) : 0.f;
        if (width != lastWidth) {
            drainGxWorker();  // (from a hook, mid-frame)
            AuroraSetHudAnchorWidth(lastWidth = width);
        }
    }
    if (on != last) {
        drainGxWorker();
        AuroraSetHudAnchoring(last = on);
    }
}

// Perspective aspects the game's cameras were widened to (hle_CameraSetup): Aurora shows those
// projections as they are. The latest 8; Aurora hears of each new one once.
void noteWidenedAspect(float aspect) {
    static float list[8] = {};
    static u32 count = 0, next = 0;
    for (u32 i = 0; i < count; i++)
        if (std::abs(list[i] - aspect) < 0.0005f) return;
    list[next] = aspect;
    next = (next + 1) % 8;
    count = std::min<u32>(count + 1, 8);
    drainGxWorker();  // (from hle_CameraSetup, mid-frame)
    AuroraSetWidenedAspects(list, count);
    logf("wide", "widened camera aspect %.4f", aspect);
}

void menuImGuiInit(const void*) {
    ImGuiIO& io = ImGui::GetIO();
    // the menu does its own navigation (above); ImGui's would move a second cursor
    io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
    // Windows' Bahnschrift; on Linux one shipped next to the program (the AppImage's
    // share/red-two/font.ttf, a condensed DejaVu) or the system's DejaVu / Noto
    std::vector<std::string> fonts;
    if (const char* f = getenv("R2_FONT")) fonts.push_back(f);
#if defined(_WIN32)
    fonts.push_back("C:\\Windows\\Fonts\\bahnschrift.ttf");
#elif defined(__ANDROID__)
    for (const char* f : {"/system/fonts/RobotoCondensed-Regular.ttf", "/system/fonts/Roboto-Regular.ttf",
                          "/system/fonts/NotoSans-Regular.ttf", "/system/fonts/DroidSans.ttf"})
        fonts.push_back(f);
#elif defined(__APPLE__)
    // one shipped in the app (Contents/Resources/font.ttf, the base path), else the system's
    if (const char* base = SDL_GetBasePath()) fonts.push_back(std::string(base) + "font.ttf");
    for (const char* f : {"/System/Library/Fonts/Supplemental/Arial Narrow.ttf", "/System/Library/Fonts/SFCompact.ttf",
                          "/System/Library/Fonts/SFNS.ttf"})
        fonts.push_back(f);
#else
    if (const char* base = SDL_GetBasePath()) {
        fonts.push_back(std::string(base) + "../share/red-two/font.ttf");
        fonts.push_back(std::string(base) + "font.ttf");
    }
    for (const char* f : {"/usr/share/fonts/TTF/DejaVuSansCondensed.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed.ttf",
                          "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                          "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"})
        fonts.push_back(f);
#endif
    for (const std::string& path : fonts) {
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) continue;
        fclose(f);
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        s_font = io.Fonts->AddFontFromFileTTF(path.c_str(), kFontPx, &cfg);
        s_fontBig = io.Fonts->AddFontFromFileTTF(path.c_str(), kBigPx, &cfg);
        if (s_font && s_fontBig) break;
    }
    if (!s_font) s_font = s_fontBig = io.Fonts->AddFontDefault();
    for (const char* path : {
#ifdef _WIN32
             "C:\\Windows\\Fonts\\ARIALNBI.TTF", "C:\\Windows\\Fonts\\ARIALNB.TTF",
#elif defined(__APPLE__)
             "/System/Library/Fonts/Supplemental/Arial Narrow Bold Italic.ttf",
             "/System/Library/Fonts/Supplemental/Arial Narrow Bold.ttf",
#else
             "/usr/share/fonts/TTF/DejaVuSansCondensed-BoldOblique.ttf",
             "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-BoldOblique.ttf",
#endif
         }) {
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        fclose(f);
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        if ((s_fontGame = io.Fonts->AddFontFromFileTTF(path, kGameFontPx, &cfg))) break;
    }
    if (!s_fontGame) s_fontGame = s_font;
    ext::fonts(io);  // (tools' own fonts: ext.h)
    hudui::loadModFonts();  // (the mods' fonts\ folders: hud.panel font)
    applyStyle();
}

static void rawMouseEvent(const SDL_Event& e);  // (below: the mouse in the game's menus)
// Touch screens (Android). Aurora hands fingers to no ImGui layer (only the keyboard and the
// mouse) and turns SDL's touch-mouse events off (window.cpp), and touch.cpp's buttons stand down
// while this menu is open: a phone without a controller could not use the launcher at all (issue
// #72: "I can't even open the game, enter the settings or anything"). While the menu is open the
// first finger is ImGui's mouse, as a touch screen: a tap presses what is under it (rows, tabs,
// switches, the arrows of a value); a drag mostly up or down scrolls the page instead, after
// letting the press go away from everything (nothing is clicked). Other fingers are ignored.
static void touchMenuEvent(const SDL_Event& e) {
    static SDL_FingerID finger = 0;
    static bool down = false, scrolling = false;
    static float startX = 0.f, startY = 0.f, lastY = 0.f;
    if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_MOTION && e.type != SDL_EVENT_FINGER_UP &&
        e.type != SDL_EVENT_FINGER_CANCELED)
        return;
    if (!ImGui::GetCurrentContext()) return;
    ImGuiIO& io = ImGui::GetIO();
    const SDL_TouchFingerEvent& t = e.tfinger;
    const float x = t.x * io.DisplaySize.x, y = t.y * io.DisplaySize.y;
    if (e.type == SDL_EVENT_FINGER_DOWN) {
        if (down || !s_open) return;  // (with the menu closed, fingers are touch.cpp's)
        down = true, scrolling = false, finger = t.fingerID;
        startX = x, startY = lastY = y;
        s_usingTouch = true, s_usingPad = false;
        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        io.AddMousePosEvent(x, y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        return;
    }
    if (!down || t.fingerID != finger) return;
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    if (e.type == SDL_EVENT_FINGER_MOTION) {
        const float dx = x - startX, dy = y - startY;
        if (!scrolling && std::abs(dy) > 14.f * s_ui && std::abs(dy) > std::abs(dx)) {
            scrolling = true;
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // (the press ends over nothing)
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            s_touchScroll += dy;
        } else if (scrolling) {
            s_touchScroll += y - lastY;
        } else {
            io.AddMousePosEvent(x, y);  // (dragging a bar: the volume)
        }
        lastY = y;
        return;
    }
    down = false;
    if (scrolling) return;
    if (e.type == SDL_EVENT_FINGER_UP) io.AddMousePosEvent(x, y);
    else io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // (canceled: no click)
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // (then nothing stays under a finger that is gone)
}

void menuEvent(const void* p) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(p);
    if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
        e.type == SDL_EVENT_MOUSE_WHEEL)
        rawMouseEvent(e);  // (the mouse in the game's menus)
    touchMenuEvent(e);
    // the window moved to another display, or the display's mode changed: with V-Sync the
    // retrace follows its refresh
    if ((e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) &&
        settings::get().vsync && !cinematicSkip()) {
        logf("gfx", "display now %d Hz", displayRefreshHz());
        viSetRateHz(frameRateHz());
    }
    if (rebindingNow()) return;  // rebinding takes these
    if (e.type == SDL_EVENT_KEY_DOWN && !s_open && !s_launcher) coopmenu::key(p);
    if (s_launcher) {  // no opening or closing: Esc (and Android's back) only leaves the folder browser / the disc page
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) &&
            !s_textEditing)
            menuStepBack();
        return;
    }
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_AC_BACK && s_open && menuStepBack()) {
        // (Android's back button / gesture: a step back out of the folder browser first)
    } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
        if (e.key.key == SDLK_F1 || e.key.key == SDLK_AC_BACK) {  // (AC_BACK: Android's back button / gesture)
            logf("menu", "F1: %s", s_open ? "close" : "open");
            s_usingPad = false;
            if (!s_open) s_padDevice = false;  // Controls shows the keyboard's
            setOpen(!s_open);
        } else if (e.key.key == SDLK_ESCAPE && s_open && !s_textEditing) {
            if (!menuStepBack()) {  // (the folder browser / the disc page: back a step)
                logf("menu", "Esc: close");
                setOpen(false);
            }
        }
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (gcMenuChord(e.gbutton, true) && (!automatedRun() || getenv("R2_HOTKEY_TEST"))) {
            logf("menu", "GameCube controller Start + Z: %s", s_open ? "close" : "open");
            s_usingPad = true;
            if (!s_open) s_padDevice = aurora::pad::port_controller(0) != 0;  // Controls shows the controller's
            setOpen(!s_open);
        }
        // Back toggles the menu when it is let go with nothing else pressed meanwhile: Back + RB
        // and the other hotkeys hold it too
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
            s_backDown = true;
            s_backChord = false;
        } else if (s_backDown) {
            s_backChord = true;
        }
    } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && s_backDown && e.gaxis.value > 16000 &&
               (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        s_backChord = true;
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP && e.gbutton.button != SDL_GAMEPAD_BUTTON_BACK) {
        gcMenuChord(e.gbutton, false);
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP && e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
        const bool toggle = s_backDown && !s_backChord && (!automatedRun() || getenv("R2_HOTKEY_TEST"));
        s_backDown = false;
        if (toggle) {
            logf("menu", "controller Back: %s", s_open ? "close" : "open");
            s_usingPad = true;
            if (!s_open) s_padDevice = aurora::pad::port_controller(0) != 0;  // Controls shows the controller's
            setOpen(!s_open);
        }
    }
}

// --- a Lua mod's window (ui.window, lua_play.cpp) -------------------------------------------------------
// Drawn over the game in the pre-flight check's look: a see-through black panel with two cut corners
// and a glowing orange edge, the choices as orange buttons in a grid (style "hologram": the same in blue,
// with scanlines, a sweeping band, flicker and a fold-out when it opens). A list taller than the screen scrolls.
// Items with info or an image get a second window on the right: the highlighted item's name, picture and text. Driven by the controller (d-pad /
// stick, A, B), the keyboard (arrows, Enter / Space, Esc / Backspace) and the mouse (hover, left click,
// right click cancels). The choices go back to Lua at the game's next frame.
struct ModButton {
    ImVec2 a, b;
};
static bool gameToWindow(float gx, float gy, ImVec2& out);  // (below, by windowToGame)
static float frameHeight();

// --- dragging mod GUIs by the title (2026-12-03; F1 Gameplay "Drag mod GUIs by the title", off by default) ------
// A window is grabbed by its title strip, a toolbar by its frame (anywhere not on a button). While held, the GUI's
// top-left corner follows the pointer (kept on screen); let go, the spot is saved (modui::setPosition,
// gui_positions.ini) and the GUI opens there from then on, its anchor ignored. A double click on the grab area puts it
// back at its anchor. The input layer (lua_play.cpp) keeps the mouse from the free camera and the game during a drag.
static std::string s_dragKey;  // the GUI being dragged ("<mod>/<id>"), empty none
static ImVec2 s_dragGrab;      // where in it the pointer holds it (px from its top-left)
static ImVec2 s_dragFrom;      // where the press was: a click that doesn't move 4 px leaves the GUI where it is
static bool s_dragMoved = false;
static bool leftHeld() {
    // (both: ImGui's state, and SDL's in case ImGui missed the button going up while the pointer was over the game)
    return ImGui::IsMouseDown(ImGuiMouseButton_Left) && (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
}
// once a frame, before the GUIs: a drag ends when the button is up (also when its GUI closed or hid meanwhile)
static void guiDragFrame() {
    if (s_dragKey.empty() || leftHeld()) return;
    s_dragKey.clear();
    modui::setDragging(false);
}
// where a GUI (w x h px) goes: the spot it is being dragged to, or the one it was left at (true), else `a` stays its
// anchor's (false)
static bool guiPlace(const std::string& key, int drag, ImVec2& a, float w, float h) {
    if (key.empty() || !modui::dragAllowed(drag)) return false;
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    if (disp.x <= 0.f || disp.y <= 0.f) return false;
    auto onScreen = [&](ImVec2 p) {
        return ImVec2(std::clamp(p.x, 0.f, std::max(0.f, disp.x - w)), std::clamp(p.y, 0.f, std::max(0.f, disp.y - h)));
    };
    if (s_dragKey == key) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const bool held = leftHeld();
        if (!held) s_dragKey.clear(), modui::setDragging(false);
        if (std::abs(m.x - s_dragFrom.x) + std::abs(m.y - s_dragFrom.y) >= 4.f) s_dragMoved = true;
        if (s_dragMoved) {
            a = onScreen(ImVec2(m.x - s_dragGrab.x, m.y - s_dragGrab.y));
            modui::setPosition(key, a.x / disp.x, a.y / disp.y, !held);  // (written to the file when let go)
            return true;
        }
    }
    float fx = 0.f, fy = 0.f;
    if (!modui::position(key, fx, fy)) return false;
    a = onScreen(ImVec2(fx * disp.x, fy * disp.y));
    return true;
}
// the pointer is over the GUI's grab area (title strip / toolbar frame): a press starts a drag, a double click puts it
// back at its anchor
static void guiGrab(const std::string& key, int drag, bool overGrab, ImVec2 a) {
    if (!overGrab || key.empty() || !s_dragKey.empty() || !modui::dragAllowed(drag)) return;
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        modui::forgetPosition(key);
        return;
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return;
    const ImVec2 m = ImGui::GetIO().MousePos;
    s_dragKey = key, s_dragGrab = ImVec2(m.x - a.x, m.y - a.y), s_dragFrom = m, s_dragMoved = false;
    modui::setDragging(true);
}
// a draggable GUI's grip: two rows of dots (brighter while the pointer is on the grab area or it is held)
static void drawGrip(ImDrawList* dl, ImVec2 c, float u, bool hot, ImU32 col) {
    const float s = 4.f * u, r = 1.3f * u;
    for (int i = -1; i <= 1; i++)
        for (int j = 0; j < 2; j++) dl->AddCircleFilled(ImVec2(c.x + float(i) * s, c.y + (float(j) - 0.5f) * s), r, alpha(col, hot ? 255 : 120));
}

// --- mods' toolbars (ui.toolbar, lua_play.cpp) ---------------------------------------------------------------------
// A strip of orange buttons in the pre-flight window's look at an edge of the screen (the level editor's top bar).
// Mouse only: hover lights a button, a left click runs it (Lua, at the game's next frame). A button's hint fades in
// under it (over it, for a bar at the bottom) once the pointer has rested there for the bar's hint_delay.
// density = "compact" GUIs (the level editor's): the screen's scale times the F1 "Editor GUI size" (75 - 150 %), never so
// small that the text can't be read (0.8: the smallest compact text, 12, is ~10 px)
static float compactUi(float ui) { return std::max(ui * float(settings::get().editorUiPct) / 100.f, 0.8f); }

float s_toolbarBottom = 0.f;  // the lowest edge of the toolbars at the top (px, 0 none): an "top" window sits under it
// ui.pick (lua_play.cpp): the SOUND BROWSER (scenegraph::browse, 2026-12-18; the black list picker before, 2026-12-11:
// "I do like the black audio gui selection box"): tabs, FIND, filters, a click picks the row (and plays it), a double
// click or USE takes it, CANCEL / the X / Esc closes it
void drawModPicker() {
    static int lastSerial = -1, doneSerial = -1;
    modui::PickView v;
    if (!modui::pickView(v)) {
        lastSerial = -1;
        return;
    }
    if (v.serial == doneSerial) return;  // (picked or cancelled: Lua closes it next game frame)
    const bool fresh = v.serial != lastSerial;
    lastSerial = v.serial;
    const ImGuiIO& io = ImGui::GetIO();
    if (fresh) ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.45f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    bool open = true;
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin((v.title + "###mod picker").c_str(), &open, kFlags)) {
        if (!v.status.empty()) ImGui::TextDisabled("%s", v.status.c_str());
        std::vector<scenegraph::BrowseTab> tabs;
        for (const modui::PickTab& t : v.tabs) tabs.push_back({t.name, t.kind, t.rows.get(), t.numbers, t.current});
        const scenegraph::BrowseOut o = scenegraph::browse("ui.pick " + v.title, tabs, fresh, v.hear, v.tab);
        if (o.op == scenegraph::BrowseOut::Op::Hear) modui::pickAction(v.serial, 0, o.tab, o.row);
        if (o.op == scenegraph::BrowseOut::Op::Stop) modui::pickAction(v.serial, 3, o.tab, o.row);
        if (o.op == scenegraph::BrowseOut::Op::Use) {
            modui::pickAction(v.serial, 1, o.tab, o.row);
            doneSerial = v.serial;
        }
        if (ImGui::Button((lang::text("UI_CANCEL") + "##cancel").c_str()) ||
            (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape)))
            open = false;
    }
    ImGui::End();
    if (!open && doneSerial != v.serial) {
        modui::pickAction(v.serial, 2, 0, -1);
        doneSerial = v.serial;
    }
}
// a checkbox (check = true / false on a window row or a toolbar button, 2026-12-19): a square at p0 .. p0 + sz, a dark
// inside, its edge, and a tick when on
static void drawCheckBox(ImDrawList* dl, ImVec2 p0, float sz, bool on, ImU32 edge, ImU32 tick, float ui) {
    const ImVec2 p1(p0.x + sz, p0.y + sz);
    dl->AddRectFilled(p0, p1, IM_COL32(10, 12, 16, 235), 2.f * ui);
    dl->AddRect(p0, p1, edge, 2.f * ui, 0, 1.5f * ui);
    if (!on) return;
    const ImVec2 pts[3] = {ImVec2(p0.x + sz * 0.22f, p0.y + sz * 0.52f), ImVec2(p0.x + sz * 0.42f, p0.y + sz * 0.74f),
                           ImVec2(p0.x + sz * 0.80f, p0.y + sz * 0.26f)};
    dl->AddPolyline(pts, 3, tick, 0, std::max(2.f, sz * 0.16f));
}

void drawModToolbars(ImDrawList* dl, float ui, float t) {
    static std::string hoverKey;  // "<toolbar>#<button>" under the pointer
    static float hoverSince = 0.f;
    static std::string hoverFired;  // the button whose on_hover was called (once a rest; 2026-12-19)
    std::string hoverId;            // the hovered button's on_hover, when it has one: toolbar, serial, index, where it is
    int hoverSerial = 0, hoverIdx = -1;
    float hoverRect[4] = {0, 0, 0, 0};
    s_toolbarBottom = 0.f;
    const std::vector<modui::ToolbarView> bars = modui::toolbars();
    if (bars.empty()) {
        hoverKey.clear();
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    if (disp.x <= 0.f || disp.y <= 0.f) return;
    // (free cam, a drag: the pointer is the camera's; a GUI being dragged: no button lights)
    const bool cameraBusy = (cam::active() && cam::pointerBusy()) || hangarbay::pointerBusy() || modui::dragging();
    std::vector<std::array<float, 4>> rects;
    std::string hovered, hint;
    ImVec2 hintA, hintB;
    bool hintAbove = false, hintRight = false;  // (hintRight: beside the button, a vertical bar's)
    float hintDelay = 0.6f, hintUi = ui;
    bool hintCompact = false;
    for (const modui::ToolbarView& v : bars) {
        // (density = "compact": the level editor's bars, about two thirds the height, times the F1 "Editor GUI size")
        const bool cpt = v.compact;
        const float u = cpt ? compactUi(ui * std::clamp(v.size, 0.5f, 3.f)) : ui * std::clamp(v.size, 0.5f, 3.f);
        const float bh = (cpt ? 24.f : 34.f) * u, padX = (cpt ? 9.f : 14.f) * u, gap = (cpt ? 3.f : 6.f) * u,
                    groupGap = (cpt ? 12.f : 22.f) * u, pad = (cpt ? 4.f : 8.f) * u, cut = (cpt ? 8.f : 14.f) * u;
        const float textPx = (cpt ? 14.f : 19.f) * u;
        const size_t n = v.buttons.size();
        std::vector<float> bw(n);
        float total = 0.f, widest = 0.f;
        for (size_t i = 0; i < n; i++) {
            const float textW = textWidth(s_fontGame, textPx, v.buttons[i].text.c_str(), 1.f * u);
            bw[i] = v.buttons[i].label ? textW + padX : std::max((cpt ? 40.f : 70.f) * u, textW + 2.f * padX);
            if (v.buttons[i].check) bw[i] += bh * 0.75f;  // (the checkbox before the text)
            widest = std::max(widest, bw[i]);
            total += (v.vertical ? bh : bw[i]) + (i == 0 ? 0.f : v.buttons[i].gapBefore ? groupGap : gap);
        }
        // (vertical, 2026-12-09: the level editor's right-click menu: one column, every button as wide as the widest)
        if (v.vertical) std::fill(bw.begin(), bw.end(), widest);
        const float w = v.vertical ? widest + 2.f * pad + cut : total + 2.f * pad + cut, h = v.vertical ? total + 2.f * pad : bh + 2.f * pad;
        const float mx = std::max(16.f * ui, disp.x * 0.035f), my = std::max(10.f * ui, disp.y * 0.02f);
        const bool placed = v.atX >= 0.f && v.atY >= 0.f;  // (at = {x, y}: its corner there, kept on screen)
        const bool top = placed ? false : v.anchor.rfind("top", 0) == 0;
        float ax = (disp.x - w) * 0.5f;
        if (v.anchor == "top_left" || v.anchor == "bottom_left") ax = mx;
        if (v.anchor == "top_right" || v.anchor == "bottom_right") ax = disp.x - mx - w;
        ImVec2 a(ax, v.anchor.rfind("top", 0) == 0 ? my : disp.y - my - h);
        // (a second "top" bar sits under the ones before it: the level editor's play bar, 2026-12-05)
        if (!placed && v.anchor == "top" && s_toolbarBottom > 0.f) a.y = s_toolbarBottom + 6.f * u;
        if (placed)
            a = ImVec2(std::clamp(v.atX * disp.x, 0.f, std::max(0.f, disp.x - w)), std::clamp(v.atY * disp.y, 0.f, std::max(0.f, disp.y - h)));
        // (dragged by its frame: F1 "Drag mod GUIs by the title"; a placed one stays where it was put)
        const bool moved = placed ? false : guiPlace(v.key, v.drag, a, w, h);
        const ImVec2 b(a.x + w, a.y + h);
        rects.push_back({a.x / disp.x, a.y / disp.y, b.x / disp.x, b.y / disp.y});
        if (top && !moved) s_toolbarBottom = std::max(s_toolbarBottom, b.y);
        const bool dragOk = !placed && modui::dragAllowed(v.drag);
        bool onButton = false;
        // the strip: the pre-flight panel's see-through black, two cut corners, the glowing orange edge
        const ImVec2 pts[6] = {ImVec2(a.x + cut, a.y), ImVec2(b.x, a.y), ImVec2(b.x, b.y - cut),
                               ImVec2(b.x - cut, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + cut)};
        const float edge = 1.4f * u;
        dl->AddConvexPolyFilled(pts, 6, IM_COL32(0, 0, 0, 165));
        dl->AddPolyline(pts, 6, alpha(kAmber, 35), ImDrawFlags_Closed, edge * 5.f);
        dl->AddPolyline(pts, 6, alpha(kAmber, 70), ImDrawFlags_Closed, edge * 2.5f);
        dl->AddPolyline(pts, 6, kAmber, ImDrawFlags_Closed, edge);
        float x = a.x + pad + cut * 0.5f, y = a.y + pad;
        for (size_t i = 0; i < n; i++) {
            const modui::ToolButton& tb = v.buttons[i];
            if (i > 0) {
                if (tb.gapBefore && v.vertical) {  // a group's divider (across, in a column)
                    const float dy = y + groupGap * 0.5f;
                    dl->AddLine(ImVec2(a.x + pad + 4.f * u, dy), ImVec2(b.x - pad - 4.f * u, dy), alpha(kAmber, 120), 1.f * u);
                } else if (tb.gapBefore) {  // a group's divider
                    const float dx = x + groupGap * 0.5f;
                    dl->AddLine(ImVec2(dx, a.y + pad + 4.f * u), ImVec2(dx, b.y - pad - 4.f * u), alpha(kAmber, 120), 1.f * u);
                }
                (v.vertical ? y : x) += tb.gapBefore ? groupGap : gap;
            }
            const ImVec2 p0(x, y), p1(x + bw[i], y + bh);
            (v.vertical ? y : x) += v.vertical ? bh : bw[i];
            const bool hot = !cameraBusy && ImGui::IsMouseHoveringRect(p0, p1, false);
            onButton |= ImGui::IsMouseHoveringRect(p0, p1, false);
            if (tb.label) {  // (label = true, 2026-12-11: a readout, plain text so it doesn't look clickable; hint only)
                const float tw = textWidth(s_fontGame, textPx, tb.text.c_str(), 1.f * u);
                drawText(dl, s_fontGame, textPx, ImVec2((p0.x + p1.x - tw) * 0.5f, (p0.y + p1.y) * 0.5f - textPx * 0.55f),
                         tb.disabled ? IM_COL32(150, 145, 140, 255) : kAmber, tb.text.c_str(), 1.f * u);
                if (hot) {
                    hovered = v.id + "#" + std::to_string(i);
                    hint = tb.hint, hintA = p0, hintB = p1, hintAbove = !top && !v.vertical, hintDelay = v.hintDelay, hintUi = u;
                    hintCompact = cpt;
                    hintRight = v.vertical;
                }
                continue;
            }
            ImU32 fill = IM_COL32(214, 110, 10, 232), border = IM_COL32(255, 181, 90, 255), text = IM_COL32(255, 255, 255, 255);
            if (tb.active && !tb.check) fill = kGold, border = IM_COL32(255, 243, 194, 255), text = IM_COL32(27, 18, 0, 255);
            if (v.elite) {  // (style = "elite": black buttons, orange text and edge; lit: a gold edge and text)
                fill = IM_COL32(0, 0, 0, 235), border = kAmber, text = kAmber;
                if (tb.active) border = kGold, text = kGold;
            }
            if (tb.check) fill = IM_COL32(20, 14, 6, 225), border = alpha(kAmber, 170);  // (a checkbox: a plain dark button)
            if (tb.disabled) fill = IM_COL32(48, 44, 40, 190), border = IM_COL32(120, 110, 100, 200), text = IM_COL32(150, 145, 140, 255);
            if (hot && !tb.disabled) {
                if (tb.check) fill = IM_COL32(60, 36, 8, 240), border = kGold;
                else if (!tb.active) fill = v.elite ? IM_COL32(45, 30, 12, 245) : IM_COL32(240, 140, 30, 245);
                const float glow = 0.6f + 0.4f * std::sin(t * 5.f);
                dl->AddRect(ImVec2(p0.x - 3.f * u, p0.y - 3.f * u), ImVec2(p1.x + 3.f * u, p1.y + 3.f * u), alpha(kGold, int(110 * glow)), 0.f, 0, 2.f * u);
            }
            dl->AddRectFilled(p0, p1, fill);
            dl->AddRect(p0, p1, border, 0.f, 0, (hot ? 2.f : 1.f) * u);
            const float tw = textWidth(s_fontGame, textPx, tb.text.c_str(), 1.f * u);
            if (tb.check) {  // the box on the left, the text after it
                const float sz = bh * 0.56f;
                drawCheckBox(dl, ImVec2(p0.x + padX * 0.7f, (p0.y + p1.y - sz) * 0.5f), sz, tb.check == 2,
                             tb.disabled ? IM_COL32(120, 110, 100, 200) : hot ? kGold : alpha(kAmber, 220), kGold, u);
                drawText(dl, s_fontGame, textPx, ImVec2(p0.x + padX * 0.7f + sz + padX * 0.6f, (p0.y + p1.y) * 0.5f - textPx * 0.55f),
                         tb.disabled ? text : IM_COL32(255, 236, 200, 255), tb.text.c_str(), 1.f * u);
            } else
                drawText(dl, s_fontGame, textPx, ImVec2((p0.x + p1.x - tw) * 0.5f, (p0.y + p1.y) * 0.5f - textPx * 0.55f), text, tb.text.c_str(), 1.f * u);
            if (hot) {
                hovered = v.id + "#" + std::to_string(i);
                hint = tb.hint, hintA = p0, hintB = p1, hintAbove = !top && !v.vertical, hintDelay = v.hintDelay, hintUi = u;
                hintCompact = cpt;
                hintRight = v.vertical;
                if (!tb.disabled && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) modui::toolbarClick(v.id, v.serial, int(i));
                if (tb.hover && !tb.disabled) {
                    const ImVec2 ds = ImGui::GetIO().DisplaySize;
                    hoverId = v.id, hoverSerial = v.serial, hoverIdx = int(i);
                    if (ds.x > 0 && ds.y > 0)
                        hoverRect[0] = p0.x / ds.x, hoverRect[1] = p0.y / ds.y, hoverRect[2] = p1.x / ds.x, hoverRect[3] = p1.y / ds.y;
                }
            }
        }
        if (dragOk) {  // the frame (not a button) is the toolbar's grab area; its grip sits in the cut corner
            const bool held = s_dragKey == v.key;
            const bool overGrab = !onButton && !((cam::active() && cam::pointerBusy()) || hangarbay::pointerBusy()) && ImGui::IsMouseHoveringRect(a, b, false);
            drawGrip(dl, ImVec2(a.x + cut * 0.55f, a.y + pad * 0.5f + cut * 0.25f), u * 0.8f, overGrab || held, kGold);
            if (overGrab || held) dl->AddPolyline(pts, 6, alpha(kGold, 200), ImDrawFlags_Closed, edge * 1.5f);
            guiGrab(v.key, v.drag, overGrab, a);
        }
    }
    // (tools' windows: the mouse over them is theirs, not the free camera's)
    ext::overlayRects(rects);
    modui::setToolbarRects(std::move(rects));
    // the hint of the button under the pointer, after it has rested there a moment
    if (hovered != hoverKey) hoverKey = hovered, hoverSince = t, hoverFired.clear();
    // on_hover: after a short rest (0.25 s), once, with no mouse button down
    if (hoverIdx >= 0 && hoverFired != hoverKey && t - hoverSince >= 0.25f && !ImGui::IsAnyMouseDown()) {
        modui::toolbarClick(hoverId, hoverSerial, hoverIdx, true, hoverRect);
        hoverFired = hoverKey;
    }
    if (hovered.empty() || hint.empty()) return;
    const float k = std::clamp((t - hoverSince - hintDelay) / 0.15f, 0.f, 1.f);
    if (k <= 0.f) return;
    const float u = hintUi, px = (hintCompact ? 13.f : 16.f) * u, hp = (hintCompact ? 5.f : 7.f) * u;
    const float tw = textWidth(s_font, px, hint.c_str(), 0.5f * u);
    const float w = tw + 2.f * hp, h = px * 1.25f + 2.f * hp;
    float hx = std::clamp(hintA.x, 8.f * u, std::max(8.f * u, disp.x - 8.f * u - w));
    float hy = hintAbove ? hintA.y - 12.f * u - h : hintB.y + 16.f * u;
    if (hintRight) {  // (beside it: under it would cover the next button; the left side when the right has no room)
        hx = hintB.x + 18.f * u;
        if (hx + w > disp.x - 8.f * u) hx = std::max(8.f * u, hintA.x - 18.f * u - w);
        hy = std::clamp((hintA.y + hintB.y - h) * 0.5f, 8.f * u, std::max(8.f * u, disp.y - 8.f * u - h));
    }
    dl->AddRectFilled(ImVec2(hx, hy), ImVec2(hx + w, hy + h), IM_COL32(0, 0, 0, int(205 * k)));
    dl->AddRect(ImVec2(hx, hy), ImVec2(hx + w, hy + h), alpha(kAmber, int(200 * k)), 0.f, 0, 1.f * u);
    drawText(dl, s_font, px, ImVec2(hx + hp, hy + hp), alpha(kText, int(255 * k)), hint.c_str(), 0.5f * u);
}
// a window's button hint along the bottom, for the controller (pad) or the mouse and keyboard. hint = { select = "START",
// back = "BACK" } names what A / B do: then the short "A  START      B  BACK" / "CLICK  START      RIGHT CLICK  BACK"
// (Enter and Esc still work), so a player window needs no hard-coded "A START B BACK" status (menu sweep 2026-12-11)
static std::string windowHint(const modui::WindowView& v, bool pad) {
    const bool named = !v.hintSelect.empty() || !v.hintBack.empty();
    const std::string sel = v.hintSelect.empty() ? lang::text("HINT_SELECT") : v.hintSelect;
    const std::string back = !v.hintBack.empty() ? v.hintBack : v.mouseOnly ? lang::text("HINT_CLOSE") : lang::text("HINT_CANCEL");
    const bool noBack = named && v.hintBack.empty();  // (a named hint without back: B does nothing there)
    const std::string click = lang::text("HINT_CLICK"), rclick = lang::text("HINT_RIGHT_CLICK");
    if (v.mouseOnly) return click + "  " + sel + (noBack ? "" : "      " + rclick + "  " + back);
    if (pad) return std::string(padName("A", "CROSS", "B")) + "  " + sel + (noBack ? "" : "      " + std::string(padName("B", "CIRCLE", "A")) + "  " + back);
    if (named) return click + "  " + sel + (noBack ? "" : "      " + rclick + "  " + back);
    return lang::text("HINT_ENTER") + " / " + click + "  " + sel + "      " + lang::text("HINT_ESC") + " / " + rclick + "  " + back;
}

void drawModWindow(ImDrawList* dl, float ui, float t) {
    static int lastSerial = -1;
    static std::string lastId;
    static int scrollRow = 0;     // the first row shown (a list taller than the screen scrolls)
    static float openedAt = 0.f;  // (the hologram look's switch-on animation)
    static float infoK = 0.f;     // the info panel's slide-in, 0 .. 1
    static float typedAt = 0.f;   // when its text started typing out
    static int infoSel = -1;      // the item it shows
    static std::string infoShown; // its text (the same text on another item, a list turned detail: no new typing out)
    // detail = true (2026-12-20): the info panel moves from beside the list to the middle and grows, 0 .. 1; where it
    // was last beside the list (its rect: where the move starts)
    static float detK = 0.f;
    static ImVec2 fromPa(-1.f, -1.f), fromPb(-1.f, -1.f);
    static int editIdx = -1;      // the text field taking typing (ui.window field), -1 none
    static std::string editText;  // its text while typing
    // the colour picker (a field with colour = true, 2026-12-19): the field it is for (-1 none), in which window, the colour
    // being picked (0 .. 1), where it opened, the last colours kept (newest first, this session)
    static int pickIdx = -1;
    static std::string pickId;
    static float pickCol[3] = {1.f, 1.f, 1.f};
    static ImVec2 pickAt;
    static std::vector<ImU32> pickRecent;
    static int slideIdx = -1;     // the slider row being dragged (ui.window slider), -1 none
    static float slideX0 = 0.f, slideX1 = 0.f;  // its track (px), from the last frame it showed
    static float slideVal = 0.f, slideMx = 0.f;  // the drag's value (not snapped yet) and the pointer's x last frame
    static int listScroll = 0;    // the list box's first row shown (ui.window list)
    // where each window (id + title) was scrolled to: back there when it shows again (2026-12-08: placing a unit
    // hides the GUI for the drag, and the long unit list came back at its top)
    static std::map<std::string, std::pair<int, int>> keptScroll;
    static std::string lastKey;
    static bool keptJustSet = false;  // (this frame: the highlight doesn't pull the restored scroll back to it)
    static int dropIdx = -1;      // the drop row pressed (ui.window item drop = true), -1 none
    static ImVec2 dropFrom;       // where the press was
    static bool dropMoved = false;  // it left that spot (a drag, not a click): the mouse is the GUI's till let go
    auto dropEnd = [&] {
        if (dropMoved) modui::setDragging(false);
        dropIdx = -1, dropMoved = false;
        modui::setCarry(-1, false);
    };
    modui::WindowView v;
    if (!modui::view(v)) {
        lastId.clear();
        lastSerial = -1;
        editIdx = -1;
        modui::setTyping(false);
        if (slideIdx >= 0) slideIdx = -1, modui::setDragging(false);
        if (dropIdx >= 0) dropEnd();
        return;
    }
    if (v.id != lastId) {
        lastId = v.id;
        editIdx = -1;
        if (slideIdx >= 0) slideIdx = -1, modui::setDragging(false);
        if (dropIdx >= 0) dropEnd();
        s_navFresh = true;  // (the buttons that opened it are not presses)
        scrollRow = 0;
        listScroll = 0;
        lastKey.clear();
        openedAt = t;
        infoK = 0.f, infoSel = -1;
        infoShown.clear();
        detK = v.detail ? 1.f : 0.f;
        fromPa = fromPb = ImVec2(-1.f, -1.f);
    }
    lastSerial = v.serial;
    keptJustSet = false;
    if (const std::string key = v.id + "\n" + v.title; key != lastKey) {  // (another window or panel: its own scroll)
        lastKey = key;
        const auto it = keptScroll.find(key);
        scrollRow = it != keptScroll.end() ? it->second.first : 0;
        listScroll = it != keptScroll.end() ? it->second.second : 0;
        keptJustSet = true;
    }
    const int n = int(v.items.size());
    // ui.window list: the items from listFrom on are a list in a box of its own right under the window (the editor
    // design 2026-12-05: FLOCK / PATHS, "a separate window below ... scrolling window of added flock groups")
    const bool hasList = v.listFrom >= 0;
    const int nMain = hasList ? std::min(v.listFrom, n) : n, nList = n - nMain;
    // tab = true (2026-12-18): the window's first items are tabs in the title strip, the grid is the rest
    int nTabs = 0;
    while (nTabs < nMain - 1 && v.items[size_t(nTabs)].tab) nTabs++;
    const int nGrid = nMain - nTabs;
    const int cols = std::clamp(v.columns, 1, std::max(1, nGrid));
    const int rows = (nGrid + cols - 1) / cols;
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    const float uiTop = ui;  // (the title over the room keeps the screen's scale)
    ui *= std::clamp(v.size, 0.5f, 3.f);  // ui.window size: buttons and texts bigger or smaller
    // density = "compact" (the level editor, 2026-12-11: "nothing scales right", panels ran off the screen): short
    // rows, small text, buttons as wide as their text, times the F1 "Editor GUI size"
    const bool cpt = v.compact;
    if (cpt) ui = compactUi(ui);
    bool hasInfo = false, hasImage = false;
    bool hasField = false, hasSlider = false, hasTable = false, hasIcon = false;
    for (const modui::Item& it : v.items)
        hasIcon |= !it.icon.empty(),
        hasInfo |= !it.info.empty() || !it.image.empty(), hasImage |= !it.image.empty(), hasField |= it.field,
            hasSlider |= it.slider || it.heading, hasTable |= !it.cells.empty();
    // the big info panel beside the list: windows driven by pad / keys. A mouse-only window (the level editor's)
    // shows an item's info as a small tip at the pointer instead, with its picture small in the tip, and stays at its
    // anchor (2026-12-05, To DO item 10 tip.png; 2026-12-05: "info windows are huge for the tips", windows
    // slid to the middle / right)
    const bool tipOnly = hasInfo && v.mouseOnly;
    if (tipOnly) hasInfo = false, hasImage = false;
    const bool side = hasList && v.listSide;  // (the list box beside the window: in the info panel's place)
    if (side) hasInfo = false, hasImage = false;
    if (editIdx >= n || (editIdx >= 0 && !v.items[size_t(editIdx)].field)) editIdx = -1;
    if (pickIdx >= n || (pickIdx >= 0 && (!v.items[size_t(pickIdx)].colour || v.id != pickId))) pickIdx = -1;
    if (slideIdx >= n || (slideIdx >= 0 && !v.items[size_t(slideIdx)].slider)) slideIdx = -1, modui::setDragging(false);
    if (dropIdx >= n || (dropIdx >= 0 && !v.items[size_t(dropIdx)].drop)) dropEnd();

    // the look: "preflight" (orange, the pre-flight check), "hologram" (blue, flickering, scanlines,
    // switches on with a fold-out from its middle line) or "elite" (black with orange text, its title and
    // status centred: Rogue Elites, 2026-12-06)
    const bool holo = v.style == "hologram";
    const bool elite = v.style == "elite";
    // "dark" (2026-12-18, the OBJECTIVES & MEDALS window): a flat dark grey tool window, rounded, thin grey lines, light
    // text, orange = on / the open tab
    const bool dark = v.style == "dark";
    const ImU32 kDarkOrange = IM_COL32(255, 154, 31, 255), kDarkLine = IM_COL32(46, 54, 64, 255), kDarkDim = IM_COL32(154, 163, 173, 255);
    const float openK = holo ? std::clamp((t - openedAt) / 0.35f, 0.f, 1.f) : 1.f;
    // a hologram's light: a slow shimmer with a short dip now and then
    const float dip = holo && std::fmod(t, 4.3f) < 0.07f ? 0.55f : 1.f;
    const float holoA = holo ? (0.9f + 0.06f * std::sin(t * 23.f) * std::sin(t * 7.f)) * dip : 1.f;
    auto fa = [&](ImU32 c) { return alpha(c, int(float((c >> IM_COL32_A_SHIFT) & 0xFF) * holoA)); };
    const ImU32 kHoloEdge = IM_COL32(70, 170, 255, 255), kHoloTitle = IM_COL32(175, 228, 255, 255);
    const ImU32 edgeC = holo ? kHoloEdge : dark ? kDarkOrange : kAmber,
                titleC = holo ? kHoloTitle : elite ? kAmber : dark ? IM_COL32(232, 234, 237, 255) : kGold;
    const ImU32 statusC = holo ? kHolo : elite ? IM_COL32(255, 182, 100, 255) : dark ? kDarkDim : kHolo;

    // layout
    // (a window with text fields: wider and taller rows, 2026-12-02)
    // (slider rows and headings: a wide row, label left, the slider right; 2026-12-05)
    const float textPx = (cpt ? 15.f : 23.f) * ui;  // (a button's text)
    float bw = (hasField ? 560.f : hasSlider ? 430.f : 196.f) * ui;
    if (cpt) {  // (compact plain buttons: as wide as the widest text, at least 120)
        bw = (hasField ? 360.f : hasSlider ? 300.f : 120.f) * ui;
        if (!hasField && !hasSlider)
            for (int i = nTabs; i < std::min(nMain, n); i++)
                bw = std::max(bw, textWidth(s_fontGame, textPx, v.items[size_t(i)].text.c_str(), 1.f * ui) + 20.f * ui +
                                      (v.items[size_t(i)].icon.empty() ? 0.f : 50.f * ui));  // (an icon row: its card too)
    }
    // width = px: every row that wide; table rows (cells) are wide rows (2026-12-18)
    if (v.width > 0.f) bw = v.width * ui;
    else if (hasTable) bw = std::max(bw, (cpt ? 640.f : 860.f) * ui);
    // (icon rows, 2026-12-19: tall enough for the objective card picture)
    const float bh = (hasField ? (cpt ? 30.f : 58.f) : hasIcon ? (cpt ? 46.f : 70.f) : (cpt ? 26.f : 44.f)) * ui, gap = (cpt ? 3.f : 8.f) * ui,
                pad = (cpt ? 10.f : 24.f) * ui, cut = (cpt ? 14.f : 30.f) * ui;
    const float titlePx = (cpt ? 18.f : 32.f) * ui, hintPx = (cpt ? 12.f : 17.f) * ui, statusPx = (cpt ? 13.f : 19.f) * ui;
    const float headGap = (cpt ? 5.f : 10.f) * ui;  // (between the status and the first row)
    float gridW = float(cols) * bw + float(cols - 1) * gap;
    // the status: "\n" starts a new line; the window grows to fit the longest
    std::vector<std::string> statusLines;
    for (size_t at = 0; !v.status.empty() && at <= v.status.size();) {
        const size_t nl = v.status.find('\n', at);
        statusLines.push_back(v.status.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    if (statusLines.size() > 12) statusLines.resize(12);
    float statusW = 0;
    for (const std::string& l : statusLines) statusW = std::max(statusW, textWidth(s_font, statusPx, l.c_str(), 2.f * ui));
    const float statusX = v.corners == "mirror" ? 0.f : cut * 0.6f;
    const bool titleIn = !v.title.empty() && !v.titleTop;  // (title_top: over the room, as the game's "SELECT MISSION")
    // tabs (tab = true) at the title strip's right end: their size, and the strip is tall enough for them
    const float tabPx = (cpt ? 13.f : 18.f) * ui, tabH = (cpt ? 24.f : 36.f) * ui, tabGap = (cpt ? 5.f : 8.f) * ui;
    auto tabW = [&](int i) { return textWidth(s_fontGame, tabPx, v.items[size_t(i)].text.c_str(), 1.f * ui) + (cpt ? 22.f : 34.f) * ui; };
    float tabsW = 0.f;
    for (int i = 0; i < nTabs; i++) tabsW += tabW(i) + (i ? tabGap : 0.f);
    const bool gripOn = modui::dragAllowed(v.drag);
    float titleBlock = titleIn ? std::max(titlePx * 1.15f, cut) : cut * 0.45f;
    if (nTabs > 0) titleBlock = std::max(titleBlock, tabH + 4.f * ui);
    if (dark && (titleIn || nTabs > 0)) titleBlock += (cpt ? 6.f : 10.f) * ui;  // (room for the line under the title strip)
    // (the title fits too: a long mission name ran past the window's edge, 2026-12-06)
    float titleW = titleIn ? (v.corners == "mirror" ? 0.f : cut * 0.6f) + textWidth(s_fontGame, titlePx, v.title.c_str(), 2.f * ui) : 0.f;
    if (nTabs > 0) titleW += tabsW + 24.f * ui + (gripOn ? 26.f * ui : 0.f);
    // a long status wraps at the window's width (its buttons, title, at least 300) instead of widening the window
    // (2026-12-08: a few short unit buttons under a long CLICK / DRAG tip made a window twice as wide as needed)
    {
        const float wrapW = std::max({gridW, titleW - statusX, 300.f * ui});
        std::vector<std::string> wrapped;
        for (const std::string& l : statusLines) {
            std::string line;
            size_t at = 0;
            while (at <= l.size()) {
                const size_t sp = l.find(' ', at);
                const std::string word = l.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
                const std::string tryLine = line.empty() ? word : line + " " + word;
                if (!line.empty() && textWidth(s_font, statusPx, tryLine.c_str(), 2.f * ui) > wrapW) {
                    wrapped.push_back(line);
                    line = word;
                } else {
                    line = tryLine;
                }
                if (sp == std::string::npos) break;
                at = sp + 1;
            }
            wrapped.push_back(line);
        }
        statusLines = std::move(wrapped);
        if (statusLines.size() > 12) statusLines.resize(12);
        statusW = 0;
        for (const std::string& l : statusLines) statusW = std::max(statusW, textWidth(s_font, statusPx, l.c_str(), 2.f * ui));
    }
    const float headH = titleBlock + statusPx * 1.2f * float(statusLines.size());
    // the buttons' hint along the bottom: the window is wide enough for the longest it can show (no jump
    // when the input changes; a one-column window was narrower than its hint)
    const float hintW = v.mouseOnly ? textWidth(s_font, hintPx, windowHint(v, false).c_str(), 2.f * ui)
                                    : std::max(textWidth(s_font, hintPx, windowHint(v, true).c_str(), 2.f * ui),
                                               textWidth(s_font, hintPx, windowHint(v, false).c_str(), 2.f * ui));
    const float hintX = v.corners == "mirror" ? cut * 0.6f : 0.f;
    const float mx = std::max(16.f * ui, disp.x * 0.035f), my = std::max(16.f * ui, disp.y * 0.06f);
    // title_top: the title over the room (the game's "SELECT MISSION" place: 320, 80 of 640 x 480, its 24 px font);
    // the window then keeps below it
    const float topFh = frameHeight(), topPx = 26.f * topFh / 480.f;
    ImVec2 topAt(disp.x * 0.5f, 0.f);
    if (v.titleTop) gameToWindow(320.f, 80.f, topAt);
    float topY = v.titleTop && !v.title.empty() ? std::max(my, topAt.y + topPx * 0.75f + 14.f * uiTop) : my;
    if (v.anchor == "top" && s_toolbarBottom > 0.f) topY = std::max(topY, s_toolbarBottom + 12.f * uiTop);  // (under the toolbar)
    // a list taller than the screen shows as many rows as fit and scrolls (a bar on the right)
    const float hintH = v.hint ? 14.f * ui + hintPx * 1.3f : 0.f;
    const float chromeH = pad * 0.8f + headH + headGap + hintH + pad * 0.7f;
    // (a list box under it keeps room for up to 4 of its rows: a LOAD list scrolls, its CONFIRM / BACK
    // box under it stays on screen; 2026-12-12)
    const float listReserve = hasList && !side && nList > 0
        ? 10.f * ui +
              (v.listTitle.empty() && v.listStatus.empty()
                   ? pad * 1.4f
                   : pad * 0.8f + (v.listTitle.empty() ? cut * 0.45f : std::max(titlePx * 0.75f * 1.2f, cut * 0.8f)) +
                         (v.listStatus.empty() ? 0.f : statusPx * 1.2f) + 10.f * ui + pad * 0.7f) +
              float(std::min(nList, 4)) * (bh + gap) - gap
        : 0.f;
    int shownRows = rows;
    if (const float room = disp.y - topY - my - chromeH - listReserve; room > 0.f && float(rows) * bh + float(rows - 1) * gap > room)
        shownRows = std::clamp(int((room + gap) / (bh + gap)), 1, rows);
    const bool scrolls = shownRows < rows;
    const float barW = scrolls ? 14.f * ui : 0.f;
    // min_rows: the list's space is at least that many rows tall (as far as the screen lets it)
    int spaceRows = shownRows;
    if (v.minRows > shownRows) {
        const float room = disp.y - topY - my - chromeH - listReserve;
        spaceRows = std::max(shownRows, std::min(v.minRows, room > 0.f ? int((room + gap) / (bh + gap)) : shownRows));
    }
    const float gridH = float(shownRows) * bh + float(shownRows - 1) * gap;
    const float spaceH = float(spaceRows) * bh + float(spaceRows - 1) * gap;
    // the list box under it shares its width: its title and status fit too (2026-12-08: "PATHS / NONE YET: ADD MAKES
    // ONE" ran past the box's edge)
    const float listTextX = v.corners == "mirror" ? 0.f : cut * 0.6f;
    const float listTextW = hasList ? listTextX + std::max(v.listTitle.empty() ? 0.f : textWidth(s_fontGame, titlePx * 0.75f, v.listTitle.c_str(), 2.f * ui),
                                                           v.listStatus.empty() ? 0.f : textWidth(s_font, statusPx, v.listStatus.c_str(), 2.f * ui))
                                    : 0.f;
    const float w = std::max({gridW + barW, statusX + statusW, titleW, side ? 0.f : listTextW, v.hint ? hintX + hintW + cut * 0.5f : 0.f}) + 2.f * pad,
                h = chromeH + spaceH;
    // the buttons fill the window's width when its title, status or hint made it wider than them (2026-12-12:
    // a start screen's NEW / LOAD / EXIT sat on the left of a window its title had widened)
    if (const float room = w - 2.f * pad - barW; room > gridW + 0.5f) {
        bw = (room - float(cols - 1) * gap) / float(cols);
        gridW = room;
    }
    // the list box: its title and status, then one wide row per item; as many rows as fit under the window (the wheel
    // scrolls the rest)
    const float listGap = 10.f * ui, listTitlePx = titlePx * 0.75f;
    const float listHead = (v.listTitle.empty() ? cut * 0.45f : std::max(listTitlePx * 1.2f, cut * 0.8f)) + (v.listStatus.empty() ? 0.f : statusPx * 1.2f);
    // (no title and no status: the same room over its buttons as under them; 2026-12-12: BACK sat low in its box)
    const bool listBare = v.listTitle.empty() && v.listStatus.empty();
    const float listChrome = listBare ? pad * 1.4f : pad * 0.8f + listHead + 10.f * ui + pad * 0.7f;
    int listShown = nList;
    if (hasList && nList > 0) {
        const float room = disp.y - topY - my - (side ? 0.f : h + listGap) - listChrome;
        if (float(nList) * (bh + gap) - gap > room) listShown = std::clamp(room > 0.f ? int((room + gap) / (bh + gap)) : 1, 1, nList);
    }
    float listH = hasList ? listChrome + (listShown > 0 ? float(listShown) * bh + float(listShown - 1) * gap : 0.f) : 0.f;
    if (side) listH = std::max(listH, h);  // (beside the window: at least as tall)
    const float sideGap = 20.f * ui, listW = side ? std::max(v.listWidth * ui, listTextW) + 2.f * pad : w;
    // (the window and its list box: placed together)
    const float hAll = side ? listH : h + (hasList ? listGap + listH : 0.f), wAll = side ? w + sideGap + listW : w;
    ImVec2 a;
    if (v.anchor == "bottom_right") a = ImVec2(disp.x - mx - wAll, disp.y - my - hAll);
    else if (v.anchor == "top_left") a = ImVec2(mx, my);
    else if (v.anchor == "top_right") a = ImVec2(disp.x - mx - wAll, my);
    else if (v.anchor == "top") a = ImVec2((disp.x - wAll) * 0.5f, topY);
    else if (v.anchor == "center") a = ImVec2((disp.x - wAll) * 0.5f, std::max(topY, (disp.y - hAll) * 0.5f));
    else if (v.anchor == "left") a = ImVec2(mx, std::max(topY, (disp.y - hAll) * 0.5f));
    else if (v.anchor == "right") a = ImVec2(disp.x - mx - wAll, std::max(topY, (disp.y - hAll) * 0.5f));
    else a = ImVec2(mx, disp.y - my - hAll);  // bottom_left
    // the info panel (items with info): always up on the right, the two windows sharing the middle; it slides
    // out from behind the list as the window opens. Window standard (2026-12-03): it is only as big as what it
    // shows: wide for pictures only when the window has any, and as tall as the highlighted item's name, picture and text
    const float pw = hasImage ? std::max(w * 1.25f, 380.f * ui) : 380.f * ui, pgap = 20.f * ui;
    // dragged by its title (F1 "Drag mod GUIs by the title"): its spot instead of the anchor (with the info panel kept
    // on screen beside it)
    const bool moved = guiPlace(v.key, v.drag, a, hasInfo ? w + pgap + pw : wAll, hAll);
    // detail (2026-12-20, John): the same window turned detail keeps its info panel, which moves to the middle and
    // grows to the screen; the buttons rise into its foot (the window's own frame not drawn)
    detK = v.detail && hasInfo ? std::min(1.f, detK + std::clamp(io.DeltaTime, 0.f, 0.1f) / 0.4f)
                               : std::max(0.f, detK - std::clamp(io.DeltaTime, 0.f, 0.1f) / 0.3f);
    const float detE = detK * detK * (3.f - 2.f * detK);
    const float pwT = std::min(disp.x - 2.f * mx, 1280.f * ui);
    const ImVec2 paT((disp.x - pwT) * 0.5f, topY), pbT(paT.x + pwT, disp.y - my);
    if (v.detail && hasInfo) {
        a = ImVec2((disp.x - w) * 0.5f, pbT.y - hAll - 4.f * ui);
        a.y += (1.f - detE) * (disp.y - a.y + 20.f * ui);
        infoK = 1.f;
    } else if (hasInfo && moved) infoK = std::min(1.f, infoK + std::clamp(io.DeltaTime, 0.f, 0.1f) / 0.32f);
    else if (hasInfo) {
        if (openK >= 1.f) infoK = std::min(1.f, infoK + std::clamp(io.DeltaTime, 0.f, 0.1f) / 0.32f);
        const float e = infoK * infoK * (3.f - 2.f * infoK);
        a.x += ((disp.x - (w + pgap + pw)) * 0.5f - a.x) * e;
    }
    // leave = true: the window (and its info panel) slide off to the left over 0.25 s (2026-12-20)
    static bool leaving = false;
    static float leaveAt = 0.f;
    if (v.leave && !leaving) leaveAt = t;
    leaving = v.leave;
    const ImVec2 aStay = a;  // (the info panel stays put while the list leaves: a detail screen takes it over)
    if (leaving) {
        const float lk = std::clamp((t - leaveAt) / 0.25f, 0.f, 1.f);
        a.x -= (a.x + wAll + 60.f * ui) * lk * lk;
    }
    const ImVec2 b(a.x + w, a.y + h);
    const ImVec2 bAll(a.x + wAll, a.y + hAll);  // (the list box's bottom: the clicks there are the window's too)
    if (disp.x > 0 && disp.y > 0) modui::setWindowRect(a.x / disp.x, a.y / disp.y, bAll.x / disp.x, bAll.y / disp.y);
    // (with the free camera on, a mouse-only window's clicks count only over the window: the rest is the camera's)
    const bool editorMouse = v.mouseOnly && (cam::active() || hangarbay::active());  // (a hangar bay: hangar_bay.h)
    const bool overWindow = ImGui::IsMouseHoveringRect(a, bAll, false);
    // the title strip (above the first row of buttons) is the window's grab area when it can be dragged
    const bool dragOk = modui::dragAllowed(v.drag);
    const float grabH = pad * 0.8f + headH;
    const bool overGrab = dragOk && openK >= 1.f && !(editorMouse && (cam::pointerBusy() || hangarbay::pointerBusy())) &&
                          ImGui::IsMouseHoveringRect(a, ImVec2(b.x, a.y + grabH), false);

    // the info panel's glass and edge (the six-cut-corner panel beside the window; 2026-12-20: a detail screen draws it
    // here, under the window's buttons that sit in its foot, which it dimmed when drawn over them)
    const auto infoGlass = [&](ImVec2 pa, ImVec2 pb) {
        ImVec2 pp[6];
        pp[0] = ImVec2(pa.x, pa.y), pp[1] = ImVec2(pb.x - cut, pa.y), pp[2] = ImVec2(pb.x, pa.y + cut);
        pp[3] = ImVec2(pb.x, pb.y), pp[4] = ImVec2(pa.x + cut, pb.y), pp[5] = ImVec2(pa.x, pb.y - cut);
        const ImU32 glass = holo ? IM_COL32(2, 16, 38, 150) : IM_COL32(0, 0, 0, 165);
        dl->AddConvexPolyFilled(pp, 6, fa(glass));
        if (holo)
            for (float sy = pa.y + 2.f; sy < pb.y - 2.f; sy += 3.f * ui)
                dl->AddLine(ImVec2(pa.x + 2.f, sy), ImVec2(pb.x - 2.f, sy), fa(IM_COL32(90, 180, 255, 16)), 1.f);
        dl->AddPolyline(pp, 6, fa(alpha(edgeC, 60)), ImDrawFlags_Closed, 1.6f * ui * 2.8f);
        dl->AddPolyline(pp, 6, fa(edgeC), ImDrawFlags_Closed, 1.6f * ui);
    };
    if (v.detail && hasInfo && infoK > 0.f) {  // (the same rect the info panel works out below)
        const ImVec2 paN = fromPa.x >= 0.f ? fromPa : paT, pbN = fromPa.x >= 0.f ? fromPb : pbT;
        infoGlass(ImVec2(paN.x + (paT.x - paN.x) * detE, paN.y + (paT.y - paN.y) * detE),
                  ImVec2(pbN.x + (pbT.x - pbN.x) * detE, pbN.y + (pbT.y - pbN.y) * detE));
    }

    // hologram switch-on: the window folds out from its middle line (drawn clipped to the open part)
    const float midY = (a.y + b.y) * 0.5f, openEase = 1.f - (1.f - openK) * (1.f - openK);
    const float halfOpen = std::max(1.f, (h * 0.5f + 4.f * ui) * openEase);
    if (holo) dl->PushClipRect(ImVec2(a.x - 12.f * ui, midY - halfOpen), ImVec2(b.x + 12.f * ui, midY + halfOpen), true);

    // the panel: two cut corners (the pre-flight check's top-left and bottom-right, or mirrored)
    const bool mirror = v.corners == "mirror";
    ImVec2 pts[6];
    if (!mirror) {
        pts[0] = ImVec2(a.x + cut, a.y), pts[1] = ImVec2(b.x, a.y), pts[2] = ImVec2(b.x, b.y - cut);
        pts[3] = ImVec2(b.x - cut, b.y), pts[4] = ImVec2(a.x, b.y), pts[5] = ImVec2(a.x, a.y + cut);
    } else {
        pts[0] = ImVec2(a.x, a.y), pts[1] = ImVec2(b.x - cut, a.y), pts[2] = ImVec2(b.x, a.y + cut);
        pts[3] = ImVec2(b.x, b.y), pts[4] = ImVec2(a.x + cut, b.y), pts[5] = ImVec2(a.x, b.y - cut);
    }
    const float edge = 1.6f * ui;
    if (v.detail && hasInfo) {
        // (detail: the buttons sit in the info panel's foot, no frame of their own)
    } else if (dark) {
        // flat dark grey, rounded, a thin grey edge and a line under the title strip
        const float rr = (cpt ? 4.f : 6.f) * ui;
        dl->AddRectFilled(ImVec2(a.x + 4.f * ui, a.y + 8.f * ui), ImVec2(b.x + 4.f * ui, b.y + 10.f * ui), IM_COL32(0, 0, 0, 90), rr);
        dl->AddRectFilled(a, b, IM_COL32(14, 17, 22, 246), rr);
        dl->AddRect(a, b, kDarkLine, rr, 0, 1.f * ui);
        if (titleIn || nTabs > 0) {
            const float ly = a.y + pad * 0.8f + titleBlock - (cpt ? 4.f : 7.f) * ui;
            dl->AddLine(ImVec2(a.x + 1.f, ly), ImVec2(b.x - 1.f, ly), kDarkLine, 1.f * ui);
        }
    } else if (!holo) {
        dl->AddConvexPolyFilled(pts, 6, elite ? IM_COL32(3, 3, 3, 238) : IM_COL32(0, 0, 0, 165));
        const ImU32 gridC = elite ? IM_COL32(255, 150, 40, 9) : IM_COL32(255, 255, 255, 10);
        for (float y = a.y + cut; y < b.y - cut; y += 16.f * ui)
            dl->AddLine(ImVec2(a.x + 2.f, y), ImVec2(b.x - 2.f, y), gridC, 1.f);
        for (float x = a.x + cut; x < b.x - cut; x += 16.f * ui)
            dl->AddLine(ImVec2(x, a.y + cut), ImVec2(x, b.y - cut), gridC, 1.f);
        dl->AddPolyline(pts, 6, alpha(kAmber, 35), ImDrawFlags_Closed, edge * 5.f);
        dl->AddPolyline(pts, 6, alpha(kAmber, 70), ImDrawFlags_Closed, edge * 2.5f);
        dl->AddPolyline(pts, 6, kAmber, ImDrawFlags_Closed, edge);
    } else {
        // deep blue glass, fine scanlines, a bright band sweeping down, and a glowing, breathing edge
        dl->AddConvexPolyFilled(pts, 6, fa(IM_COL32(2, 16, 38, 150)));
        for (float y = a.y + 2.f; y < b.y - 2.f; y += 3.f * ui)
            dl->AddLine(ImVec2(a.x + 2.f, y), ImVec2(b.x - 2.f, y), fa(IM_COL32(90, 180, 255, 16)), 1.f);
        for (float x = a.x + cut; x < b.x - cut; x += 24.f * ui)
            dl->AddLine(ImVec2(x, a.y + cut), ImVec2(x, b.y - cut), fa(IM_COL32(90, 180, 255, 9)), 1.f);
        const float bandH = 46.f * ui, bandY = a.y - bandH + std::fmod(t * 0.45f, 1.4f) / 1.4f * (h + 2.f * bandH);
        const float by0 = std::max(bandY, a.y + 2.f), by1 = std::min(bandY + bandH, b.y - 2.f);
        if (by1 > by0)
            dl->AddRectFilledMultiColor(ImVec2(a.x + 2.f, by0), ImVec2(b.x - 2.f, by1), IM_COL32(90, 190, 255, 0),
                                        IM_COL32(90, 190, 255, 0), fa(IM_COL32(120, 205, 255, 34)), fa(IM_COL32(120, 205, 255, 34)));
        const float breathe = 0.75f + 0.25f * std::sin(t * 2.2f);
        dl->AddPolyline(pts, 6, fa(alpha(kHoloEdge, int(40 * breathe))), ImDrawFlags_Closed, edge * 6.f);
        dl->AddPolyline(pts, 6, fa(alpha(kHoloEdge, int(85 * breathe))), ImDrawFlags_Closed, edge * 2.8f);
        dl->AddPolyline(pts, 6, fa(kHoloEdge), ImDrawFlags_Closed, edge);
    }

    // title and status (a hologram's title jumps sideways for a moment now and then)
    float y = a.y + pad * 0.8f;
    const float glitch = holo && std::fmod(t + 1.3f, 5.1f) < 0.05f ? 4.f * ui : 0.f;
    const float titleX = a.x + pad + (mirror ? 0.f : cut * 0.6f);
    // (elite: the title and status lines centred in the window)
    auto centreX = [&](ImFont* f, float px, const std::string& l) { return a.x + (w - textWidth(f, px, l.c_str(), 2.f * ui)) * 0.5f; };
    if (titleIn)
        drawText(dl, s_fontGame, titlePx, ImVec2((elite ? centreX(s_fontGame, titlePx, v.title) : titleX) + glitch, y), fa(titleC),
                 v.title.c_str(), 2.f * ui, fa(alpha(edgeC, 45)));
    y += titleBlock;
    if (!statusLines.empty()) {
        const float pulse = v.busy ? 0.65f + 0.35f * std::sin(t * 6.f) : 1.f;
        for (const std::string& l : statusLines) {
            drawText(dl, s_font, statusPx, ImVec2(elite ? centreX(s_font, statusPx, l) : titleX, y - 2.f * ui),
                     fa(alpha(statusC, int(255 * pulse))), l.c_str(), 2.f * ui);
            y += statusPx * 1.2f;
        }
    }
    y += headGap;
    if (dragOk) {  // the grip at the title strip's right end, and a gold line under the strip while it is hot or held
        const bool hot = overGrab || s_dragKey == v.key;
        drawGrip(dl, ImVec2(b.x - pad - (mirror ? cut * 0.6f : 0.f), a.y + std::max(cut * 0.5f, pad * 0.8f + titlePx * 0.5f)), ui, hot, titleC);
        if (hot) dl->AddLine(ImVec2(a.x + cut, a.y + grabH), ImVec2(b.x - cut * 0.3f, a.y + grabH), fa(alpha(titleC, 150)), 1.f * ui);
    }

    // input: controller and keyboard (pollNav: repeats held directions), then the mouse. A mouse-only
    // window (input = "mouse") leaves the controllers and keyboard to the game: only the mouse here.
    // a text field taking typing: the keys are its letters (US layout), Enter keeps the text, Esc puts it back
    const bool typingNow = editIdx >= 0;
    modui::setTyping(typingNow || pickIdx >= 0);  // (the colour picker open: a mod refreshing its window waits too)
    pollNav(!v.mouseOnly && !typingNow && pickIdx < 0);
    bool typingDone = false;
    if (typingNow) {
        const bool shift = io.KeyShift;
        const size_t maxLen = size_t(v.items[size_t(editIdx)].maxLen);
        auto put = [&](char ch) {
            if (!io.KeyCtrl && editText.size() < maxLen) editText += ch;
        };
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))  // (Ctrl+V: the clipboard's plain letters)
            if (char* clip = SDL_GetClipboardText()) {
                for (const char* p = clip; *p && editText.size() < maxLen; p++)
                    if (*p >= ' ' && *p < 0x7F) editText += *p;
                SDL_free(clip);
            }
        // (a controller has no letters, but it can end the typing: A / START keeps the text, B puts the old one back)
        if (s_padPress[NavAccept] || s_padPress[NavStart]) typingDone = true;
        for (int k = 0; k < 26; k++)
            if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_A + k), true)) put(char((shift ? 'A' : 'a') + k));
        static const char kShiftDigits[] = ")!@#$%^&*(";
        for (int k = 0; k < 10; k++) {
            if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_0 + k), true)) put(shift ? kShiftDigits[k] : char('0' + k));
            if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_Keypad0 + k), true)) put(char('0' + k));
        }
        static const struct { ImGuiKey key; char plain, shifted; } kPunct[] = {
            {ImGuiKey_Space, ' ', ' '},      {ImGuiKey_Minus, '-', '_'},     {ImGuiKey_Period, '.', '>'},
            {ImGuiKey_Comma, ',', '<'},      {ImGuiKey_Apostrophe, '\'', '"'}, {ImGuiKey_Slash, '/', '?'},
            {ImGuiKey_Semicolon, ';', ':'},  {ImGuiKey_Equal, '=', '+'},     {ImGuiKey_LeftBracket, '[', '{'},
            {ImGuiKey_RightBracket, ']', '}'}, {ImGuiKey_KeypadDecimal, '.', '.'},
        };
        for (const auto& p : kPunct)
            if (ImGui::IsKeyPressed(p.key, true)) put(shift ? p.shifted : p.plain);
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true) && !editText.empty()) {
            editText.pop_back();
            while (!editText.empty() && (u8(editText.back()) & 0xC0) == 0x80) editText.pop_back();  // (a whole UTF-8 letter)
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) typingDone = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || s_padPress[NavBack]) editIdx = -1, modui::setTyping(false);  // (the old text stays)
    }
    int sel = std::clamp(modui::selected(), 0, n - 1);
    // a slider row with the highlight: left / right move its value a step (pad and keys; the mouse drags it)
    if (!v.mouseOnly && !typingNow && v.items[size_t(sel)].slider && !v.items[size_t(sel)].disabled && (s_nav[NavLeft] || s_nav[NavRight])) {
        const modui::Item& it = v.items[size_t(sel)];
        const float st = it.sstep > 0.f ? it.sstep : (it.smax - it.smin) / 20.f;
        modui::slide(sel, std::clamp(it.svalue + (s_nav[NavRight] ? st : -st), it.smin, it.smax));
        s_nav[NavLeft] = s_nav[NavRight] = false;
    }
    int want = sel;
    static int sideFrom = 0;  // (where the highlight left the window for the list box beside it)
    if (sel < nTabs) {  // (on a tab: left / right go along the tabs, down into the grid)
        if (s_nav[NavRight]) want = (sel + 1) % nTabs;
        if (s_nav[NavLeft]) want = (sel + nTabs - 1) % nTabs;
        if (s_nav[NavDown]) want = nTabs;
    } else if (side && sel >= nMain) {  // (in the list box beside the window: left goes back to the window)
        const int k = sel - nMain;
        if (s_nav[NavDown]) want = nMain + (k + 1) % nList;
        if (s_nav[NavUp]) want = nMain + (k + nList - 1) % nList;
        if (s_nav[NavLeft]) want = std::clamp(sideFrom, nTabs, nMain - 1);
    } else if (side && nList > 0 && s_nav[NavRight] && ((sel - nTabs) % cols == cols - 1 || sel == nMain - 1)) {
        sideFrom = sel;
        want = nMain + std::clamp(listScroll, 0, nList - 1);
    } else {  // (the grid's positions count from its first item; up from its top row goes to the tabs)
        const int g = sel - nTabs, ng = (side ? nMain : n) - nTabs, r = g / cols, c = g % cols;
        int wg = g;
        if (s_nav[NavRight]) wg = (c + 1 < cols && g + 1 < ng) ? g + 1 : r * cols;
        if (s_nav[NavLeft]) wg = c > 0 ? g - 1 : std::min(r * cols + cols - 1, ng - 1);
        if (s_nav[NavDown]) wg = g + cols < ng ? g + cols : c;
        if (s_nav[NavUp]) wg = r > 0 ? g - cols : nTabs > 0 ? -1 : std::min((rows - 1) * cols + c, ng - 1);
        want = wg < 0 ? 0 : nTabs + wg;
    }
    if (want != sel) modui::select(sel = want);
    bool chose = s_nav[NavAccept], cancelled = !typingNow && (s_nav[NavBack] || (!v.mouseOnly && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                                                                       ImGui::IsKeyPressed(ImGuiKey_Backspace, false))));
    const bool mouseMoved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
    int hovered = -1;

    // scrolling: the wheel over the window scrolls; the highlight is always kept in view
    if (scrolls) {
        static int lastSel = -1;
        if (ImGui::IsMouseHoveringRect(a, b, false) && io.MouseWheel != 0.f) scrollRow -= io.MouseWheel > 0.f ? 1 : -1;
        else if (sel != lastSel && !keptJustSet && sel >= nTabs && sel < nMain) {
            const int sr = (sel - nTabs) / cols;
            if (sr < scrollRow) scrollRow = sr;
            if (sr >= scrollRow + shownRows) scrollRow = sr - shownRows + 1;
        }
        lastSel = sel;
    }
    scrollRow = scrolls ? std::clamp(scrollRow, 0, rows - shownRows) : 0;
    keptScroll[lastKey].first = scrollRow;

    // a table row's cells (item cells, 2026-12-18): in columns sized by the window's widths (shares; 1 for a cell past
    // them), each in its own colour or the row's, a badge as a small tag; head: the column names (dim, small)
    auto drawCells = [&](const modui::Item& it, ImVec2 p0, ImVec2 p1, ImU32 text, bool head) {
        const size_t nc = it.cells.size();
        if (nc == 0) return;
        float total = 0.f;
        std::vector<float> wf(nc);
        for (size_t k = 0; k < nc; k++) total += wf[k] = k < v.widths.size() && v.widths[k] > 0.f ? v.widths[k] : 1.f;
        const float ip = (cpt ? 8.f : 12.f) * ui, cg = (cpt ? 8.f : 12.f) * ui;
        const float room = std::max(1.f, (p1.x - p0.x) - 2.f * ip - cg * float(nc - 1));
        const float cpx = head ? (cpt ? 11.f : 14.f) * ui : (cpt ? 14.f : 19.f) * ui;
        const float midY2 = (p0.y + p1.y) * 0.5f;
        float x = p0.x + ip;
        for (size_t k = 0; k < nc; k++) {
            const modui::Cell& c = it.cells[k];
            const float cw = room * wf[k] / total;
            dl->PushClipRect(ImVec2(x, p0.y), ImVec2(x + cw, p1.y), true);
            if (c.badge && !head) {
                const float bpx = cpx * 0.78f;
                const float tw = textWidth(s_font, bpx, c.text.c_str(), 1.f * ui);
                const float bw2 = std::min(cw, tw + 14.f * ui), bh2 = bpx * 1.55f;
                const float bx = c.centre ? x + (cw - bw2) * 0.5f : x;
                const ImU32 bc = c.color ? c.color : (dark ? kDarkOrange : kAmber);
                const ImVec2 q0(bx, midY2 - bh2 * 0.5f), q1(bx + bw2, midY2 + bh2 * 0.5f);
                if (c.badge == 1) dl->AddRectFilled(q0, q1, fa(bc), 2.f * ui);
                else dl->AddRect(q0, q1, fa(bc), 2.f * ui, 0, 1.f * ui);
                drawText(dl, s_font, bpx, ImVec2(bx + (bw2 - tw) * 0.5f, midY2 - bpx * 0.55f),
                         fa(c.badge == 1 ? IM_COL32(20, 20, 20, 255) : bc), c.text.c_str(), 1.f * ui);
            } else {
                const ImU32 col = head ? (c.color ? c.color : dark ? IM_COL32(139, 149, 161, 255) : alpha(titleC, 200)) : c.color ? c.color : text;
                const float tw = textWidth(s_font, cpx, c.text.c_str(), head ? 1.5f * ui : 1.f * ui);
                const float tx = c.centre ? x + std::max(0.f, (cw - tw) * 0.5f) : x;
                drawText(dl, s_font, cpx, ImVec2(tx, head ? p1.y - cpx * 1.5f : midY2 - cpx * 0.55f), fa(col), c.text.c_str(), head ? 1.5f * ui : 1.f * ui);
            }
            dl->PopClipRect();
            x += cw + cg;
        }
    };
    // the buttons (textPx: with the layout)
    // one row (button, heading, slider or field) at p0 .. p1: drawn, and hovered set when the pointer is on it
    auto drawRow = [&](int i, ImVec2 p0, ImVec2 p1) {
        const modui::Item& it = v.items[size_t(i)];
        if (ImGui::IsMouseHoveringRect(p0, p1, false)) hovered = i;
        if (it.heading) {
            // a heading: gold text over its group of rows with a thin line under it, not a button (text_color: its own;
            // dark: orange over a grey line)
            if (hovered == i) hovered = -1;
            const float hpx = (cpt ? 13.f : 19.f) * ui;
            const ImU32 hc = it.textColor ? it.textColor : dark ? kDarkOrange : titleC;
            drawText(dl, s_fontGame, hpx, ImVec2(p0.x + 2.f * ui, p1.y - hpx * 1.35f), fa(hc), it.text.c_str(), 1.f * ui);
            dl->AddLine(ImVec2(p0.x, p1.y - 4.f * ui), ImVec2(p1.x, p1.y - 4.f * ui), dark ? kDarkLine : fa(alpha(edgeC, 110)), 1.f * ui);
            return;
        }
        if (it.header) {  // a table's column names: dim small text in the columns, not a button
            if (hovered == i) hovered = -1;
            drawCells(it, p0, p1, 0, true);
            return;
        }
        // (mouse-only: the button under the pointer, or the slider being dragged)
        const bool on = v.mouseOnly ? (slideIdx >= 0 ? i == slideIdx : i == hovered) : i == sel;
        const bool off = it.disabled || (v.busy && !it.cancel);
        ImU32 fill, border, text, onFill, onBorder, onText, ring;
        const bool row = !it.cells.empty();
        if (dark) {
            // dark grey buttons with light text, an orange edge under the pointer; current = lit orange (a tab, a toggle
            // that is on); a table row: a darker strip, current = an orange edge
            fill = row ? IM_COL32(22, 27, 34, 245) : IM_COL32(28, 34, 42, 245), border = row ? kDarkLine : IM_COL32(74, 85, 98, 255);
            text = IM_COL32(232, 234, 237, 255);
            if (it.tab) border = kDarkLine, text = kDarkDim;
            if (it.cancel) fill = IM_COL32(14, 17, 22, 200), border = kDarkLine, text = kDarkDim;
            onFill = IM_COL32(38, 46, 56, 250), onBorder = kDarkOrange, onText = IM_COL32(255, 255, 255, 255), ring = kDarkOrange;
            if (it.current && row) border = kDarkOrange;
            else if (it.current) {
                fill = kDarkOrange, border = kDarkOrange, text = IM_COL32(20, 20, 20, 255);
                onFill = IM_COL32(255, 176, 80, 255), onBorder = IM_COL32(255, 214, 160, 255), onText = text;
            }
        } else if (elite) {
            // black buttons with orange text; the chosen one lit orange with black text
            fill = IM_COL32(8, 8, 8, 240), border = alpha(kAmber, 190), text = kAmber;
            if (it.cancel) fill = IM_COL32(0, 0, 0, 200), border = alpha(kAmber, 110), text = alpha(kAmber, 210);
            if (it.current) fill = IM_COL32(30, 18, 4, 230), border = alpha(kAmber, 150), text = IM_COL32(255, 207, 138, 255);
            onFill = kAmber, onBorder = IM_COL32(255, 214, 150, 255), onText = IM_COL32(10, 6, 0, 255), ring = kAmber;
        } else if (!holo) {
            fill = IM_COL32(214, 110, 10, 232), border = IM_COL32(255, 181, 90, 255), text = IM_COL32(255, 255, 255, 255);
            if (it.cancel) fill = IM_COL32(0, 0, 0, 110), border = kAmber, text = kAmber;
            if (it.current) fill = IM_COL32(60, 38, 8, 200), border = alpha(kAmber, 150), text = IM_COL32(255, 207, 138, 255);
            if (it.textColor) fill = IM_COL32(60, 38, 8, 200), border = alpha(kAmber, 150);  // (a coloured text reads on the dark fill, not on orange)
            onFill = kGold, onBorder = IM_COL32(255, 243, 194, 255), onText = IM_COL32(27, 18, 0, 255), ring = kGold;
        } else {
            fill = IM_COL32(18, 80, 150, 150), border = IM_COL32(110, 200, 255, 220), text = IM_COL32(220, 242, 255, 255);
            if (it.cancel) fill = IM_COL32(0, 10, 25, 110), border = kHoloEdge, text = kHoloTitle;
            if (it.current) fill = IM_COL32(8, 36, 70, 190), border = alpha(kHoloEdge, 150), text = IM_COL32(150, 210, 255, 255);
            onFill = IM_COL32(130, 215, 255, 230), onBorder = IM_COL32(225, 248, 255, 255), onText = IM_COL32(0, 20, 45, 255), ring = kHoloEdge;
        }
        if (it.textColor) text = it.textColor;  // (text_color: its own text colour, lit / disabled keep theirs)
        if (off) fill = IM_COL32(48, 44, 40, 190), border = IM_COL32(120, 110, 100, 200), text = IM_COL32(150, 145, 140, 255);
        if (dark && off) fill = IM_COL32(20, 24, 30, 200), border = IM_COL32(40, 46, 54, 255), text = IM_COL32(96, 104, 114, 255);
        if (holo && off) fill = IM_COL32(20, 30, 45, 170), border = IM_COL32(70, 95, 120, 200), text = IM_COL32(110, 135, 160, 255);
        if (on && !off) {
            fill = onFill, border = onBorder, text = onText;
            const float glow = 0.6f + 0.4f * std::sin(t * 5.f);
            if (!dark)
                dl->AddRect(ImVec2(p0.x - 3.f * ui, p0.y - 3.f * ui), ImVec2(p1.x + 3.f * ui, p1.y + 3.f * ui), fa(alpha(ring, int(110 * glow))), 0.f, 0, 3.f * ui);
        }
        const float rr = dark ? 3.f * ui : 0.f;
        dl->AddRectFilled(p0, p1, fa(fill), rr);
        dl->AddRect(p0, p1, fa(on && off ? ring : border), rr, 0, (on || (dark && it.current && row) ? 2.f : 1.f) * ui);
        if (row) {  // a table row: its cells in the window's columns
            drawCells(it, p0, p1, text, false);
            return;
        }
        if (it.current && !on && !dark) {  // "you have this": a dashed inner line
            for (float x = p0.x + 4.f * ui; x < p1.x - 4.f * ui; x += 10.f * ui)
                dl->AddLine(ImVec2(x, p1.y - 5.f * ui), ImVec2(std::min(x + 5.f * ui, p1.x - 4.f * ui), p1.y - 5.f * ui), fa(alpha(edgeC, 200)), 1.f * ui);
        }
        if (it.slider) {
            // a slider: its label on the left, the track (filled up to the value, a knob on it) and the value on the right
            const float labelW = (cpt ? 120.f : 170.f) * ui, valW = (cpt ? 52.f : 74.f) * ui, lpx = (cpt ? 14.f : 21.f) * ui, vpx = lpx;
            float px = lpx;
            if (const float tw = textWidth(s_fontGame, px, it.text.c_str(), 1.f * ui); tw > labelW - 16.f * ui) px *= (labelW - 16.f * ui) / tw;
            drawText(dl, s_fontGame, px, ImVec2(p0.x + 10.f * ui, (p0.y + p1.y) * 0.5f - px * 0.55f), fa(text), it.text.c_str(), 1.f * ui);
            const float x0 = p0.x + labelW, x1 = p1.x - valW, my2 = (p0.y + p1.y) * 0.5f;
            // (the dragged row's track; with none dragged, the hovered row's: a press there starts a drag along it)
            if (slideIdx >= 0 ? i == slideIdx : i == hovered) slideX0 = x0, slideX1 = x1;
            const float k = it.smax > it.smin ? std::clamp((it.svalue - it.smin) / (it.smax - it.smin), 0.f, 1.f) : 0.f;
            const float kx = x0 + (x1 - x0) * k, th = 4.f * ui;
            // (dark, 2026-12-19: a near-black track, filled orange up to the value (lighter under the pointer), a white knob)
            const ImU32 trackC = dark ? IM_COL32(10, 12, 16, 255) : IM_COL32(0, 0, 0, 190);
            const ImU32 fillC = dark ? (off ? IM_COL32(90, 70, 50, 255) : on ? IM_COL32(255, 176, 80, 255) : kDarkOrange)
                                     : on && !off ? IM_COL32(27, 18, 0, 230) : IM_COL32(255, 230, 170, 235);
            const ImU32 knobC = dark ? (off ? IM_COL32(110, 116, 124, 255) : IM_COL32(255, 255, 255, 255))
                                     : on && !off ? IM_COL32(27, 18, 0, 255) : IM_COL32(255, 255, 255, 255);
            const float tr = dark ? th : 0.f;
            dl->AddRectFilled(ImVec2(x0, my2 - th), ImVec2(x1, my2 + th), fa(trackC), tr);
            dl->AddRectFilled(ImVec2(x0, my2 - th), ImVec2(kx, my2 + th), fa(fillC), tr);
            dl->AddRect(ImVec2(x0, my2 - th), ImVec2(x1, my2 + th), fa(dark ? kDarkLine : alpha(text, 150)), tr, 0, 1.f * ui);
            const float kw = (cpt ? 3.f : 5.f) * ui, kh = (cpt ? 8.f : 13.f) * ui;
            dl->AddRectFilled(ImVec2(kx - kw, my2 - kh), ImVec2(kx + kw, my2 + kh), fa(knobC), dark ? kw * 0.6f : 0.f);
            char val[48];
            const float st = it.sstep;
            snprintf(val, sizeof val, st >= 1.f || st <= 0.f ? "%.0f%s" : st >= 0.1f ? "%.1f%s" : "%.2f%s", double(it.svalue), it.unit.c_str());
            const float vw = textWidth(s_font, vpx, val, 1.f * ui);
            drawText(dl, s_font, vpx, ImVec2(p1.x - 8.f * ui - vw, my2 - vpx * 0.55f), fa(text), val, 1.f * ui);
            return;
        }
        if (it.field) {
            // a text field: its label on the left, the text in a dark box on the right (the end shown when it is long),
            // a blinking caret while it takes typing
            const bool editing = i == editIdx;
            const float labelW = (cpt ? 120.f : 170.f) * ui, lpx = (cpt ? 14.f : 21.f) * ui, vpx = (cpt ? 15.f : 25.f) * ui;
            float px = lpx;
            if (const float tw = textWidth(s_fontGame, px, it.text.c_str(), 1.f * ui); tw > labelW - 16.f * ui) px *= (labelW - 16.f * ui) / tw;
            drawText(dl, s_fontGame, px, ImVec2(p0.x + 10.f * ui, (p0.y + p1.y) * 0.5f - px * 0.55f), fa(text), it.text.c_str(), 1.f * ui);
            const float inset = (cpt ? 4.f : 7.f) * ui;
            const ImVec2 f0(p0.x + labelW, p0.y + inset), f1(p1.x - inset, p1.y - inset);
            // (dark, 2026-12-19: a near-black box with a grey edge, orange while it takes typing)
            if (dark) {
                dl->AddRectFilled(f0, f1, fa(IM_COL32(10, 12, 16, 255)), 2.f * ui);
                dl->AddRect(f0, f1, fa(editing ? kDarkOrange : on ? IM_COL32(110, 120, 132, 255) : kDarkLine), 2.f * ui, 0, (editing ? 2.f : 1.f) * ui);
            } else {
                dl->AddRectFilled(f0, f1, fa(IM_COL32(0, 0, 0, editing ? 220 : 170)));
                dl->AddRect(f0, f1, fa(editing ? ring : alpha(border, 160)), 0.f, 0, (editing ? 2.f : 1.f) * ui);
            }
            if (it.colour) {
                // a colour field: the box filled with the colour and its #rrggbb on it; empty: the placeholder's word
                // (e.g. DEFAULT) in the dark box; orange edge while its picker is open
                unsigned rgb = 0;
                const bool has = it.value.size() == 7 && it.value[0] == '#' && std::sscanf(it.value.c_str() + 1, "%6x", &rgb) == 1;
                if (has) {
                    const ImU32 fill = IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
                    dl->AddRectFilled(ImVec2(f0.x + 1.f, f0.y + 1.f), ImVec2(f1.x - 1.f, f1.y - 1.f), fa(fill), 2.f * ui);
                    const float lum = 0.299f * float((rgb >> 16) & 255) + 0.587f * float((rgb >> 8) & 255) + 0.114f * float(rgb & 255);
                    std::string hx = it.value;
                    for (char& ch : hx) ch = char(std::toupper(u8(ch)));
                    drawText(dl, s_font, vpx * 0.85f, ImVec2(f0.x + 8.f * ui, (f0.y + f1.y) * 0.5f - vpx * 0.47f),
                             fa(lum > 140.f ? IM_COL32(20, 20, 24, 255) : IM_COL32(255, 255, 255, 235)), hx.c_str(), 1.f * ui);
                } else {
                    std::string w = it.placeholder.empty() ? lang::text("UI_PICK") : it.placeholder;
                    for (char& ch : w) ch = char(std::toupper(u8(ch)));
                    drawText(dl, s_font, vpx * 0.85f, ImVec2(f0.x + 8.f * ui, (f0.y + f1.y) * 0.5f - vpx * 0.47f), fa(alpha(kText, 140)), w.c_str(), 1.f * ui);
                }
                if (i == pickIdx) dl->AddRect(f0, f1, fa(dark ? kDarkOrange : ring), 2.f * ui, 0, 2.f * ui);
                return;
            }
            const std::string& shown = editing ? editText : it.value;
            const bool empty = shown.empty();
            const std::string drawn = empty && !editing ? it.placeholder : shown;
            const float room = f1.x - f0.x - 18.f * ui;
            size_t from = 0;  // (a long text shows its end)
            while (from < drawn.size() && textWidth(s_font, vpx, drawn.c_str() + from, 1.f * ui) > room) {
                from++;
                while (from < drawn.size() && (u8(drawn[from]) & 0xC0) == 0x80) from++;
            }
            const ImU32 vc = empty ? alpha(kText, 110) : IM_COL32(255, 255, 255, 255);
            const float ty = (f0.y + f1.y) * 0.5f - vpx * 0.55f;
            dl->PushClipRect(f0, f1, true);
            drawText(dl, s_font, vpx, ImVec2(f0.x + 8.f * ui, ty), fa(vc), drawn.c_str() + from, 1.f * ui);
            if (editing && std::fmod(t, 1.f) < 0.55f) {
                const float cx = f0.x + 8.f * ui + textWidth(s_font, vpx, shown.c_str() + std::min(from, shown.size()), 1.f * ui) + 2.f * ui;
                dl->AddRectFilled(ImVec2(cx, ty), ImVec2(cx + 2.f * ui, ty + vpx * 1.1f), fa(dark ? kDarkOrange : kGold));
            }
            dl->PopClipRect();
            return;
        }
        if (it.check) {
            // a checkbox row (check = true / false, 2026-12-19): the box on the left (ticked = on), the text after it
            const float sz = std::min((p1.y - p0.y) * 0.6f, (cpt ? 16.f : 24.f) * ui), bx = p0.x + (cpt ? 7.f : 10.f) * ui;
            const ImU32 tickC = dark ? kDarkOrange : elite ? kAmber : holo ? kHoloEdge : kGold;
            drawCheckBox(dl, ImVec2(bx, (p0.y + p1.y - sz) * 0.5f), sz, it.check == 2, fa(off ? IM_COL32(90, 96, 104, 255) : on ? tickC : alpha(text, 200)),
                         fa(off ? IM_COL32(120, 110, 100, 255) : tickC), ui);
            const float lx = bx + sz + (cpt ? 7.f : 10.f) * ui;
            float cpx = textPx;
            if (const float cw = textWidth(s_fontGame, cpx, it.text.c_str(), 1.f * ui); cw > p1.x - lx - 6.f * ui) cpx *= (p1.x - lx - 6.f * ui) / cw;
            drawText(dl, s_fontGame, cpx, ImVec2(lx, (p0.y + p1.y) * 0.5f - cpx * 0.55f), fa(text), it.text.c_str(), 1.f * ui);
            return;
        }
        if (!it.icon.empty()) {
            // an objective card row (icon, 2026-12-19): the card on the left, the text after it
            const float chh = (p1.y - p0.y) - (cpt ? 8.f : 12.f) * ui;
            const ImVec2 c0(p0.x + (cpt ? 6.f : 9.f) * ui, (p0.y + p1.y - chh) * 0.5f);
            const ImU32 ic = it.iconColor ? it.iconColor : dark ? kDarkOrange : elite ? kAmber : kGold;
            cardicon::draw(dl, c0, chh, it.icon, fa(off ? IM_COL32(110, 116, 124, 255) : ic), it.iconCaption.c_str(), on);
            const float lx = c0.x + cardicon::widthFor(chh) + (cpt ? 9.f : 13.f) * ui;
            float ipx = textPx;
            if (const float cw = textWidth(s_fontGame, ipx, it.text.c_str(), 1.f * ui); cw > p1.x - lx - 6.f * ui) ipx *= (p1.x - lx - 6.f * ui) / cw;
            drawText(dl, s_fontGame, ipx, ImVec2(lx, (p0.y + p1.y) * 0.5f - ipx * 0.55f), fa(text), it.text.c_str(), 1.f * ui);
            return;
        }
        float px = textPx;
        const float fit = (p1.x - p0.x) - 14.f * ui;
        if (const float tw = textWidth(s_fontGame, px, it.text.c_str(), 1.f * ui); tw > fit) px *= fit / tw;
        const float tw = textWidth(s_fontGame, px, it.text.c_str(), 1.f * ui);
        drawText(dl, s_fontGame, px, ImVec2((p0.x + p1.x - tw) * 0.5f, (p0.y + p1.y) * 0.5f - px * 0.55f), fa(text), it.text.c_str(), 1.f * ui);
    };
    for (int g = scrollRow * cols; g < std::min(nGrid, (scrollRow + shownRows) * cols); g++) {
        const ImVec2 p0(a.x + pad + float(g % cols) * (bw + gap), y + float(g / cols - scrollRow) * (bh + gap));
        drawRow(nTabs + g, p0, ImVec2(p0.x + bw, p0.y + bh));
    }
    // the tabs (tab = true) at the title strip's right end, left of the grip
    if (nTabs > 0) {
        float tx = b.x - pad - (gripOn ? 26.f * ui : 0.f) - (mirror ? cut * 0.6f : 0.f) - tabsW;
        const float ty = a.y + pad * 0.8f + std::max(0.f, ((titleIn ? titlePx * 1.15f : tabH) - tabH) * 0.5f) - 2.f * ui;
        for (int i = 0; i < nTabs; i++) {
            const float tw = tabW(i);
            drawRow(i, ImVec2(tx, ty), ImVec2(tx + tw, ty + tabH));
            tx += tw + tabGap;
        }
    }
    // the scroll bar: where the shown rows are in the whole list, with arrows when more is above / below
    if (scrolls) {
        const float x0 = a.x + pad + gridW + 6.f * ui, x1 = x0 + 6.f * ui, xm = (x0 + x1) * 0.5f;
        const float t0 = y + 10.f * ui, t1 = y + gridH - 10.f * ui;
        dl->AddRectFilled(ImVec2(x0, t0), ImVec2(x1, t1), fa(alpha(edgeC, 40)));
        const float k0 = float(scrollRow) / float(rows), k1 = float(scrollRow + shownRows) / float(rows);
        dl->AddRectFilled(ImVec2(x0, t0 + (t1 - t0) * k0), ImVec2(x1, t0 + (t1 - t0) * k1), fa(alpha(edgeC, 220)));
        const float s = 5.f * ui;
        if (scrollRow > 0) dl->AddTriangleFilled(ImVec2(xm, y), ImVec2(xm - s, y + s), ImVec2(xm + s, y + s), fa(edgeC));
        if (scrollRow + shownRows < rows)
            dl->AddTriangleFilled(ImVec2(xm, y + gridH), ImVec2(xm - s, y + gridH - s), ImVec2(xm + s, y + gridH - s), fa(edgeC));
    }
    // the list box under or beside the window (ui.window list): the same look, its own title and status, one wide row per item
    if (hasList) {
        const ImVec2 la = side ? ImVec2(b.x + sideGap, a.y) : ImVec2(a.x, b.y + listGap), lb(la.x + listW, la.y + listH);
        const float listX = la.x + pad + (mirror ? 0.f : cut * 0.6f);
        if (holo && side) {  // (beside the window it folds out as the window does)
            const float mid = (la.y + lb.y) * 0.5f, half = std::max(1.f, (listH * 0.5f + 4.f * ui) * openEase);
            dl->PushClipRect(ImVec2(la.x - 12.f * ui, mid - half), ImVec2(lb.x + 12.f * ui, mid + half), false);
        } else if (holo) dl->PushClipRectFullScreen();  // (the window's fold-out clip is only its own)
        ImVec2 lp[6];
        if (!mirror) {
            lp[0] = ImVec2(la.x + cut, la.y), lp[1] = ImVec2(lb.x, la.y), lp[2] = ImVec2(lb.x, lb.y - cut);
            lp[3] = ImVec2(lb.x - cut, lb.y), lp[4] = ImVec2(la.x, lb.y), lp[5] = ImVec2(la.x, la.y + cut);
        } else {
            lp[0] = ImVec2(la.x, la.y), lp[1] = ImVec2(lb.x - cut, la.y), lp[2] = ImVec2(lb.x, la.y + cut);
            lp[3] = ImVec2(lb.x, lb.y), lp[4] = ImVec2(la.x + cut, lb.y), lp[5] = ImVec2(la.x, lb.y - cut);
        }
        if (dark) {
            dl->AddRectFilled(la, lb, IM_COL32(14, 17, 22, 246), (cpt ? 4.f : 6.f) * ui);
            dl->AddRect(la, lb, kDarkLine, (cpt ? 4.f : 6.f) * ui, 0, 1.f * ui);
        } else {
            dl->AddConvexPolyFilled(lp, 6, fa(holo ? IM_COL32(2, 16, 38, 150) : IM_COL32(0, 0, 0, 165)));
            if (holo)
                for (float sy = la.y + 2.f; sy < lb.y - 2.f; sy += 3.f * ui)
                    dl->AddLine(ImVec2(la.x + 2.f, sy), ImVec2(lb.x - 2.f, sy), fa(IM_COL32(90, 180, 255, 16)), 1.f);
            dl->AddPolyline(lp, 6, fa(alpha(edgeC, 60)), ImDrawFlags_Closed, edge * 2.5f);
            dl->AddPolyline(lp, 6, fa(edgeC), ImDrawFlags_Closed, edge);
        }
        float ly = la.y + (listBare ? pad * 0.7f : pad * 0.8f);
        if (listBare) {
        } else if (!v.listTitle.empty()) {
            drawText(dl, s_fontGame, listTitlePx, ImVec2(listX, ly), fa(titleC), v.listTitle.c_str(), 2.f * ui, fa(alpha(edgeC, 45)));
            ly += std::max(listTitlePx * 1.2f, cut * 0.8f);
        } else {
            ly += cut * 0.45f;
        }
        if (!v.listStatus.empty()) {
            drawText(dl, s_font, statusPx, ImVec2(listX, ly - 2.f * ui), fa(kHolo), v.listStatus.c_str(), 2.f * ui);
            ly += statusPx * 1.2f;
        }
        if (!listBare) ly += 10.f * ui;
        const bool listScrolls = listShown < nList;
        if (listScrolls && ImGui::IsMouseHoveringRect(la, lb, false) && io.MouseWheel != 0.f) listScroll -= io.MouseWheel > 0.f ? 1 : -1;
        static int lastListSel = -1;
        if (sel != lastListSel && !keptJustSet && sel >= nMain) {  // (the highlight is kept in view)
            const int k = sel - nMain;
            if (k < listScroll) listScroll = k;
            if (k >= listScroll + listShown) listScroll = k - listShown + 1;
        }
        lastListSel = sel;
        listScroll = listScrolls ? std::clamp(listScroll, 0, nList - listShown) : 0;
        keptScroll[lastKey].second = listScroll;
        const float rowW = listW - 2.f * pad - (listScrolls ? 14.f * ui : 0.f);
        for (int k = 0; k < listShown; k++) {
            const ImVec2 p0(la.x + pad, ly + float(k) * (bh + gap));
            drawRow(nMain + listScroll + k, p0, ImVec2(p0.x + rowW, p0.y + bh));
        }
        if (listScrolls) {  // (where the shown rows are in the whole list)
            const float x0 = la.x + pad + rowW + 6.f * ui, x1 = x0 + 6.f * ui;
            const float t0 = ly + 4.f * ui, t1 = ly + float(listShown) * (bh + gap) - gap - 4.f * ui;
            dl->AddRectFilled(ImVec2(x0, t0), ImVec2(x1, t1), fa(alpha(edgeC, 40)));
            const float k0 = float(listScroll) / float(nList), k1 = float(listScroll + listShown) / float(nList);
            dl->AddRectFilled(ImVec2(x0, t0 + (t1 - t0) * k0), ImVec2(x1, t0 + (t1 - t0) * k1), fa(alpha(edgeC, 220)));
        }
        if (holo) dl->PopClipRect();
    }
    if (editorMouse && (cam::pointerBusy() || hangarbay::pointerBusy())) hovered = -1;  // (the camera has the mouse: free cam, a drag)
    // a slider: a press on its row starts a drag (the mouse stays the window's until let go); the value goes to the
    // pointer on the track, then moves with it, snapped to the step, and goes to Lua's on_change as it changes. Shift
    // held (2026-12-10: "holding shift slows down sliders", PATHS RIDE SPEED jumped 42 -> 54): it moves a tenth as fast
    if (slideIdx < 0 && hovered >= 0 && v.items[size_t(hovered)].slider && !v.items[size_t(hovered)].disabled && !v.busy &&
        editIdx < 0 && !modui::dragging() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        slideIdx = hovered;
        modui::select(sel = hovered);
        modui::setDragging(true);
        s_usingPad = false;
        const modui::Item& it = v.items[size_t(hovered)];
        slideVal = it.svalue, slideMx = io.MousePos.x;
        if (slideX1 > slideX0 && !io.KeyShift)  // (a press: the value under the pointer; with Shift it stays, to fine-tune)
            slideVal = it.smin + std::clamp((io.MousePos.x - slideX0) / (slideX1 - slideX0), 0.f, 1.f) * (it.smax - it.smin);
    }
    if (slideIdx >= 0) {
        if (!leftHeld()) {
            slideIdx = -1;
            modui::setDragging(false);
        } else if (slideX1 > slideX0) {
            const modui::Item& it = v.items[size_t(slideIdx)];
            const float dx = io.MousePos.x - slideMx;
            slideMx = io.MousePos.x;
            slideVal = std::clamp(slideVal + dx / (slideX1 - slideX0) * (it.smax - it.smin) * (io.KeyShift ? 0.1f : 1.f), it.smin, it.smax);
            float val = slideVal;
            if (it.sstep > 0.f) val = it.smin + std::round((val - it.smin) / it.sstep) * it.sstep;
            val = std::clamp(val, it.smin, it.smax);
            if (val != it.svalue) modui::slide(slideIdx, val);
        }
        hovered = -1;  // (no click, tip or highlight change while dragging)
    }
    // a drop row (the editor's UNITS / OBJECTS, 2026-12-05 "drag n drop"): a press only arms it. Let go where it
    // was pressed it is a click (on_select); dragged off the window and let go over the world it is on_drop (Lua
    // spawns it under the pointer); let go back over the window it is nothing
    if (dropIdx < 0 && slideIdx < 0 && hovered >= 0 && v.items[size_t(hovered)].drop && !v.items[size_t(hovered)].disabled &&
        !v.busy && editIdx < 0 && !modui::dragging() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        dropIdx = hovered, dropFrom = io.MousePos, dropMoved = false;
        modui::select(sel = hovered);
        s_usingPad = false;
        hovered = -1;  // (its click waits for the let-go)
    }
    if (dropIdx >= 0) {
        const float dx = io.MousePos.x - dropFrom.x, dy = io.MousePos.y - dropFrom.y;
        if (!dropMoved && dx * dx + dy * dy > 36.f) dropMoved = true, modui::setDragging(true);
        if (!leftHeld()) {
            if (!dropMoved) chose = true, sel = dropIdx;
            else if (!overWindow) modui::drop(dropIdx);
            dropEnd();
        } else if (dropMoved) {
            modui::setCarry(dropIdx, overWindow);  // (Lua's ui.carrying: the cards show over the unit passed)
            // its name under the pointer while it is carried (red-ish over the window: letting go there does nothing)
            const std::string& name = v.items[size_t(dropIdx)].text;
            const float px = 15.f * ui, padX = 8.f * ui;
            const float tw = textWidth(s_font, px, name.c_str(), 1.f * ui);
            const ImVec2 p0(io.MousePos.x + 16.f * ui, io.MousePos.y + 12.f * ui);
            const ImVec2 p1(p0.x + tw + padX * 2.f, p0.y + px + padX * 1.4f);
            ImDrawList* top = ImGui::GetForegroundDrawList();
            top->AddRectFilled(p0, p1, overWindow ? IM_COL32(60, 16, 12, 210) : IM_COL32(12, 10, 6, 210));
            top->AddRect(p0, p1, overWindow ? IM_COL32(200, 70, 50, 255) : kGold);
            drawText(top, s_font, px, ImVec2(p0.x + padX, p0.y + padX * 0.7f), overWindow ? kText : kGold, name.c_str(), 1.f * ui);
            // an objective card row (icon): the card itself is carried, under the name (2026-12-19)
            if (const modui::Item& di = v.items[size_t(dropIdx)]; !di.icon.empty()) {
                const ImU32 ic = di.iconColor ? di.iconColor : IM_COL32(255, 154, 31, 255);
                cardicon::draw(top, ImVec2(p0.x, p1.y + 4.f * ui), 74.f * ui, di.icon, overWindow ? alpha(ic, 110) : ic, di.iconCaption.c_str(), true);
            }
            // and its picture under the name (the unit's photo; 2026-12-08: show the unit while it is dragged), faded
            // over the window
            int picW = 0, picH = 0;
            if (const std::string& pic = v.items[size_t(dropIdx)].image; !pic.empty())
                if (void* tex = modlist::thumbnail(pic, &picW, &picH); tex && picW > 0 && picH > 0) {
                    const float qw = 180.f * ui, qh = qw * float(picH) / float(picW);
                    const ImVec2 q0(p0.x, p1.y + 4.f * ui), q1(q0.x + qw, q0.y + qh);
                    top->AddImage(ImTextureID(uintptr_t(tex)), q0, q1, ImVec2(0, 0), ImVec2(1, 1),
                                  overWindow ? IM_COL32(255, 255, 255, 90) : IM_COL32(255, 255, 255, 230));
                    top->AddRect(q0, q1, overWindow ? IM_COL32(200, 70, 50, 255) : kGold);
                }
        }
        hovered = -1;
    }
    if (modui::dragging()) hovered = -1;                       // (a GUI is being dragged)
    if (overGrab && !(hovered >= 0 && hovered < nTabs)) guiGrab(v.key, v.drag, true, a);  // (a tab's click is the tab's)
    if (hovered >= 0 && mouseMoved && hovered != sel) modui::select(sel = hovered), s_usingPad = false;
    if (hovered >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        modui::select(sel = hovered);
        chose = true;
        s_usingPad = false;
    }
    // a right click on a row with on_right is the row's (2026-12-20: the event card's THEN rows), else the window's cancel
    const bool rightRow = hovered >= 0 && size_t(hovered) < v.items.size() && v.items[size_t(hovered)].right &&
                          !v.items[size_t(hovered)].disabled && !v.busy && !typingNow && pickIdx < 0;
    if (rightRow && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && openK >= 1.f) {
        modui::rightClick(hovered);
        s_usingPad = false;
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && (!editorMouse || (overWindow && !(cam::pointerBusy() || hangarbay::pointerBusy()))))
        cancelled = true, s_usingPad = false;
    if (openK < 1.f) chose = cancelled = false;  // (not while a hologram is still switching on)
    if (typingNow && editIdx >= 0) {
        // typing ends with Enter or a click anywhere else (that click does nothing more); the text goes to Lua
        if (chose && hovered == editIdx) chose = false;
        if (typingDone || chose || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            modui::fieldDone(editIdx, editText);
            editIdx = -1;
            modui::setTyping(false);
        }
        chose = cancelled = false;
    } else if (pickIdx >= 0) {
        chose = cancelled = false;  // (the colour picker takes the mouse and keys)
    } else if (cancelled) modui::cancel();
    else if (chose && !v.busy && v.items[size_t(sel)].field && v.items[size_t(sel)].colour && !v.items[size_t(sel)].disabled) {
        const auto& ci = v.items[size_t(sel)];
        unsigned rgb = 0xFFFFFF;
        if (!(ci.value.size() == 7 && ci.value[0] == '#' && std::sscanf(ci.value.c_str() + 1, "%6x", &rgb) == 1)) rgb = 0xFFFFFF;
        pickCol[0] = float((rgb >> 16) & 255) / 255.f, pickCol[1] = float((rgb >> 8) & 255) / 255.f, pickCol[2] = float(rgb & 255) / 255.f;
        pickIdx = sel, pickId = v.id, pickAt = ImVec2(io.MousePos.x + 24.f * ui, io.MousePos.y - 60.f * ui);
        modui::setTyping(true);
    } else if (chose && !v.busy && v.items[size_t(sel)].field && !v.items[size_t(sel)].disabled) {
        editIdx = sel, editText = v.items[size_t(sel)].value;  // (a field chosen: it takes typing)
        modui::setTyping(true);
    } else if (chose) modui::choose(sel);

    // the colour picker (ImGui window by the row): hue / shade, #hex, the recent colours; OK / the placeholder's word /
    // CANCEL (Esc, the window's X). Only OK and the word go to Lua (on_change), once
    if (pickIdx >= 0) {
        const auto& ci = v.items[size_t(pickIdx)];
        ImGui::SetNextWindowPos(ImVec2(std::clamp(pickAt.x, 0.f, std::max(0.f, io.DisplaySize.x - 330.f * ui)),
                                       std::clamp(pickAt.y, 0.f, std::max(0.f, io.DisplaySize.y - 420.f * ui))),
                                ImGuiCond_Appearing);
        ImGui::SetNextWindowBgAlpha(0.96f);
        bool open = true, done = false;
        std::string out;
        if (ImGui::Begin((ci.text + "###mod colour picker").c_str(), &open,
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::SetNextItemWidth(260.f * ui);
            ImGui::ColorPicker3("##pick", pickCol,
                                ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHex |
                                    ImGuiColorEditFlags_NoSidePreview);
            const ImVec4 now(pickCol[0], pickCol[1], pickCol[2], 1.f);
            ImGui::ColorButton("##now", now, ImGuiColorEditFlags_NoTooltip, ImVec2(260.f * ui, 22.f * ui));
            if (!pickRecent.empty()) {
                ImGui::TextDisabled("%s", lang::text("UI_COLOUR_RECENT").c_str());
                for (size_t k = 0; k < pickRecent.size(); k++) {
                    if (k) ImGui::SameLine();
                    const ImVec4 rc = ImGui::ColorConvertU32ToFloat4(pickRecent[k]);
                    ImGui::PushID(int(k));
                    if (ImGui::ColorButton("##recent", rc, 0, ImVec2(26.f * ui, 26.f * ui))) pickCol[0] = rc.x, pickCol[1] = rc.y, pickCol[2] = rc.z;
                    ImGui::PopID();
                }
            }
            ImGui::Separator();
            if (ImGui::Button((lang::text("UI_OK") + "##ok").c_str(), ImVec2(80.f * ui, 0.f))) {
                char hx[8];
                std::snprintf(hx, sizeof hx, "#%02x%02x%02x", int(std::lround(pickCol[0] * 255.f)), int(std::lround(pickCol[1] * 255.f)),
                              int(std::lround(pickCol[2] * 255.f)));
                out = hx, done = true;
                const ImU32 c = IM_COL32(int(std::lround(pickCol[0] * 255.f)), int(std::lround(pickCol[1] * 255.f)), int(std::lround(pickCol[2] * 255.f)), 255);
                pickRecent.erase(std::remove(pickRecent.begin(), pickRecent.end(), c), pickRecent.end());
                pickRecent.insert(pickRecent.begin(), c);
                if (pickRecent.size() > 8) pickRecent.resize(8);
            }
            if (!ci.placeholder.empty() && ci.placeholder[0] != '#') {  // (the field's word for no colour: "default", "fog")
                std::string w = ci.placeholder;
                for (char& ch : w) ch = char(std::toupper(u8(ch)));
                ImGui::SameLine();
                if (ImGui::Button(w.c_str())) out.clear(), done = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", lang::text("UI_COLOUR_NONE", {w}).c_str());
            }
            ImGui::SameLine();
            if (ImGui::Button((lang::text("UI_CANCEL") + "##cancel").c_str())) open = false;
        }
        ImGui::End();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) open = false;
        if (done) modui::fieldDone(pickIdx, out);
        if (done || !open) pickIdx = -1, modui::setTyping(false);
    }

    // the buttons' hint along the bottom
    const std::string hint = editIdx >= 0 ? lang::text("HINT_TYPING") : windowHint(v, s_usingPad && !v.mouseOnly);
    if (v.hint)
        drawText(dl, s_font, hintPx, ImVec2(elite ? centreX(s_font, hintPx, hint) : a.x + pad + (mirror ? cut * 0.6f : 0.f), y + spaceH + 14.f * ui),
                 holo ? fa(alpha(kHoloTitle, 200)) : elite ? alpha(kAmber, 190) : dark ? kDarkDim : alpha(kText, 200), hint.c_str(), 2.f * ui);
    if (holo) {
        // the fold-out's bright seam while it opens
        if (openK < 1.f)
            for (float s : {-1.f, 1.f})
                dl->AddLine(ImVec2(a.x, midY + s * halfOpen), ImVec2(b.x, midY + s * halfOpen), alpha(kHoloTitle, int(255 * (1.f - openK))), 2.f * ui);
        dl->PopClipRect();
    }

    // title_top: the title over the room where the game puts "SELECT MISSION"
    if (v.titleTop && !v.title.empty()) {
        const float tw = textWidth(s_fontGame, topPx, v.title.c_str(), 1.f * uiTop);
        drawText(dl, s_fontGame, topPx, ImVec2(topAt.x - tw * 0.5f + glitch, topAt.y - topPx * 0.55f), fa(titleC), v.title.c_str(),
                 1.f * uiTop, fa(alpha(edgeC, 60)));
    }

    // the info panel: the item's name, its picture (image) and its text typing out
    if (infoK > 0.f && hasInfo) {
        // (hover, keys or pad: the panel follows the highlight. A highlighted item with nothing to show (CONFIRM, BACK)
        // keeps what it showed: the item marked current (picked) if it has info, else the last one; 2026-12-12: the
        // clicked mission's info went blank on the way to CONFIRM)
        int want = std::clamp(sel, 0, n - 1);
        const auto shows = [&](int i) { return i >= 0 && i < n && (!v.items[size_t(i)].info.empty() || !v.items[size_t(i)].image.empty()); };
        // (a picked item (current) with an info_button holds the panel: hovering other rows doesn't take it away
        //  until another one is picked; 2026-12-12, LOAD MISSION)
        int held = -1;
        for (int i = 0; i < n && held < 0; i++)
            if (v.items[size_t(i)].current && !v.items[size_t(i)].infoButton.empty() && shows(i)) held = i;
        if (held >= 0) want = held;
        else if (!shows(want)) {
            int cur = -1;
            for (int i = 0; i < n && cur < 0; i++)
                if (v.items[size_t(i)].current && shows(i)) cur = i;
            if (cur >= 0) want = cur;
            else if (shows(infoSel)) want = infoSel;
        }
        if (want != infoSel) {
            infoSel = want;
            const modui::Item& wi = v.items[size_t(std::clamp(infoSel, 0, n - 1))];
            if (wi.info + "\n" + wi.image != infoShown) infoShown = wi.info + "\n" + wi.image, typedAt = t;
        }
        const modui::Item& it = v.items[size_t(std::clamp(infoSel, 0, n - 1))];
        const float e = infoK * infoK * (3.f - 2.f * infoK);
        // (detail: the panel moves from beside the list to the screen's middle, from the top to the bottom, and the
        //  window's buttons sit in its foot; 2026-12-20. detE: how far along)
        const bool det = detE > 0.f;
        const float pwU = det ? pw + (pwT - pw) * detE : pw;
        const float ix0 = pad, iw = pwU - 2.f * pad;
        const float lpx = statusPx * (1.05f + 0.15f * detE), lineH = lpx * 1.3f, nameH = titlePx * 0.8f * 1.35f * (1.f - detE);
        // the whole text word-wrapped first (each line with where it starts), so the panel's size doesn't change
        // while it types out
        struct Wrapped { size_t from; std::string text; };
        std::vector<Wrapped> lines;
        {
            const std::string& full = it.info;
            std::string line;
            size_t lineFrom = 0;
            for (size_t at = 0; at < full.size();) {
                if (full[at] == '\n') { lines.push_back({lineFrom, line}); line.clear(); lineFrom = ++at; continue; }
                size_t end = full.find_first_of(" \n", at);
                if (end == std::string::npos) end = full.size();
                const std::string word = full.substr(at, end - at);
                const std::string tryLine = line.empty() ? word : line + " " + word;
                if (!line.empty() && textWidth(s_font, lpx, tryLine.c_str(), 1.f * ui) > iw) {
                    lines.push_back({lineFrom, line});
                    line = word, lineFrom = at;
                } else {
                    if (line.empty()) lineFrom = at;
                    line = tryLine;
                }
                at = end;
                if (at < full.size() && full[at] == ' ') at++;
            }
            if (!line.empty() || lines.empty()) lines.push_back({lineFrom, line});
        }
        // its height: the name, the picture (16:9, only while the item has one) and the text, no empty space;
        // never taller than the list beside it (the picture gives way first)
        float th = it.image.empty() ? 0.f : iw * 9.f / 16.f;
        const float textH = float(lines.size()) * lineH;
        const bool infoBtn = !it.infoButton.empty();  // (info_button: a button at the panel's foot)
        const float btnH = (infoBtn ? bh + 14.f * ui : 0.f) + (v.detail ? (hAll + 8.f * ui) * detE : 0.f);  // (+ detail's buttons)
        float ph = pad * 0.8f + nameH + (th > 0.f ? th + 14.f * ui : 0.f) + textH + btnH + pad * 0.7f;
        ph = std::max(ph, cut * 2.f + 8.f * ui);
        // beside the window (unfolding from its left edge), as tall as it shows but no taller than the window; a
        // list turning detail starts from where its panel last was
        ImVec2 paN, pbN;
        if (!v.detail) {
            const float phN = std::min(ph, hAll);
            paN = ImVec2(aStay.x + w + pgap - (1.f - e) * 40.f * ui, aStay.y), pbN = ImVec2(paN.x + pw, paN.y + phN);
            if (e >= 1.f) fromPa = paN, fromPb = pbN;
        } else if (fromPa.x >= 0.f) paN = fromPa, pbN = fromPb;
        else paN = paT, pbN = pbT;
        const auto mixV = [&](ImVec2 p0, ImVec2 p1) { return ImVec2(p0.x + (p1.x - p0.x) * detE, p0.y + (p1.y - p0.y) * detE); };
        const ImVec2 pa = mixV(paN, paT), pb = mixV(pbN, pbT);
        if (ph > pb.y - pa.y && th > 0.f) th = std::max(0.f, th - (ph - (pb.y - pa.y)));  // (the picture gives way first)
        ph = pb.y - pa.y;
        const float pw = pb.x - pa.x;
        if (det) dl->PushClipRect(ImVec2(0.f, 0.f), disp, true);
        else dl->PushClipRect(pa, ImVec2(pa.x + (pw + 12.f * ui) * e, pb.y + 12.f * ui), true);
        if (!v.detail) infoGlass(pa, pb);  // (detail: drawn under the window's buttons, above)
        float iy = pa.y + pad * 0.8f;
        const float ix = pa.x + ix0;
        if (detE < 0.5f) drawText(dl, s_fontGame, titlePx * 0.8f, ImVec2(ix, iy), fa(alpha(titleC, int(255.f * (1.f - 2.f * detE)))), it.text.c_str(), 2.f * ui, fa(alpha(edgeC, 45)));
        iy += nameH;
        // the picture (only an item with an image has the space): fitted, kept in proportion
        if (th > 0.f) {
            dl->AddRectFilled(ImVec2(ix, iy), ImVec2(ix + iw, iy + th), fa(holo ? IM_COL32(10, 40, 80, 90) : IM_COL32(30, 20, 5, 120)));
            int imgW = 0, imgH = 0;
            if (void* tex = modlist::thumbnail(it.image, &imgW, &imgH); tex && imgW > 0 && imgH > 0) {
                float dw = iw, dh = iw * float(imgH) / float(imgW);
                if (dh > th) dw *= th / dh, dh = th;
                const ImVec2 q0(ix + (iw - dw) * 0.5f, iy + (th - dh) * 0.5f);
                dl->AddImage(ImTextureID(uintptr_t(tex)), q0, ImVec2(q0.x + dw, q0.y + dh));
            }
            dl->AddRect(ImVec2(ix, iy), ImVec2(ix + iw, iy + th), fa(alpha(edgeC, 150)), 0.f, 0, 1.f * ui);
            iy += th + 14.f * ui;
        }
        // (2026-12-20, John: white text hard to read on the see-through hologram) a darker band behind the text; the
        // glass around it stays see-through
        // (its corners cut the panel's way, top-right and bottom-left: a round corner ran over the panel's cut corner)
        if (!it.info.empty()) {
            const float ty0 = iy - 6.f * ui, ty1 = std::min(iy + textH + 6.f * ui, pb.y - pad * 0.3f - btnH);
            const float bx0 = ix - 10.f * ui, bx1 = ix + iw + 10.f * ui, bc = std::min(cut * 0.6f, (ty1 - ty0) * 0.5f);
            if (ty1 > ty0 + 2.f) {
                const ImVec2 bp[6] = {ImVec2(bx0, ty0), ImVec2(bx1 - bc, ty0), ImVec2(bx1, ty0 + bc),
                                      ImVec2(bx1, ty1), ImVec2(bx0 + bc, ty1), ImVec2(bx0, ty1 - bc)};
                dl->AddConvexPolyFilled(bp, 6, fa(holo ? IM_COL32(0, 5, 14, 190) : IM_COL32(0, 0, 0, 120)));
            }
        }
        // the text, typed out (about 55 letters a second) along the lines wrapped above
        const size_t shown = size_t(std::max(0.f, (t - typedAt) * 55.f));
        const bool typing = shown < it.info.size();
        for (size_t i = 0; i < lines.size(); ++i) {
            const Wrapped& l = lines[i];
            if (l.from > shown && !(i == 0 && shown == 0)) break;
            std::string txt = l.text.substr(0, std::min(l.text.size(), shown > l.from ? shown - l.from : size_t(0)));
            const bool last = i + 1 == lines.size() || lines[i + 1].from > shown;
            if (last && (typing ? std::fmod(t, 0.6f) < 0.3f : std::fmod(t, 1.2f) < 0.6f)) txt += "_";
            if (iy + lineH <= pb.y - pad * 0.3f - btnH) drawText(dl, s_font, lpx, ImVec2(ix, iy), fa(IM_COL32(220, 240, 255, 235)), txt.c_str(), 1.f * ui);
            iy += lineH;
            if (last) break;
        }
        // the item's info_button at the foot (a click: on_info_button)
        if (infoBtn && e > 0.95f) {
            const ImVec2 q0(ix, pb.y - pad * 0.7f - bh), q1(ix + iw, pb.y - pad * 0.7f);
            const bool over = ImGui::IsMouseHoveringRect(q0, q1, false);
            dl->AddRectFilled(q0, q1, fa(over ? kGold : kAmber));
            dl->AddRect(q0, q1, fa(alpha(IM_COL32(255, 255, 255, 255), over ? 220 : 120)), 0.f, 0, 1.5f * ui);
            const float bw2 = textWidth(s_fontGame, textPx, it.infoButton.c_str(), 1.f * ui);
            drawText(dl, s_fontGame, textPx, ImVec2((q0.x + q1.x - bw2) * 0.5f, (q0.y + q1.y - textPx) * 0.5f),
                     fa(over ? IM_COL32(20, 14, 4, 255) : IM_COL32(255, 255, 255, 255)), it.infoButton.c_str(), 1.f * ui);
            if (over && !v.busy && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) modui::infoButton(infoSel);
        }
        dl->PopClipRect();
    }
    // the tip: the hovered item's info, after the pointer has rested on it a moment (as the toolbars' hints)
    if (tipOnly) {
        static int tipItem = -1;
        static float tipSince = 0.f;
        const int over = hovered >= 0 && hovered < n && (!v.items[size_t(hovered)].info.empty() || !v.items[size_t(hovered)].image.empty()) ? hovered : -1;
        if (over != tipItem) tipItem = over, tipSince = t;
        const float k = over >= 0 ? std::clamp((t - tipSince - 0.5f) / 0.15f, 0.f, 1.f) : 0.f;
        if (k > 0.f) {
            const std::string& full = v.items[size_t(over)].info;
            const float px = (cpt ? 13.f : 15.f) * ui, hp = (cpt ? 5.f : 7.f) * ui, maxW = (cpt ? 360.f : 420.f) * ui, lineH = px * 1.3f;
            std::vector<std::string> lines;  // word-wrapped to maxW
            std::string line;
            float widest = 0.f;
            for (size_t at = 0; at <= full.size();) {
                const size_t end = std::min(full.find_first_of(" \n", at), full.size());
                const std::string word = full.substr(at, end - at);
                const std::string tryLine = line.empty() ? word : line + " " + word;
                if (!line.empty() && textWidth(s_font, px, tryLine.c_str(), 0.5f * ui) > maxW) lines.push_back(line), line = word;
                else line = tryLine;
                if (end >= full.size() || full[end] == '\n') {
                    lines.push_back(line), line.clear();
                    if (end >= full.size()) break;
                }
                at = end + 1;
            }
            if (full.empty()) lines.clear();
            for (const std::string& l : lines) widest = std::max(widest, textWidth(s_font, px, l.c_str(), 0.5f * ui));
            // the item's picture (skyboxes, the level's snapshot) small at the top of the tip
            const std::string& img = v.items[size_t(over)].image;
            int imgW = 0, imgH = 0;
            void* tex = img.empty() ? nullptr : modlist::thumbnail(img, &imgW, &imgH);
            float picW = 0.f, picH = 0.f;
            if (tex && imgW > 0 && imgH > 0) {
                // (2026-12-05: the unit pictures "bigger to show more detail")
                picW = 400.f * ui, picH = picW * float(imgH) / float(imgW);
                if (picH > 250.f * ui) picW *= 250.f * ui / picH, picH = 250.f * ui;
                widest = std::max(widest, picW);
            }
            const float picGap = picH > 0.f && !lines.empty() ? 6.f * ui : 0.f;
            const float w = widest + 2.f * hp, h = picH + picGap + float(lines.size()) * lineH + 2.f * hp;
            if (w <= 2.f * hp) return;
            const ImVec2 m = io.MousePos;
            const float tx = std::clamp(m.x + 18.f * ui, 8.f * ui, std::max(8.f * ui, disp.x - 8.f * ui - w));
            const float ty = m.y + 22.f * ui + h <= disp.y - 8.f * ui ? m.y + 22.f * ui : std::max(8.f * ui, m.y - 12.f * ui - h);
            dl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + w, ty + h), IM_COL32(0, 0, 0, int(205 * k)));
            dl->AddRect(ImVec2(tx, ty), ImVec2(tx + w, ty + h), alpha(kAmber, int(200 * k)), 0.f, 0, 1.f * ui);
            if (picH > 0.f) {
                const ImVec2 q0(tx + hp, ty + hp);
                dl->AddImage(ImTextureID(uintptr_t(tex)), q0, ImVec2(q0.x + picW, q0.y + picH), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, int(255 * k)));
                dl->AddRect(q0, ImVec2(q0.x + picW, q0.y + picH), alpha(kAmber, int(150 * k)), 0.f, 0, 1.f * ui);
            }
            for (size_t i = 0; i < lines.size(); ++i)
                drawText(dl, s_font, px, ImVec2(tx + hp, ty + hp + picH + picGap + float(i) * lineH), alpha(kText, int(255 * k)), lines[i].c_str(), 0.5f * ui);
        }
    }
    (void)lastSerial;
}

void toast(const std::string& text) {
    // (none over a cutscene: 2026-12-08, "OBJECT DESTROYED (DEBUG)" showed when a scene's BOOM killed an object)
    if (cutscene::playing()) return;
    s_toast = text;
    s_toastTb = tbNow();
}

// The mouse in the game's own menus (hle_game.cpp mouseMenuUpdate): the pointer in their 640x480
// layout - the frame (displayAspect fitted into the window), its 4:3 middle at full height, and
// the menus' 450-line frame buffer, stretched to the full height in widescreen (letterbox fill),
// else 15 lines of border above and below; layout row = frame buffer line + 16 (the frame's top
// half is copied from EFB row 16). Clicks and the wheel add up until the game's next frame. The
// pointer comes from SDL's events (menuEvent): Aurora routes the mouse past ImGui while its menu
// is closed, so ImGui's own mouse state does not follow it then.
namespace {
bool s_anyGamepad = false;  // a controller is connected (menuDraw, twice a second)
std::mutex s_gameMouseMu;
GameMouse s_gameMouse;
struct RawMouse {
    bool known = false, moved = false, left = false, right = false;
    bool leftHeld = false, leftUp = false;  // (dragging: the volume slider)
    float x = 0.f, y = 0.f;  // window coordinates (ImGui's display coordinates)
    int wheel = 0;
} s_rawMouse;
}  // namespace
static void rawMouseEvent(const SDL_Event& e) {
    static const bool log = envFlag("R2_MOUSE_LOG");  // R2_MOUSE_LOG=1: the mouse in the game's menus
    if (log && e.type != SDL_EVENT_MOUSE_MOTION) logf("mouse", "event %X", e.type);
    // a touch screen's taps arrive as mouse events too (SDL's touch mouse): on a phone they press
    // the on-screen buttons (touch.cpp), and pointing at a menu item under them would select it
    const SDL_MouseID which = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.which
                              : e.type == SDL_EVENT_MOUSE_WHEEL ? e.wheel.which
                                                                : e.button.which;
    if (which == SDL_TOUCH_MOUSEID || which == SDL_PEN_MOUSEID) return;
    std::lock_guard lk(s_gameMouseMu);
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
        s_rawMouse.known = s_rawMouse.moved = true;
        s_rawMouse.x = e.motion.x, s_rawMouse.y = e.motion.y;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        s_rawMouse.known = true;
        s_rawMouse.x = e.button.x, s_rawMouse.y = e.button.y;
        if (e.button.button == SDL_BUTTON_LEFT) s_rawMouse.left = s_rawMouse.leftHeld = true;
        else if (e.button.button == SDL_BUTTON_RIGHT) s_rawMouse.right = true;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        s_rawMouse.x = e.button.x, s_rawMouse.y = e.button.y;
        if (e.button.button == SDL_BUTTON_LEFT) s_rawMouse.leftHeld = false, s_rawMouse.leftUp = true;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (e.wheel.y != 0.f) s_rawMouse.wheel = e.wheel.y > 0.f ? 1 : -1;
        break;
    default: break;
    }
}
float displayAspect();
GameMouse takeGameMouse() {
    std::lock_guard lk(s_gameMouseMu);
    GameMouse m = s_gameMouse;
    s_gameMouse.moved = s_gameMouse.left = s_gameMouse.right = s_gameMouse.leftUp = false;
    s_gameMouse.wheel = 0;
    return m;
}
static bool windowToGame(ImVec2 p, float& gx, float& gy) {
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    if (W <= 0.f || H <= 0.f) return false;
    const float a = displayAspect() > 0.f ? displayAspect() : W / H;
    float fw = W, fh = H;
    if (W / H > a) fw = H * a;
    else fh = W / a;
    const float fx = (W - fw) * 0.5f, fy = (H - fh) * 0.5f;
    const float bw = fh * 4.f / 3.f, bx = fx + (fw - bw) * 0.5f;
    const float lines = float(std::clamp(viXfbLines(), 200u, 528u));
    gx = (p.x - bx) * 640.f / bw;
    gy = settings::get().aspect != settings::Aspect::R4_3 ? (p.y - fy) / fh * lines + 16.f
                                                          : (p.y - fy) / fh * 480.f - (480.f - lines) * 0.5f + 16.f;
    return p.x >= fx && p.x < fx + fw && p.y >= fy && p.y < fy + fh;
}
// The other way: a point of the game's 640 x 480 layout on the window (mod windows: the room's title)
static bool gameToWindow(float gx, float gy, ImVec2& out);

// The custom level's end screen panel (award_screen.h Panel, 2026-12-18, medal system M4): between the game's title
// (y 115 of 448) and its row (y 360), a dark panel with the reason (lost) or the medal line (won), the medal picture,
// the objectives with a tick / cross / dash, the stats in the colour of the medal each one made, and the NEXT line.
static ImU32 tierColour(int tier, int a = 255) {
    switch (tier) {
    case 1: return IM_COL32(208, 138, 74, a);
    case 2: return IM_COL32(200, 205, 212, a);
    case 3: return IM_COL32(255, 210, 74, a);
    case 4: return IM_COL32(127, 212, 255, a);
    default: return IM_COL32(232, 234, 237, a);
    }
}
static std::string tierName(int tier) {
    static const char* const k[] = {"MEDAL_NONE", "MEDAL_BRONZE", "MEDAL_SILVER", "MEDAL_GOLD", "MEDAL_ACE"};
    return lang::text(k[std::clamp(tier, 0, 4)]);
}
// a five-point star (filled as a fan: it is not convex)
static void drawStar(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    ImVec2 p[10];
    for (int i = 0; i < 10; i++) {
        const float ang = -1.5707963f + float(i) * 0.6283185f, rr = (i % 2) ? r * 0.45f : r;
        p[i] = ImVec2(c.x + std::cos(ang) * rr, c.y + std::sin(ang) * rr);
    }
    for (int i = 0; i < 10; i++) dl->AddTriangleFilled(c, p[i], p[(i + 1) % 10], col);
}
static void drawAwardPanel(ImDrawList* dl, float ui) {
    award::Panel pv;
    if (!award::panel(pv)) return;
    const award::Info& in = pv.info;
    // (John 2026-12-18: the panel has its own title and BACK button, so it takes most of the screen; its scale is
    // the game's lines, as tall as 128..340 was 212 of them)
    ImVec2 a, b, s0, s1;
    if (!gameToWindow(64.f, 58.f, a) || !gameToWindow(576.f, 408.f, b) || !gameToWindow(0.f, 128.f, s0) || !gameToWindow(0.f, 340.f, s1)) return;
    const float u = (s1.y - s0.y) / 212.f;
    const float headPx = 17.f * u, rowPx = 12.f * u, labPx = 10.f * u, rowStep = rowPx * 1.6f, titlePx = 28.f * u;
    const float k = std::clamp(pv.since / 0.45f, 0.f, 1.f), fade = k * k * (3.f - 2.f * k);
    const int A = int(255 * fade);
    auto fa = [&](ImU32 c) { return alpha(c, int(float((c >> IM_COL32_A_SHIFT) & 0xFF) * fade)); };
    const float W = b.x - a.x;
    dl->AddRectFilled(a, b, IM_COL32(8, 10, 14, int(200 * fade)), 8.f * u);
    dl->AddRect(a, b, IM_COL32(46, 54, 64, A), 8.f * u, 0, 1.2f * u);
    const float padX = 14.f * u;
    float y = a.y + 12.f * u;
    auto centred = [&](ImFont* f, float px, const std::string& t, ImU32 col, float yy) {
        const float tw = textWidth(f, px, t.c_str(), 1.f * u);
        drawText(dl, f, px, ImVec2(a.x + (W - tw) * 0.5f, yy), col, t.c_str(), 1.f * u);
    };
    // the title (gold won, red lost), then the reason (lost) or the medal (won, the level gives medals)
    {
        std::string t = in.title.empty() ? (pv.won ? lang::text("AWARD_COMPLETE") : lang::text("AWARD_FAILED")) : in.title;
        for (char& ch : t) ch = char(std::toupper(u8(ch)));
        centred(s_fontGame, titlePx, t, fa(pv.won ? IM_COL32(255, 214, 70, 255) : IM_COL32(255, 106, 94, 255)), y);
        y += titlePx * 1.45f;
    }
    if (!pv.won && !in.reason.empty()) {
        std::string r = in.reason;
        for (char& ch : r) ch = char(std::toupper(u8(ch)));
        centred(s_fontGame, headPx, r, fa(IM_COL32(255, 106, 94, 255)), y);
        y += headPx * 1.5f;
    } else if (pv.won && in.medal >= 0) {
        std::string m = in.medal > 0 ? lang::text("AWARD_MEDAL", {tierName(in.medal)}) : lang::text("MEDAL_NONE");
        if (in.newBest) m += lang::text("AWARD_NEW_BEST");
        centred(s_fontGame, headPx, m, fa(tierColour(in.medal)), y);
        y += headPx * 1.5f;
    }
    // the BACK button at the foot (A / Enter / a click), the NEXT line over it
    const float btnPx = 13.f * u, btnH = 26.f * u;
    const float btnW = textWidth(s_fontGame, btnPx, pv.back.c_str(), 1.5f * u) + 48.f * u;
    const ImVec2 q0(a.x + (W - btnW) * 0.5f, b.y - 14.f * u - btnH), q1(q0.x + btnW, q0.y + btnH);
    const float nextY = q0.y - 10.f * u - labPx * 1.3f;
    const float bottom = (in.next.empty() ? q0.y : nextY) - 10.f * u;
    float top = y;
    {  // (the medal and the columns in the middle of the room left)
        const int rowsN = int(std::max(in.goals.size(), in.stats.size()));
        float h = rowsN > 0 ? labPx * 1.6f + float(rowsN) * rowStep : 0.f;
        if (pv.won && in.medal >= 0) h = std::max(h, 2.f * 44.f * u + 12.f * u);
        top += std::max(0.f, (bottom - top - h) * 0.5f);
    }
    float x = a.x + padX;
    // the medal picture (won with medals): a ring in the medal's colour, a star in it; none earned: a grey ring
    if (pv.won && in.medal >= 0) {
        const float r = std::min(44.f * u, (bottom - top) * 0.45f);
        const ImVec2 c(x + r, top + std::min((bottom - top) * 0.5f, r + 6.f * u));
        const ImU32 col = in.medal > 0 ? tierColour(in.medal) : IM_COL32(90, 98, 108, 255);
        // a slow shine on the ring
        dl->AddCircleFilled(c, r, fa(in.medal > 0 ? alpha(col, 60) : IM_COL32(20, 24, 30, 255)), 48);
        dl->AddCircle(c, r, fa(col), 48, 4.f * u);
        dl->AddCircle(c, r * 0.74f, fa(alpha(col, 170)), 48, 1.5f * u);
        if (in.medal > 0) drawStar(dl, c, r * 0.55f, fa(col));
        else centred(s_font, labPx, "-", fa(col), c.y - labPx * 0.6f);
        x += r * 2.f + 16.f * u;
    }
    // two columns: the objectives, then the stats
    const bool both = !in.goals.empty() && !in.stats.empty();
    const float colW = (b.x - padX - x - (both ? 14.f * u : 0.f)) / (both ? 2.f : 1.f);
    auto fit = [&](ImFont* f, float px, const std::string& t, float room, float track) {
        const float tw = textWidth(f, px, t.c_str(), track);
        return tw > room && tw > 0.f ? px * room / tw : px;
    };
    // a column's heading (shrunk to fit its column)
    auto heading = [&](float cx, float yy, const char* t) {
        const float px = fit(s_fontGame, labPx, t, colW, 1.5f * u);
        drawText(dl, s_fontGame, px, ImVec2(cx, yy), fa(IM_COL32(139, 149, 161, 255)), t, 1.5f * u);
        return yy + labPx * 1.6f;
    };
    if (!in.goals.empty()) {
        float yy = heading(x, top, lang::text("AWARD_OBJECTIVES").c_str());
        const float step = std::min(rowStep, (bottom - yy) / float(in.goals.size()));
        // every row the same size: the size the longest name fits at (a bonus row leaves room for its tag)
        const std::string bonus = lang::text("AWARD_BONUS");
        const float s0 = rowPx * 0.42f, tagW = textWidth(s_font, labPx * 0.9f, bonus.c_str(), 1.f * u) + 8.f * u;
        float gpx = rowPx;
        for (const award::Goal& g : in.goals)
            gpx = std::min(gpx, fit(s_font, rowPx, g.text, colW - (s0 * 2.f + 8.f * u) - (g.bonus ? tagW + 8.f * u : 0.f), 1.f * u));
        for (const award::Goal& g : in.goals) {
            const float cy = yy + step * 0.5f, s = rowPx * 0.42f;
            const ImVec2 ic(x + s + 1.f * u, cy);
            if (g.state == 1) {  // a tick
                dl->AddLine(ImVec2(ic.x - s, ic.y), ImVec2(ic.x - s * 0.3f, ic.y + s * 0.7f), fa(IM_COL32(91, 217, 122, 255)), 2.2f * u);
                dl->AddLine(ImVec2(ic.x - s * 0.3f, ic.y + s * 0.7f), ImVec2(ic.x + s, ic.y - s * 0.8f), fa(IM_COL32(91, 217, 122, 255)), 2.2f * u);
            } else if (g.state == 2) {  // a cross
                dl->AddLine(ImVec2(ic.x - s, ic.y - s), ImVec2(ic.x + s, ic.y + s), fa(IM_COL32(255, 106, 94, 255)), 2.2f * u);
                dl->AddLine(ImVec2(ic.x + s, ic.y - s), ImVec2(ic.x - s, ic.y + s), fa(IM_COL32(255, 106, 94, 255)), 2.2f * u);
            } else {  // a dash: not done / missed
                dl->AddLine(ImVec2(ic.x - s, ic.y), ImVec2(ic.x + s, ic.y), fa(IM_COL32(107, 118, 130, 255)), 2.2f * u);
            }
            const float tx = x + s * 2.f + 8.f * u;
            float room = colW - (tx - x);
            if (g.bonus) {
                const float bpx = labPx * 0.9f, bw = textWidth(s_font, bpx, bonus.c_str(), 1.f * u) + 8.f * u;
                const ImVec2 q0(x + colW - bw, cy - bpx * 0.75f), q1(x + colW, cy + bpx * 0.75f);
                dl->AddRect(q0, q1, fa(IM_COL32(74, 85, 98, 255)), 2.f * u, 0, 1.f * u);
                drawText(dl, s_font, bpx, ImVec2(q0.x + 4.f * u, cy - bpx * 0.55f), fa(IM_COL32(154, 163, 173, 255)), bonus.c_str(), 1.f * u);
                room -= bw + 6.f * u;
            }
            (void)room;
            const float px = gpx;
            drawText(dl, s_font, px, ImVec2(tx, cy - px * 0.55f),
                     fa(g.state == 1 ? IM_COL32(232, 234, 237, 255) : IM_COL32(154, 163, 173, 255)), g.text.c_str(), 1.f * u);
            yy += step;
        }
        if (both) x += colW + 14.f * u;
    }
    if (!in.stats.empty()) {
        float yy = heading(x, top, (pv.won && in.medal >= 0 ? lang::text("AWARD_STATS_MEDALS") : lang::text("AWARD_STATS")).c_str());
        const float step = std::min(rowStep, (bottom - yy) / float(in.stats.size()));
        float lpx = rowPx;  // (every label the same size)
        for (const award::Stat& st : in.stats)
            lpx = std::min(lpx, fit(s_font, rowPx, st.label, colW - textWidth(s_fontGame, rowPx, st.value.c_str(), 1.f * u) - 10.f * u, 1.f * u));
        for (const award::Stat& st : in.stats) {
            const float cy = yy + step * 0.5f;
            const float vw = textWidth(s_fontGame, rowPx, st.value.c_str(), 1.f * u);
            drawText(dl, s_fontGame, rowPx, ImVec2(x + colW - vw, cy - rowPx * 0.55f), fa(tierColour(st.tier)), st.value.c_str(), 1.f * u);
            const float px = lpx;
            drawText(dl, s_font, px, ImVec2(x, cy - px * 0.55f), fa(IM_COL32(200, 205, 212, 255)), st.label.c_str(), 1.f * u);
            yy += step;
        }
    }
    if (!in.next.empty()) centred(s_fontGame, labPx * 1.1f, in.next, fa(IM_COL32(127, 212, 255, 230)), nextY);
    // the button: orange (the only choice), lighter under the pointer; a click goes back as A does
    const bool hot = k >= 1.f && ImGui::IsMouseHoveringRect(q0, q1, false);
    dl->AddRectFilled(q0, q1, fa(hot ? IM_COL32(255, 176, 80, 255) : IM_COL32(255, 154, 31, 255)), 3.f * u);
    const float bw2 = textWidth(s_fontGame, btnPx, pv.back.c_str(), 1.5f * u);
    drawText(dl, s_fontGame, btnPx, ImVec2(q0.x + (btnW - bw2) * 0.5f, (q0.y + q1.y) * 0.5f - btnPx * 0.55f), fa(IM_COL32(20, 20, 20, 255)),
             pv.back.c_str(), 1.5f * u);
    if (hot && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) award::pressBack();
}

static bool gameToWindow(float gx, float gy, ImVec2& out) {
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    if (W <= 0.f || H <= 0.f) return false;
    const float a = displayAspect() > 0.f ? displayAspect() : W / H;
    float fw = W, fh = H;
    if (W / H > a) fw = H * a;
    else fh = W / a;
    const float fx = (W - fw) * 0.5f, fy = (H - fh) * 0.5f;
    const float bw = fh * 4.f / 3.f, bx = fx + (fw - bw) * 0.5f;
    const float lines = float(std::clamp(viXfbLines(), 200u, 528u));
    out.x = bx + gx * bw / 640.f;
    out.y = settings::get().aspect != settings::Aspect::R4_3 ? fy + (gy - 16.f) / lines * fh
                                                             : fy + (gy - 16.f + (480.f - lines) * 0.5f) / 480.f * fh;
    return true;
}
static float frameHeight() {  // the game picture's height on the window
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    if (W <= 0.f || H <= 0.f) return H;
    const float a = displayAspect() > 0.f ? displayAspect() : W / H;
    return W / H > a ? H : W / a;
}
// R2_MOUSE_TEST="<s>:<x>,<y>[:l|r|u|d];..." (tests): at those seconds the pointer moves to that
// place (fractions of the window) through SDL events, then a left / right click or the wheel
static void mouseTest() {
    static const char* spec = getenv("R2_MOUSE_TEST");
    if (!spec || !*spec) return;
    static const u64 t0 = tbNow();
    static int releaseFrames = -1;
    static Uint8 releaseButton = 0;
    SDL_Window* win = aurora_get_window();
    if (!win) return;
    const SDL_WindowID id = SDL_GetWindowID(win);
    if (releaseFrames >= 0 && releaseFrames-- == 0) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = id, e.button.button = releaseButton, e.button.down = false;
        {
            std::lock_guard lk(s_gameMouseMu);
            e.button.x = s_rawMouse.x, e.button.y = s_rawMouse.y;
        }
        SDL_PushEvent(&e);
    }
    if (double(tbNow() - t0) / double(kTbClock) < atof(spec)) return;
    double fx = 0, fy = 0;
    char act = 0;
    const char* c = strchr(spec, ':');
    if (c) {
        fx = atof(c + 1);
        if (const char* comma = strchr(c, ',')) fy = atof(comma + 1);
        const char* c2 = strchr(c + 1, ':');
        const char* semi = strchr(spec, ';');
        if (c2 && (!semi || c2 < semi)) act = c2[1];
    }
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = id;
    e.motion.x = float(fx * w), e.motion.y = float(fy * h);
    SDL_PushEvent(&e);
    if (act == 'l' || act == 'r') {
        SDL_Event b{};
        b.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        b.button.windowID = id, b.button.button = act == 'l' ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT, b.button.down = true;
        b.button.clicks = 1;
        b.button.x = float(fx * w), b.button.y = float(fy * h);
        SDL_PushEvent(&b);
        releaseFrames = 3, releaseButton = b.button.button;
    } else if (act == 'u' || act == 'd') {
        SDL_Event wh{};
        wh.type = SDL_EVENT_MOUSE_WHEEL;
        wh.wheel.windowID = id, wh.wheel.y = act == 'u' ? 1.f : -1.f;
        SDL_PushEvent(&wh);
    }
    logf("test", "mouse test: %.2f, %.2f of the window%s%c", fx, fy, act ? " " : "", act ? act : ' ');
    const char* semi = strchr(spec, ';');
    spec = semi ? semi + 1 : nullptr;
}

// The aspect Aurora renders at: the setting's, or the window's (-1) up to settings::kMaxAspect -
// a wider window gets a fixed 52:9 frame with bars at the sides.
static float s_appliedAspect = 0.f;

static float settingAspect() {
    const float a = settings::aspectValue(settings::get().aspect);
    if (a > 0.f) return std::min(a, settings::kMaxAspect);
    int w = 0, h = 0;
    if (SDL_Window* win = aurora_get_window()) SDL_GetWindowSizeInPixels(win, &w, &h);
    return w > 0 && h > 0 && float(w) / float(h) > settings::kMaxAspect ? settings::kMaxAspect : -1.f;
}

// Frames shown at their own aspect in widescreen (ZeDctr's Red Two Plus fork): with the setting
// cinemaBars a letterboxed cinematic (the VI's 304 lines; not the front end's own letterboxed
// screens, mode 6) renders at 2.105:1 (4:3 * 480 / 304) and shows with black bars, the game's
// cameras opening nothing (Aurora: the letterbox camera's own aspect, r = 1); and a full-screen
// documentary / teaser movie (hle_game.cpp) at 4:3 instead of stretched. The game's camera
// aspect constants keep the setting's aspect meanwhile (menuDraw).
static float ownFrameAspect() {
    const settings::Settings& s = settings::get();
    if (s.aspect == settings::Aspect::R4_3) return 0.f;
    if (movieFullscreenActive()) return 4.f / 3.f;
    const u32 lines = viXfbLines();
    if (s.cinemaBars && !s.cinemaBarsWide && lines > 0 && lines < 400 && (!*regionId() || peekGuest32(gaddr::kMainMode) != 6))
        return 4.f / 3.f * 480.f / float(lines);
    return 0.f;
}

float displayAspect() {
    const float own = ownFrameAspect();
    return own > 0.f ? own : settingAspect();
}

// The internal resolution's frame buffer scale, held where the frame buffer still fits the GPU's
// largest texture: 5K and 8K at the widest aspects would pass it (8K at 32:9 is 15,360 wide, at
// 52:9 24,960; the usual limit is 16,384).
// A frame buffer larger than the window is shrunk to it with Aurora's area resampler (each
// screen pixel the average of the frame buffer pixels it covers: supersampling); bilinear, which
// at 3x and more reads one pixel of each block, otherwise.
static void applyFrameBufferScale() {
    static float sent = -1.f;
    static int sentSampler = -1;
    float scale = settings::resolutionScale(settings::get().resolution);
    int w = 0, h = 0;
    if (SDL_Window* win = aurora_get_window()) SDL_GetWindowSizeInPixels(win, &w, &h);
    float aspect = 0.f;
    int sampler = SAMPLER_BILINEAR;
    if (scale > 0.f) {
        aspect = s_appliedAspect;
        if (aspect <= 0.f)  // the window's shape
            aspect = w > 0 && h > 0 ? std::min(float(w) / float(h), settings::kMaxAspect) : 4.f / 3.f;
        aspect = std::max(aspect, 4.f / 3.f);
        const float limit = float(gfx::maxTextureSize());
        const float most = std::floor(limit / (480.f * aspect) * 4.f) / 4.f;  // (quarter steps)
        if (scale > most) scale = std::max(most, 1.f);
        if (w > 0 && h > 0 && (480.f * scale > float(h) + 0.5f || 480.f * scale * aspect > float(w) + 0.5f))
            sampler = SAMPLER_AREA;
    }
    if (sampler != sentSampler) {
        sentSampler = sampler;
        aurora_set_resampler(AuroraSampler(sampler));
    }
    if (scale == sent) return;
    if (scale > 0.f) {
        const bool held = scale != settings::resolutionScale(settings::get().resolution);
        logf("gfx", "internal resolution %.0f lines (frame buffer about %.0fx%.0f)%s%s", 480.f * scale, 480.f * scale * aspect,
             480.f * scale, sampler == SAMPLER_AREA ? ", averaged down to the window" : "",
             held ? ": held there, the frame buffer must fit the GPU's largest textures" : "");
    }
    sent = scale;
    VISetFrameBufferScale(scale);
}

// Cinema bars on wide screens (settings cinemaBarsWide; To DO 12-15-26 item 4, 2026-12-05): over a letterboxed
// cinematic that fills the widescreen picture (the VI's 304 lines; not the front end's own screens, mode 6; not a
// full-screen movie), black bars at the top and bottom of the picture cut it to a 2.39:1 frame, or 1.2 x the picture's
// own aspect when that is wider (21:9 screens still get bars). They slide in and out over 0.4 s. Drawn on ImGui's
// background list: over the game, under every window (mod GUIs hide in cutscenes anyway).
static void drawCinemaBars(ImDrawList* dl, float W, float H) {
    static float k = 0.f;
    static u64 lastTb = 0;
    const settings::Settings& s = settings::get();
    const u32 lines = viXfbLines();
    const bool want = s.cinemaBarsWide && s.aspect != settings::Aspect::R4_3 && lines > 0 && lines < 400 &&
                      peekGuest32(gaddr::kMainMode) != 6 && !movieFullscreenActive();
    const u64 now = tbNow();
    const float dt = lastTb ? std::clamp(float(double(now - lastTb) / double(kTbClock)), 0.f, 0.1f) : 0.f;
    lastTb = now;
    k = std::clamp(k + (want ? dt : -dt) / 0.4f, 0.f, 1.f);
    if (k <= 0.f || W < 2.f || H < 2.f) return;
    // the picture's box in the window (the display aspect, bars at the sides past it)
    const float a = displayAspect() > 0.f ? displayAspect() : W / H;
    float pw = W, ph = H;
    if (W / H > a) pw = H * a;
    else ph = W / a;
    const float x0 = (W - pw) * 0.5f, y0 = (H - ph) * 0.5f;
    const float target = std::max(2.39f, (pw / ph) * 1.2f);
    const float bar = std::max(0.f, (ph - pw / target) * 0.5f);
    const float e = k * k * (3.f - 2.f * k);  // (smoothstep)
    const float b = std::floor(bar * e + 0.5f);
    if (b < 1.f) return;
    const ImU32 black = IM_COL32(0, 0, 0, 255);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + pw, y0 + b), black);
    dl->AddRectFilled(ImVec2(x0, y0 + ph - b), ImVec2(x0 + pw, y0 + ph), black);
}

static void applyDisplayAspect() {
    const float a = displayAspect();
    if (a != s_appliedAspect) {  // (AuroraSetDisplayAspect drains Aurora's FIFO: the GX worker first)
        s_appliedAspect = a;
        drainGxWorker();
        AuroraSetDisplayAspect(a);
    }
    applyFrameBufferScale();  // (the window's shape may have changed)
}

// ubershaders (Aurora patch 0021): R2_UBER=0/1/2 (off, hybrid, every draw: testing) overrides
int uberShaderMode() {
    static const char* uberEnv = getenv("R2_UBER");
    return uberEnv ? atoi(uberEnv) : settings::get().ubershaders ? 1 : 0;
}

void applyDisplaySettings() {
    const settings::Settings& s = settings::get();
    applyDisplayAspect();  // (and the internal resolution: applyFrameBufferScale)
    drainGxWorker();  // (the setters below drain Aurora's FIFO)
    AuroraSetUberShaders(uberShaderMode());
    AuroraSetForcedAnisotropy(u16(s.anisotropy));  // (Aurora patch 0030)
    aurora_enable_vsync(s.vsync);  // (the surface is set up again on the render worker when it changes)
    // widescreen: letterboxed cinematics fill the screen (4:3 keeps the original bars)
    AuroraSetLetterboxFill(s.aspect != settings::Aspect::R4_3);
    if (SDL_Window* w = aurora_get_window()) {
        const bool full = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != 0;
        if (full != settings::fullscreenNow()) SDL_SetWindowFullscreen(w, settings::fullscreenNow());
    }
    viSetRateHz(frameRateHz());  // (the frame rate setting; with V-Sync in step with the display)
}

// Before the game starts, every pipeline in the cache is built (gx_bridge.cpp precompileShaders);
// frames of its own show how far it got.
void drawShaderProgress(u32 done, u32 total, u64 texDone, u64 texTotal, u64 texBytes) {
    if (!GImGui || !GImGui->WithinFrameScope) return;  // (no UI frame before the first XFB exists)
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    const float ui = std::clamp(disp.y / 1080.f, 0.6f, 3.f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(0, 0), disp, IM_COL32(0, 0, 0, 255));
    const float cx = disp.x * 0.5f, cy = disp.y * 0.5f;
    const bool textures = texTotal != 0;
    const std::string titleText = textures ? lang::text("SHADERS_TITLE_TEXTURES") : lang::text("SHADERS_TITLE");
    const char* title = titleText.c_str();
    const float tpx = 38.f * ui, track = 5.f * ui;
    const float top = textures ? cy - 120.f * ui : cy - 80.f * ui;
    drawText(dl, s_fontBig, tpx, ImVec2(cx - textWidth(s_fontBig, tpx, title, track) * 0.5f, top), kGold, title, track);
    const float w = std::min(disp.x * 0.5f, 720.f * ui), h = 8.f * ui;
    const float px = 22.f * ui;
    // one bar with its caption under it
    const auto bar = [&](float y, float f, const char* caption) {
        const ImVec2 a(cx - w * 0.5f, y - h * 0.5f), b(cx + w * 0.5f, y + h * 0.5f);
        dl->AddRectFilled(a, b, IM_COL32(30, 52, 86, 255), h * 0.5f);
        f = std::clamp(f, 0.f, 1.f);
        if (f > 0.f) dl->AddRectFilled(a, ImVec2(a.x + w * f, b.y), kAmber, h * 0.5f);
        drawText(dl, s_font, px, ImVec2(cx - textWidth(s_font, px, caption) * 0.5f, b.y + 14.f * ui), kText, caption);
        return b.y;
    };
    std::string line = lang::text("SHADERS_COUNT", {std::to_string(done), std::to_string(total)});
    float y = textures ? cy - 40.f * ui : cy;
    float below = bar(y, total ? float(done) / float(total) : 1.f, line.c_str());
    if (textures) {
        char gib[32];
        snprintf(gib, sizeof gib, "%.1f", double(texBytes) / double(1ull << 30));
        line = lang::text("SHADERS_TEXTURES", {std::to_string(texDone), std::to_string(texTotal), gib});
        below = bar(cy + 50.f * ui, float(texDone) / float(texTotal), line.c_str());
    }
    const std::string noteText = textures ? lang::text("SHADERS_NOTE_TEXTURES") : lang::text("SHADERS_NOTE");
    const std::string note2Text = lang::text("SHADERS_NOTE_DRIVER");
    const char* note = noteText.c_str();
    const char* note2 = note2Text.c_str();
    const float npx = 19.f * ui;
    drawText(dl, s_font, npx, ImVec2(cx - textWidth(s_font, npx, note) * 0.5f, below + 66.f * ui), kDim, note);
    drawText(dl, s_font, npx, ImVec2(cx - textWidth(s_font, npx, note2) * 0.5f, below + 92.f * ui), kDim, note2);
}

// the keyboard's key for GameCube B, in capitals ("" none)
static const std::string& keyForGcB() {
    static std::string name;
    if (name.empty()) {
        for (const auto& b : aurora::pad::bindings_for_control(aurora::pad::ProfileTarget::keyboard(0), aurora::pad::controls().b)) {
            name = aurora::binding::input_label(b.input, nullptr);
            break;
        }
        for (char& ch : name) ch = char(std::toupper((unsigned char)ch));
    }
    return name;
}
// what to press for GameCube B, as a word
static std::string nameForGcB() {
    if (!s_anyGamepad) return keyForGcB();
    switch (const char glyph = buttonGlyphForGcB(); glyph) {
    case 'x': return "CROSS";
    case 'o': return "CIRCLE";
    case 's': return "SQUARE";
    case 't': return "TRIANGLE";
    default: return std::string(1, glyph);
    }
}

// Online co-op's messages, in the MULTIPLAYER screen's blue hologram look
constexpr ImU32 kCoopEdge = IM_COL32(70, 170, 255, 255), kCoopTitle = IM_COL32(175, 228, 255, 255), kCoopReady = IM_COL32(130, 235, 140, 255);
static void coopGlass(ImDrawList* dl, float ui, float t, ImVec2 a, ImVec2 b) {
    const float breathe = 0.8f + 0.2f * std::sin(t * 2.2f);
    panel(dl, a, b, 14.f * ui, IM_COL32(6, 30, 62, 215), IM_COL32(2, 12, 30, 225), alpha(kCoopEdge, int(255 * breathe)), 1.6f * ui);
    for (float y = a.y + 3.f * ui; y < b.y - 2.f * ui; y += 3.f * ui)
        dl->AddLine(ImVec2(a.x + 2.f * ui, y), ImVec2(b.x - 2.f * ui, y), IM_COL32(90, 180, 255, 14), 1.f);
}
// three lights that take turns: something is waited for
static void coopWaitLights(ImDrawList* dl, float ui, float t, ImVec2 middle) {
    for (int i = 0; i < 3; i++) {
        const float k = 0.5f + 0.5f * std::sin(t * 4.f - float(i) * 1.1f);
        dl->AddCircleFilled(ImVec2(middle.x + float(i - 1) * 15.f * ui, middle.y), (2.6f + 1.8f * k) * ui, alpha(kCoopEdge, int(90 + 165 * k)), 16);
    }
}
// a message box: `top` is the middle of its upper edge
static void drawCoopBox(ImDrawList* dl, float ui, float t, ImVec2 top, float size, const std::string& head, const std::string& text, bool waits) {
    ui *= size;
    const float px1 = 27.f * ui, px2 = 19.f * ui, gap = 5.f * ui, padX = 30.f * ui, padY = 11.f * ui, lights = waits ? 18.f * ui : 0.f;
    const float w1 = textWidth(s_fontGame, px1, head.c_str(), 1.f * ui), w2 = textWidth(s_fontGame, px2, text.c_str(), 1.f * ui);
    const float w = std::max({w1, w2, 230.f * ui}) + 2.f * padX, h = 2.f * padY + px1 + (text.empty() ? 0.f : gap + px2) + lights;
    const ImVec2 a(top.x - w * 0.5f, top.y), b(top.x + w * 0.5f, top.y + h);
    coopGlass(dl, ui, t, a, b);
    drawText(dl, s_fontGame, px1, ImVec2(top.x - w1 * 0.5f, a.y + padY), kCoopTitle, head.c_str(), 1.f * ui, alpha(kCoopEdge, 40));
    if (!text.empty()) drawText(dl, s_fontGame, px2, ImVec2(top.x - w2 * 0.5f, a.y + padY + px1 + gap), kText, text.c_str(), 1.f * ui);
    if (waits) coopWaitLights(dl, ui, t, ImVec2(top.x, b.y - padY - 3.f * ui));
}
// the host's SELECT MISSION, watched: an outline around the screen, a bar at its top with QUIT GAME. True: the pointer is
// on that button
static bool drawWatchFrame(ImDrawList* dl, float ui, float t, const coop::Overlay& o, ImVec2 pointer) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float edge = 10.f * ui, cut = 26.f * ui, barH = 74.f * ui, sp = 1.f * ui, breathe = 0.8f + 0.2f * std::sin(t * 2.2f);
    const ImVec2 a(edge, edge), b(screen.x - edge, screen.y - edge);
    const ImVec2 bar[4] = {ImVec2(a.x + cut, a.y), ImVec2(b.x - cut, a.y), ImVec2(b.x - cut - barH, a.y + barH), ImVec2(a.x + cut + barH, a.y + barH)};
    dl->AddConvexPolyFilled(bar, 4, IM_COL32(3, 18, 42, 222));
    for (float y = 3.f * ui; y < barH - 2.f * ui; y += 3.f * ui)
        dl->AddLine(ImVec2(bar[0].x + y + 2.f * ui, a.y + y), ImVec2(bar[1].x - y - 2.f * ui, a.y + y), IM_COL32(90, 180, 255, 14), 1.f);
    const ImVec2 pts[8] = {ImVec2(a.x + cut, a.y), ImVec2(b.x - cut, a.y), ImVec2(b.x, a.y + cut), ImVec2(b.x, b.y - cut),
                           ImVec2(b.x - cut, b.y), ImVec2(a.x + cut, b.y), ImVec2(a.x, b.y - cut), ImVec2(a.x, a.y + cut)};
    const ImVec2 under[4] = {bar[0], bar[3], bar[2], bar[1]};
    for (const auto& [wide, strong] : {std::pair{14.f, 34}, std::pair{7.f, 70}, std::pair{2.2f, 255}}) {
        dl->AddPolyline(pts, 8, alpha(kCoopEdge, int(float(strong) * breathe)), ImDrawFlags_Closed, wide * ui);
        dl->AddPolyline(under, 4, alpha(kCoopEdge, int(float(strong) * 0.7f * breathe)), ImDrawFlags_None, wide * 0.7f * ui);
    }
    const std::string key = nameForGcB(), what = lang::text(o.quitSure ? "COOP_QUIT_SURE" : "COOP_QUIT");
    const std::string quit = key.empty() ? what : key + "   " + what, left = lang::text("COOP_WATCHING", {o.name});
    const float px1 = 30.f * ui, px2 = 19.f * ui, px3 = 20.f * ui, middle = screen.x * 0.5f;
    const float quitW = textWidth(s_fontGame, px3, quit.c_str(), sp) + 36.f * ui;
    const ImVec2 q1(bar[2].x - 6.f * ui, a.y + barH - 17.f * ui), q0(q1.x - quitW, a.y + 17.f * ui);
    const bool over = pointer.x >= q0.x && pointer.x <= q1.x && pointer.y >= q0.y && pointer.y <= q1.y;
    // (a long line gets smaller rather than run into the button)
    const float room = 2.f * (q0.x - middle - 24.f * ui);
    const auto line = [&](float px, float y, ImU32 col, const std::string& text) {
        const float full = textWidth(s_fontGame, px, text.c_str(), sp);
        if (full > room) px *= std::max(room / full, 0.4f);
        const float w = textWidth(s_fontGame, px, text.c_str(), sp);
        drawText(dl, s_fontGame, px, ImVec2(middle - w * 0.5f, y), col, text.c_str(), sp);
        return w;
    };
    const float headW = line(px1, a.y + 10.f * ui, kCoopTitle, o.head);
    line(px2, a.y + 45.f * ui, kText, o.text);
    const float leftX = bar[3].x + 6.f * ui;
    if (const float w = textWidth(s_fontGame, px3, left.c_str(), sp); leftX + w < middle - std::max(headW, room * 0.5f) * 0.5f - 60.f * ui)
        drawText(dl, s_fontGame, px3, ImVec2(leftX, a.y + (barH - px3) * 0.5f), kCoopEdge, left.c_str(), sp);
    coopWaitLights(dl, ui, t, ImVec2(middle - headW * 0.5f - 34.f * ui, a.y + 10.f * ui + px1 * 0.5f));
    const ImU32 line3 = o.quitSure ? IM_COL32(255, 110, 80, 255) : over ? kCoopTitle : kCoopEdge;
    panel(dl, q0, q1, 8.f * ui, over ? IM_COL32(24, 84, 150, 235) : IM_COL32(8, 40, 82, 225), over ? IM_COL32(12, 52, 104, 235) : IM_COL32(4, 22, 50, 225), line3, 1.4f * ui);
    drawText(dl, s_fontGame, px3, ImVec2(q0.x + 18.f * ui, (q0.y + q1.y - px3) * 0.5f), o.quitSure ? line3 : kText, quit.c_str(), sp);
    return over;
}
// ship select with this player's craft picked: the hangar dark, and who is ready
static void drawShipWait(ImDrawList* dl, float ui, float t, const coop::Overlay& o) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    dl->AddRectFilled(ImVec2(0.f, 0.f), screen, IM_COL32(0, 4, 12, 185));
    const std::string you = lang::text("COOP_YOU"), ready = lang::text("COOP_READY"), key = nameForGcB();
    const std::string theirs = o.theirShip == coop::Overlay::Ready      ? ready
                               : o.theirShip == coop::Overlay::Choosing ? lang::text("COOP_CHOOSING_SHIP")
                                                                        : lang::text("COOP_ON_THE_WAY");
    const std::string hint = key.empty() ? std::string() : lang::text("COOP_OTHER_SHIP", {key});
    const float px1 = 40.f * ui, px2 = 25.f * ui, px3 = 19.f * ui, sp = 1.f * ui, padX = 44.f * ui, rowH = 44.f * ui;
    const float w1 = textWidth(s_fontGame, px1, o.head.c_str(), sp), w3 = textWidth(s_fontGame, px3, hint.c_str(), sp);
    const float row1 = textWidth(s_fontGame, px2, you.c_str(), sp) + textWidth(s_fontGame, px2, ready.c_str(), sp);
    const float row2 = textWidth(s_fontGame, px2, o.name.c_str(), sp) + textWidth(s_fontGame, px2, theirs.c_str(), sp);
    const float w = std::max({w1, w3, std::max(row1, row2) + 60.f * ui, 480.f * ui}) + 2.f * padX, h = 262.f * ui;
    const ImVec2 a((screen.x - w) * 0.5f, (screen.y - h) * 0.5f), b(a.x + w, a.y + h);
    coopGlass(dl, ui, t, a, b);
    drawText(dl, s_fontGame, px1, ImVec2((screen.x - w1) * 0.5f, a.y + 24.f * ui), kCoopTitle, o.head.c_str(), sp, alpha(kCoopEdge, 45));
    coopWaitLights(dl, ui * 1.3f, t, ImVec2(screen.x * 0.5f, a.y + 86.f * ui));
    const auto row = [&](float y, const std::string& name, const std::string& state, bool isReady) {
        dl->AddRectFilled(ImVec2(a.x + padX - 14.f * ui, y), ImVec2(b.x - padX + 14.f * ui, y + rowH - 6.f * ui), IM_COL32(60, 150, 235, 34));
        const float ty = y + (rowH - 6.f * ui - px2) * 0.5f;
        drawText(dl, s_fontGame, px2, ImVec2(a.x + padX, ty), kText, name.c_str(), sp);
        drawText(dl, s_fontGame, px2, ImVec2(b.x - padX - textWidth(s_fontGame, px2, state.c_str(), sp), ty), isReady ? kCoopReady : kAmber, state.c_str(), sp);
    };
    row(a.y + 112.f * ui, you, ready, true);
    row(a.y + 112.f * ui + rowH, o.name, theirs, o.theirShip == coop::Overlay::Ready);
    drawText(dl, s_fontGame, px3, ImVec2((screen.x - w3) * 0.5f, b.y - 40.f * ui), kCoopEdge, hint.c_str(), sp);
}

void menuDraw() {
    // widescreen: the game's cameras take the aspect the frame is rendered at (so they also cull
    // for it); 4:3 restores the original
    applyDisplayAspect();  // match window: a resize may cross the 52:9 limit
    if (ownFrameAspect() <= 0.f) {  // (the game's cameras keep the setting's aspect through those)
        // (match window: the window's own shape. Aurora's render size still had the cinematic's for
        // the first frame after one shown with bars, issue #111)
        int w = 0, h = 0;
        if (s_appliedAspect > 0.f) setGameAspect(s_appliedAspect);
        else if (SDL_Window* win = aurora_get_window(); win && SDL_GetWindowSizeInPixels(win, &w, &h) && w > 0 && h > 0)
            setGameAspect(std::min(double(w) / double(h), double(settings::kMaxAspect)));
    }
    settings::Settings& s = settings::get();
    modsPoll();
    // button prompts follow the bindings (a controller connected, a rebind): checked twice a second
    {
        static u64 lastIconsTb = 0;
        const u64 now = tbNow();
        if (now - lastIconsTb >= kTbClock / 2) {
            // (reads controller names from SDL: not while the input thread updates the controllers)
            if (input::JoystickAccess joy; joy) {
                lastIconsTb = now;
                buttonIconsUpdate();
                s_anyGamepad = SDL_HasGamepad();  // (the overlays' button names; no SDL call there)
            }
        }
    }
    // volume: (volume / 100)^2 roughly follows loudness; silent in the background if asked
    {
        SDL_Window* win = aurora_get_window();
        const bool focused = !win || (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;
        const float v = float(std::clamp(s.volume, 0, 100)) / 100.f;
        audio::setGain(!s.backgroundAudio && !focused ? 0.f : v * v);
    }
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->WithinFrameScope) return;
    static bool testOpen = envFlag("R2_MENU");  // screenshots of the menu in automated runs
    if (testOpen) {
        testOpen = false;
        setOpen(true);
        if (const char* sec = getenv("R2_MENU_SECTION")) s_section = std::clamp(atoi(sec), 0, int(SectionCount) - 1);
        if (const char* row = getenv("R2_MENU_ROW")) s_rowSel[s_section] = std::max(0, atoi(row));
        s_usingPad = envFlag("R2_MENU_PAD");
        s_padDevice = envFlag("R2_MENU_PAD");  // (the Controls page shows the controller)
        // R2_MENU_PAD=ps: a PlayStation controller's button names in the hints (automated runs
        // read no controllers in the menu)
        if (const char* v = getenv("R2_MENU_PAD"); v && !strcmp(v, "ps")) {
            s_padType = SDL_GAMEPAD_TYPE_PS5;
            s_padPsPressed = true;
        }
    }

    // presented frames per second (half-second window)
    s_fpsFrames++;
    const u64 now = tbNow();
    if (now - s_fpsTb >= kTbClock / 2) {
        s_fps = s_fpsTb ? float(double(s_fpsFrames) * double(kTbClock) / double(now - s_fpsTb)) : 0.f;
        s_fpsFrames = 0;
        s_fpsTb = now;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float ui = std::clamp(io.DisplaySize.y / 1080.f, 0.6f, 3.f);
    const float t = float(double(SDL_GetTicks()) / 1000.0);
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    if (s.showFps && !s_open) {
        char buf[48];
        snprintf(buf, sizeof buf, "%.0f", s_fps);
        snprintf(buf, sizeof buf, "%s", lang::text("FPS_N", {buf}).c_str());
        const float px = 20.f * ui;
        const ImVec2 at(14.f * ui, 12.f * ui);
        const float tw = textWidth(s_font, px, buf, 2.f * ui);
        panel(fg, ImVec2(at.x - 8.f * ui, at.y - 5.f * ui), ImVec2(at.x + tw + 10.f * ui, at.y + px + 5.f * ui), 6.f * ui,
              IM_COL32(6, 14, 30, 170), IM_COL32(2, 6, 14, 190), alpha(kGold, 140), 1.f);
        drawText(fg, s_font, px, at, kGold, buf, 2.f * ui);
    }
    // tools' status lines (ext.h statusText), under the FPS
    if (!s_open && !s_launcher) {
        const std::string lines = ext::statusLines();
        float y = (s.showFps ? 44.f : 12.f) * ui;
        for (size_t start = 0; start < lines.size();) {
            const size_t end = std::min(lines.find('\n', start), lines.size());
            const std::string where = lines.substr(start, end - start);
            start = end + 1;
            const float px = 18.f * ui;
            const ImVec2 at(14.f * ui, y);
            const float tw = textWidth(s_font, px, where.c_str(), 1.5f * ui);
            panel(fg, ImVec2(at.x - 8.f * ui, at.y - 5.f * ui), ImVec2(at.x + tw + 10.f * ui, at.y + px + 5.f * ui), 6.f * ui,
                  IM_COL32(6, 14, 30, 170), IM_COL32(2, 6, 14, 190), alpha(kGold, 140), 1.f);
            drawText(fg, s_font, px, at, kText, where.c_str(), 1.5f * ui);
            y += px + 14.f * ui;
        }
    }
    // the mouse in the game's menus (hle_game.cpp): its place in their layout, clicks and wheel
    mouseTest();
    RawMouse raw;
    {
        std::lock_guard lk(s_gameMouseMu);
        raw = s_rawMouse;
        s_rawMouse.moved = s_rawMouse.left = s_rawMouse.right = s_rawMouse.leftUp = false;
        s_rawMouse.wheel = 0;
        // (not while a full-screen picture covers the game: the menu under it would hover and click, ext::screenTaken)
        if (!s_open && !s_launcher && !ext::screenTaken()) {
            float gx = 0.f, gy = 0.f;
            s_gameMouse.inside = raw.known && windowToGame(ImVec2(raw.x, raw.y), gx, gy);
            s_gameMouse.x = gx, s_gameMouse.y = gy;
            s_gameMouse.moved |= raw.moved;
            s_gameMouse.left |= raw.left;
            s_gameMouse.right |= raw.right;
            s_gameMouse.leftHeld = raw.leftHeld;
            s_gameMouse.leftUp |= raw.leftUp;
            if (raw.wheel) s_gameMouse.wheel = raw.wheel;
        }
    }
    // cinema bars over wide cutscenes (settings cinemaBarsWide)
    if (!s_launcher) drawCinemaBars(ImGui::GetBackgroundDrawList(), io.DisplaySize.x, io.DisplaySize.y);
    // a custom cutscene's letterbox (cutscene.cpp)
    if (!s_launcher) cutscene::drawBars(ImGui::GetBackgroundDrawList(), io.DisplaySize.x, io.DisplaySize.y);
    // a mod's list picker (ui.pick: the level editor's voice lines, sounds and songs)
    if (!s_launcher && !s_open) drawModPicker();
    // Overlays over the game (ZeDctr's Red Two Plus fork), in a font like its menus': the
    // documentary's progress bar, the press-to-skip hint, the audio commentary's state.
    if (!s_open) {
        // the 640 x (frame buffer lines) layout of the frame's 4:3 middle
        const auto gameBox = [&](float& ox, float& oy, float& sx, float& sy) {
            const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
            const float lines = float(std::clamp(viXfbLines(), 200u, 528u));
            const float a = displayAspect() > 0.f ? displayAspect() : W / H;
            float fw = W, fh = H;
            if (W / H > a) fw = H * a;
            else fh = W / a;
            const float bw = fh * 4.f / 3.f;
            ox = (W - fw) * 0.5f + (fw - bw) * 0.5f;
            oy = (H - fh) * 0.5f;
            sx = bw / 640.f;
            sy = fh / lines;
        };
        const auto shadowText = [&](float px, ImVec2 at, ImU32 col, const char* txt, float sp, float a) {
            const float sh = std::max(2.f, px * 0.08f);
            drawText(fg, s_fontGame, px, ImVec2(at.x + sh, at.y + sh), IM_COL32(0, 0, 0, int(215 * a)), txt, sp);
            drawText(fg, s_fontGame, px, at, col, txt, sp);
        };
        if (!s_launcher) {  // online co-op: the partner's name at their craft, what the two wait for
            const coop::Overlay o = coop::overlay();
            const float W = io.DisplaySize.x, H = io.DisplaySize.y;
            if (o.shipSelect) drawShipWait(fg, ui, t, o);
            else if (o.watching) {
                if (drawWatchFrame(fg, ui, t, o, raw.known ? ImVec2(raw.x, raw.y) : ImVec2(-1.f, -1.f)) && raw.left) coop::quitClicked();
            }
            else if (!o.head.empty() && (o.middle || (!coopmenu::shown() && nav::currentScreen() != "multiplayer")))
                drawCoopBox(fg, ui, t, ImVec2(W * 0.5f, o.middle ? H * 0.28f : 20.f * ui), o.middle ? 1.25f : 1.f, o.head, o.text, o.waits);
            if (o.placed && s.coopShowPosition) {
                const float a = displayAspect() > 0.f ? displayAspect() : W / H;
                const float fw = std::min(W, H * a), fh = std::min(H, W / a), px = 24.f * ui;
                float x = o.behind ? -o.x : o.x, y = o.behind ? -o.y : o.y;
                const float edge = 0.92f, far = std::max(std::abs(x), std::abs(y));
                const bool off = o.behind || far > edge;
                if (off) x *= edge / std::max(far, 0.01f), y *= edge / std::max(far, 0.01f);
                const ImVec2 at(W * 0.5f + x * fw * 0.5f, H * 0.5f - y * fh * 0.5f);
                char tag[48];
                if (o.away > 300) snprintf(tag, sizeof tag, "%s  %.1f", o.name.c_str(), o.away / 1000);
                else snprintf(tag, sizeof tag, "%s", o.name.c_str());
                const float tw = textWidth(s_fontGame, px, tag, 1.f * ui);
                // (green at full health, amber at half, red near none)
                const float hurt = 1.f - o.health;
                const ImU32 col = IM_COL32(int(130 + 125 * std::min(hurt * 2.f, 1.f)), int(hurt < 0.5f ? 225 - 70 * hurt : 190 - 260 * (hurt - 0.5f)), int(130 - 90 * hurt), 230);
                if (off) {  // an arrow toward them
                    const float n = std::max(std::hypot(x * fw, y * fh), 1.f), dx = x * fw / n, dy = -y * fh / n, r = 11.f * ui;
                    fg->AddTriangleFilled(ImVec2(at.x + dx * r, at.y + dy * r), ImVec2(at.x - dx * r - dy * r * 0.8f, at.y - dy * r + dx * r * 0.8f),
                                          ImVec2(at.x - dx * r + dy * r * 0.8f, at.y - dy * r - dx * r * 0.8f), col);
                }
                const float tx = std::clamp(at.x - tw * 0.5f, 8.f * ui, std::max(8.f * ui, W - tw - 8.f * ui));
                float ty = off && at.y < H * 0.5f ? at.y + 16.f * ui : at.y - 52.f * ui;
                if (!off) {  // the arrow over their craft, its name over the arrow
                    const float size = 16.f * ui, high = kLocatorHeight * size;
                    const ImVec2 tip(W * 0.5f + o.topX * fw * 0.5f, std::max(H * 0.5f - o.topY * fh * 0.5f - 6.f * ui, high + px * 1.5f + 8.f * ui));
                    drawLocator(fg, tip, size, float(ImGui::GetTime()) * 1.6f, col);
                    ty = tip.y - high - px * 1.35f;
                }
                shadowText(px, ImVec2(tx, ty), col, tag, 1.f * ui, 0.8f);
            }
        }
        const MovieOverlay mv = movieOverlay();
        if (mv.active && mv.totalSec > 0.0) {
            float ox, oy, sx, sy;
            gameBox(ox, oy, sx, sy);
            const double actionAge = mv.lastActionTb ? double(now - mv.lastActionTb) / double(kTbClock) : 99.0;
            if (mv.paused || actionAge < 2.0) {
                const double el = std::clamp(mv.curSec, 0.0, mv.totalSec), rem = std::max(0.0, mv.totalSec - el);
                char elBuf[16], remBuf[16];
                snprintf(elBuf, sizeof elBuf, "%d:%02d", int(el + 0.5) / 60, int(el + 0.5) % 60);
                snprintf(remBuf, sizeof remBuf, "-%d:%02d", int(rem + 0.5) / 60, int(rem + 0.5) % 60);
                const float px = 23.f * sy, track = 0.6f * sx;
                const float x0 = ox + 200.f * sx, x1 = ox + 440.f * sx, cy = oy + 408.f * sy, bh = 12.f * sy, gap = 14.f * sx;
                fg->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(x1, cy + bh * 0.5f), IM_COL32(115, 118, 124, 215));
                const float frac = float(std::clamp(el / mv.totalSec, 0.0, 1.0));
                if (frac > 0.f) fg->AddRectFilled(ImVec2(x0, cy - bh * 0.5f), ImVec2(x0 + (x1 - x0) * frac, cy + bh * 0.5f), IM_COL32(255, 255, 255, 255));
                // the times centered on the bar by the digits' own height
                const ImFontGlyph* g0 = s_fontGame->FindGlyph('0');
                const float mid = g0 && s_fontGame->FontSize > 0.f ? (g0->Y0 + g0->Y1) * 0.5f * (px / s_fontGame->FontSize) : px * 0.46f;
                shadowText(px, ImVec2(x0 - gap - textWidth(s_fontGame, px, elBuf, track), cy - mid), IM_COL32(255, 255, 255, 255), elBuf, track, 1.f);
                shadowText(px, ImVec2(x1 + gap, cy - mid), IM_COL32(255, 255, 255, 255), remBuf, track, 1.f);
            }
            if (mv.paused) {  // the pause menu's rows (the game draws them: CONTINUE at y 230, BACK 264)
                const ImVec2 mp(raw.x, raw.y);
                const bool click = raw.left;
                for (int i = 0; i < 2; i++) {
                    const float ry = (i ? 264.f : 230.f) - 18.f;
                    if (mp.x >= ox + 220.f * sx && mp.x <= ox + 420.f * sx && mp.y >= oy + (ry - 14.f) * sy && mp.y <= oy + (ry + 14.f) * sy)
                        moviePauseMouse(i, click);
                }
            }
        }
        // medal progress: the mission's numbers against the best medal still within reach, below the
        // radar at the HUD's right edge, framed like the weapon's card in the corner (4:3: further
        // down on the pause screen, whose objectives reach that far)
        if (const MedalOverlay md = medalOverlay(); md.active) {
            float ox, oy, sx, sy;
            gameBox(ox, oy, sx, sy);
            const float H = sy * float(std::clamp(viXfbLines(), 200u, 528u)), u = H / 480.f;  // (u: the HUD's own pixel)
            float right = ox + 640.f * sx;
            if (s.hudEdges && s.aspect != settings::Aspect::R4_3) {
                const float mid = ox + 320.f * sx, a = displayAspect() > 0.f ? displayAspect() : io.DisplaySize.x / std::max(io.DisplaySize.y, 1.f);
                const float fw = std::min(io.DisplaySize.x, H * a);
                right = mid + (fw / H >= kThreeScreens ? H * 16.f / 9.f : fw) * 0.5f;
            }
            const float w = 158.f * u, pad = 8.f * u, px = 12.5f * u, step = 14.5f * u, head = 15.f * u, sp = 0.3f * u;
            const float x1 = right - 20.f * u, x0 = x1 - w, y0 = oy + (md.paused && right - (ox + 320.f * sx) < 340.f * u ? 336.f : 182.f) * u, y1 = y0 + pad * 1.6f + head + step * 6.f;
            constexpr ImU32 kMedal[5] = {0, 0, IM_COL32(214, 138, 78, 255), IM_COL32(206, 212, 222, 255), IM_COL32(255, 205, 50, 255)};
            constexpr ImU32 kGreen = IM_COL32(120, 226, 96, 255), kRed = IM_COL32(255, 84, 60, 255), kWhite = IM_COL32(240, 240, 240, 255);
            panel(fg, ImVec2(x0, y0), ImVec2(x1, y1), 8.f * u, IM_COL32(6, 6, 4, 135), IM_COL32(0, 0, 0, 150), IM_COL32(222, 150, 20, 170), 1.2f * u);
            // the medal
            // (md.tier / md.dropped: 2 bronze, 3 silver, 4 gold)
            const auto tierText = [](int tier) {
                return tier == 4 ? lang::text("MEDAL_GOLD") : tier == 3 ? lang::text("MEDAL_SILVER") : lang::text("MEDAL_BRONZE");
            };
            std::string titleText;
            ImU32 col = kMedal[md.tier];
            const float blink = 0.55f + 0.45f * std::sin(t * 9.f);
            if (md.dropped) {
                titleText = lang::text("MEDAL_LOST", {tierText(md.dropped)});
                col = alpha(kRed, int(120.f + 135.f * blink));
            } else if (md.gone) {
                titleText = lang::text("MEDAL_NONE");
                col = kRed;
            } else
                titleText = tierText(md.tier);
            const char* title = titleText.c_str();
            const float ty = y0 + pad * 0.6f, r = 5.2f * u;
            const ImVec2 dot(x0 + pad + r, ty + head * 0.52f);
            fg->AddCircleFilled(dot, r, md.dropped ? kMedal[md.dropped] : kMedal[md.tier], 24);
            fg->AddCircle(dot, r, IM_COL32(0, 0, 0, 150), 24, 1.f * u);
            if (md.gone || md.dropped) fg->AddLine(ImVec2(dot.x - r, dot.y + r), ImVec2(dot.x + r, dot.y - r), kRed, 1.8f * u);
            shadowText(head, ImVec2(x0 + pad + r * 2.f + 5.f * u, ty), col, title, sp, 1.f);
            if (md.held && !md.dropped) {
                const std::string earnedText = lang::text("MEDAL_EARNED");
                const char* earned = earnedText.c_str();
                shadowText(px * 0.85f, ImVec2(x1 - pad - textWidth(s_fontGame, px * 0.85f, earned, sp), ty + head * 0.12f), alpha(kWhite, 150), earned, sp, 1.f);
            }
            for (int i = 0; i < 6; i++) {
                const MedalOverlay::Row& row = md.rows[i];
                const float y = y0 + pad * 0.8f + head + step * float(i);
                const ImU32 rc = row.state == MedalOverlay::Lost    ? kRed
                                 : row.state == MedalOverlay::Close ? kAmber
                                 : row.state == MedalOverlay::Met   ? kGreen
                                                                    : kWhite;
                shadowText(px, ImVec2(x0 + pad, y), alpha(kWhite, 205), row.label, sp, 1.f);
                shadowText(px, ImVec2(x1 - pad - textWidth(s_fontGame, px, row.goal, sp), y), alpha(kMedal[md.tier], 225), row.goal, sp, 1.f);
                shadowText(px, ImVec2(x1 - pad - 36.f * u - textWidth(s_fontGame, px, row.now, sp), y), rc, row.now, sp, 1.f);
            }
        }
        // press B to skip: the hint in the bottom-right corner after another button is pressed in a cutscene
        const CutsceneSkipOverlay sk = cutsceneSkipOverlay();
        if (sk.visible) {
            const float a = sk.alpha, px = 38.f * ui, track = 1.f * ui, r = 18.f * ui, gap = 14.f * ui;
            // the button: the controller's face bound to GameCube B, or the keyboard's key
            const bool pad = s_anyGamepad;
            const std::string keyName = pad ? std::string() : keyForGcB();
            const std::string label = pad || keyName.empty() ? lang::text("SKIP_PRESS") : lang::text("SKIP_PRESS_KEY", {keyName});
            const float labelW = textWidth(s_fontGame, px, label.c_str(), track);
            const float x0 = io.DisplaySize.x - 36.f * ui - (r * 2.f + gap + labelW), cy = io.DisplaySize.y - 44.f * ui;
            const ImVec2 c(x0 + r, cy);
            fg->AddCircle(c, r, IM_COL32(0, 0, 0, int(140 * a)), 32, 4.5f * ui);
            fg->AddCircle(c, r, IM_COL32(255, 255, 255, int(115 * a)), 32, 3.f * ui);
            const ImU32 gc = alpha(IM_COL32(255, 255, 255, 255), int(255 * a));
            const float gR = 7.5f * ui, gT = 2.6f * ui;
            if (pad) switch (const char glyph = buttonGlyphForGcB(); glyph) {
            case 'x':
                fg->AddLine(ImVec2(c.x - gR, c.y - gR), ImVec2(c.x + gR, c.y + gR), gc, gT);
                fg->AddLine(ImVec2(c.x + gR, c.y - gR), ImVec2(c.x - gR, c.y + gR), gc, gT);
                break;
            case 'o': fg->AddCircle(c, gR * 1.05f, gc, 24, gT); break;
            case 's': fg->AddRect(ImVec2(c.x - gR, c.y - gR), ImVec2(c.x + gR, c.y + gR), gc, 0.f, 0, gT); break;
            case 't':
                fg->AddTriangle(ImVec2(c.x, c.y - gR * 1.15f), ImVec2(c.x + gR * 1.1f, c.y + gR * 0.85f),
                                ImVec2(c.x - gR * 1.1f, c.y + gR * 0.85f), gc, gT);
                break;
            default: {
                const char txt[2] = {glyph, 0};
                const float bPx = 22.f * ui;
                shadowText(bPx, ImVec2(c.x - textWidth(s_fontGame, bPx, txt, 0.f) * 0.5f, c.y - bPx * 0.5f), gc, txt, 0.f, a);
            }
            }
            shadowText(px, ImVec2(x0 + r * 2.f + gap, cy - px * 0.5f),
                       IM_COL32(255, 255, 255, int(255 * a)), label.c_str(), track, a);
        }
        // the audio commentary: paused, or for 6 s after a line starts, which button pauses it
        const CommentaryOverlay co = commentaryOverlay();
        if (co.active && (co.paused || co.secs < 6.0)) {
            const std::string key = hotkeys::label(settings::HkCommentary, s_anyGamepad);
            const std::string line1Text = co.paused ? lang::text("COMMENTARY_PAUSED") : lang::text("COMMENTARY");
            const char* line1 = line1Text.c_str();
            const std::string line2 = co.paused ? lang::text("COMMENTARY_RESUME", {key}) : lang::text("COMMENTARY_PAUSE", {key});
            const float px1 = 38.f * ui, px2 = 28.f * ui, t1 = 1.f * ui, t2 = 0.8f * ui;
            const float cx = io.DisplaySize.x * 0.5f, y0 = io.DisplaySize.y - 90.f * ui;
            const float fade = co.paused ? 1.f : float(std::clamp(6.0 - co.secs, 0.0, 1.0));
            shadowText(px1, ImVec2(cx - textWidth(s_fontGame, px1, line1, t1) * 0.5f, y0),
                       co.paused ? IM_COL32(185, 190, 198, int(240 * fade)) : IM_COL32(235, 215, 125, int(255 * fade)), line1, t1, fade);
            if (key != "-")
                shadowText(px2, ImVec2(cx - textWidth(s_fontGame, px2, line2.c_str(), t2) * 0.5f, y0 + px1 + 4.f * ui),
                           co.paused ? IM_COL32(155, 160, 168, int(225 * fade)) : IM_COL32(255, 255, 255, int(245 * fade)), line2.c_str(), t2, fade);
        }
    }
    // save state messages: 2.5 s at the top, fading out
    if (!s_toast.empty()) {
        const double age = double(now - s_toastTb) / double(kTbClock);
        if (age < 2.5) {
            const float a = age < 2.0 ? 1.f : float((2.5 - age) / 0.5);
            const float px = 24.f * ui;
            const float tw = textWidth(s_font, px, s_toast.c_str(), 3.f * ui);
            // (under a mod toolbar at the top: the level editor's buttons hid it, 2026-12-02)
            const float below = s_toolbarBottom > 0.f ? s_toolbarBottom + 14.f * ui + px * 0.5f + 12.f * ui : 0.f;
            const ImVec2 c(io.DisplaySize.x * 0.5f, std::max(64.f * ui, below));
            const ImVec2 pa(c.x - tw * 0.5f - 22.f * ui, c.y - px * 0.5f - 12.f * ui),
                pb(c.x + tw * 0.5f + 22.f * ui, c.y + px * 0.5f + 12.f * ui);
            panel(fg, pa, pb, 10.f * ui, alpha(IM_COL32(8, 18, 38, 255), int(225 * a)), alpha(IM_COL32(2, 6, 14, 255), int(235 * a)),
                  alpha(kGold, int(200 * a)), 1.5f * ui);
            drawText(fg, s_font, px, ImVec2(c.x - tw * 0.5f, c.y - px * 0.55f), alpha(kGold, int(255 * a)), s_toast.c_str(),
                     3.f * ui);
        } else {
            s_toast.clear();
        }
    }
    // RetroAchievements pop-ups: top right, stacked, 5 s each (only the first few at a time)
    {
        auto& list = ra::popups();
        const double secs = double(now) / double(kTbClock);
        constexpr double kShow = 5.0;
        float y = 18.f * ui;
        int shown = 0;
        for (auto it = list.begin(); it != list.end() && shown < 3; shown++) {
            if (it->shownAt < 0) it->shownAt = secs;
            const double age = secs - it->shownAt;
            if (age > kShow) {
                it = list.erase(it);
                continue;
            }
            const float a = float(std::min({1.0, age / 0.25, (kShow - age) / 0.5}));
            const float px = 19.f * ui, tpx = 16.f * ui, badge = 64.f * ui, padIn = 12.f * ui;
            // the text: a title line, then the text's lines (split at '\n')
            std::vector<std::string> lines;
            for (size_t p0 = 0; p0 <= it->text.size();) {
                const size_t nl = it->text.find('\n', p0);
                lines.push_back(it->text.substr(p0, nl == std::string::npos ? std::string::npos : nl - p0));
                if (nl == std::string::npos) break;
                p0 = nl + 1;
            }
            float tw = textWidth(s_font, tpx, it->title.c_str(), 2.f * ui);
            for (const auto& l : lines) tw = std::max(tw, textWidth(s_font, px, l.c_str(), 0.f));
            void* tex = ra::image(it->badgeUrl);
            const float textX = it->badgeUrl.empty() ? padIn : padIn * 2.f + badge;
            const float w = std::min(textX + tw + padIn * 1.5f, io.DisplaySize.x * 0.6f);
            const float h = std::max(badge, tpx + 6.f * ui + float(lines.size()) * (px + 4.f * ui)) + padIn * 2.f;
            const float slide = (1.f - std::min(1.f, float(age / 0.25))) * 40.f * ui;
            const ImVec2 pa(io.DisplaySize.x - w - 18.f * ui + slide, y), pb(pa.x + w, y + h);
            panel(fg, pa, pb, 10.f * ui, alpha(IM_COL32(8, 18, 38, 255), int(230 * a)), alpha(IM_COL32(2, 6, 14, 255), int(240 * a)),
                  alpha(kGold, int(200 * a)), 1.5f * ui);
            if (tex)
                fg->AddImage(ImTextureID(uintptr_t(tex)), ImVec2(pa.x + padIn, pa.y + padIn),
                             ImVec2(pa.x + padIn + badge, pa.y + padIn + badge), ImVec2(0, 0), ImVec2(1, 1), alpha(IM_COL32_WHITE, int(255 * a)));
            float ty = pa.y + padIn;
            drawText(fg, s_font, tpx, ImVec2(pa.x + textX, ty), alpha(kAmber, int(255 * a)), it->title.c_str(), 2.f * ui);
            ty += tpx + 6.f * ui;
            for (size_t i = 0; i < lines.size(); i++) {
                drawText(fg, s_font, px, ImVec2(pa.x + textX, ty), alpha(i == 0 ? kGold : kText, int(255 * a)), lines[i].c_str(), 0.f);
                ty += px + 4.f * ui;
            }
            y = pb.y + 10.f * ui;
            ++it;
        }
    }
    guiDragFrame();  // (a mod GUI's drag ends once the button is up)
    if (!s_open && !s_launcher) drawModToolbars(fg, ui, t);  // (Lua mods' toolbars, ui.toolbar: lua_play.cpp)
    else modui::setToolbarRects({});
    drawModTray(fg, compactUi(ui), t, s_font, s_fontGame, !s_open && !s_launcher);  // (a Lua mod's card tray, ui.tray)
    if (!s_open && !s_launcher) drawAwardPanel(fg, ui);    // (a custom level's end screen: award_screen.h, 2026-12-18)
    if (!s_open && !s_launcher) drawModWindow(fg, ui, t);  // (a Lua mod's window: lua_play.cpp)
    if (!s_open && !s_launcher) mouse::draw(fg, ui);  // (mouse flying's cursor: mouse_flight.cpp)
    if (!s_open && !s_launcher) wingcmd::draw(fg, ui);  // (a mod's wingman lock icon and prompt: wingman_cmd.cpp)
    if (!s_open && !s_launcher) targetcomp::draw(fg, ui);  // (RS hold-to-lock missiles' red arrows: target_comp.cpp)
    if (!s_open && !s_launcher) hudui::draw(fg, ui);  // (mods' HUD panels, hud.panel: lua_hud.cpp)
    // (the free camera's status, panel and tools: free_cam.cpp; not over a custom cutscene playing)
    if (!s_open && !s_launcher && !cutscene::playing()) freecam::draw(fg, ui);
    if (!s_open && !s_launcher && !cutscene::playing()) hangarbay::draw(fg, ui);  // (a hangar bay's marks and pointer: hangar_bay.cpp)
    ext::draw(s_open, s_launcher);  // (tools' windows over the game: ext.h)
    if (s_open && !drawMenu(s, t)) {
        logf("menu", "controller B: close");
        setOpen(false);
    }
    if (s_open) bindSelfTest();
    padSelfTest();
}

void cleanViewFrame() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->WithinFrameScope || s_open || s_launcher || !hudui::cleanView()) return;
    // every window out of this frame's draw (Begin works Hidden out again each frame; a hidden window is not hovered,
    // so it takes no clicks either)
    for (ImGuiWindow* w : ctx->Windows) w->Hidden = true;
    // the overlays drawn straight on the screen: emptied (taken afresh, as the frame's first use does), the cutscene
    // letterboxes drawn again
    for (ImGuiViewportP* vp : ctx->Viewports) vp->BgFgDrawListsLastFrame[0] = vp->BgFgDrawListsLastFrame[1] = -1;
    (void)ImGui::GetForegroundDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    drawCinemaBars(bg, io.DisplaySize.x, io.DisplaySize.y);
    cutscene::drawBars(bg, io.DisplaySize.x, io.DisplaySize.y);
}

}  // namespace rt::gfx

namespace rt::modui {
float topToolbarBottom() { return rt::gfx::s_toolbarBottom; }  // (mod_ui.h)
}  // namespace rt::modui
