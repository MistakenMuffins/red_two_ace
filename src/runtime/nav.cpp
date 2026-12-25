// Where the player is and where "back" goes (nav.h): the stages, the menu place a custom level or the Custom
// Missions room was opened from, and the debug line (2026-12-11: "On: MENU, options", "On: HANGAR, RETURN:
// EXTRAS").
#include "nav.h"

#include "custom_level.h"
#include "game_addrs.h"
#include "lang.h"
#include "ext.h"
#include "lua_core.h"
#include "lua_menu.h"
#include "mission_select.h"
#include "runtime.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <mutex>

namespace rt::nav {
namespace {

// MissionSelectUpdate's own state (r13-0x4A04; MissionSelectInit sets 0): 0 moving over the mission grid, 2 a prompt on
// the grid, 3 the craft select (A made its object, CraftSelectCreate? 7FD871A0), 4 the grid with the mission's panels and
// video up (MissionPanelsShow?). Only 3 is the hangar: "!= 0" called the grid with its panels up craft select (2026-12-11)
constexpr gaddr::GameAddr kSelectState{0x8009639Cu};
constexpr u32 kSelectCraft = 3;

Place s_menu;        // the last menu place shown (what a level or the room opened now goes back to)
Place s_level;       // where the running custom level goes back to
Place s_room;        // where the Custom Missions room goes back to
bool s_levelSet = false;
std::string s_stage, s_screen, s_return;  // shown now (frame)

std::mutex s_textMu;
std::string s_text;
std::string s_onScreen;  // its screen part ("main", "mission_select", a level id): automated runs wait for one
std::atomic<int> s_debug{-1};  // nav.debug(on): -1 = the tool's own setting

std::string upper(std::string s) {
    for (char& ch : s) ch = char(std::toupper(u8(ch)));
    return s;
}

// The game screens a menu place can be (the front end's real pages, not its passing screens: the attract demo,
// Select Mission 27 on the way to a level, the results 28-34, the boot screens)
bool menuPage(int screen) {
    return screen == 4 || (screen >= 6 && screen <= 20) || screen == 23 || screen == 24 || screen == 35 || screen == 36;
}

std::string gameScreenText(int screen) {
    const std::string n = lua::menu::gameScreenName(screen);
    if (!n.empty()) return n;
    switch (screen) {
    case 0: return "license";
    case 21: return "press_start";
    case 22: return "copyright";
    case 24: return "save_name";
    case 25: return "are_you_sure";
    case 26: return "erase";
    case 28: case 29: case 30: case 31: case 32: case 33: case 34: return "results";
    case 37: return "ending";
    default: break;
    }
    char b[16];
    snprintf(b, sizeof b, "screen %d", screen);
    return b;
}

}  // namespace

std::string placeName(const Place& p) {
    if (p.kind != "menu") return p.kind;
    if (!p.luaScreen.empty()) return p.luaScreen;
    if (p.screen == 4) return "main_menu";
    return gameScreenText(p.screen);
}

std::string backText(const Place& p) {
    // (menus\text\<code>.lua: BACK_TO_MISSIONS, BACK_TO_MISSION_SELECT, BACK_TO = "BACK TO %1" and the page's own
    // name as SCREEN_<NAME>, such as SCREEN_EXTRAS)
    if (p.kind == "missions") return lang::text("BACK_TO_MISSIONS");
    if (p.kind == "mission_select") return lang::text("BACK_TO_MISSION_SELECT");
    const std::string id = upper(placeName(p));
    std::string n = id;
    for (char& ch : n)
        if (ch == '_') ch = ' ';
    return lang::text("BACK_TO", {lang::textOr("SCREEN_" + id, n)});
}

void frame(Ctx& c) {
    (void)c;
    const u32 mode = rd32(gaddr::kMainMode);
    std::string stage, screen, ret;
    if (mode == 6 || mode == 7) {
        const int n = int(rd8(gaddr::kScreenByte));
        const std::string lua = lua::menu::shownScreen();
        stage = "MENU";
        screen = !lua.empty() ? lua : gameScreenText(n);
        // (a Lua screen of its own is remembered by name; a game screen, also one menu.replace builds, by number)
        if (lua::menu::luaScreenExists(lua)) s_menu = Place{"menu", lua, 3, lua::menu::cursorRow()};
        else if (menuPage(n)) s_menu = Place{"menu", "", n, lua::menu::cursorRow()};
        ret = lua::menu::backName();
    } else if (mode == 5) {
        stage = "MENU", screen = "intro";
    } else if (mode == 2) {
        if (missionsel::inRoom()) {
            const std::string name = missionsel::roomName();
            stage = name.empty() ? "MISSION SELECT" : "MENU", screen = name.empty() ? "custom_missions" : name, ret = placeName(s_room);
        } else if (rd32(kSelectState) == kSelectCraft) stage = "HANGAR", screen = "craft_select", ret = "mission_select";
        else stage = "MISSION SELECT", screen = "mission_select";
    } else if (mode == 3 || mode == 1) {
        const std::string id = level::currentId();
        if (mode == 1 || (id.empty() && level::loading())) {
            stage = "LOADING", screen = !level::loadingId().empty() ? level::loadingId() : "";
        } else if (!id.empty()) {
            const std::string st = level::stageName();
            stage = st == "hangar" ? "HANGAR" : st == "editor" ? "EDITOR" : "MISSION";
            screen = id, ret = placeName(s_level);
        } else {
            char b[16];
            snprintf(b, sizeof b, "l%02u", rd32(gaddr::kMission));
            stage = "MISSION", screen = b, ret = "mission_select";
        }
        if (mode == 3 && rd32(gaddr::kGameState) == 2 && !ext::pauseCovered()) screen = stage + " " + screen, stage = "PAUSE";
    } else {
        stage = "LOADING";
    }
    if (stage != s_stage || screen != s_screen || ret != s_return) {
        logf("nav", "on: %s%s%s%s%s", stage.c_str(), screen.empty() ? "" : ", ", screen.c_str(), ret.empty() ? "" : ", return: ",
             ret.c_str());
        s_stage = stage, s_screen = screen, s_return = ret;
    }
    std::string text = "On: " + stage;
    if (!screen.empty()) text += ", " + screen;
    if (!ret.empty()) text += ", RETURN: " + upper(ret);
    std::lock_guard lk(s_textMu);
    s_text = std::move(text);
    s_onScreen = screen;
}

std::string currentScreen() {
    std::lock_guard lk(s_textMu);
    return s_onScreen;
}

std::string debugText() {
    std::lock_guard lk(s_textMu);
    return s_text;
}
int debugSwitch() { return s_debug.load(std::memory_order_relaxed); }

void noteLevelStart(bool fromRoom, bool fromLevel) {
    if (fromLevel && s_levelSet) return;  // (the editor's LOAD: the next level keeps this one's way back)
    if (fromRoom) s_level = Place{"missions"};
    else s_level = s_menu;
    s_levelSet = true;
    logf("nav", "custom level started: back goes to %s", placeName(s_level).c_str());
}

void noteRoomOpen() {
    s_room = s_menu;
    logf("nav", "custom missions room opened: back goes to %s", placeName(s_room).c_str());
}

const Place& levelReturn() { return s_level; }

std::string setLevelReturn(const std::string& where) {
    Place p;
    if (where == "missions" || where == "mission_select") p.kind = where;
    else if (where == "main_menu" || where == "main") p.screen = 4;
    else if (lua::menu::luaScreenExists(where)) p.luaScreen = where, p.screen = 3;
    else if (const int n = lua::menu::gameScreenNumber(where); n >= 0 && menuPage(n)) p.screen = n;
    else return "\"" + where + "\" is not \"missions\", \"mission_select\", \"main_menu\" or a menu screen's name";
    s_level = p;
    s_levelSet = true;
    logf("nav", "level.set_return: back goes to %s", placeName(p).c_str());
    return "";
}

void toMenu(const Place& p) {
    if (p.kind != "menu" || (p.luaScreen.empty() && p.screen == 4)) return;  // (the main menu itself: nothing more)
    lua::menu::returnTo(p.luaScreen, p.screen, p.row);
    logf("nav", "back to the menus: on to %s once the main menu is up", placeName(p).c_str());
}

void leaveRoom() { toMenu(s_room); }

void bind(sol::state& lua) {
    sol::table nav = lua.create_named_table("nav");
    // nav.current() -> {stage = "MENU", screen = "options", back = "main_menu"}: where the player is (the debug line's
    // words; back is "" where the game decides)
    nav["current"] = [](sol::this_state ts) {
        sol::state_view L(ts);
        sol::table t = L.create_table();
        t["stage"] = s_stage, t["screen"] = s_screen, t["back"] = s_return;
        return t;
    };
    // nav.debug(on): the debug line on / off for this session (nil: back to the setting); a developer tool shows it
    // (debugSwitch), so without one it does nothing
    nav["debug"] = [](sol::object on) {
        s_debug.store(on.is<bool>() ? (on.as<bool>() ? 1 : 0) : -1, std::memory_order_relaxed);
    };
}

}  // namespace rt::nav
