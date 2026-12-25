// multiplayer.*: hosting, joining and the list of open games of online co-op, for menus\multiplayer.lua. What goes online is
// coop_net.cpp's; the options are settings: listed and direct are on
// upstream's own pages too (coop_menu.cpp), spectators only here.
//
// Only the game's own menus (menus\*.lua) and the built-in tools may connect, host or change the options: a mod must not
// open a connection by itself. Any mod may read get_status and get_options.
//
// Threads: the game's thread (Lua); coop_net.h's functions return at once.
#include "lua_coop.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <string>

#include "coop.h"
#include "coop_net.h"
#include "lua_core.h"
#include "settings.h"

namespace rt::lua::coopapi {
namespace {

void builtInOnly(const char* what) {
    const int mod = currentMod();
    if (mod >= 0 && (modCore(mod) || strncmp(modName(mod), "menus/", 6) == 0)) return;
    throw sol::error(std::string(what) + ": only the game's own menus can do this, not a mod");
}

// words from another player: plain letters, not too many
std::string plain(const std::string& s, size_t most) {
    std::string out;
    for (const char ch : s)
        if (ch >= ' ' && ch < 0x7F && out.size() < most) out += ch;
    return out;
}

}  // namespace

void bind(sol::state& lua) {
    sol::table mp = lua.create_named_table("multiplayer");
    mp["is_available"] = [] { return coopnet::available(); };
    mp["get_status"] = [](sol::this_state ts) {
        sol::table t = sol::state_view(ts).create_table();
        t["active"] = coopnet::active();
        t["hosting"] = coopnet::active() && coopnet::hosting();
        t["linked"] = coopnet::linked();
        t["failed"] = coopnet::failed();
        t["code"] = coopnet::code();
        t["text"] = coopnet::status();
        t["partner"] = plain(coop::partnerName(), 16);
        t["ping"] = coopnet::roundTripMs();
        t["spectators"] = coopnet::spectators();
        t["follow"] = coop::followsHost();
        return t;
    };
    // the open games as last heard, and how many lists have come so far (a new number: a new list)
    mp["get_rooms"] = [](sol::this_state ts) -> std::tuple<sol::table, unsigned> {
        builtInOnly("multiplayer.get_rooms");
        sol::state_view L(ts);
        sol::table list = L.create_table();
        const unsigned heard = coopnet::roomsHeard();
        int i = 1;
        for (const coopnet::Room& r : coopnet::rooms()) {
            sol::table t = L.create_table();
            t["code"] = r.code;
            t["name"] = plain(r.name, 16);
            t["about"] = plain(r.about, 40);
            t["players"] = r.players, t["max"] = r.max;
            t["same_version"] = r.same;
            t["spectators"] = r.spectators;
            list[i++] = t;
        }
        return {list, heard};
    };
    mp["refresh_rooms"] = [] {
        builtInOnly("multiplayer.refresh_rooms");
        coopnet::refreshRooms();
    };
    mp["host"] = [] {
        builtInOnly("multiplayer.host");
        coop::open(true, "");
    };
    mp["join"] = [](const std::string& typed) {
        builtInOnly("multiplayer.join");
        const std::string code = coopnet::cleanCode(typed);
        if (code.empty()) return false;
        coop::open(false, code);
        return true;
    };
    mp["close"] = [] {
        builtInOnly("multiplayer.close");
        coopnet::close();
    };
    mp["copy_code"] = [] {
        builtInOnly("multiplayer.copy_code");
        const std::string code = coopnet::code();
        return !code.empty() && SDL_SetClipboardText(code.c_str());
    };
    mp["is_code"] = [](const std::string& typed) { return !coopnet::cleanCode(typed).empty(); };
    mp["get_options"] = [](sol::this_state ts) {
        sol::table t = sol::state_view(ts).create_table();
        t["listed"] = settings::get().coopListed;
        t["direct"] = settings::get().coopDirect;
        t["spectators"] = settings::get().coopSpectators;
        return t;
    };
    mp["set_options"] = [](const sol::table& t) {
        builtInOnly("multiplayer.set_options");
        settings::Settings& s = settings::get();
        s.coopListed = t.get_or("listed", s.coopListed);
        s.coopDirect = t.get_or("direct", s.coopDirect);
        s.coopSpectators = t.get_or("spectators", s.coopSpectators);
        settings::save();
    };
}

}  // namespace rt::lua::coopapi
